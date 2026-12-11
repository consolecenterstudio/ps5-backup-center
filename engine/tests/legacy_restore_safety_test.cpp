#include "accounts/accounts.hpp"
#include "core/fs.hpp"
#include "files/files.hpp"
#include "images/images.hpp"
#include "saves/garlic_core.h"
#include "saves/inspect.hpp"
#include "saves/operations.hpp"
#include "saves/restore.hpp"
#include "saves/restore_state.hpp"
#include "saves/switch_import.hpp"
#include "saves/verified_restore.hpp"
#include "tasks/tasks.hpp"

#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <mutex>
#include <thread>

namespace pbc::saves {
bool locked_incoming_allowed(const std::string& state_dir, std::string& error);
}
#define restore_incoming_allowed locked_incoming_allowed
#include "../src/saves/restore.cpp"
#undef restore_incoming_allowed

using pbc::Json;
namespace {
struct Fixture {
    std::string mode, mounted;
    std::atomic<unsigned> imports{0}, finishes{0}, recoveries{0};
    int game = 0;
    std::mutex mutex;
    std::condition_variable cv;
    bool entered = false, released = false;
} fixture;
constexpr const char* receiving = "/user/home/00000001/savedata_prospero/PPSA00001/sdimg_slot";
void check(bool ok, const char* why) { if (!ok) { std::cerr << why << '\n'; std::exit(1); } }
void write(const std::string& path, const std::string& value) {
    check(pbc::fs::write_atomic(pbc::fs::host(path), value), "write legacy restore fixture");
}
Json read_json(const std::string& path) {
    std::string text; Json value;
    check(pbc::fs::read(pbc::fs::host(path), text) && Json::parse(text, value), "read durable legacy restore task"); return value;
}
void block() {
    std::unique_lock<std::mutex> lock(fixture.mutex);
    fixture.entered = true; fixture.cv.notify_all();
    check(fixture.cv.wait_for(lock, std::chrono::seconds(5), [] { return fixture.released; }), "release blocked platform operation");
}
void wait_blocked() {
    std::unique_lock<std::mutex> lock(fixture.mutex);
    check(fixture.cv.wait_for(lock, std::chrono::seconds(5), [] { return fixture.entered; }), "platform operation reached fixture barrier");
}
void release() { std::lock_guard<std::mutex> lock(fixture.mutex); fixture.released = true; fixture.cv.notify_all(); }
pbc::saves::RestoreSaveRequest setup(const std::string& root, const std::string& mode = "", bool two = false) {
    fixture.mode = mode; fixture.mounted.clear(); fixture.imports = 0; fixture.finishes = 0; fixture.recoveries = 0;
    fixture.game = mode == "game_running" ? 1 : mode == "game_unknown" ? -1 : 0;
    fixture.entered = fixture.released = false;
    write(root + "/source/sdimg_slot", "incoming");
    if (two) write(root + "/source/sdimg_zslot", "incoming second slot");
    write(receiving, "receiving");
    pbc::saves::RestoreSaveRequest request;
    request.images_dir = root + "/source"; request.user_id = "00000001"; request.title_id = "PPSA00001"; request.state_dir = root + "/state";
    return request;
}
Json task_request(const pbc::saves::RestoreSaveRequest& request) {
    Json value = Json::object(); value.set("images_dir", request.images_dir); value.set("user_id", request.user_id);
    value.set("title_id", request.title_id); value.set("state_dir", request.state_dir); value.set("check_only", request.check_only); return value;
}
void save_task(const Json& request, const Json& report, const std::string& code, pbc::tasks::State state = pbc::tasks::State::failed) {
    pbc::tasks::Task task; task.id = "restore"; task.type = pbc::tasks::Type::restore_save; task.state = state;
    task.request = request; task.report = report; task.code = code; task.started = 1; task.finished = state == pbc::tasks::State::failed ? 2 : 0;
    write(request["state_dir"].as_string() + "/tasks/task-restore.json", task.to_json(true).dump());
}
pbc::tasks::Task wait_finished(pbc::tasks::Queue& queue, const std::string& id) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    for (;;) {
        pbc::tasks::Task task; check(queue.get(id, task), "queued restore exists");
        if (task.state == pbc::tasks::State::done || task.state == pbc::tasks::State::failed) return task;
        check(std::chrono::steady_clock::now() < deadline, "queued restore reached a terminal state");
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
}
void terminal_failures() {
    for (const std::string mode : {"game_running", "game_unknown", "first_import", "account_mismatch", "second_preflight", "finish_failure", "stopped"}) {
        const auto root = "/terminal/" + mode;
        const auto request = setup(root, mode, mode == "second_preflight");
        const std::atomic<bool> stop{mode == "stopped"};
        const auto result = pbc::saves::restore_save(request, nullptr, stop);
        const bool no_write = mode != "second_preflight" && mode != "finish_failure";
        check(!result.ok && result.report["no_live_write"].as_bool() == no_write, "restore proof follows the first possible live write across all slots");
        save_task(task_request(request), result.report, result.code);
        pbc::tasks::Queue queue(pbc::fs::host(request.state_dir + "/tasks"));
        check(queue.load(), "reload failed restore"); pbc::tasks::Task task; check(queue.get("restore", task), "failed restore retained");
        check(task.state == (no_write ? pbc::tasks::State::failed : pbc::tasks::State::paused), "harmless terminal failures stay terminal; possible writes need reconciliation");
        check(pbc::saves::restore_recovery_status(request.state_dir)["incoming_paused"].as_bool() != no_write, "only possible live writes pause incoming saves on restart");
        check(queue.resume("restore") == no_write, "only a proven harmless failure may be manually retried");
    }
    for (const std::string mode : {"legacy_game_running", "legacy_preflight", "stale_running_proof", "requires_recovery"}) {
        auto request = setup("/migration/" + mode); Json report = Json::object();
        const bool safe = mode == "legacy_game_running";
        if (mode == "stale_running_proof" || mode == "requires_recovery") report.set("no_live_write", true);
        if (mode == "requires_recovery") report.set("requires_recovery", true);
        save_task(task_request(request), report, mode == "legacy_preflight" ? "preflight" : "game_running",
                  mode == "stale_running_proof" ? pbc::tasks::State::running : pbc::tasks::State::failed);
        pbc::tasks::Queue queue(pbc::fs::host(request.state_dir + "/tasks")); check(queue.load(), "reload older restore proof");
        pbc::tasks::Task task; check(queue.get("restore", task), "older restore retained");
        check(task.state == (safe ? pbc::tasks::State::failed : pbc::tasks::State::paused), "migration never guesses that a per-slot failure or active attempt made no writes");
    }
}
void paused_download() {
    const auto request = setup("/download", "download");
    pbc::tasks::Queue queue(pbc::fs::host(request.state_dir + "/tasks"));
    queue.open_remote = [](const std::string&, std::string&) { return pbc::store::local(); };
    Json body = task_request(request); body.set("remote", "fixture"); body.set("bundle", "/incoming");
    const auto id = queue.add_restore_save(body, "download"); queue.start(); wait_blocked();
    std::string error;
    { std::lock_guard<std::recursive_mutex> native_operation(pbc::saves::operation_mutex());
      check(pbc::saves::restore_pause_incoming(request.state_dir, "native", "native recovery failed", error), "persist concurrent native pause"); }
    release(); const auto task = wait_finished(queue, id); queue.stop();
    check(task.state == pbc::tasks::State::failed && task.code == "restore_reconciliation_required" &&
          task.report["no_live_write"].as_bool() && fixture.imports == 0 && fixture.finishes == 0, "legacy restore rechecks pause under its operation lock after downloading");
    std::string bytes; check(pbc::fs::read(pbc::fs::host(receiving), bytes) && bytes == "receiving", "paused incoming restore leaves the receiving save unchanged");
}
void paused_exceptions() {
    auto request = setup("/exceptions"); std::string error;
    check(pbc::saves::restore_pause_incoming(request.state_dir, "native", "requires recovery", error), "prepare paused console");
    request.check_only = true;
    pbc::tasks::Queue checks(pbc::fs::host(request.state_dir + "/checks"));
    const auto check_id = checks.add_restore_save(task_request(request), "check"); checks.start();
    check(wait_finished(checks, check_id).state == pbc::tasks::State::done, "check-only inspection remains available while incoming saves are paused"); checks.stop();
    check(fixture.imports == 1 && fixture.finishes == 0, "check-only exception never imports into live saves");
    Json recovery = task_request(request); recovery.set("check_only", false); recovery.set("recover_transaction", true);
    recovery.set("verified_transaction", true); recovery.set("transaction_id", "native"); recovery.set("sync_window", "window");
    pbc::tasks::Queue recoveries(pbc::fs::host(request.state_dir + "/recoveries"));
    recoveries.incoming_window_valid = [](const std::string& window) { return window == "window"; };
    const auto recovery_id = recoveries.add_restore_save(recovery, "recover"); recoveries.start();
    check(wait_finished(recoveries, recovery_id).state == pbc::tasks::State::done, "explicit guarded recovery remains reachable while incoming saves are paused"); recoveries.stop();
    check(fixture.recoveries == 1 && fixture.finishes == 0, "recovery exception uses its dedicated entry point");
}
void remote_refusal() {
    const auto request = setup("/offline"); Json body = task_request(request); body.set("remote", "offline");
    pbc::tasks::Queue queue(pbc::fs::host(request.state_dir + "/tasks"));
    const auto id = queue.add_restore_save(body, "offline"); queue.start();
    check(wait_finished(queue, id).report["no_live_write"].as_bool(), "failed download records that no restore began"); queue.stop();
    pbc::tasks::Queue restarted(pbc::fs::host(request.state_dir + "/tasks")); check(restarted.load(), "reload download refusal");
    pbc::tasks::Task task; check(restarted.get(id, task) && task.state == pbc::tasks::State::failed &&
        !pbc::saves::restore_recovery_status(request.state_dir)["incoming_paused"].as_bool(), "failed download stays terminal and does not pause the console");
}
void resumed_proof(const bool cancel) {
    const auto request = setup(cancel ? "/retry-cancel" : "/retry-pause", "blocking_finish");
    Json report = Json::object(); report.set("no_live_write", true);
    save_task(task_request(request), report, "game_running");
    pbc::tasks::Queue queue(pbc::fs::host(request.state_dir + "/tasks"));
    check(queue.load() && queue.resume("restore"), "manually retry a harmless failure"); queue.start(); wait_blocked();
    check(cancel ? queue.cancel("restore") : queue.pause("restore"), "interrupt a new attempt after a possible write");
    const auto persisted = read_json(request.state_dir + "/tasks/task-restore.json");
    check(!persisted["report"]["no_live_write"].as_bool(), "running attempt clears previous no-write proof durably before platform writes");
    pbc::tasks::Queue restarted(pbc::fs::host(request.state_dir + "/tasks"));
    check(restarted.load() && !restarted.resume("restore") &&
          pbc::saves::restore_recovery_status(request.state_dir)["incoming_paused"].as_bool(), "paused or cancelled possibly written retry cannot replay after restart");
    release(); queue.stop();
}
void native_handoff_queue_admission() {
    const std::string root = "/native-handoff";
    auto persist = [&](const std::string& id, pbc::tasks::Type type, const Json& request) {
        pbc::tasks::Task task; task.id = id; task.type = type; task.state = pbc::tasks::State::queued; task.title = id; task.request = request;
        write(root + "/tasks/task-" + id + ".json", task.to_json(true).dump());
    };
    Json save = Json::object(); save.set("user_id", "00000001"); save.set("title_id", "PPSA00001");
    persist("restore-save", pbc::tasks::Type::restore_save, save);
    Json generic = Json::object(), parts = Json::array(); parts.push("save"); generic.set("parts", parts);
    persist("restore-generic", pbc::tasks::Type::restore, generic);
    Json full = Json::object(), categories = Json::array(); categories.push("saves"); full.set("categories", categories);
    persist("restore-full", pbc::tasks::Type::restore, full);
    auto admit = [](const pbc::tasks::Task& task, std::string& error) {
        if (task.request["legacy_manual_reviewed"].as_bool()) return true;
        error = "native sync owns this queued save restore";
        return false;
    };
    pbc::tasks::Queue queue(pbc::fs::host(root + "/tasks")); queue.admit = admit;
    check(queue.load() && queue.pause_unadmitted() == 3, "native handoff pauses every persisted legacy save restore before worker startup");
    for (const char* id : {"restore-save", "restore-generic", "restore-full"}) {
        pbc::tasks::Task task; check(queue.get(id, task) && task.state == pbc::tasks::State::paused && task.code == "native_sync_review_required",
                                     "paused legacy restore is durable and visibly requires review");
    }
    check(!queue.resume("restore-save"), "an unreviewed remote resume cannot requeue a paused legacy save restore");
    check(queue.resume("restore-save", true), "a reviewed local resume explicitly records manual authority");
    pbc::tasks::Task reviewed; check(queue.get("restore-save", reviewed) && reviewed.state == pbc::tasks::State::queued &&
        reviewed.request["legacy_manual_reviewed"].as_bool(), "reviewed local resume records durable authority before requeueing");
    check(!queue.first_in_line("restore-save", false), "a remote priority action cannot inherit local restore authority");
    check(queue.get("restore-save", reviewed) && reviewed.state == pbc::tasks::State::paused &&
        !reviewed.request["legacy_manual_reviewed"].as_bool(), "remote priority action revokes local-only restore authority");
    check(queue.resume("restore-save", true), "local review can explicitly re-authorize a paused restore");
    check(queue.pause("restore-save") && !queue.resume("restore-save", false),
          "a remote retry cannot inherit a prior local-review marker");
    check(queue.get("restore-save", reviewed) && reviewed.state == pbc::tasks::State::paused &&
        !reviewed.request["legacy_manual_reviewed"].as_bool(), "remote retry revokes local-only restore authority durably");

    const std::string first_root = "/native-handoff-first";
    auto persist_first = [&](const std::string& id, pbc::tasks::Type type, const Json& request) {
        pbc::tasks::Task task; task.id = id; task.type = type; task.state = pbc::tasks::State::queued; task.title = id; task.request = request;
        write(first_root + "/tasks/task-" + id + ".json", task.to_json(true).dump());
    };
    persist_first("restore-first", pbc::tasks::Type::restore_save, save);
    pbc::tasks::Queue first(pbc::fs::host(first_root + "/tasks")); first.admit = admit;
    check(first.load() && !first.first_in_line("restore-first"), "priority cannot re-admit a queued legacy save restore");
    pbc::tasks::Task blocked; check(first.get("restore-first", blocked) && blocked.state == pbc::tasks::State::paused,
                                    "priority denial persists the same reviewed-pause state");
}
}  // namespace

namespace pbc::accounts {
std::vector<Account> list() { Account account; account.user_id = "00000001"; account.account_id = "0x1234567890abcdef"; return {account}; }
}
extern "C" void gc_set_log(void (*)(const char*)) {}
extern "C" int gc_probe_running_title(char out[16]) { std::snprintf(out, 16, "%s", fixture.game > 0 ? "PPSA12345" : ""); return fixture.game; }
extern "C" int gc_unmount() { fixture.mounted.clear(); return 0; }
extern "C" int gc_import_encrypted(const char* image, const char*, int, const char*, gc_import_info* out, char*, size_t) {
    ++fixture.imports; fixture.mounted = image; *out = {};
    if (fixture.mode == "first_import") return -1;
    std::snprintf(out->title_id, sizeof out->title_id, "PPSA00001");
    std::snprintf(out->dir_name, sizeof out->dir_name, "%s", std::string(pbc::fs::basename(image)).substr(6).c_str());
    out->user_account_known = 1; out->match = fixture.mode != "account_mismatch";
    out->user_account_id = 0x1234567890abcdefULL;
    out->sfo_zeroed = fixture.mode == "second_preflight" && fixture.finishes != 0; return 0;
}
extern "C" int gc_import_finish(const char*, const gc_finish_options*, gc_finish_info* out, char*, size_t) {
    ++fixture.finishes; *out = {}; out->db_ok = 1; out->account_id = 0x1234567890abcdefULL; write(receiving, "installed");
    if (fixture.mode == "blocking_finish") block();
    return fixture.mode == "finish_failure" ? -1 : 0;
}
extern "C" int gc_mount_save(const char*, gc_mount_info* out, char*, size_t) { *out = {}; out->sfo_ok = out->files = out->owner_fields_known = 1; out->user_id = 1; out->account_id = 0x1234567890abcdefULL; out->owner_parameters_valid = 1; out->ps4 = 0; return 0; }

// Unrelated task backends are deliberately unavailable; task persistence and restore execution are production code.
namespace pbc::images {
bool parse_task_type(std::string_view, Op&) { return false; }
bool parse_op(std::string_view, Op&) { return false; }
const char* task_type(Op) { return "unused"; }
bool Options::from_json(const Json&, Options&, std::string&) { std::abort(); }
Result run(const Options&, const std::function<void(const Progress&)>&, std::atomic<bool>&) { std::abort(); }
}
namespace pbc::backup {
std::string make_bundle_name(const Request&) { std::abort(); }
Result run(Request&, Journal&, const ProgressFn&, const std::atomic<bool>&) { std::abort(); }
Result restore(const RestoreRequest&, const ProgressFn&, const std::atomic<bool>&) { std::abort(); }
}
namespace pbc::files {
bool cleanup(store::Store&, const std::string&, Json&, std::string&) { std::abort(); }
Result run(const Request&, const backup::ProgressFn&, std::atomic<bool>&) { std::abort(); }
Result remove_items(store::Store&, const std::string&, const std::vector<std::string>&, const backup::ProgressFn&, std::atomic<bool>&) { std::abort(); }
}
namespace pbc::saves {
bool locked_incoming_allowed(const std::string& state_dir, std::string& error) {
    std::atomic<bool> available{false};
    std::thread observer([&] {
        available = operation_mutex().try_lock();
        if (available) operation_mutex().unlock();
    });
    observer.join(); check(!available, "incoming pause must be checked while the save operation mutex is held");
    return restore_incoming_allowed(state_dir, error);
}
RestoreSaveResult verified_restore_save(const RestoreSaveRequest&, const backup::ProgressFn&, const std::atomic<bool>&) { std::abort(); }
RestoreSaveResult recover_verified_restore(const RestoreSaveRequest& request) {
    check(request.transaction_id == "native" && request.window_valid && request.window_valid(), "recovery retains explicit window authority");
    ++fixture.recoveries; RestoreSaveResult result; result.ok = true; return result;
}
InspectResult inspect_save(const std::string&, const Json&, const OpenRemote&, const backup::ProgressFn&, const std::atomic<bool>&) { std::abort(); }
SwitchImportResult import_switch(store::Store&, const SwitchImportRequest&, const backup::ProgressFn&, const std::atomic<bool>&) { std::abort(); }
SwitchImportResult export_switch(store::Store&, const SwitchExportRequest&, const std::atomic<bool>&) { std::abort(); }
std::vector<std::string> fetch_images(store::Store&, const std::string&, const std::string& staging, const std::string&, const std::string&,
                                     const backup::ProgressFn&, const std::atomic<bool>&, std::string&, bool, const std::string&) {
    check(fixture.mode == "download", "unexpected remote restore download"); block();
    const auto image = pbc::fs::join(staging, "sdimg_slot"); write(image, "downloaded incoming"); return {image};
}
}
int main(int argc, char** argv) {
    check(argc == 2, "legacy safety host root missing"); pbc::fs::set_host_root(argv[1]);
    terminal_failures(); paused_download(); paused_exceptions(); remote_refusal(); resumed_proof(false); resumed_proof(true); native_handoff_queue_admission();
    std::cout << "legacy restore pause and restart safety tests passed\n";
}
