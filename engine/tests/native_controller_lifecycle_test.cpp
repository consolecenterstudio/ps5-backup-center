#define main native_sync_fixture_main
#include "native_sync_test.cpp"
#undef main

#include <cstdio>
#include <semaphore>
#include "saves/restore_transaction.hpp"

namespace {
class AcquisitionRaceStore final : public MemoryStore {
public:
    std::function<void()> before_acquire;
    bool create_exclusive(const std::string& path, std::string_view data, std::string& error) override {
        if (before_acquire) {
            auto callback = std::move(before_acquire); before_acquire = {};
            callback();
        }
        return MemoryStore::create_exclusive(path, data, error);
    }
};

struct Lifecycle {
    std::shared_ptr<MemoryStore> backend = std::make_shared<MemoryStore>();
    Json seeded = metadata();
    std::atomic<std::int64_t> clock{100}, wall{10000}, restored_at{0};
    std::atomic<int> game_state{0}, content{0}, inspections{0}, configured{0}, reconciled{0}, restores{0};
    std::atomic<bool> fail_publish{false}, block_inspection{false}, block_probe{false};
    std::atomic<bool> changed_share{false};
    std::atomic<bool> changed_private{false};
    std::binary_semaphore inspection_entered{0}, inspection_resume{0}, probe_entered{0}, probe_resume{0};
    std::function<void(int)> inspecting;
    std::function<bool(const std::function<bool()>&)> reconciling;
    std::function<void(ControllerHooks&)> customize_hooks;
    std::unique_ptr<Controller> controller;
    std::string directory, root;

    Lifecycle(std::string name, std::string remote_hash = a, int generations = 1)
        : directory("/lifecycle-" + name), root("/" + name) {
        remote(seeded, remote_hash); common(seeded, a);
        seed(root, generations);
    }
    void seed(const std::string& path, int generations) {
        std::string error; Depot depot(*backend, path);
        check(depot.initialize(error), "lifecycle seed read");
        for (int i = 0; i < generations; ++i)
            check(depot.acquire(token1, c1, depot.snapshot()["generation"].as_int(), error) && depot.commit(seeded, error) && depot.release(error), "lifecycle seed generation");
    }
    std::string fingerprint() const { return content == 0 ? a : content == 1 ? b : c; }
    Json status() { std::string error; return controller->request("GET", "status", Json(), error); }
    Json prefs() { std::string error; return controller->request("GET", "prefs", Json(), error); }
    Json plan() { std::string error; return controller->request("GET", "plan", Json(), error); }
    Json post(const std::string& operation, const Json& body) {
        std::string error; auto result = controller->request("POST", operation, body, error);
        if (!error.empty()) std::cerr << error << '\n';
        check(error.empty(), "lifecycle request accepted"); return result;
    }
    void refresh() { std::string error; auto body = Json::object(); body.set("refresh", true); controller->request("GET", "plan", body, error); check(error.empty(), "lifecycle refresh accepted"); }
    ControllerHooks hooks() {
        ControllerHooks hooks;
        hooks.now = [&] { return wall.load(); };
        hooks.monotonic = [&] { return std::chrono::steady_clock::time_point(std::chrono::seconds(clock.load())); };
        hooks.game = [&] {
            if (block_probe.exchange(false)) { probe_entered.release(); probe_resume.acquire(); }
            Json result = Json::object(); result.set("state", game_state == 0 ? "idle" : game_state == 1 ? "running" : "unknown");
            result.set("title_id", game_state == 1 ? "PPSA00099" : ""); return result;
        };
        hooks.scanned = [] { return true; };
        hooks.inventory = [&] { return seeded["inventories"][c1]; };
        hooks.validations = [] { return preferences()["validated"]; }; hooks.recovery_status = [] { return Json::object(); };
        hooks.destination_identity = [&](const Json& value) { return value["remote_id"].as_string() + (changed_share ? "/new-share" : ""); };
        hooks.configure = [&](Json& value, std::string&) {
            ++configured; value.set("private_root", "/private/" + value["remote_id"].as_string() + (changed_private ? "/new-private" : ""));
            if (value["depot_root"].as_string().empty()) value.set("depot_root", changed_share ? "/changed-share/native-save-sync" : value["remote_id"].as_string() == "smb-new" ? "/new-depot" : root);
            value.set("destination_identity", value["remote_id"].as_string() + (changed_share ? "/new-share" : "")); return true;
        };
        hooks.storage = [storage = backend](const Json&, std::string&) -> std::unique_ptr<pbc::store::Store> { return std::make_unique<SharedStore>(storage); };
        hooks.inspect = [&](const Json&, Json& result, const std::atomic<bool>&, std::string&) {
            const int call = ++inspections;
            if (inspecting) inspecting(call);
            if (block_inspection.exchange(false)) { inspection_entered.release(); inspection_resume.acquire(); }
            result = local(fingerprint()); return true;
        };
        hooks.operations = [&](const Json&, const std::function<bool()>& window, const std::atomic<bool>&) {
            TransferOps ops; ops.idle = [&] { return game_state == 0; }; ops.window = window;
            ops.inspect = [&](Json& result, std::string&) { result = local(fingerprint()); return true; };
            ops.archive = [&](const Json&, const std::string&, const std::string&, Json& result, std::string&) { result = archive(fingerprint()); result.set("recovery_complete", true); return true; };
            ops.verify_archive = [](const Json&, std::string&) { return true; };
            ops.publish_archive = [&](const Json& source, const std::string&, Json& result, std::string& error) {
                if (fail_publish.exchange(false)) { error = "simulated publication failure"; return false; }
                result = source; return true;
            };
            ops.preflight = [](const Json&, const Json&, std::string&) { return true; };
            ops.restore = [&](const Json&, const Json& source, const Json&, const std::string&, std::string&) { ++restores; restored_at = clock.load(); content = source["fingerprint"].as_string() == b ? 1 : 2; return true; };
            ops.recover_verification_failure = [](const Json&, const std::string&, std::string&) { return false; }; return ops;
        };
        hooks.reconcile = [&](const Json& config, const Json& active, const std::function<bool()>& authority, const Depot::Observation& observed, std::string& error) {
            ++reconciled;
            if (reconciling && !reconciling(authority)) { error = "recovery waits for a fresh idle window"; return false; }
            Depot depot(*backend, config["depot_root"].as_string(), observed);
            return depot.initialize(error) && depot.adopt_reconciled(active["owner_token"].as_string(), c1, error) && depot.release(error);
        };
        return hooks;
    }
    void start(bool publish = false, bool follow = false, const Json& extra = Json::object()) {
        auto configured_hooks = hooks(); if (customize_hooks) customize_hooks(configured_hooks);
        std::string error; controller = std::make_unique<Controller>(directory, c1, configured_hooks); check(controller->start(error), "lifecycle controller starts");
        Json config = Json::object(); config.set("enabled", true); config.set("remote_id", "smb-old"); config.set("depot_root", root);
        config.set("publish_enabled", publish); config.set("follow_all", follow);
        for (const auto& [name, value] : extra.members()) config.set(name, value);
        post("prefs", config);
        eventually([&] { return configured > 0 && status()["game"]["state"].as_string() == "idle" && status()["runtime"]["settle_until"].as_int() > 0; });
    }
    void settle() { clock = status()["runtime"]["settle_until"].as_int() + 1; refresh(); }
    std::string window() {
        auto body = Json::object(); body.set("action", "enter"); body.set("acknowledge_offline_uncertainty", true);
        return post("window", body)["window_id"].as_string();
    }
    Json selection(const std::string& id) {
        const auto reviewed = plan(); auto body = Json::object(), keys = Json::array(); keys.push(key);
        body.set("revision", reviewed["revision"]); body.set("generation", reviewed["generation"]); body.set("keys", keys); body.set("window_id", id); return body;
    }
    void session() {
        game_state = 1; ++clock;
        eventually([&] { return status()["game"]["state"].as_string() == "running"; });
        check(!controller->window_valid(), "independent observation revokes authority while the worker is blocked");
        game_state = 0; ++clock;
        eventually([&] { return status()["game"]["state"].as_string() == "idle" && status()["runtime"]["settle_until"].as_int() == clock.load() + 60; });
    }
};

void blocked_inspection_session() {
    Lifecycle test("blocked-inspection", b); test.start(); test.settle();
    eventually([&] { return test.status()["last_generation"].as_int() == 1; });
    const auto old_window = test.window(); eventually([&] { return test.plan()["rows"][0]["action"].as_string() == "pull"; });
    const auto stale = test.selection(old_window);
    test.block_inspection = true; test.refresh();
    check(test.inspection_entered.try_acquire_for(std::chrono::seconds(5)), "worker is blocked in inspection");
    test.session();
    std::string error; test.controller->request("POST", "start", stale, error); check(!error.empty(), "old pre-play authority is rejected after a blocked-worker game session");
    test.inspection_resume.release(); eventually([&] { return test.status()["runtime"]["startup_check"].as_bool(); });
    test.clock = test.status()["runtime"]["settle_until"].as_int() - 1;
    const int before = test.inspections; test.refresh(); std::this_thread::sleep_for(std::chrono::milliseconds(250));
    check(test.inspections == before && test.restores == 0, "pending refresh and restore wait for the new settling deadline");
    test.settle(); const auto fresh_window = test.window(); eventually([&] { return test.plan()["rows"][0]["action"].as_string() == "pull"; });
    test.post("start", test.selection(fresh_window));
    eventually([&] { return test.restores == 1 && test.status()["active_transaction"].is_null(); });
    check(test.restored_at >= test.status()["runtime"]["settle_until"].as_int(), "restore occurs only after fresh settling and a fresh explicit window");
    test.controller->stop();
}

void accepted_command_reconciliation() {
    Lifecycle test("queued-settings"); test.content = 1; test.fail_publish = true;
    std::binary_semaphore entered(0), resume(0), reconcile_entered(0), reconcile_resume(0);
    test.inspecting = [&](int call) { if (call == 2) { entered.release(); resume.acquire(); } };
    test.reconciling = [&](const std::function<bool()>&) { reconcile_entered.release(); reconcile_resume.acquire(); return true; };
    test.start(true, true); test.settle();
    check(entered.try_acquire_for(std::chrono::seconds(5)), "automatic publish waits before acquiring ownership");
    auto body = Json::object(); body.set("publish_enabled", false); const auto accepted = test.post("prefs", body);
    check(accepted["accepted"].as_bool(), "setting accepted during background publishing");
    resume.release(); check(reconcile_entered.try_acquire_for(std::chrono::seconds(5)), "failed publication reconciles before queued settings");
    check(test.status()["pending_command"]["operation"].as_string() == "prefs" && !test.status()["command_running"].as_bool(), "queued setting remains visible and pending throughout reconciliation");
    Json disk; std::string error;
    check(pbc::saves::restore_read_journal(test.directory + "/native-sync/state.json", disk, error) && disk["pending_command"]["body"].has("publish_enabled") && !disk["pending_command"]["body"]["publish_enabled"].as_bool(true), "accepted setting remains durable throughout reconciliation");
    reconcile_resume.release();
    eventually([&] { return test.configured == 2 && !test.prefs()["publish_enabled"].as_bool() && test.status()["pending_command"].is_null(); });
    check(test.status()["last_command_result"].as_string() == "completed", "queued command reports its actual completion");
    test.controller->stop();
}

void interrupted_reconciliation() {
    Lifecycle test("blocked-reconciliation"); test.content = 1; test.fail_publish = true;
    std::binary_semaphore entered(0), resume(0); std::atomic<bool> authority_after_session{true};
    test.reconciling = [&](const std::function<bool()>& authority) {
        if (test.reconciled == 1) { entered.release(); resume.acquire(); authority_after_session = authority(); return authority_after_session.load(); }
        return authority();
    };
    test.start(true, true); test.settle();
    check(entered.try_acquire_for(std::chrono::seconds(5)), "interrupted transaction begins reconciliation");
    test.session(); resume.release();
    eventually([&] { return !authority_after_session.load(); });
    check(!test.status()["active_transaction"].is_null(), "session invalidation cannot mark interrupted reconciliation complete");
    test.clock = test.status()["runtime"]["settle_until"].as_int() - 1; std::this_thread::sleep_for(std::chrono::milliseconds(250));
    check(test.reconciled == 1, "reconciliation waits for a fresh post-close settling period");
    test.settle(); test.window(); test.refresh();
    eventually([&] { return test.reconciled >= 2 && test.status()["active_transaction"].is_null(); });
    test.controller->stop();
}

void destination_isolation() {
    Lifecycle test("old-depot", a, 4); test.start(false, true); test.settle();
    eventually([&] { return test.status()["last_generation"].as_int() == 4 && test.status()["archives"][key]["verified"].as_bool(); });
    auto decisions = Json::object(), choice = Json::object(); choice.set("source", "local"); decisions.set(key, choice);
    auto body = Json::object(); body.set("decisions", decisions); test.post("prefs", body);
    eventually([&] { return test.status()["pending_command"].is_null(); });
    test.window(); body = Json::object(); body.set("remote_id", "smb-new"); test.post("prefs", body);
    eventually([&] { return test.prefs()["remote_id"].as_string() == "smb-new" && test.status()["nas_checked_at"].as_int() > 0; });
    check(test.status()["last_generation"].as_int() == 1 && test.status()["archives"].is_null() && test.prefs()["decisions"].is_null(), "new depot starts with its own generation floor, archive cache and decisions");
    check(!test.controller->window_valid(), "destination switch revokes the old window");
    body.set("remote_id", "smb-old"); test.post("prefs", body);
    eventually([&] { return test.prefs()["remote_id"].as_string() == "smb-old" && test.status()["last_generation"].as_int() == 4; });
    check(test.status()["archives"][key]["verified"].as_bool() && test.prefs()["decisions"][key]["source"].as_string() == "local", "returning to a depot restores only its own cached state");
    check(test.backend->remove(test.root + "/generations/generation-0000000004.json"), "simulate rollback at the original destination");
    test.refresh(); eventually([&] { return test.status()["error"].as_string().find("generations disappeared") != std::string::npos; });
    test.controller->stop(); std::string error;
    test.controller = std::make_unique<Controller>(test.directory, c1, test.hooks()); check(test.controller->start(error), "destination state survives restart");
    eventually([&] { return test.status()["runtime"]["settle_until"].as_int() > test.clock.load(); });
    test.settle(); eventually([&] { return test.status()["error"].as_string().find("generations disappeared") != std::string::npos; });
    check(test.status()["last_generation"].as_int() == 4, "same-depot rollback protection remains durable across switches and restart"); test.controller->stop();
}

void stalled_game_observation() {
    Lifecycle test("stalled-probe"); test.start(); test.settle();
    eventually([&] { return test.status()["last_generation"].as_int() == 1; });
    const auto id = test.window(); test.block_probe = true;
    check(test.probe_entered.try_acquire_for(std::chrono::seconds(3)), "game observer is blocked independently of the worker");
    std::this_thread::sleep_for(std::chrono::milliseconds(2100));
    check(!test.controller->window_valid(id), "stale game observation fails closed without waiting for the blocked probe");
    test.probe_resume.release(); eventually([&] { return test.status()["runtime"]["settle_until"].as_int() > test.clock.load(); });
    check(!test.controller->window_valid(id), "resuming game observation never revives pre-gap authority"); test.controller->stop();
}

void reconciliation_clock_rollback() {
    Lifecycle test("reconciliation-clock"); test.content = 1; test.fail_publish = true;
    test.reconciling = [&](const std::function<bool()>&) { return test.reconciled > 1; };
    test.start(true, true); test.settle(); eventually([&] { return test.reconciled == 1 && !test.status()["active_transaction"].is_null(); });
    const auto attempted_at = test.clock.load(); test.wall = 10; test.clock = attempted_at + 29; test.refresh();
    std::this_thread::sleep_for(std::chrono::milliseconds(250)); check(test.reconciled == 1, "reconciliation respects its 30-second monotonic retry delay");
    test.clock = attempted_at + 31; test.refresh();
    eventually([&] { return test.reconciled == 2 && test.status()["active_transaction"].is_null(); });
    check(test.status()["last_reconciliation"].as_int() == 10, "wall time is display evidence and cannot stall reconciliation"); test.controller->stop();
}

void unsupported_state_versions() {
    unsigned cases = 0;
    for (const Json& version : std::vector<Json>{Json(), false, true, "1", 0, 2, 1.5, 1.9, 1e100}) {
        Lifecycle test("state-version-" + std::to_string(cases++)); std::string error;
        auto state = Json::object(), config = Json::object(); config.set("enabled", true); config.set("remote_id", "smb-old"); config.set("depot_root", test.root);
        state.set("version", version); state.set("config", config);
        const auto path = test.directory + "/native-sync/state.json";
        check(pbc::saves::restore_write_journal(path, state, error), "persist unsupported controller state fixture");
        test.controller = std::make_unique<Controller>(test.directory, c1, test.hooks());
        const bool started = test.controller->start(error);
        if (started) test.controller->stop();
        check(!started, "unsupported controller state versions cannot resume background work");
        Json retained;
        check(pbc::saves::restore_read_journal(path, retained, error) && retained.dump() == state.dump(), "rejected controller state remains available for reviewed recovery");
        check(test.configured == 0 && test.inspections == 0 && test.reconciled == 0 && test.restores == 0, "unsupported state cannot invoke configuration, transfer or reconciliation callbacks");
    }
}

void queued_command_restart() {
    Lifecycle test("queued-restart"); std::string error;
    Depot depot(*test.backend, test.root); check(depot.initialize(error) && depot.acquire(token1, c1, 1, error), "seed interrupted ownership for restart");
    auto state = Json::object(), config = Json::object(), active = Json::object(), pending = Json::object(), body = Json::object();
    config.set("enabled", true); config.set("remote_id", "smb-old"); config.set("depot_root", test.root); config.set("private_root", "/private/smb-old"); config.set("publish_enabled", true);
    active.set("state", "metadata"); active.set("owner_token", token1); active.set("console_id", c1);
    body.set("publish_enabled", false); pending.set("id", "accepted-settings"); pending.set("operation", "prefs"); pending.set("body", body); pending.set("config_epoch", 99);
    state.set("version", 1); state.set("config", config); state.set("active_transaction", active); state.set("pending_command", pending); state.set("last_reconciliation", 9999999);
    check(pbc::saves::restore_write_journal(test.directory + "/native-sync/state.json", state, error), "persist accepted settings alongside interrupted ownership");
    test.controller = std::make_unique<Controller>(test.directory, c1, test.hooks()); check(test.controller->start(error), "load pending settings and interrupted ownership");
    eventually([&] { return test.status()["runtime"]["settle_until"].as_int() > 0; });
    check(test.configured == 0 && !test.status()["pending_command"].is_null(), "restart retains settings behind reconciliation and fresh settling");
    test.settle(); eventually([&] { return test.reconciled == 1 && test.configured == 1 && test.status()["pending_command"].is_null(); });
    check(!test.prefs()["publish_enabled"].as_bool() && test.status()["last_command_result"].as_string() == "completed", "resumed non-live settings execute once after reconciliation"); test.controller->stop();
}

void destination_entry_reconfiguration() {
    Lifecycle test("changed-entry", a, 4); test.start(); test.settle(); eventually([&] { return test.status()["last_generation"].as_int() == 4; });
    test.changed_share = true; auto body = Json::object(); body.set("remote_id", "smb-old"); test.post("prefs", body);
    eventually([&] { return test.prefs()["depot_root"].as_string() == "/changed-share/native-save-sync" && test.status()["nas_checked_at"].as_int() > 0; });
    check(test.status()["last_generation"].as_int() == 1 && test.status()["error"].as_string().empty(), "changing a share under the same remote ID derives its new default and isolated generation floor");
    body.set("depot_root", "/changed-share/custom"); test.post("prefs", body);
    eventually([&] { return test.prefs()["depot_root"].as_string() == "/changed-share/custom" && test.status()["pending_command"].is_null(); });
    body = Json::object(); body.set("remote_id", "smb-old"); test.post("prefs", body);
    eventually([&] { return test.status()["pending_command"].is_null(); });
    check(test.prefs()["depot_root"].as_string() == "/changed-share/custom", "unchanged physical destination preserves an explicitly chosen custom depot root"); test.controller->stop();
}

void private_archive_move_preserves_depot_floor() {
    Lifecycle test("private-move", a, 4); test.start(false, true); test.settle();
    eventually([&] { return test.status()["last_generation"].as_int() == 4 && test.status()["archives"][key]["verified"].as_bool(); });
    check(test.backend->remove(test.root + "/generations/generation-0000000004.json"), "simulate shared-depot rollback before private archive move");
    test.refresh(); eventually([&] { return test.status()["error"].as_string().find("generations disappeared") != std::string::npos; });
    test.changed_private = true; auto body = Json::object(); body.set("remote_id", "smb-old"); test.post("prefs", body);
    eventually([&] { return test.prefs()["private_root"].as_string().ends_with("/new-private") && test.status()["pending_command"].is_null(); });
    test.refresh(); eventually([&] { return test.status()["error"].as_string().find("generations disappeared") != std::string::npos; });
    check(test.status()["last_generation"].as_int() == 4 && test.status()["archives"].is_null(), "private archive cache resets independently of unchanged shared-depot rollback protection");
    test.controller->stop(); std::string error;
    test.controller = std::make_unique<Controller>(test.directory, c1, test.hooks()); check(test.controller->start(error), "restart after moving the private archive root");
    eventually([&] { return test.status()["runtime"]["settle_until"].as_int() > test.clock.load(); });
    test.settle(); eventually([&] { return test.status()["error"].as_string().find("generations disappeared") != std::string::npos; });
    check(test.status()["last_generation"].as_int() == 4, "shared-depot floor remains durable independently of private archive roots"); test.controller->stop();
}

void stale_profile_confirmation_after_rollback() {
    Lifecycle test("profile-floor", a, 4);
    auto inventories = test.seeded["inventories"];
    for (const auto& console : {c1, c2}) {
        auto own = inventories[console], accounts = own["accounts"], added = accounts[0];
        added.set("user_id", "00000002"); accounts.push(added); own.set("accounts", accounts); inventories.set(console, own);
    }
    test.seeded.set("inventories", inventories); test.seed(test.root, 1);
    test.start(); test.settle(); eventually([&] { return test.plan()["generation"].as_int() == 5; });
    std::string error;
    const auto dialog = test.controller->request("GET", "profiles", Json(), error);
    auto mappings = dialog["profiles"], added = mappings[0], members = Json::array();
    added.set("id", dialog["new_profile_id"]);
    for (auto member : added["members"].items()) { member.set("user_id", "00000002"); members.push(member); }
    added.set("members", members); mappings.push(added);
    remote(test.seeded, b); test.seed(test.root, 1); test.refresh();
    eventually([&] { return test.status()["last_generation"].as_int() == 6; });
    check(test.backend->remove(test.root + "/generations/generation-0000000006.json"), "roll back while an ordinary profile dialog remains open");
    test.refresh(); eventually([&] { return test.status()["error"].as_string().find("generations disappeared") != std::string::npos; });
    auto body = Json::object(); body.set("generation", dialog["generation"]); body.set("profiles", mappings); test.post("profiles", body);
    eventually([&] { return test.status()["pending_command"].is_null(); });
    check(test.status()["last_command_result"].as_string() == "failed" && test.status()["last_command_error"].as_string().find("generations disappeared") != std::string::npos,
          "a stale profile dialog cannot publish over a known missing generation");
    Depot actual(*test.backend, test.root); check(actual.initialize(error) && actual.snapshot()["generation"].as_int() == 5 && actual.snapshot()["profiles"].size() == 1,
          "failed mapping leaves the rolled-back depot and missing history untouched");
    test.controller->stop();
}

void reconciliation_preserves_generation_floor() {
    Lifecycle test("reconcile-floor", a, 4); std::string error;
    Depot depot(*test.backend, test.root); check(depot.initialize(error) && depot.acquire(token1, c1, 4, error), "seed interrupted metadata ownership");
    check(test.backend->remove(test.root + "/generations/generation-0000000004.json"), "roll back an interrupted metadata transaction");
    auto state = Json::object(), config = Json::object(), active = Json::object();
    config.set("enabled", true); config.set("remote_id", "smb-old"); config.set("depot_root", test.root); config.set("private_root", "/private/smb-old");
    active.set("state", "metadata"); active.set("owner_token", token1); active.set("console_id", c1);
    state.set("version", 1); state.set("config", config); state.set("last_generation", 4); state.set("active_transaction", active);
    check(pbc::saves::restore_write_journal(test.directory + "/native-sync/state.json", state, error), "persist known floor and interrupted owner");
    test.controller = std::make_unique<Controller>(test.directory, c1, test.hooks()); check(test.controller->start(error), "restart interrupted controller with floor");
    eventually([&] { return test.status()["runtime"]["settle_until"].as_int() > 0; }); test.settle();
    eventually([&] { return test.status()["error"].as_string().find("generations disappeared") != std::string::npos; });
    check(test.reconciled == 0 && !test.status()["active_transaction"].is_null(), "rollback blocks reconciliation callbacks and retains durable ownership");
    test.controller->stop();
}

void failed_inspection_preserves_generation_floor(bool foreign_commit) {
    Lifecycle test(foreign_commit ? "observed-floor" : "inventory-floor", a, 3); test.content = 1;
    std::atomic<bool> fail_inspection{false};
    test.customize_hooks = [&](ControllerHooks& hooks) {
        const auto original = hooks.inspect;
        hooks.inspect = [&, original](const Json& config, Json& result, const std::atomic<bool>& stop, std::string& error) {
            if (fail_inspection) { error = "save inspection unavailable"; return false; }
            return original(config, result, stop, error);
        };
    };
    test.start(); test.settle(); eventually([&] { return test.plan()["generation"].as_int() == 3; });
    const auto stale = test.selection("");
    if (foreign_commit) { remote(test.seeded, c); test.seed(test.root, 1); }
    else {
        auto inventories = test.seeded["inventories"], inventory = inventories[c1]; inventory.set("name", "updated local inventory");
        inventories.set(c1, inventory); test.seeded.set("inventories", inventories);
    }
    fail_inspection = true; test.refresh();
    eventually([&] { return test.status()["last_generation"].as_int() == 4 && test.status()["error"].as_string() == "save inspection unavailable"; });
    Json durable; std::string error;
    check(pbc::saves::restore_read_journal(test.directory + "/native-sync/state.json", durable, error) && durable["last_generation"].as_int() == 4,
          "observed and locally committed generations become durable before inspection completes");
    check(test.backend->remove(test.root + "/generations/generation-0000000004.json"), "roll back the generation whose inspection failed");
    fail_inspection = false; test.post("start", stale);
    eventually([&] { return test.status()["pending_command"].is_null(); });
    check(test.status()["last_command_error"].as_string().find("generations disappeared") != std::string::npos,
          "an accepted cached transfer cannot write below the floor after an incomplete refresh");
    Depot actual(*test.backend, test.root); check(actual.initialize(error) && actual.snapshot()["generation"].as_int() == 3 && actual.snapshot()["saves"][key]["fingerprint"].as_string() == a,
          "stale transfer leaves missing metadata and the previous NAS save untouched");
    test.controller->stop();
}

void acquisition_observation_preserves_generation_floor(const std::string& operation) {
    Lifecycle test("acquire-floor-" + operation, a, 3); test.content = 1;
    if (operation == "profiles") {
        auto inventories = test.seeded["inventories"];
        for (const auto& console : {c1, c2}) {
            auto inventory = inventories[console], accounts = inventory["accounts"], added = accounts[0];
            added.set("user_id", "00000002"); accounts.push(added); inventory.set("accounts", accounts); inventories.set(console, inventory);
        }
        test.seeded.set("inventories", inventories); test.seed(test.root, 1);
    }
    const auto storage = std::make_shared<AcquisitionRaceStore>();
    storage->files = test.backend->files; test.backend = storage;
    const auto initial_generation = operation == "profiles" ? 4 : 3;
    test.start(); test.settle(); eventually([&] { return test.plan()["generation"].as_int() == initial_generation; });
    auto body = test.selection("");
    if (operation == "profiles") {
        std::string error; const auto dialog = test.controller->request("GET", "profiles", Json(), error);
        check(error.empty(), "read ordinary profile confirmation before acquisition race");
        auto mappings = dialog["profiles"], added = mappings[0], members = Json::array();
        added.set("id", dialog["new_profile_id"]);
        for (auto member : added["members"].items()) { member.set("user_id", "00000002"); members.push(member); }
        added.set("members", members); mappings.push(added);
        body = Json::object(); body.set("generation", dialog["generation"]); body.set("profiles", mappings);
    }
    storage->before_acquire = [&] {
        std::string error; Depot peer(*storage, test.root); auto changed = test.seeded; remote(changed, c);
        check(peer.initialize(error) && peer.acquire(token2, c2, initial_generation, error) && peer.commit(changed, error) && peer.release(error),
              "peer publishes between initial metadata read and local ownership acquisition");
    };
    if (operation == "inventory") {
        auto inventories = test.seeded["inventories"], inventory = inventories[c1]; inventory.set("name", "changed local inventory");
        inventories.set(c1, inventory); test.seeded.set("inventories", inventories); test.refresh();
    } else test.post(operation, body);
    eventually([&] { return test.status()["error"].as_string() == "reviewed plan is stale" && test.status()["pending_command"].is_null(); });
    Json durable; std::string error;
    check(test.status()["last_generation"].as_int() == initial_generation + 1 &&
          pbc::saves::restore_read_journal(test.directory + "/native-sync/state.json", durable, error) && durable["last_generation"].as_int() == initial_generation + 1,
          "a newer generation first read inside failed acquisition is retained durably");
    char removed[64]; std::snprintf(removed, sizeof removed, "/generations/generation-%010d.json", initial_generation + 1);
    check(storage->remove(test.root + removed), "roll back the generation observed during acquisition");
    test.clock += 31; test.refresh(); eventually([&] { return test.status()["error"].as_string().find("generations disappeared") != std::string::npos; });
    check(!test.status()["active_transaction"].is_null(), "missing acquisition history retains durable ownership for reviewed recovery");
    Depot actual(*storage, test.root);
    check(actual.initialize(error) && actual.snapshot()["generation"].as_int() == initial_generation && actual.snapshot()["saves"][key]["fingerprint"].as_string() == a,
          "failed acquisition and rollback never recreate a missing generation or replace its save pointer");
    test.controller->stop();
}

void incomplete_chain_preserves_verified_history() {
    Lifecycle test("partial-chain", a, 3); test.content = 1;
    test.start(); test.settle(); eventually([&] { return test.plan()["generation"].as_int() == 3; });
    const auto stale = test.selection(""); remote(test.seeded, c); test.seed(test.root, 1);
    std::string error;
    check(test.backend->publish_immutable(test.root + "/generations/generation-0000000005.json", "{", token1, error), "simulate unreadable trailing metadata");
    test.refresh(); eventually([&] { return test.status()["error"].as_string().find("metadata unreadable") != std::string::npos; });
    Json durable;
    check(pbc::saves::restore_read_journal(test.directory + "/native-sync/state.json", durable, error) && durable["last_generation"].as_int() == 4,
          "a valid newer chain prefix becomes durable even when its next generation is unreadable");
    for (const auto* name : {"generation-0000000004.json", "generation-0000000005.json"})
        check(test.backend->remove(test.root + "/generations/" + name), "simulate loss of a verified prefix and its unreadable tail");
    test.post("start", stale); eventually([&] { return test.status()["pending_command"].is_null(); });
    check(test.status()["last_command_error"].as_string().find("generations disappeared") != std::string::npos,
          "discarding unreadable metadata cannot mask loss of its previously verified history");
    Depot actual(*test.backend, test.root);
    check(actual.initialize(error) && actual.snapshot()["generation"].as_int() == 3 && actual.snapshot()["saves"][key]["fingerprint"].as_string() == a,
          "a failed chain read never authorizes replacement of missing history");
    test.controller->stop();
}

void selected_choices_across_commits(bool incoming, bool foreign_commit) {
    Lifecycle test(std::string("batch-") + (incoming ? "pull" : "publish") + (foreign_commit ? "-foreign" : ""));
    const auto second_key = save_key(person, "PS5", "PPSA00002");
    auto values = test.seeded["saves"], second = values[key], reference = second["archive"];
    second.set("title_id", "PPSA00002"); reference.set("title_id", "PPSA00002"); second.set("archive", reference); values.set(second_key, second); test.seeded.set("saves", values);
    common(test.seeded, c); auto baselines = test.seeded["baselines"], own = baselines[c1]; own.set(second_key, own[key]); baselines.set(c1, own); test.seeded.set("baselines", baselines); test.seed(test.root, 1);
    std::map<std::string, std::string> content{{"PPSA00001", b}, {"PPSA00002", b}};
    const auto inspected = [&] {
        auto result = local(""); auto saves = Json::array();
        for (const auto& [title, fingerprint] : content) { auto value = save(fingerprint); value.set("title_id", title); saves.push(value); }
        result.set("saves", saves); return result;
    };
    std::atomic<int> publications{0}, installs{0}, cleanups{0};
    test.customize_hooks = [&](ControllerHooks& hooks) {
        hooks.inspect = [&](const Json&, Json& result, const std::atomic<bool>&, std::string&) { result = inspected(); return true; };
        const auto original = hooks.operations;
        hooks.operations = [&, original](const Json& config, const std::function<bool()>& window, const std::atomic<bool>& stop) {
            auto ops = original(config, window, stop);
            ops.inspect = [&](Json& result, std::string&) { result = inspected(); return true; };
            ops.archive = [](const Json& row, const std::string&, const std::string&, Json& result, std::string&) {
                result = archive(row["local"]["fingerprint"].as_string()); result.set("title_id", row["title_id"]); result.set("recovery_complete", true); return true;
            };
            ops.publish_archive = [&](const Json& source, const std::string&, Json& result, std::string&) { ++publications; result = source; return true; };
            ops.restore = [&](const Json& row, const Json& source, const Json&, const std::string&, std::string&) { ++installs; content[row["title_id"].as_string()] = source["fingerprint"].as_string(); return true; };
            return ops;
        };
        hooks.cleanup = [&](const Json&, const Json&, std::string& error) {
            if (++cleanups == 1 && foreign_commit) {
                Depot other(*test.backend, test.root);
                return other.initialize(error) && other.acquire(token2, c2, other.snapshot()["generation"].as_int(), error) && other.commit(other.snapshot(), error) && other.release(error);
            }
            return true;
        };
    };
    auto extra = Json::object(), decisions = Json::object();
    for (const auto& selected : {key, second_key}) {
        auto choice = Json::object(); choice.set("generation", 2); choice.set("local_fingerprint", b); choice.set("depot_fingerprint", a); choice.set("source", incoming ? "depot" : "local"); decisions.set(selected, choice);
    }
    extra.set("decisions", decisions); test.start(false, false, extra); test.settle(); eventually([&] { return test.plan()["rows"].size() == 2; });
    const auto window = incoming ? test.window() : "";
    if (incoming) eventually([&] { return test.plan()["rows"][0]["action"].as_string() == "pull"; });
    const auto reviewed = test.plan(); auto body = Json::object(), keys = Json::array(); keys.push(key); keys.push(second_key);
    body.set("keys", keys); body.set("generation", reviewed["generation"]); body.set("revision", reviewed["revision"]); body.set("window_id", window); test.post("start", body);
    eventually([&] { return test.status()["pending_command"].is_null(); });
    check((incoming ? installs.load() : publications.load()) == (foreign_commit ? 1 : 2), "only own consecutive commits preserve the remaining reviewed choices");
    check(test.status()["last_command_result"].as_string() == (foreign_commit ? "failed" : "completed"), "foreign commits invalidate the batch, while unchanged selected rows complete");
    if (foreign_commit) check(test.status()["last_command_error"].as_string().find("selected save changed") != std::string::npos, "foreign generation requires a new reviewed plan");
    test.controller->stop();
}

void archive_retry_backoff() {
    Lifecycle test("archive-retries"); std::atomic<int> attempts{0}; std::atomic<bool> available{false};
    test.customize_hooks = [&](ControllerHooks& hooks) {
        const auto original = hooks.operations;
        hooks.operations = [&, original](const Json& config, const std::function<bool()>& window, const std::atomic<bool>& stop) {
            auto ops = original(config, window, stop); const auto archive_operation = ops.archive;
            ops.archive = [&, archive_operation](const Json& row, const std::string& role, const std::string& token, Json& result, std::string& error) {
                ++attempts;
                if (!available) { error = "SMB archive write failed"; return false; }
                return archive_operation(row, role, token, result, error);
            }; return ops;
        };
    };
    test.start(false, true); test.settle();
    const int delays[] = {30, 60, 120};
    for (int attempt = 1; attempt <= 3; ++attempt) {
        eventually([&] { return attempts >= attempt && test.status()["runtime"]["retry_at"].as_int() > test.clock.load(); });
        const auto runtime = test.status()["runtime"];
        check(runtime["network_failures"].as_int() == attempt && runtime["retry_at"].as_int() - test.clock.load() == delays[attempt - 1], "archive failures retain exponential backoff despite successful inspections");
        if (attempt == 3) available = true;
        test.clock = runtime["retry_at"].as_int();
    }
    eventually([&] { return attempts >= 4 && test.status()["runtime"]["network_failures"].as_int() == 0 && test.status()["archives"][key]["verified"].as_bool(); });
    check(test.status()["runtime"]["retry_at"].as_int() == 0, "completed archive work resets backoff"); test.controller->stop();
}

void stale_preferences_do_not_replace_newer_choices() {
    Lifecycle test("preferences-revision"); test.start();
    const auto stale = test.prefs(); auto first = Json::object(), choices = Json::object(), choice = Json::object();
    choice.set("source", "local"); choices.set(key, choice); first.set("decisions", choices); first.set("prefs_revision", stale["prefs_revision"]); test.post("prefs", first);
    eventually([&] { return test.status()["pending_command"].is_null(); });
    auto second = Json::object(); second.set("decisions", Json::object()); second.set("prefs_revision", stale["prefs_revision"]);
    std::string error; test.controller->request("POST", "prefs", second, error);
    check(error.find("preferences changed") != std::string::npos && test.prefs()["decisions"][key]["source"].as_string() == "local", "a stale cached map cannot erase later accepted source decisions");
    test.controller->stop();
}

void concurrent_start_stop() {
    // Engine startup can publish the controller just as shutdown begins. The
    // controller must end stopped whichever side wins the race.
    for (int attempt = 0; attempt < 32; ++attempt) {
        Controller controller("/lifecycle-start-stop-" + std::to_string(attempt), c1, ControllerHooks{});
        std::string start_error;
        std::thread starter([&] { controller.start(start_error); });
        std::thread stopper([&] { controller.stop(); });
        starter.join();
        stopper.join();
        std::string error;
        check(controller.request("GET", "status", Json(), error).is_null() && error == "native save sync is stopping",
              "racing startup and shutdown leaves no callable native controller");
        error.clear();
        check(!controller.start(error) && error == "native save sync is stopping",
              "a stopped controller cannot create workers after shutdown wins");
    }
}
}  // namespace

int main(int argc, char** argv) {
    check(argc == 2, "lifecycle fixture root required"); pbc::fs::set_host_root(argv[1]); check(pbc::fs::mkdirs(pbc::fs::host("/")), "lifecycle fixture directory");
    blocked_inspection_session(); accepted_command_reconciliation(); interrupted_reconciliation(); destination_isolation(); stalled_game_observation(); reconciliation_clock_rollback(); unsupported_state_versions(); queued_command_restart(); destination_entry_reconfiguration(); private_archive_move_preserves_depot_floor();
    stale_profile_confirmation_after_rollback(); reconciliation_preserves_generation_floor();
    failed_inspection_preserves_generation_floor(false); failed_inspection_preserves_generation_floor(true);
    for (const auto& operation : {"start", "profiles", "inventory"}) acquisition_observation_preserves_generation_floor(operation);
    incomplete_chain_preserves_verified_history();
    for (const bool incoming : {false, true}) for (const bool foreign : {false, true}) selected_choices_across_commits(incoming, foreign);
    archive_retry_backoff(); stale_preferences_do_not_replace_newer_choices(); concurrent_start_stop();
    std::cout << "native controller lifecycle regression tests passed\n";
}
