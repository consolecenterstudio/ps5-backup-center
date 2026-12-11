#include "native_sync/controller.hpp"

#include <algorithm>
#include <set>
#include <cerrno>
#include <sys/stat.h>

#include "core/fs.hpp"
#include "core/util.hpp"
#include "native_sync/model.hpp"
#include "saves/restore_transaction.hpp"

namespace pbc::native_sync {
namespace {
std::string configuration_revision(const Json& config) {
    const auto text = config.dump(); Sha256 hash; hash.add(text.data(), text.size()); return hash.hex();
}
bool actionable(const std::string& action) { return action == "pull" || action == "publish" || action == "confirm_baseline"; }
Json find_row(const Json& plan, const std::string& key) {
    Json result; unsigned found = 0;
    for (const auto& row : plan["rows"].items()) if (row["key"].as_string() == key) { result = row; ++found; }
    return found == 1 ? result : Json();
}
std::string scope_key(const Json& config, bool private_archive) {
    if (config["remote_id"].as_string().empty()) return {};
    Json identity = Json::object();
    identity.set("remote", config["destination_identity"].as_string().empty() ? config["remote_id"] : config["destination_identity"]);
    if (private_archive) identity.set("private_root", config["private_root"]);
    identity.set("depot_root", config["depot_root"]);
    const auto text = identity.dump(); Sha256 hash; hash.add(text.data(), text.size()); return hash.hex();
}
std::string destination_key(const Json& config) { return scope_key(config, true); }
void remember_generation(Json& state, const Json& config) {
    const auto key = scope_key(config, false); if (key.empty()) return;
    auto floors = state["generation_floors"]; if (!floors.is_object()) floors = Json::object();
    const auto completed = state["active_transaction"]["state"].as_string() == "completed" ? state["active_transaction"]["generation"].as_int() : 0;
    const auto generation = std::max({floors[key].as_int(), state["last_generation"].as_int(), state["last_completed"]["generation"].as_int(), completed});
    floors.set(key, generation); state.set("generation_floors", floors); state.set("last_generation", generation);
}
Json destination_state(const Json& state, const Json& config) {
    Json saved = Json::object();
    for (const char* key : {"last_generation", "archives", "last_completed"}) saved.set(key, state[key]);
    for (const char* key : {"decisions", "replacement_permissions", "followed_saves"}) saved.set(key, config[key]);
    return saved;
}
}  // namespace

Controller::Controller(std::string state_dir, std::string console, ControllerHooks hooks)
    : dir_(fs::join(state_dir, "native-sync")), console_(std::move(console)), hooks_(std::move(hooks)) {}

std::int64_t Controller::now() const { return hooks_.now ? hooks_.now() : now_unix(); }
std::chrono::steady_clock::time_point Controller::monotonic() const { return hooks_.monotonic ? hooks_.monotonic() : std::chrono::steady_clock::now(); }
std::int64_t Controller::scheduler_time() const { return std::chrono::duration_cast<std::chrono::seconds>(monotonic().time_since_epoch()).count(); }

bool Controller::persist(std::string& error) {
    remember_generation(state_, config_);
    state_.set("version", 1); state_.set("config", config_); state_.set("runtime", runtime_.save());
    if (const auto key = destination_key(config_); !key.empty()) {
        auto destinations = state_["destinations"]; if (!destinations.is_object()) destinations = Json::object();
        destinations.set(key, destination_state(state_, config_)); state_.set("destinations", destinations);
    }
    return saves::restore_write_journal(fs::join(dir_, "state.json"), state_, error);
}

bool Controller::accept_depot(const Json& config, const Json& snapshot, std::string& error) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto key = scope_key(config, false), current = scope_key(config_, false);
    auto floors = state_["generation_floors"]; if (!floors.is_object()) floors = Json::object();
    const auto floor = std::max(floors[key].as_int(), key == current ? state_["last_generation"].as_int() : 0);
    const auto generation = snapshot["generation"].as_int(-1);
    if (key.empty() || generation < floor) { error = "native depot generations disappeared; review recovery before publishing"; return false; }
    if (generation > floors[key].as_int() || (key == current && generation > state_["last_generation"].as_int())) {
        floors.set(key, generation); state_.set("generation_floors", floors);
        if (key == current) state_.set("last_generation", generation);
        if (!persist(error)) return false;
    }
    return true;
}

bool Controller::finish_check(std::uint64_t epoch, std::string& error) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (epoch != game_epoch_ || !settled_locked()) { error = "game observation changed before pending work completed"; return false; }
    runtime_.checked(scheduler_time(), runtime_.save()["pending_uploads"].as_bool()); return persist(error);
}

bool Controller::reconcile(const Json& config, const Json& active, std::uint64_t epoch, std::string& error) {
    auto storage = hooks_.storage(config, error); if (!storage) return false;
    Depot depot(*storage, config["depot_root"].as_string(),
        [this, &config](const Json& snapshot, std::string& err) { return accept_depot(config, snapshot, err); });
    if (!depot.initialize(error) || !accept_depot(config, depot.snapshot(), error) || !operation_allowed(epoch)) return false;
    const auto authority = [this, epoch] { return operation_allowed(epoch) && window_valid(); };
    const Depot::Observation observed = [this, &config](const Json& snapshot, std::string& err) { return accept_depot(config, snapshot, err); };
    if (!hooks_.reconcile || !hooks_.reconcile(config, active, authority, observed, error) || !operation_allowed(epoch)) return false;
    Json current;
    return depot.read(current, error) && accept_depot(config, current, error) && operation_allowed(epoch);
}

bool Controller::start(std::string& error) {
    std::lock_guard<std::mutex> lifecycle(lifecycle_mu_);
    std::lock_guard<std::mutex> lock(mutex_);
    error.clear();
    if (!startup_error_.empty()) { error = startup_error_; return false; }
    if (stopped_) { error = "native save sync is stopping"; return false; }
    const auto refused = [&] {
        startup_error_ = error.empty() ? "native sync startup failed" : error;
        error = startup_error_; stop_ = true;
        state_ = config_ = depot_ = plan_ = Json::object(); command_ = game_ = Json(); window_id_.clear();
        return false;
    };
    struct stat st{};
    const std::string path = fs::join(dir_, "state.json");
    if (::lstat(fs::host(path).c_str(), &st) == 0) {
        if (!saves::restore_read_journal(path, state_, error)) return refused();
        if (state_["version"].as_number(-1) != 1) { error = "unsupported native-sync state version"; return refused(); }
        if (!state_["config"].is_object()) { error = "invalid native-sync state configuration"; return refused(); }
        config_ = state_["config"];
    } else if (errno != ENOENT) { error = "native-sync state unreadable"; return refused(); }
    runtime_.load(state_["runtime"]); game_ = Json(); game_seen_ = {}; ++game_epoch_; window_id_.clear(); reconcile_after_ = {};
    state_.set("state", "starting"); state_.set("sync_ready", false);
    state_.set("console_id", console_);
    const auto pending = state_["pending_command"];
    if ((pending["operation"].as_string() == "prefs" || pending["operation"].as_string() == "profiles") && pending["body"].is_object()) {
        command_ = pending; command_.set("config_epoch", config_epoch_);
    } else if (!pending.is_null()) {
        state_.set("last_command_error", "interrupted live selection cancelled; review a new plan and window");
        state_.set("pending_command", Json());
    }
    state_.set("command_running", false);
    if (!persist(error)) return refused();
    stop_ = false; observer_ = std::thread([this] { observe_games(); }); worker_ = std::thread([this] { loop(); }); return true;
}

void Controller::stop() {
    std::lock_guard<std::mutex> lifecycle(lifecycle_mu_);
    stopped_ = true;
    stop_ = true; cv_.notify_all(); if (observer_.joinable()) observer_.join(); if (worker_.joinable()) worker_.join();
}
bool Controller::enabled() const { std::lock_guard<std::mutex> lock(mutex_); return startup_error_.empty() && config_["enabled"].as_bool(); }
bool Controller::owns_automation() const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!startup_error_.empty() || !config_["remote_id"].as_string().empty()) return true;
    // Reserve the legacy boundary as soon as setup is accepted, before its
    // asynchronous configuration callback can race the old scheduler.
    const auto pending = state_["pending_command"], body = pending["body"];
    return pending["operation"].as_string() == "prefs" && !body["remote_id"].as_string().empty();
}
bool Controller::protects_archive(const std::string& remote) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return !startup_error_.empty() || (!remote.empty() && config_["remote_id"].as_string() == remote);
}
bool Controller::configured_archive(const std::string& remote) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return startup_error_.empty() && !remote.empty() && config_["remote_id"].as_string() == remote;
}
bool Controller::window_valid(const std::string& id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return window_locked(id);
}
bool Controller::settled_locked() const {
    return !stop_ && config_["enabled"].as_bool() && game_["state"].as_string() == "idle" &&
           game_seen_ != std::chrono::steady_clock::time_point{} && std::chrono::steady_clock::now() - game_seen_ < std::chrono::seconds(2) &&
           runtime_.settled(scheduler_time());
}
bool Controller::window_locked(const std::string& id) const {
    if (!startup_error_.empty()) return false;
    const auto at = monotonic();
    return !stop_ && config_["enabled"].as_bool() && game_["state"].as_string() == "idle" &&
           game_seen_ != std::chrono::steady_clock::time_point{} && std::chrono::steady_clock::now() - game_seen_ < std::chrono::seconds(2) &&
           window_epoch_ == game_epoch_ && !window_id_.empty() && (id.empty() || id == window_id_) && at < window_end_ && at - window_seen_ < std::chrono::seconds(15);
}
bool Controller::operation_allowed(std::uint64_t epoch) const {
    std::lock_guard<std::mutex> lock(mutex_); return epoch == game_epoch_ && settled_locked();
}
void Controller::observe_games() {
    while (!stop_) {
        bool probe; std::uint64_t epoch;
        { std::lock_guard<std::mutex> lock(mutex_); probe = config_["enabled"].as_bool(); epoch = game_epoch_; }
        const auto started = std::chrono::steady_clock::now();
        auto observed = probe && hooks_.game ? hooks_.game() : Json();
        std::unique_lock<std::mutex> lock(mutex_);
        if (probe && config_["enabled"].as_bool() && epoch == game_epoch_) {
            const auto at = std::chrono::steady_clock::now();
            const bool gap = game_seen_ != std::chrono::steady_clock::time_point{} && at - game_seen_ >= std::chrono::seconds(2);
            const auto before = runtime_.save().dump();
            if (gap) runtime_.observe("unknown", "", scheduler_time());
            if (at - started >= std::chrono::seconds(2) || (observed["state"].as_string() != "idle" && observed["state"].as_string() != "running")) {
                observed = Json::object(); observed.set("state", "unknown");
            }
            const auto state = observed["state"].as_string();
            if (gap || (state != "idle" && (state != game_["state"].as_string() || observed["title_id"].as_string() != game_["title_id"].as_string()))) {
                ++game_epoch_; window_id_.clear(); state_.set("sync_ready", false);
            }
            game_ = observed; game_seen_ = at;
            runtime_.observe(state, observed["title_id"].as_string(), scheduler_time());
            if (before != runtime_.save().dump()) {
                std::string error;
                if (!persist(error)) { state_.set("error", error); config_.set("enabled", false); window_id_.clear(); }
                cv_.notify_all();
            }
        }
        cv_.wait_for(lock, std::chrono::milliseconds(100), [&] { return stop_.load(); });
    }
}
void Controller::configure_destination(Json updated) {
    remember_generation(state_, config_);
    auto destinations = state_["destinations"]; if (!destinations.is_object()) destinations = Json::object();
    const auto previous = destination_key(config_), next = destination_key(updated);
    if (!previous.empty()) destinations.set(previous, destination_state(state_, config_));
    const bool adopt_identity = config_["destination_identity"].as_string().empty() &&
        config_["remote_id"].as_string() == updated["remote_id"].as_string() &&
        config_["private_root"].as_string() == updated["private_root"].as_string() && config_["depot_root"].as_string() == updated["depot_root"].as_string();
    if (!previous.empty() && previous != next && !adopt_identity) {
        const auto saved = destinations[next];
        for (const char* key : {"last_generation", "archives", "last_completed"}) state_.set(key, saved[key]);
        for (const char* key : {"decisions", "replacement_permissions", "followed_saves"}) updated.set(key, saved[key]);
        depot_ = Json::object(); plan_ = Json::object(); window_id_.clear();
        state_.set("sync_ready", false); state_.set("nas_checked_at", 0); state_.set("plan_revision", "");
    }
    state_.set("destinations", destinations); config_ = updated; remember_generation(state_, config_);
}

Json Controller::request(const std::string& method, const std::string& operation, const Json& body, std::string& error) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!startup_error_.empty()) {
        if (method != "GET" || operation != "status") { error = startup_error_; return Json(); }
        Json status = Json::object(); status.set("state", "blocked"); status.set("console_id", console_);
        status.set("blocker", "native_sync_startup_failed"); status.set("error", startup_error_);
        status.set("enabled", false); status.set("sync_ready", false); status.set("window_open", false); status.set("retention_paused", true);
        status.set("message", "Native sync state requires review. Backups continue; automatic retention is paused.");
        return status;
    }
    if (stop_) { error = "native save sync is stopping"; return Json(); }
    if (method == "GET") {
        if (operation == "status") {
            Json status = state_; status.set("config", Json()); status.set("runtime", runtime_.save());
            status.set("window_id", window_id_); status.set("window_open", window_locked()); status.set("game", game_); status.set("play_epoch", game_epoch_);
            status.set("sync_ready", state_["sync_ready"].as_bool() && status["window_open"].as_bool());
            status.set("recovery", hooks_.recovery_status ? hooks_.recovery_status() : Json()); status.set("enabled", config_["enabled"].as_bool());
            status.set("prefs_revision", configuration_revision(config_));
            return status;
        }
        if (operation == "prefs") { Json value = config_; value.set("validated", hooks_.validations()); value.set("prefs_revision", configuration_revision(config_)); return value; }
        if (operation == "profiles") {
            Json value = Json::object(); value.set("profiles", depot_["profiles"]); value.set("inventories", depot_["inventories"]); value.set("new_profile_id", random_id(16));
            value.set("proposals", propose_profiles(depot_["inventories"])); value.set("generation", depot_["generation"]); return value;
        }
        if (operation == "plan") { if (body["refresh"].as_bool()) { refresh_requested_ = true; cv_.notify_all(); } return plan_; }
    }
    if (method != "POST") { error = "unsupported native-sync operation"; return Json(); }
    if (operation == "prefs" && !(body.has("enabled") && !body["enabled"].as_bool()) && body.has("prefs_revision") && body["prefs_revision"].as_string() != configuration_revision(config_)) {
        error = "native sync preferences changed; refresh before saving"; return Json();
    }
    if (operation == "window") {
        if (body["action"].as_string() == "close") {
            if (!body["window_id"].as_string().empty() && body["window_id"].as_string() != window_id_) { error = "sync window changed"; return Json(); }
            window_id_.clear(); state_.set("sync_ready", false); refresh_requested_ = true; cv_.notify_all(); return Json::object();
        }
        if (body["action"].as_string() == "heartbeat") {
            if (!window_locked(body["window_id"].as_string()) || body["window_id"].as_string().empty()) { error = "sync window expired; enter Sync before playing again"; return Json(); }
            window_seen_ = monotonic(); return Json::object();
        }
        if (body["action"].as_string() != "enter" || !body["acknowledge_offline_uncertainty"].as_bool() || !config_["enabled"].as_bool()) {
            error = "enter Sync before playing and acknowledge offline uncertainty"; return Json();
        }
        if (state_["command_running"].as_bool()) { error = "wait for the current operation to stop before opening another window"; return Json(); }
        if (game_["state"].as_string() != "idle" || game_seen_ == std::chrono::steady_clock::time_point{} || std::chrono::steady_clock::now() - game_seen_ >= std::chrono::seconds(2)) {
            error = "wait for a confirmed idle console before opening a sync window"; return Json();
        }
        if (window_id_.empty() || monotonic() >= window_end_ || monotonic() - window_seen_ >= std::chrono::seconds(15)) { window_id_ = random_id(16); window_end_ = monotonic() + std::chrono::minutes(15); }
        window_seen_ = monotonic(); window_epoch_ = game_epoch_;
        reconcile_after_ = {};
        refresh_requested_ = true; state_.set("sync_ready", false); cv_.notify_all();
        Json result = Json::object(); result.set("window_id", window_id_); result.set("expires_in_seconds", 900);
        result.set("warning", "Checking the NAS. The other PS5 may have unpublished changes."); return result;
    }
    if (operation == "prefs" && body.has("enabled") && !body["enabled"].as_bool()) {
        if (!state_["pending_command"].is_null()) {
            state_.set("last_command", state_["pending_command"]); state_.set("last_command_result", "cancelled");
            state_.set("last_command_error", "native sync configuration was cancelled by pause");
        }
        ++config_epoch_; command_ = Json(); state_.set("pending_command", Json());
        config_.set("enabled", false); window_id_.clear(); state_.set("sync_ready", false);
        if (!persist(error)) return Json();
        return config_;
    }
    if (operation == "prefs" && body.size() == (body.has("prefs_revision") ? 2u : 1u) && body["enabled"].as_bool() && !config_["remote_id"].as_string().empty()) {
        if (!config_["enabled"].as_bool()) { runtime_.load(runtime_.save()); game_ = Json(); game_seen_ = {}; ++game_epoch_; }
        config_.set("enabled", true); runtime_.request_check();
        if (!persist(error)) return Json();
        cv_.notify_all(); return config_;
    }
    if (!state_["active_transaction"].is_null()) { error = "native sync has an interrupted transaction to reconcile"; return Json(); }
    if (state_["command_running"].as_bool() || !command_.is_null()) { error = "native sync is busy"; return Json(); }
    if (operation != "prefs" && operation != "profiles" && operation != "start") { error = "unsupported native-sync operation"; return Json(); }
    if (operation == "prefs" && (body.has("validated") || body.has("validation_reports"))) { error = "validation evidence cannot be set as a preference"; return Json(); }
    if (operation == "prefs" && body.has("replacement_permissions")) {
        if (!body["replacement_permissions"].is_object()) { error = "replacement permissions must name individual saves"; return Json(); }
        const auto validated = hooks_.validations();
        for (const auto& [key, permission] : body["replacement_permissions"].members()) if (permission.as_bool()) {
            const auto row = find_row(plan_, key);
            const auto proof = validated[row["profile_id"].as_string()][row["platform"].as_string()];
            if (!proof["recovery"].as_bool() || !proof["gameplay"].as_bool() || !proof["full_set_titles"][row["title_id"].as_string()].as_bool()) {
                error = "this profile/title needs validated full-set replacement and recovery first"; return Json();
            }
        }
    }
    if (operation == "start") {
        if (!config_["enabled"].as_bool() || body["revision"].as_string() != plan_["revision"].as_string() ||
            body["generation"].as_int(-1) != plan_["generation"].as_int(-2) || !body["keys"].is_array() || !body["keys"].size()) {
            error = "review a current native save plan first"; return Json();
        }
        std::set<std::string> keys;
        for (const auto& key : body["keys"].items()) {
            const Json row = find_row(plan_, key.as_string());
            if (!keys.insert(key.as_string()).second || !actionable(row["action"].as_string())) { error = "native row is blocked or ambiguous"; return Json(); }
            if (row["action"].as_string() == "pull" && (body["window_id"].as_string().empty() || !window_locked(body["window_id"].as_string()))) { error = "an active incoming-sync window is required"; return Json(); }
        }
    }
    command_ = Json::object(); command_.set("id", random_id(16)); command_.set("operation", operation); command_.set("body", body); command_.set("plan", plan_); command_.set("config_epoch", config_epoch_);
    state_.set("pending_command", command_); state_.set("sync_ready", false);
    if (!persist(error)) { command_ = Json(); return Json(); }
    cv_.notify_all(); Json result = Json::object(); result.set("accepted", true); return result;
}

void Controller::failure(const std::string& error, bool network, bool interrupted) {
    bool notify = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        notify = !interrupted && state_["error"].as_string() != error;
        state_.set("state", interrupted ? "waiting_for_idle" : network ? "offline" : "blocked"); state_.set("error", error); state_.set("sync_ready", false);
        state_.set("message", interrupted ? "Game state changed. Pending work waits for a confirmed idle console and a fresh settling period." : network ? "Sync unavailable. Local play is allowed; changes remain pending." : "Review blocked saves before syncing. Both versions remain preserved.");
        if (interrupted) { runtime_.request_check(); refresh_requested_ = true; }
        else if (network) runtime_.network_failed(scheduler_time()); else runtime_.checked(scheduler_time(), true, false);
        std::string persist_error; if (!persist(persist_error)) state_.set("persistence_error", persist_error);
    }
    if (notify && hooks_.notify) hooks_.notify("Save sync needs attention", error);
}

bool Controller::refresh(const Json& config, std::uint64_t epoch, std::string& error) {
    const auto allowed = [&] {
        if (operation_allowed(epoch)) return true;
        error = "game observation changed during save inspection; pending work retained"; return false;
    };
    if (!allowed()) return false;
    auto storage = hooks_.storage(config, error); if (!storage) return false;
    Depot depot(*storage, config["depot_root"].as_string(),
        [this, &config](const Json& snapshot, std::string& err) { return accept_depot(config, snapshot, err); });
    if (!depot.initialize(error)) return false;
    if (!allowed()) return false;
    if (!accept_depot(config, depot.snapshot(), error)) return false;
    const Json inventory = hooks_.inventory();
    if (!inventory["complete"].as_bool()) { error = "local profile inventory is incomplete"; return false; }
    if (!allowed()) return false;
    if (depot.snapshot()["inventories"][console_].dump() != inventory.dump()) {
        const std::string token = random_id(16);
        {
            std::lock_guard<std::mutex> lock(mutex_);
            Json active = Json::object(); active.set("state", "metadata"); active.set("owner_token", token); active.set("console_id", console_);
            state_.set("active_transaction", active); if (!persist(error)) return false;
        }
        if (!depot.acquire(token, console_, depot.snapshot()["generation"].as_int(), error)) return false;
        if (!allowed()) return false;
        Json value = depot.snapshot(), inventories = value["inventories"];
        inventories.set(console_, inventory); value.set("inventories", inventories);
        if (!depot.commit(value, error) || !accept_depot(config, depot.snapshot(), error) || !depot.release(error)) return false;
        { std::lock_guard<std::mutex> lock(mutex_); state_.set("active_transaction", Json()); if (!persist(error)) return false; }
    }
    Json local; if (!hooks_.inspect(config, local, stop_, error)) return false;
    if (!allowed()) return false;
    Json prefs = config; prefs.set("validated", hooks_.validations()); prefs.set("recovery", hooks_.recovery_status());
    const Json plan = make_plan(console_, depot.snapshot(), local, prefs, config["decisions"], window_valid());
    bool ready = plan["rows"].size() > 0 || depot.snapshot()["profiles"].size() > 0, pending = false, conflicts = false;
    for (const auto& row : plan["rows"].items()) {
        const auto action = row["action"].as_string();
        ready = ready && action == "none";
        pending = pending || action == "publish" || row["pending_action"].as_string() == "publish";
        conflicts = conflicts || row["blocker"].as_string() == "both_changed" || row["blocker"].as_string() == "initial_difference_review";
    }
    bool announce = false, announce_conflict = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (epoch != game_epoch_ || !settled_locked()) { error = "game observation changed before inspection completed; pending work retained"; return false; }
        announce = ready && !state_["sync_ready"].as_bool() && window_locked();
        announce_conflict = conflicts && state_["state"].as_string() != "conflict";
        depot_ = depot.snapshot(); plan_ = plan; runtime_.inspected(scheduler_time(), pending);
        state_.set("last_generation", depot_["generation"]); state_.set("plan_revision", plan_["revision"]);
        state_.set("state", conflicts ? "conflict" : ready ? "checked" : "pending"); state_.set("error", ""); state_.set("nas_checked_at", now());
        state_.set("message", conflicts ? "Both versions are preserved. Choose a source." : ready ? "NAS checked; other PS5 may have unpublished changes" : "Pending saves or setup requirements");
        state_.set("sync_ready", ready && window_locked());
        state_.set("offline_uncertainty", "NAS checked; other PS5 may have unpublished changes");
        if (!persist(error)) return false;
    }
    if (announce && hooks_.notify) hooks_.notify("Sync ready", "NAS checked; other PS5 may have unpublished changes");
    if (announce_conflict && hooks_.notify) hooks_.notify("Save sync conflict", "Both versions are preserved. Choose a source before syncing this title.");
    return true;
}

bool Controller::archive_pending(const Json& config, const Json& plan, std::uint64_t epoch, std::string& error) {
    auto operations = hooks_.operations(config, [] { return false; }, stop_);
    for (const auto& row : plan["rows"].items()) {
        if (!operation_allowed(epoch)) { error = "game observation changed before private backup; pending work retained"; return false; }
        if (!row["local"].is_object() || row["local"]["inspection"].as_string() != "ok" || !opaque_id(row["profile_id"].as_string()) ||
            !(config["follow_all"].as_bool() || config["followed_saves"][row["key"].as_string()].as_bool())) continue;
        Json previous;
        { std::lock_guard<std::mutex> lock(mutex_); previous = state_["archives"][row["key"].as_string()]; }
        if (previous["fingerprint"].as_string() == row["local"]["fingerprint"].as_string() && previous["verified"].as_bool() && content_hash(previous["archive_sha256"].as_string())) continue;
        error.clear(); Json archive;
        if (!operations.idle || !operations.archive || !operations.verify_archive || !operations.idle() ||
            !operation_allowed(epoch) || !operations.archive(row, "source", random_id(16), archive, error) ||
            !operations.verify_archive(archive, error) || !operation_allowed(epoch)) {
            if (error.empty()) error = "private save archive failed";
            return false;
        }
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (epoch != game_epoch_ || !settled_locked()) { error = "game observation changed while archiving; pending work retained"; return false; }
            auto archives = state_["archives"]; if (!archives.is_object()) archives = Json::object();
            archives.set(row["key"].as_string(), archive); state_.set("archives", archives); if (!persist(error)) return false;
        }
        if (hooks_.notify) hooks_.notify("Private save backup complete", row["title_id"].as_string());
    }
    return true;
}

bool Controller::run_rows(const Json& config, const Json& reviewed, const Json& keys, const Json& decisions, const std::string& window, std::uint64_t epoch, std::string& error) {
    std::int64_t expected = reviewed["generation"].as_int(-1);
    Json batch_decisions = decisions;
    const auto authority = [this, window, epoch] { return !window.empty() && operation_allowed(epoch) && window_valid(window); };
    for (const auto& selected : keys.items()) {
        if (!operation_allowed(epoch)) { error = "game observation changed or native sync stopped; pending work retained"; return false; }
        auto storage = hooks_.storage(config, error); if (!storage) return false;
        Depot depot(*storage, config["depot_root"].as_string(),
            [this, &config](const Json& snapshot, std::string& err) { return accept_depot(config, snapshot, err); });
        if (!depot.initialize(error)) return false;
        if (!accept_depot(config, depot.snapshot(), error)) return false;
        Json current; if (!hooks_.inspect(config, current, stop_, error)) return false;
        if (!operation_allowed(epoch)) { error = "game observation changed during transfer inspection; pending work retained"; return false; }
        Json prefs = config; prefs.set("validated", hooks_.validations()); prefs.set("recovery", hooks_.recovery_status());
        const auto fresh = make_plan(console_, depot.snapshot(), current, prefs, batch_decisions, authority());
        if (depot.snapshot()["generation"].as_int() != expected || find_row(reviewed, selected.as_string()).dump() != find_row(fresh, selected.as_string()).dump()) {
            error = "selected save changed; review a fresh plan"; return false;
        }
        TransferOps operations = hooks_.operations(config, authority, stop_);
        const auto idle_operation = operations.idle;
        operations.idle = [this, epoch, idle_operation] { return operation_allowed(epoch) && idle_operation && idle_operation() && operation_allowed(epoch); };
        const auto inspect_operation = operations.inspect;
        operations.inspect = [this, epoch, inspect_operation](Json& result, std::string& err) {
            if (!operation_allowed(epoch) || !inspect_operation || !inspect_operation(result, err) || !operation_allowed(epoch)) {
                if (err.empty()) err = "game observation changed during transfer inspection; pending work retained";
                return false;
            }
            return true;
        };
        const auto archive_operation = operations.archive;
        const auto verify_operation = operations.verify_archive;
        operations.archive = [this, epoch, archive_operation, verify_operation](const Json& row, const std::string& role, const std::string& token, Json& result, std::string& err) {
            if (!operation_allowed(epoch)) { err = "game observation changed before transfer backup"; return false; }
            if (role == "source") {
                Json previous;
                { std::lock_guard<std::mutex> lock(mutex_); previous = state_["archives"][row["key"].as_string()]; }
                if (previous["fingerprint"].as_string() == row["local"]["fingerprint"].as_string() && verify_operation && verify_operation(previous, err)) { result = previous; return operation_allowed(epoch); }
                err.clear();
            }
            return archive_operation && archive_operation(row, role, token, result, err) && operation_allowed(epoch);
        };
        operations.journal = [this](const Json& journal, std::string& err) {
            std::lock_guard<std::mutex> lock(mutex_); state_.set("active_transaction", journal);
            if (!saves::restore_write_journal(fs::join(dir_, "transfers/" + journal["owner_token"].as_string() + ".json"), journal, err)) return false;
            return persist(err);
        };
        Json result;
        if (!execute_row(depot, console_, random_id(16), fresh, selected.as_string(), prefs, batch_decisions, operations, result, error)) return false;
        if (!accept_depot(config, depot.snapshot(), error)) return false;
        ++expected;
        // Only our completed commit may advance choices captured by this selection.
        // The next iteration still checks its entire original row and generation.
        for (const auto& next : keys.items()) {
            auto choice = decisions[next.as_string()]; const auto original = find_row(reviewed, next.as_string());
            if (choice["generation"].as_int(-1) == reviewed["generation"].as_int() &&
                choice["local_fingerprint"].as_string() == original["local"]["fingerprint"].as_string() &&
                choice["depot_fingerprint"].as_string() == original["depot"]["fingerprint"].as_string()) {
                choice.set("generation", expected); batch_decisions.set(next.as_string(), choice);
            }
        }
        if (hooks_.cleanup) {
            std::string cleanup_error;
            if (!hooks_.cleanup(config, result, cleanup_error)) { std::lock_guard<std::mutex> lock(mutex_); state_.set("workspace_cleanup_error", cleanup_error); }
        }
        { std::lock_guard<std::mutex> lock(mutex_); state_.set("active_transaction", Json()); state_.set("last_completed", result); if (!persist(error)) return false; }
        if (hooks_.notify) hooks_.notify(result["row"]["action"].as_string() == "publish" ? "Save upload complete" : "Save sync completed", result["row"]["title_id"].as_string());
    }
    return refresh(config, epoch, error);
}

void Controller::loop() {
    bool reminded = false;
    while (!stop_) {
        bool probe = false;
        { std::lock_guard<std::mutex> lock(mutex_); probe = config_["enabled"].as_bool(); }
        // Engine callbacks may take its mutex; never call them while holding ours.
        const bool scanned = probe && hooks_.scanned();
        Json config, command, active; bool due = false, settled = false, reconcile_due = false; std::uint64_t epoch;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            if (!window_id_.empty() && !window_locked()) { window_id_.clear(); state_.set("sync_ready", false); }
            config = config_; active = state_["active_transaction"]; epoch = game_epoch_; settled = settled_locked();
            // Keep accepted commands durable while an interrupted transaction owns
            // the worker. Only dequeue a command when its branch will execute.
            if (active.is_null() && !command_.is_null()) {
                state_.set("command_running", true); std::string e;
                if (persist(e)) { command = command_; command_ = Json(); }
                else { state_.set("command_running", false); state_.set("persistence_error", e); }
            }
            reconcile_due = settled && scanned && monotonic() >= reconcile_after_;
            due = active.is_null() && command.is_null() && command_.is_null() && settled && scanned && (refresh_requested_ || runtime_.due(scheduler_time(), true));
            if (due) refresh_requested_ = false;
        }
        if (config["enabled"].as_bool() && scanned && !reminded) {
            reminded = true; if (hooks_.notify) hooks_.notify("Save sync", "Open Backup Center or the paired web page and select Sync before playing.");
        }
        std::string error;
        if (!active.is_null() && config["enabled"].as_bool() && reconcile_due) {
            { std::lock_guard<std::mutex> lock(mutex_); state_.set("last_reconciliation", now()); reconcile_after_ = monotonic() + std::chrono::seconds(30); }
            if (reconcile(config, active, epoch, error)) {
                std::lock_guard<std::mutex> lock(mutex_); state_.set("active_transaction", Json()); persist(error); refresh_requested_ = true;
            } else {
                if (error.empty()) error = "Interrupted sync requires an idle sync window or recovery review";
            }
        } else if (!active.is_null()) {
            // Durable ownership is reconciled before any new mutation.
        } else if (!command.is_null()) {
            const auto op = command["operation"].as_string(); const Json body = command["body"];
            if (op == "prefs") {
                Json updated = config;
                for (const auto& [key, value] : body.members()) {
                    if (key == "enabled" || key == "remote_id" || key == "depot_root" || key == "publish_enabled" || key == "follow_all" || key == "followed_saves" || key == "decisions" || key == "replacement_permissions") updated.set(key, value);
                }
                if (!body.has("depot_root") && (updated["remote_id"].as_string() != config["remote_id"].as_string() ||
                    (hooks_.destination_identity && !config["destination_identity"].as_string().empty() &&
                     hooks_.destination_identity(updated) != config["destination_identity"].as_string()))) updated.set("depot_root", "");
                if (hooks_.configure(updated, error)) {
                    std::lock_guard<std::mutex> lock(mutex_);
                    if (command["config_epoch"].as_int() != static_cast<std::int64_t>(config_epoch_)) error = "native sync configuration was cancelled";
                    else if (body.has("prefs_revision") && body["prefs_revision"].as_string() != configuration_revision(config_)) error = "native sync preferences changed; refresh before saving";
                    else {
                        if (!config_["enabled"].as_bool() && updated["enabled"].as_bool()) {
                            runtime_.load(runtime_.save()); game_ = Json(); game_seen_ = {}; ++game_epoch_;
                        } else runtime_.request_check();
                        configure_destination(updated); refresh_requested_ = true; persist(error);
                    }
                }
            } else if (op == "profiles") {
                auto storage = hooks_.storage(config, error);
                if (storage) {
                    Depot depot(*storage, config["depot_root"].as_string(),
                        [this, &config](const Json& snapshot, std::string& err) { return accept_depot(config, snapshot, err); });
                    if (depot.initialize(error) && accept_depot(config, depot.snapshot(), error) && body["generation"].as_int(-1) == depot.snapshot()["generation"].as_int() && validate_profiles(body["profiles"], depot.snapshot()["inventories"], error)) {
                        bool changed_existing = false;
                        for (const auto& old : depot.snapshot()["profiles"].items()) {
                            bool same = false; for (const auto& next : body["profiles"].items()) if (next.dump() == old.dump()) same = true;
                            if (!same) changed_existing = true;
                        }
                        if (changed_existing) error = "changing an existing profile mapping requires separate reviewed migration";
                        else {
                            const auto token = random_id(16); Json transaction = Json::object(); transaction.set("state", "metadata"); transaction.set("owner_token", token); transaction.set("console_id", console_);
                            { std::lock_guard<std::mutex> lock(mutex_); state_.set("active_transaction", transaction); persist(error); }
                            if (error.empty() && depot.acquire(token, console_, depot.snapshot()["generation"].as_int(), error)) {
                                auto value = depot.snapshot(); value.set("profiles", body["profiles"]);
                                if (depot.commit(value, error) && accept_depot(config, depot.snapshot(), error) && depot.release(error)) { std::lock_guard<std::mutex> lock(mutex_); state_.set("active_transaction", Json()); persist(error); refresh_requested_ = true; }
                            }
                        }
                    } else if (error.empty()) error = "profile inventory changed; review mappings again";
                }
            } else if (op == "start") {
                if (!operation_allowed(epoch)) error = "wait for a confirmed idle console and the 60-second settling period";
                else run_rows(config, command["plan"], body["keys"], config["decisions"], body["window_id"].as_string(), epoch, error);
            }
        } else if (due) {
            if (refresh(config, epoch, error)) {
                Json preview; { std::lock_guard<std::mutex> lock(mutex_); preview = plan_; }
                if (archive_pending(config, preview, epoch, error)) {
                    Json keys = Json::array();
                    for (const auto& row : preview["rows"].items()) if (config["publish_enabled"].as_bool() && (row["action"].as_string() == "publish" || row["action"].as_string() == "confirm_baseline") &&
                        (config["follow_all"].as_bool() || config["followed_saves"][row["key"].as_string()].as_bool())) keys.push(row["key"]);
                    if (!keys.size() || run_rows(config, preview, keys, config["decisions"], "", epoch, error)) finish_check(epoch, error);
                }
            }
        }
        if (!error.empty()) failure(error, error.find("SMB") != std::string::npos || error.find("unavailable") != std::string::npos || error.find("connexion") != std::string::npos,
                                    !operation_allowed(epoch) && config["enabled"].as_bool());
        {
            std::unique_lock<std::mutex> lock(mutex_);
            if (!command.is_null()) {
                state_.set("command_running", false);
                if (state_["pending_command"]["id"].as_string() == command["id"].as_string()) state_.set("pending_command", Json());
                state_.set("last_command", command); state_.set("last_command_result", error.empty() ? "completed" : "failed"); state_.set("last_command_error", error);
                std::string e; if (!persist(e)) state_.set("persistence_error", e);
            }
            if (!stop_ && !(state_["active_transaction"].is_null() && !command_.is_null())) cv_.wait_for(lock, std::chrono::seconds(1));
        }
        if (!command.is_null() && hooks_.ownership_changed) hooks_.ownership_changed(owns_automation());
    }
}

}  // namespace pbc::native_sync
