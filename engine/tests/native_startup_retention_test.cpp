#include "core/fs.hpp"
#include "files/files.hpp"
#include "images/images.hpp"
#include "native_sync/controller.hpp"
#include "native_sync/runtime.hpp"
#include "plans/plans.hpp"
#include "saves/inspect.hpp"
#include "saves/restore.hpp"
#include "saves/restore_state.hpp"
#include "saves/restore_transaction.hpp"
#include "saves/switch_import.hpp"
#include "saves/verified_restore.hpp"
#include "tasks/tasks.hpp"

#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <iostream>
#include <mutex>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>

using pbc::Json;
namespace {
std::atomic<unsigned> backups{0};
void check(bool ok, const char* why) { if (!ok) { std::cerr << why << '\n'; std::exit(1); } }
void write(const std::string& path, const std::string& value) {
    check(pbc::fs::write_atomic(pbc::fs::host(path), value), "write startup retention fixture");
}
std::string read(const std::string& path) {
    std::string value; check(pbc::fs::read(pbc::fs::host(path), value), "read startup retention fixture"); return value;
}
Json state() {
    Json value = Json::object(), config = Json::object();
    config.set("enabled", false); config.set("remote_id", "remote:archive");
    value.set("version", 1); value.set("config", config); value.set("active_transaction", "private rejected state"); return value;
}
pbc::native_sync::ControllerHooks hooks(std::atomic<unsigned>& calls);
void automation_ownership() {
    std::atomic<unsigned> calls{0}; std::string error;
    std::mutex mutex; std::condition_variable cv; bool entered = false, release = false;
    auto delayed = hooks(calls);
    delayed.configure = [&](Json&, std::string&) {
        std::unique_lock<std::mutex> lock(mutex); entered = true; cv.notify_all();
        cv.wait(lock, [&] { return release; }); return true;
    };
    check(pbc::fs::mkdirs(pbc::fs::host("/automation-ownership/native-sync")), "create empty native-state fixture directory");
    pbc::native_sync::Controller controller("/automation-ownership", "console-startup-001", std::move(delayed));
    check(controller.start(error) && !controller.owns_automation(), "empty native state leaves legacy automation available");
    Json setup = Json::object(); setup.set("remote_id", "remote:archive");
    check(controller.request("POST", "prefs", setup, error)["accepted"].as_bool() && controller.owns_automation(),
          "accepted native destination setup reserves legacy automation before configuration commits");
    { std::unique_lock<std::mutex> lock(mutex); check(cv.wait_for(lock, std::chrono::seconds(5), [&] { return entered; }), "native setup reaches delayed configuration"); release = true; }
    cv.notify_all();
    controller.stop();

    Json saved = Json::object(), config = Json::object(); config.set("enabled", false); config.set("remote_id", "remote:archive");
    saved.set("version", 1); saved.set("config", config); write("/automation-paused/native-sync/state.json", saved.dump());
    pbc::native_sync::Controller resumed("/automation-paused", "console-startup-001", hooks(calls));
    error.clear(); check(resumed.start(error) && !resumed.enabled() && resumed.owns_automation(),
                          "paused configured workflow retains ownership of legacy automation");
    resumed.stop();

    pbc::native_sync::Controller refused("/automation-refused", "console-startup-001", hooks(calls));
    write("/automation-refused/native-sync/state.json", "{"); error.clear();
    check(!refused.start(error) && refused.owns_automation(), "refused native state keeps legacy automation blocked until review");
}
pbc::native_sync::ControllerHooks hooks(std::atomic<unsigned>& calls) {
    pbc::native_sync::ControllerHooks result;
    result.now = [&] { ++calls; return 0; };
    result.monotonic = [&] { ++calls; return std::chrono::steady_clock::time_point{}; };
    result.game = result.inventory = result.validations = result.recovery_status = [&] { ++calls; return Json::object(); };
    result.scanned = [&] { ++calls; return false; };
    result.destination_identity = [&](const Json&) { ++calls; return std::string(); };
    result.configure = [&](Json&, std::string&) { ++calls; return true; };
    result.storage = [&](const Json&, std::string&) -> std::unique_ptr<pbc::store::Store> { ++calls; return nullptr; };
    result.inspect = [&](const Json&, Json&, const std::atomic<bool>&, std::string&) { ++calls; return false; };
    result.operations = [&](const Json&, const std::function<bool()>&, const std::atomic<bool>&) { ++calls; return pbc::native_sync::TransferOps{}; };
    result.reconcile = [&](const Json&, const Json&, const std::function<bool()>&, const pbc::native_sync::Depot::Observation&, std::string&) { ++calls; return false; };
    result.cleanup = [&](const Json&, const Json&, std::string&) { ++calls; return false; };
    result.notify = [&](const std::string&, const std::string&) { ++calls; };
    return result;
}
void refusal(const std::string& mode, bool running) {
    const auto root = "/startup-" + mode + (running ? "-running" : "-queued"), path = root + "/native-sync/state.json";
    auto saved = state(); std::string expected, inspected_path = path;
    if (mode == "fractional" || mode == "future") {
        saved.set("version", mode == "fractional" ? 1.5 : 2.0); write(path, saved.dump()); expected = "unsupported native-sync state version";
    } else if (mode == "config") {
        saved.set("config", "private unknown configuration"); write(path, saved.dump()); expected = "invalid native-sync state configuration";
    } else if (mode == "truncated") {
        write(path, "{"); expected = "invalid restore journal";
    } else if (mode == "linked") {
        inspected_path = root + "/state-source.json"; write(inspected_path, saved.dump());
        check(pbc::fs::mkdirs(pbc::fs::host(root + "/native-sync")) &&
              ::symlink(pbc::fs::host(inspected_path).c_str(), pbc::fs::host(path).c_str()) == 0, "create unreadable linked native state");
        expected = "restore journal unreadable";
    } else if (mode == "parent") {
        inspected_path = root + "/native-sync"; write(inspected_path, "not a directory"); expected = "native-sync state unreadable";
    } else {
        check(mode == "persist", "known startup refusal fixture"); expected = "cannot open journal directory";
    }
    const auto original_state = mode == "persist" ? std::string() : read(inspected_path);
    for (int i = 0; i < 8; ++i) {
        const auto archive = root + "/private/older-" + std::to_string(i) + ".pbck";
        write(archive + "/manifest.json", R"({"item":{"key":"ps5:PPSA00001"},"components":[{"part":"save"}]})");
        write(archive + "/complete", "completed older ordinary backup\n");
    }
    std::string error; const auto history = pbc::saves::restore_tree_signature(root + "/private", error);
    check(!history.empty(), "capture pre-workflow archive history");
    pbc::backup::Request request; request.item.key = "ps5:PPSA00001"; request.item.title = "Ordinary scanned title";
    request.item.kind = pbc::Kind::game_ps5; request.item.title_id = "PPSA00001";
    pbc::Component component; component.part = pbc::Part::save; request.item.components.push_back(component); request.parts = {pbc::Part::save};
    request.folder = root + "/private"; request.remote_id = "remote:archive"; request.keep = 5; request.bundle_name = "continued.pbck";
    std::string task_id;
    {
        pbc::tasks::Queue original(pbc::fs::host(root + "/tasks")); task_id = original.add_backup(request);
        if (running) {
            pbc::tasks::Task task; check(original.get(task_id, task), "read interrupted backup fixture"); task.state = pbc::tasks::State::running;
            write(root + "/tasks/task-" + task_id + ".json", task.to_json(true).dump());
        }
    }
    pbc::plans::Plan plan; plan.id = "participating"; plan.name = "Unlimited history"; plan.place = request.remote_id;
    plan.items.push_back(request.item.key); plan.keep = 0;
    const auto plans_path = root + "/plans.json";
    pbc::plans::Store plans(pbc::fs::host(plans_path)); check(plans.put(plan) == plan.id, "persist unlimited participating plan");
    pbc::plans::Store reopened_plans(pbc::fs::host(plans_path)); reopened_plans.load();
    check(reopened_plans.get(plan.id, plan) && plan.keep == 0, "participating plan retains unlimited history after restart");
    const auto original_plans = read(plans_path);
    pbc::tasks::Queue queue(pbc::fs::host(root + "/tasks")); check(queue.load(), "reload previously queued backup");
    pbc::tasks::Task queued; check(queue.get(task_id, queued) && queued.state == pbc::tasks::State::queued && queued.request["keep"].as_int() == 5,
                                "queued retention snapshot survives a separately updated unlimited plan");
    std::atomic<unsigned> native_calls{0};
    pbc::native_sync::Controller controller(mode == "persist" ? "relative" : root, "console-startup-001", hooks(native_calls));
    check(!controller.start(error), "invalid native state refuses startup");
    check(controller.protects_archive(request.remote_id) && controller.protects_archive("remote:unknown") && controller.protects_archive("disk:local") && controller.protects_archive(""),
          "startup refusal retains protection for every destination before generic work resumes");
    check(error == expected, "startup refusal reports the specific schema or filesystem failure");
    check(!controller.enabled() && !controller.window_valid(), "refused controller cannot enable incoming work or open a window");
    for (const auto& operation : {"prefs", "profiles", "start", "window"}) for (const bool enable : {false, true}) {
        Json body = Json::object(); body.set("enabled", enable); body.set("action", "enter"); body.set("acknowledge_offline_uncertainty", true);
        error.clear(); check(controller.request("POST", operation, body, error).is_null() && error == expected, "mutations cannot clear the startup error or overwrite rejected state");
    }
    for (const auto& operation : {"prefs", "profiles", "plan"}) {
        error.clear(); Json body = Json::object(); body.set("refresh", true);
        check(controller.request("GET", operation, body, error).is_null() && error == expected, "untrusted state cannot authorize configuration reads or refresh work");
    }
    error.clear(); const auto status = controller.request("GET", "status", Json(), error);
    check(error.empty() && status["state"].as_string() == "blocked" && status["blocker"].as_string() == "native_sync_startup_failed" && status["error"].as_string() == expected &&
          status["retention_paused"].as_bool() && !status["enabled"].as_bool(true) && !status["sync_ready"].as_bool(true) && !status["window_open"].as_bool(true), "blocked status explains retention protection without claiming readiness");
    check(!status.has("config") && !status.has("active_transaction") && !status.has("pending_command") && status.dump().find("private") == std::string::npos,
          "blocked status does not disclose or interpret rejected state contents");
    std::atomic<unsigned> opened{0}, finished{0}, retention{0}; const auto previous_backups = backups.load();
    queue.open_remote = [&](const std::string& remote, std::string&) { check(remote == request.remote_id, "backup retains its queued destination"); ++opened; return pbc::store::local(); };
    queue.on_finished = [&](const pbc::tasks::Task& task) {
        check(task.type == pbc::tasks::Type::backup && task.state == pbc::tasks::State::done && task.request["keep"].as_int() == 5 &&
              task.request["parts"][0].as_string() == "save", "real queue completion retains the old retention request and matching save parts");
        if (!controller.protects_archive(task.request["remote"].as_string())) ++retention;
        ++finished;
    };
    queue.start(); const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!finished) { check(std::chrono::steady_clock::now() < deadline, "queued backup finishes despite refused native startup"); std::this_thread::sleep_for(std::chrono::milliseconds(1)); }
    queue.stop(); controller.stop();
    check(opened == 1 && finished == 1 && backups == previous_backups + 1 && retention == 0 && native_calls == 0, "generic backup completes without native callbacks or a retention call");
    check(pbc::saves::restore_tree_signature(root + "/private", error) == history && read(plans_path) == original_plans, "older completed archives and unlimited plans remain byte-for-byte intact");
    if (mode != "persist") check(read(inspected_path) == original_state, "startup refusal, reads and mutations leave rejected native state intact");
    else check(!pbc::fs::exists(pbc::fs::host("relative/native-sync/state.json")), "failed startup persistence creates no native state");
    if (mode == "linked") { struct stat metadata{}; check(::lstat(pbc::fs::host(path).c_str(), &metadata) == 0 && S_ISLNK(metadata.st_mode), "rejected linked state is retained"); }
    if (mode == "fractional" && !running) {
        saved = state(); saved.set("active_transaction", Json()); write(path, saved.dump());
        error.clear(); check(!controller.start(error) && error == expected && controller.protects_archive("remote:unknown") && read(path) == saved.dump(), "external repair cannot silently clear a refused instance's retention latch");
        pbc::native_sync::Controller reviewed(root, "console-startup-001", hooks(native_calls));
        check(reviewed.start(error) && reviewed.protects_archive(request.remote_id) && !reviewed.protects_archive("remote:other") && !reviewed.protects_archive(""), "a new successful controller restores destination-scoped retention protection"); reviewed.stop();
    }
}
}  // namespace

// Queue execution is real; host backends report a successful backup without SDK or network work.
namespace pbc::backup {
std::string make_bundle_name(const Request&) { return "continued.pbck"; }
Result run(Request& request, Journal&, const ProgressFn&, const std::atomic<bool>&) { ++backups; Result result; result.ok = true; result.bundle = fs::join(request.folder, request.bundle_name); return result; }
Result restore(const RestoreRequest&, const ProgressFn&, const std::atomic<bool>&) { std::abort(); }
}
namespace pbc::images {
bool parse_task_type(std::string_view, Op&) { return false; }
bool parse_op(std::string_view, Op&) { return false; }
const char* task_type(Op) { return "unused"; }
bool Options::from_json(const Json&, Options&, std::string&) { std::abort(); }
Result run(const Options&, const std::function<void(const Progress&)>&, std::atomic<bool>&) { std::abort(); }
}
namespace pbc::files {
bool cleanup(store::Store&, const std::string&, Json&, std::string&) { std::abort(); }
Result run(const Request&, const backup::ProgressFn&, std::atomic<bool>&) { std::abort(); }
Result remove_items(store::Store&, const std::string&, const std::vector<std::string>&, const backup::ProgressFn&, std::atomic<bool>&) { std::abort(); }
}
namespace pbc::saves {
RestoreSaveResult restore_save(const RestoreSaveRequest&, const backup::ProgressFn&, const std::atomic<bool>&) { std::abort(); }
RestoreSaveResult recover_verified_restore(const RestoreSaveRequest&) { std::abort(); }
InspectResult inspect_save(const std::string&, const Json&, const OpenRemote&, const backup::ProgressFn&, const std::atomic<bool>&) { std::abort(); }
SwitchImportResult import_switch(store::Store&, const SwitchImportRequest&, const backup::ProgressFn&, const std::atomic<bool>&) { std::abort(); }
SwitchImportResult export_switch(store::Store&, const SwitchExportRequest&, const std::atomic<bool>&) { std::abort(); }
std::vector<std::string> fetch_images(store::Store&, const std::string&, const std::string&, const std::string&, const std::string&, const backup::ProgressFn&, const std::atomic<bool>&, std::string&, bool, const std::string&) { std::abort(); }
}
int main(int argc, char** argv) {
    check(argc == 2, "startup retention fixture host root required"); pbc::fs::set_host_root(argv[1]);
    automation_ownership();
    for (const std::string mode : {"fractional", "future", "config", "truncated", "linked", "parent", "persist"}) for (const bool running : {false, true}) refusal(mode, running);
    std::cout << "production controller startup refusal, automation ownership and queued retention tests passed (14 restart cases)\n";
}
