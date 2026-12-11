#include "engine.hpp"

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <set>
#include <sys/stat.h>
#include <unistd.h>

#include "accounts/accounts.hpp"
#include "accounts/identity.hpp"
#include "backup/backup.hpp"
#include "core/fs.hpp"
#include "core/notify.hpp"
#include "core/ours.hpp"
#include "core/util.hpp"
#include "core/titles.hpp"
#include "native_sync/archive.hpp"
#include "native_sync/legacy_handoff.hpp"
#include "native_sync/model.hpp"
#include "store/smb.hpp"
#include "saves/garlic_core.h"
#include "saves/inspect.hpp"
#include "saves/operations.hpp"
#include "saves/restore_database.hpp"
#include "saves/restore_state.hpp"
#include "saves/restore_transaction.hpp"
#include "saves/source_selection.hpp"
#include "saves/verified_restore.hpp"
#include "sync_profiles.hpp"
#include "sqlite3.h"

namespace pbc {
namespace {
Json game_probe() {
    char title[16] = {}; const int state = gc_probe_running_title(title);
    Json result = Json::object();
    result.set("state", state < 0 ? "unknown" : state == 0 || is_ours(title) ? "idle" : "running"); result.set("title_id", title); return result;
}
bool idle() { return game_probe()["state"].as_string() == "idle"; }
std::string digest(const std::string& text) { Sha256 hash; hash.add(text.data(), text.size()); return hash.hex(); }
std::string destination_identity(const store::Remote& remote) {
    auto host = remote.ftp.host;
    for (auto& c : host) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    auto share = remote.ftp.root; const auto slash = share.find('/', 1); if (slash != std::string::npos) share.resize(slash);
    Json identity = Json::object(); identity.set("type", "smb"); identity.set("host", host);
    identity.set("port", remote.ftp.port ? remote.ftp.port : 445); identity.set("share", share);
    return digest(identity.dump());
}
bool authenticated_smb(const store::Remote& remote) {
    return remote.type == "smb" && !remote.id.empty() && !remote.ftp.host.empty() &&
        !remote.ftp.user.empty() && remote.ftp.user != "anonymous" && !remote.ftp.password.empty();
}
bool configured_destination(const store::Remotes& remotes, const Json& config, store::Remote& captured) {
    return remotes.find(config["remote_id"].as_string(), captured) && authenticated_smb(captured) &&
        config["destination_identity"].as_string() == destination_identity(captured) &&
        captured.folder() == config["private_root"].as_string();
}
std::unique_ptr<store::Store> native_storage(const store::Remotes& remotes, const Json& config, std::string& error) {
    store::Remote captured;
    if (!configured_destination(remotes, config, captured)) {
        error = "native SMB destination changed; review and configure it again"; return nullptr;
    }
    // Open this validated snapshot, without resolving its mutable ID a second time.
    captured.ftp.account = captured.id;
    return store::smb(captured.ftp, error);
}
std::function<bool()> destination_window(const store::Remotes& remotes, Json config, std::function<bool()> window) {
    return [&remotes, config = std::move(config), window = std::move(window)] {
        store::Remote captured;
        return window && window() && configured_destination(remotes, config, captured);
    };
}
Json native_validation_reports(const std::string& directory, const std::string& application, const std::string& console) {
    Json reports; std::string error;
    // Reviewed official-release trials produce this file; preferences cannot set it.
    if (!saves::restore_read_journal(fs::join(directory, "native-sync/validation-reports.json"), reports, error) ||
        reports["version"].as_number(-1) != 1 || reports["console_id"].as_string() != console ||
        reports["engine_version"].as_string() != engine_version || !native_sync::content_hash(reports["official_engine_sha256"].as_string())) return Json::object();
    if (saves::restore_file_hash(fs::join(application, "pbc-engine2.elf")) != reports["official_engine_sha256"].as_string()) return Json::object();
    Json validated = Json::object();
    for (const auto& [profile, platforms] : reports["profiles"].members()) {
        Json accepted = Json::object();
        for (const auto& [platform, capability] : platforms.members()) {
            if (platform != "PS4" && platform != "PS5") continue;
            const auto identity = accounts::read_identity(capability["user_id"].as_string());
            char account[17]; std::snprintf(account, sizeof account, "%016llx", static_cast<unsigned long long>(identity.account_id));
            if (identity.status == PBC_ID_UNKNOWN || capability["account_status"].as_string() != accounts::identity_status(identity.status) || capability["account_id"].as_string() != account) continue;
            Json proof = capability;
            const bool trial = capability["trial_profile"].as_bool() && reports["release_channel"].as_string() == "prerelease";
            if (!trial && reports["release_channel"].as_string() != "stable") continue;
            proof.set("official_prerelease", trial); accepted.set(platform, proof);
        }
        validated.set(profile, accepted);
    }
    return validated;
}
std::string save_directory(const std::string& user, const std::string& title, bool ps4) { return "/user/home/" + user + (ps4 ? "/savedata/" : "/savedata_prospero/") + title; }
std::string metadata_directory(const std::string& user, const std::string& title, bool ps4) { return "/user/home/" + user + (ps4 ? "/savedata_meta/user/" : "/savedata_prospero_meta/user/") + title; }
std::string database_path(const std::string& user, bool ps4) { return std::string("/system_data/") + (ps4 ? "savedata/" : "savedata_prospero/") + user + "/db/user/savedata.db"; }
bool optional_directory(const std::string& directory, std::vector<fs::Entry>& entries, bool& exists, std::string& error) {
    struct stat st{}; entries.clear();
    if (::lstat(fs::host(directory).c_str(), &st) != 0) { exists = false; if (errno == ENOENT) return true; error = "save directory unreadable"; return false; }
    exists = true;
    if (!S_ISDIR(st.st_mode) || !fs::list(fs::host(directory), entries)) { error = "save directory unreadable or linked"; return false; }
    return true;
}
std::string raw_signature(const std::string& directory, std::string& error) {
    std::vector<fs::Entry> files; bool exists = false;
    if (!optional_directory(directory, files, exists, error) || !exists) return {};
    Sha256 hash;
    for (const auto& file : files) {
        if (file.dir || !saves::valid_save_component(file.name)) { error = "unknown save layout"; return {}; }
        const auto content = saves::restore_file_hash(fs::join(directory, file.name));
        if (content.empty()) { error = "save image/key unreadable"; return {}; }
        const auto line = file.name + "\t" + content + "\n"; hash.add(line.data(), line.size());
    }
    return hash.hex();
}
bool images_in(const std::string& directory, std::vector<std::string>& images, Json& slots, std::string& error) {
    std::vector<fs::Entry> files; bool exists = false; slots = Json::array(); images.clear();
    if (!optional_directory(directory, files, exists, error)) return false;
    for (const auto& file : files) if (!file.dir && file.name.starts_with("sdimg_") && !file.name.starts_with("sdimg_sce_bu_")) {
        if (!saves::valid_save_component(file.name) || file.name.size() <= 6) { error = "invalid save slot"; return false; }
        images.push_back(fs::join(directory, file.name)); slots.push(file.name.substr(6));
    }
    return true;
}
bool registered_slots(const Json& rows, const Json& slots) {
    if (!rows.is_array() || !slots.is_array() || !slots.size() || rows.size() != slots.size()) return false;
    std::set<std::string> expected, registered;
    constexpr char hex[] = "0123456789abcdef";
    for (const auto& slot : slots.items()) {
        if (!slot.is_string() || !saves::valid_save_component(slot.as_string())) return false;
        std::string encoded;
        for (const unsigned char c : slot.as_string()) { encoded += hex[c >> 4]; encoded += hex[c & 15]; }
        if (!expected.insert(encoded).second) return false;
    }
    for (const auto& row : rows.items()) {
        const auto& dir = row["dir_name"];
        if (dir["type"].as_int(-1) != SQLITE_TEXT || !expected.count(dir["value"].as_string()) ||
            !registered.insert(dir["value"].as_string()).second) return false;
    }
    return registered == expected;
}
bool archive_allowed(const Json& config, const Json& archive) {
    return native_sync::archive_path(archive["path"].as_string(), config["private_root"].as_string()) ||
           native_sync::archive_path(archive["path"].as_string(), config["depot_root"].as_string() + "/archives");
}
struct TemporaryTree {
    std::string path;
    ~TemporaryTree() { if (!path.empty()) fs::remove_tree(fs::host(path)); }
};
bool upload_file(store::Store& storage, const std::string& from, const std::string& to, const std::atomic<bool>& stop, std::string& error) {
    auto local = store::local(); auto source = local->open(from, error); auto writer = storage.create(to, error);
    if (!source || !writer) return false;
    char buffer[65536];
    for (;;) {
        if (stop) { writer->abort(); error = "backup stopped"; return false; }
        const long n = source->read(buffer, sizeof buffer);
        if (n < 0) { writer->abort(); error = "backup source unreadable"; return false; }
        if (!n) break;
        if (!writer->write(buffer, static_cast<std::size_t>(n))) { writer->abort(); error = "NAS backup write failed"; return false; }
    }
    return writer->commit(error);
}
}  // namespace

std::shared_ptr<void> Engine::legacy_transfer_reservation_locked() {
    ++legacy_sync_inflight_;
    return std::shared_ptr<void>(nullptr, [this](void*) {
        std::lock_guard<std::recursive_mutex> lock(legacy_sync_mu_);
        if (legacy_sync_inflight_) --legacy_sync_inflight_;
    });
}

Json Engine::native_sync_api(const std::string& method, const std::string& operation, const Json& body, std::string& error) {
    // Preferences can reserve native ownership asynchronously. Serialize that
    // reservation with legacy admission before accepting the command.
    std::unique_lock<std::recursive_mutex> handoff;
    const bool preferences = method == "POST" && operation == "prefs";
    if (preferences) {
        handoff = std::unique_lock<std::recursive_mutex>(legacy_sync_mu_);
        legacy_save_handoff_blocked_ = true;
    }
    std::shared_ptr<native_sync::Controller> controller;
    {
        std::lock_guard<std::mutex> lock(native_sync_mu_);
        if (!native_sync_ready_ || !native_sync_) { error = "native save sync is starting"; return Json(); }
        controller = native_sync_;
        ++native_sync_calls_;
    }
    const Json result = controller->request(method, operation, body, error);
    if (preferences) legacy_save_handoff_blocked_ = controller->owns_automation();
    {
        std::lock_guard<std::mutex> lock(native_sync_mu_);
        --native_sync_calls_;
        native_sync_cv_.notify_all();
    }
    return result;
}

bool Engine::legacy_save_sync_allowed() const {
    return !legacy_save_handoff_blocked_.load();
}

bool Engine::legacy_inbound_save_restore_allowed(bool local) const {
    return native_sync::legacy_inbound_save_restore_allowed(local, legacy_save_sync_allowed());
}

bool Engine::legacy_task_admitted(const tasks::Task& task, std::string& error) const {
    if (task.request["verified_transaction"].as_bool() || task.request["recover_transaction"].as_bool()) return true;
    bool writes_save = false;
    if (task.type == tasks::Type::restore_save) writes_save = !task.request["check_only"].as_bool();
    else if (task.type == tasks::Type::restore) {
        const Json& categories = task.request["categories"];
        const Json& parts = task.request["parts"];
        if (categories.is_array() && categories.size()) {
            for (const auto& category : categories.items()) writes_save = writes_save || category.as_string() == "saves";
        }
        if (!parts.is_array() || parts.size() == 0) {
            if (!categories.is_array() || categories.size() == 0) writes_save = true;
        } else {
            bool known = false;
            for (const auto& value : parts.items()) {
                Part part;
                if (!parse_part(value.as_string(), part)) continue;
                known = true;
                if (part == Part::save) writes_save = true;
            }
            if (!known) writes_save = true;
        }
    }
    if (!writes_save || task.request["legacy_manual_reviewed"].as_bool() || !legacy_save_handoff_blocked_) return true;
    error = "native save sync owns this queued save restore; review it locally before resuming";
    return false;
}

bool Engine::native_archive_protected(const std::string& remote) const {
    std::shared_ptr<native_sync::Controller> controller;
    {
        std::lock_guard<std::mutex> lock(native_sync_mu_);
        if (!native_sync_ready_) return true;
        controller = native_sync_;
    }
    return controller && controller->protects_archive(remote);
}

bool Engine::native_archive_configured(const std::string& remote) const {
    std::shared_ptr<native_sync::Controller> controller;
    {
        std::lock_guard<std::mutex> lock(native_sync_mu_);
        // Startup and rejected state must pause destructive retention, but
        // neither is authority to change a user's persisted plan settings.
        if (!native_sync_ready_) return false;
        controller = native_sync_;
    }
    return controller && controller->configured_archive(remote);
}

void Engine::native_enforce_configured_retention() {
    if (!plans_) return;
    for (auto plan : plans_->list()) {
        if (plan.keep == 0 || !native_archive_configured(plan.place)) continue;
        plan.keep = 0;
        if (plans_->put(plan).empty()) log("native sync could not preserve unlimited retention for plan=%s", plan.id.c_str());
    }
}

void Engine::native_sync_init() {
    native_sync::ControllerHooks hooks;
    hooks.game = game_probe;
    hooks.scanned = [this] { MuGuard lock(mu_, __FILE__, __LINE__); return scanned_at_ != 0 && !scanning_; };
    hooks.inventory = [this] {
        Json result = Json::object(); std::vector<fs::Entry> entries;
        const bool read = fs::list(fs::host("/user/home"), entries);
        unsigned expected = 0;
        for (const auto& entry : entries) if (entry.dir && sync_profiles::valid_user(entry.name)) ++expected;
        const auto accounts = accounts::list();
        result.set("complete", read && accounts.size() == expected); result.set("accounts", accounts::to_json(accounts)); result.set("name", console_name()); return result;
    };
    hooks.validations = [this] { return native_validation_reports(dir_, app_dir_, link_id_); };
    hooks.recovery_status = [this] { return saves::restore_recovery_status(dir_); };
    hooks.destination_identity = [this](const Json& config) {
        store::Remote remote;
        return remotes_->find(config["remote_id"].as_string(), remote) && remote.type == "smb" ? destination_identity(remote) : std::string();
    };
    hooks.configure = [this](Json& config, std::string& error) {
        // Block new legacy work for the entire handoff, including paired consoles
        // that are not represented by an SMB remote. An older operation is allowed
        // to finish; the user can retry setup once it has released this boundary.
        std::unique_lock<std::recursive_mutex> legacy(legacy_sync_mu_, std::try_to_lock);
        if (!legacy.owns_lock()) { error = "wait for the existing legacy save sync to finish before enabling native sync"; return false; }
        store::Remote remote;
        if (!remotes_->find(config["remote_id"].as_string(), remote) || !authenticated_smb(remote)) {
            error = "native save sync requires an existing authenticated SMB backup destination"; return false;
        }
        const auto root = remote.folder();
        auto share = remote.ftp.root; const auto slash = share.find('/', 1); if (slash != std::string::npos) share.resize(slash);
        const auto depot = config["depot_root"].as_string().empty() ? share + "/native-save-sync" : config["depot_root"].as_string();
        if (!native_sync::archive_path(root + "/probe", share) || !native_sync::archive_path(depot + "/probe", share) || root == depot ||
            root.starts_with(depot + "/") || depot.starts_with(root + "/")) { error = "private archive and shared depot roots must be separate folders on the SMB share"; return false; }
        if (legacy_sync_inflight_ || queue_->has_work() || parties_running_ || auto_running_) { error = "wait for existing legacy save sync to finish before enabling native sync"; return false; }
        config.set("private_root", root); config.set("depot_root", depot); config.set("destination_identity", destination_identity(remote));
        if (config["enabled"].as_bool()) {
            for (auto plan : plans_->list()) if (plan.place == remote.id && plan.keep != 0) {
                plan.keep = 0; if (plans_->put(plan).empty()) { error = "cannot preserve unlimited archive retention"; return false; }
                plans::Plan check; if (!plans_->get(plan.id, check) || check.keep != 0) { error = "archive retention readback failed"; return false; }
            }
        }
        // Selection alone reserves native ownership, so persisted legacy automation
        // cannot revive if publishing starts later with the fast resume path.
        for (const auto& target : remotes_->list()) {
            Json body = Json::object(); body.set("peer", target.id); body.set("auto", "off");
            set_parties_prefs(body, error); if (!error.empty()) return false;
        }
        const Json peers = link_ ? link_->peers() : Json::array();
        for (const auto& peer : peers.items()) if (peer["paired"].as_bool()) {
            Json body = Json::object(); body.set("peer", peer["instance"].as_string()); body.set("auto", "off");
            set_parties_prefs(body, error); if (!error.empty()) return false;
        }
        return true;
    };
    hooks.storage = [this](const Json& config, std::string& error) -> std::unique_ptr<store::Store> {
        return native_storage(*remotes_, config, error);
    };
    hooks.inspect = [this](const Json& config, Json& result, const std::atomic<bool>& stop, std::string& error) { return native_sync_inspect(config, result, stop, error); };
    hooks.operations = [this](const Json& config, const std::function<bool()>& window, const std::atomic<bool>& stop) { return native_sync_operations(config, window, stop); };
    hooks.reconcile = [this](const Json& config, const Json& active, const std::function<bool()>& window, const native_sync::Depot::Observation& observed, std::string& error) { return native_sync_reconcile(config, active, window, observed, error); };
    hooks.cleanup = [this](const Json& config, const Json& completed, std::string& error) {
        std::lock_guard<std::recursive_mutex> operation(saves::operation_mutex());
        if (completed["row"]["action"].as_string() != "pull") return true;
        const auto token = completed["owner_token"].as_string();
        if (token.size() != 32 || token.find_first_not_of("0123456789abcdef") != std::string::npos) { error = "invalid completed restore token"; return false; }
        const std::atomic<bool> stop{false};
        auto storage = native_storage(*remotes_, config, error); if (!storage) return false;
        if (!archive_allowed(config, completed["source"]) || !archive_allowed(config, completed["receiving_safety"]) ||
            !native_sync::verify_archive(*storage, completed["source"], stop, error) || !native_sync::verify_archive(*storage, completed["receiving_safety"], stop, error)) return false;
        const auto path = fs::join(dir_, "restore-transactions/" + token); saves::RestoreTransaction transaction(path);
        if (!transaction.load(error) || !transaction.archive_receipts(completed, error)) return false;
        for (const auto& file : transaction.journal()["files"].items()) if (file["displace"].as_bool()) {
            const auto target = file["target"].as_string();
            const auto hidden = fs::join(std::string(fs::dirname(target)), ".pbc-displaced-" + token + "-" + std::string(fs::basename(target)));
            if (saves::restore_file_hash(hidden) != file["before_hash"].as_string() || ::unlink(fs::host(hidden).c_str()) != 0) { error = "verified displaced-slot cleanup failed; NAS safety copy retained"; return false; }
        }
        // Only disposable prepared copies are removed. Journals and both verified
        // NAS archives remain; an archived transaction can never be replayed.
        return fs::remove_tree(fs::host(fs::join(path, "prepared"))) && fs::remove_tree(fs::host(fs::join(path, "before"))) &&
               fs::remove_tree(fs::host(fs::join(dir_, "restore-prepared/" + token)));
    };
    hooks.notify = [](const std::string& title, const std::string& detail) { notify::send(title, detail); };
    hooks.ownership_changed = [this](bool owns) {
        legacy_save_handoff_blocked_ = owns;
        if (owns) native_enforce_configured_retention();
    };
    auto controller = std::make_shared<native_sync::Controller>(dir_, link_id_, std::move(hooks));
    // Publish an unready controller before starting it. Shutdown can safely
    // stop this single-use controller concurrently; its lifecycle mutex makes
    // start/stop mutually exclusive without holding this engine lock over a
    // worker join or a storage callback.
    {
        std::lock_guard<std::mutex> lock(native_sync_mu_);
        if (quit_ || native_sync_stopping_) return;
        native_sync_ = controller;
        native_sync_ready_ = false;
    }
    std::string error;
    if (!controller->start(error)) {
        log("native sync startup blocked: %s", error.c_str());
        notify::send("Save sync needs attention", "Native sync state requires review. Backups continue; automatic retention is paused.");
    }
    legacy_save_handoff_blocked_ = controller->owns_automation();
    bool stop_after_start = false;
    {
        std::lock_guard<std::mutex> lock(native_sync_mu_);
        stop_after_start = quit_ || native_sync_stopping_;
        if (!stop_after_start) native_sync_ready_ = true;
    }
    if (stop_after_start) {
        controller->stop();
        return;
    }
    native_enforce_configured_retention();
    // A refused controller still protects queued archive history from retention.
}

bool Engine::native_sync_inspect(const Json&, Json& result, const std::atomic<bool>& stop, std::string& error) {
    std::lock_guard<std::recursive_mutex> operation(saves::operation_mutex());
    if (stop || !idle()) { error = "save inspection waits for a confirmed idle console"; return false; }
    Json cached, cache = Json::object(); std::string cache_error;
    saves::restore_read_journal(fs::join(dir_, "native-sync/content-cache.json"), cached, cache_error);
    result = Json::object(); Json observations = Json::array(), complete_users = Json::array();
    for (const auto& account : accounts::list()) {
        bool complete = true;
        auto uncertain = [&](const std::string& platform, const std::string& title, const std::string& reason) {
            Json item = Json::object(); item.set("user_id", account.user_id); item.set("platform", platform); item.set("title_id", title);
            item.set("inspection", "unknown"); item.set("reason", reason); observations.push(item);
        };
        for (const bool ps4 : {false, true}) {
            const auto platform = ps4 ? "PS4" : "PS5";
            const auto root = "/user/home/" + account.user_id + (ps4 ? "/savedata" : "/savedata_prospero");
            std::vector<fs::Entry> titles; bool exists = false;
            if (!optional_directory(root, titles, exists, error)) { complete = false; continue; }
            for (const auto& title : titles) {
                if (native_sync::save_key("profile-placeholder", platform, title.name).empty()) continue;
                if (!title.dir) { uncertain(platform, title.name, "title path is not a directory"); continue; }
                if (stop || !idle()) { error = "save inspection interrupted by game state"; return false; }
                const auto directory = fs::join(root, title.name); std::vector<std::string> images; Json slots;
                std::string detail;
                if (!images_in(directory, images, slots, detail)) { uncertain(platform, title.name, detail); continue; }
                if (images.empty()) { uncertain(platform, title.name, "no primary images; inspect database and retained recovery files"); continue; }
                const auto raw = raw_signature(directory, detail);
                Json before_state; std::string state_error;
                const bool state_known = saves::restore_save_state(account.user_id, title.name, ps4, before_state, state_error);
                const auto key = account.user_id + std::string(":") + platform + ":" + title.name;
                Json version;
                if (detail.empty() && !raw.empty() && cached[key]["raw"].as_string() == raw && cached[key]["version"].as_number(-1) == 2) version = cached[key]["images"];
                else if (detail.empty()) version = saves::inspect_images(images, detail, &stop);
                if (!detail.empty() || version.size() != images.size() || raw_signature(directory, detail) != raw) { uncertain(platform, title.name, detail.empty() ? "save changed during inspection" : detail); continue; }
                Json item = Json::object(); item.set("user_id", account.user_id); item.set("platform", platform); item.set("title_id", title.name);
                item.set("title", titles::name(title.name).empty() ? title.name : titles::name(title.name));
                const auto save_format = version[0]["save_format"].as_string(), app_version = version[0]["app_version"].as_string();
                bool matching_format = true;
                for (const auto& image : version.items()) matching_format = matching_format && image["save_format"].as_string() == save_format && image["app_version"].as_string() == app_version;
                item.set("format", std::string(ps4 ? "ps4-pfs-v1/" : "ps5-pfs-v1/") + save_format + "/" + app_version); item.set("inspection", matching_format ? "ok" : "unknown"); item.set("slots", slots);
                item.set("fingerprint_version", native_sync::fingerprint_version); item.set("fingerprint", native_sync::semantic_fingerprint(version));
                if (state_known) {
                    Json after_state;
                    if (!saves::restore_save_state(account.user_id, title.name, ps4, after_state, state_error) || after_state.dump() != before_state.dump()) { uncertain(platform, title.name, "save state changed during inspection"); continue; }
                    item.set("state_fingerprint", before_state["fingerprint"]);
                }
                const auto identity = accounts::read_identity(account.user_id);
                char expected[17]; std::snprintf(expected, sizeof expected, "%016llx", static_cast<unsigned long long>(identity.account_id));
                const auto user = static_cast<std::uint32_t>(std::strtoul(account.user_id.c_str(), nullptr, 16));
                bool owned = identity.status != PBC_ID_UNKNOWN;
                for (const auto& image : version.items()) owned = owned && image["platform"].as_string() == platform && image["title_id"].as_string() == title.name &&
                    image["owner_fields_known"].as_bool() && image["owner_parameters_valid"].as_bool() && image["owner_user_id"].as_int(-1) == user && image["owner_account_id"].as_string() == expected;
                Json rows; std::string database_error;
                item.set("ownership_verified", owned);
                item.set("database_verified", identity.status != PBC_ID_UNKNOWN && saves::restore_database_rows(database_path(account.user_id, ps4), title.name, rows, database_error) &&
                    saves::restore_database_owner(rows, identity.account_id, user) && registered_slots(rows, slots));
                observations.push(item);
                Json entry = Json::object(); entry.set("raw", raw); entry.set("version", 2); entry.set("images", version); cache.set(key, entry);
            }
        }
        if (complete) complete_users.push(account.user_id);
    }
    if (!error.empty()) error.clear();
    result.set("saves", observations); result.set("complete_users", complete_users); result.set("game_state", idle() ? "idle" : "unknown");
    if (!saves::restore_write_journal(fs::join(dir_, "native-sync/content-cache.json"), cache, error)) return false;
    return !stop && result["game_state"].as_string() == "idle";
}

native_sync::TransferOps Engine::native_sync_operations(const Json& config, const std::function<bool()>& window, const std::atomic<bool>& stop) {
    native_sync::TransferOps operations;
    const auto authority = destination_window(*remotes_, config, window);
    operations.idle = [this, config, &stop] { store::Remote captured; return !stop && idle() && configured_destination(*remotes_, config, captured); };
    operations.window = authority;
    operations.inspect = [this, config, &stop](Json& result, std::string& error) { return native_sync_inspect(config, result, stop, error); };
    operations.verify_archive = [this, config, &stop](const Json& reference, std::string& error) {
        if (!archive_allowed(config, reference)) { error = "archive is outside the configured native roots"; return false; }
        auto storage = native_storage(*remotes_, config, error);
        return storage && native_sync::verify_archive(*storage, reference, stop, error);
    };
    operations.archive = [this, config, &stop](const Json& row, const std::string& role, const std::string& transaction, Json& reference, std::string& error) {
        std::lock_guard<std::recursive_mutex> operation(saves::operation_mutex());
        if (!idle() || stop) { error = "backup waits for a confirmed idle console"; return false; }
        const auto user = row["user_id"].as_string(), title = row["title_id"].as_string(); const bool ps4 = row["platform"].as_string() == "PS4";
        if (!sync_profiles::valid_user(user) || native_sync::save_key(row["profile_id"].as_string(), row["platform"].as_string(), title).empty()) { error = "invalid archive profile/title"; return false; }
        const auto work = fs::join(dir_, "native-sync/archive-prepared/" + transaction + "-" + role + "-" + random_id(8));
        TemporaryTree cleanup{work};
        auto storage = native_storage(*remotes_, config, error); if (!storage) return false;
        fs::Space space;
        if (!fs::space(fs::host(dir_), space) || space.free < (1ull << 30)) { error = "insufficient console workspace for verified snapshots"; return false; }
        const auto images = save_directory(user, title, ps4), metadata = metadata_directory(user, title, ps4);
        Json before_state; std::string state_error;
        const bool state_known = saves::restore_save_state(user, title, ps4, before_state, state_error);
        if (role == "receiving-safety" && !state_known) { error = "destination_game_setup_required: receiving state could not be captured"; return false; }
        if (!row["local"].is_null() && state_known && before_state["fingerprint"].as_string() != row["local"]["state_fingerprint"].as_string()) { error = "receiving/source state changed since the preview"; return false; }
        std::uint64_t required = 0;
        if (!saves::restore_tree_bytes(images, required, error) || !saves::restore_tree_bytes(metadata, required, error) || !saves::restore_workspace(dir_, required, error)) return false;
        fs::Space nas;
        if (!storage->space(config["private_root"].as_string(), nas) || required > (1ull << 50) || nas.free < required + (1ull << 30)) { error = "insufficient or unknown NAS backup space"; return false; }
        Json snapshot = Json::array();
        if (!saves::restore_snapshot_tree(images, fs::join(work, "images"), snapshot, error) ||
            !saves::restore_snapshot_tree(metadata, fs::join(work, "meta"), snapshot, error)) return false;
        const auto db_snapshot = fs::join(work, "savedata.db"); Json rows; std::string db_error;
        const bool db_ok = saves::restore_database_snapshot(database_path(user, ps4), db_snapshot, db_error) && saves::restore_database_rows(db_snapshot, title, rows, db_error);
        if (role == "receiving-safety" && !db_ok) { error = "destination_game_setup_required: consistent receiving save database unavailable"; return false; }
        if (row["local"].is_null()) {
            if (!db_ok || !rows.is_array() || rows.size() || snapshot.size()) { error = "receiving absence is inconsistent with save images or database rows"; return false; }
            const auto bundle = fs::join(config["private_root"].as_string(), "native-" + transaction + "-absence-" + random_id(8) + ".pbck");
            fs::Entry database_file;
            if (!fs::stat(fs::host(db_snapshot), database_file) || !storage->mkdirs(bundle) ||
                !upload_file(*storage, db_snapshot, fs::join(bundle, "savedata.db"), stop, error)) return false;
            Json manifest = Json::object(), files = Json::array(), file = Json::object();
            manifest.set("format", "pbc-native-absence"); manifest.set("version", 1); manifest.set("user_id", user); manifest.set("title_id", title); manifest.set("platform", row["platform"]); manifest.set("database_rows", rows);
            file.set("path", "savedata.db"); file.set("size", database_file.size); file.set("sha256", saves::restore_file_hash(db_snapshot)); files.push(file); manifest.set("files", files);
            const auto text = manifest.dump();
            if (!storage->write_small(fs::join(bundle, "manifest.json"), text) || !storage->write_small(fs::join(bundle, "complete"), digest(text) + "\n")) { error = "absence snapshot publication failed"; return false; }
            reference = Json::object(); reference.set("absent", true); reference.set("verified", true); reference.set("recovery_complete", true); reference.set("path", bundle); reference.set("source_user_id", user);
            reference.set("console_id", link_id_); reference.set("platform", row["platform"]); reference.set("title_id", title); reference.set("archive_sha256", digest(text));
            reference.set("receiving_state", before_state["fingerprint"]);
            Json after_state;
            if (!saves::restore_save_state(user, title, ps4, after_state, error) || after_state.dump() != before_state.dump()) { error = "receiving absence changed during safety backup"; return false; }
            return native_sync::verify_archive(*storage, reference, stop, error);
        }
        std::vector<std::string> prepared; Json slots;
        if (!images_in(fs::join(work, "images"), prepared, slots, error) || prepared.empty()) { if (error.empty()) error = "source save disappeared"; return false; }
        const auto inspected = saves::inspect_images(prepared, error, &stop);
        if (!error.empty() || native_sync::semantic_fingerprint(inspected) != row["local"]["fingerprint"].as_string()) { if (error.empty()) error = "source save changed before private archive"; return false; }
        for (const auto& file : snapshot.items()) if (saves::restore_file_hash(file["target"].as_string()) != file["sha256"].as_string()) { error = "save changed during private snapshot"; return false; }
        if (db_ok) {
            Json current; if (!saves::restore_database_rows(database_path(user, ps4), title, current, error) || current.dump() != rows.dump()) { error = "save database changed during private snapshot"; return false; }
        }
        Item item; item.key = "native:" + user + ":" + title; item.title = title; item.title_id = title; item.platform = ps4 ? "PS4" : "PS5"; item.kind = ps4 ? Kind::game_ps4 : Kind::game_ps5; item.place_id = "internal";
        Component component; component.part = Part::save; component.label = "Native save";
        const auto relative = std::string(ps4 ? "ps4/" : "ps5/") + user + "/" + title;
        component.sources.push_back({fs::join(work, "images"), relative + "/images", true});
        if (fs::is_dir(fs::host(fs::join(work, "meta")))) component.sources.push_back({fs::join(work, "meta"), relative + "/meta", true});
        if (db_ok) component.sources.push_back({db_snapshot, relative + "/database/savedata.db", false});
        component.meta = Json::object(); component.meta.set("user_id", user); component.meta.set("format", ps4 ? "ps4-savedata" : "ps5-savedata"); item.components.push_back(component);
        item.components.back().meta.set("recovery_files", snapshot);
        backup::Request request; request.item = item; request.parts = {Part::save}; request.folder = config["private_root"].as_string(); request.store = storage.get(); request.keep = 0;
        request.bundle_name = "native-" + transaction + "-" + role + "-" + random_id(8) + ".pbck"; request.origin = "native-sync"; request.console_id = link_id_; request.console_link = link_id_;
        backup::Journal journal(fs::host(fs::join(work, "backup.journal")));
        const auto backed = backup::run(request, journal, nullptr, stop);
        if (!backed.ok || !backed.unreadable.empty() || !backed.changed.empty()) { error = backed.error.empty() ? "private backup incomplete" : backed.error; return false; }
        std::string manifest; if (!storage->read_small(fs::join(backed.bundle, "manifest.json"), manifest, 16u << 20)) { error = "private backup manifest unreadable"; return false; }
        reference = row["local"]; reference.set("console_id", link_id_); reference.set("source_user_id", user); reference.set("path", backed.bundle);
        reference.set("archive_sha256", digest(manifest)); reference.set("verified", true); reference.set("recovery_complete", db_ok);
        if (state_known) {
            Json after_state;
            if (!saves::restore_save_state(user, title, ps4, after_state, error) || after_state.dump() != before_state.dump()) { error = "save state changed before archive verification"; return false; }
            reference.set("receiving_state", before_state["fingerprint"]);
        }
        return native_sync::verify_archive(*storage, reference, stop, error);
    };
    operations.publish_archive = [this, config, &stop](const Json& source, const std::string& transaction, Json& result, std::string& error) {
        auto storage = native_storage(*remotes_, config, error); if (!storage || !archive_allowed(config, source)) return false;
        return native_sync::copy_archive(*storage, source, fs::join(config["depot_root"].as_string(), "archives/" + transaction + ".pbck"), stop, result, error);
    };
    auto request = [this, config, authority, &stop](const Json& row, const Json& source, const std::string& transaction, bool check, std::string& error) {
        saves::RestoreSaveResult result;
        if (!authority() || !idle() || stop || !archive_allowed(config, source)) { result.error = error = "restore requires an idle incoming-sync window"; return result; }
        auto storage = native_storage(*remotes_, config, error); if (!storage) { result.error = error; return result; }
        std::uint64_t incoming_bytes = 0;
        if (!native_sync::archive_bytes(*storage, source, incoming_bytes, error) || !saves::restore_workspace(dir_, incoming_bytes, error)) { result.error = error; return result; }
        const auto staging = fs::join(dir_, "native-sync/downloads/" + transaction);
        TemporaryTree cleanup{staging};
        const auto files = saves::fetch_images(*storage, source["path"].as_string(), staging, row["title_id"].as_string(), "", nullptr, stop, error, true, source["source_user_id"].as_string());
        if (files.empty()) { result.error = error; return result; }
        const auto incoming = saves::inspect_images(files, error, &stop);
        if (!error.empty() || incoming.size() != files.size() || native_sync::semantic_fingerprint(incoming) != source["fingerprint"].as_string()) {
            result.error = error = "incoming archive content differs from the reviewed fingerprint"; return result;
        }
        saves::RestoreSaveRequest restore; restore.images_dir = staging; restore.user_id = row["user_id"].as_string(); restore.source_user_id = source["source_user_id"].as_string(); restore.title_id = row["title_id"].as_string();
        restore.allow_resign = true; restore.allow_confirmed_zero = true; restore.state_dir = dir_; restore.transaction_id = transaction; restore.verified_transaction = true; restore.window_valid = authority; restore.check_only = check;
        restore.replace_complete_set = row["replace_complete_set"].as_bool();
        restore.expected_receiving_state = row["expected_receiving_state"].as_string().empty() ? row["local"]["state_fingerprint"].as_string() : row["expected_receiving_state"].as_string();
        result = saves::verified_restore_save(restore, nullptr, stop); error = result.error; return result;
    };
    operations.preflight = [request](const Json& row, const Json& source, std::string& error) { return request(row, source, "preflight-" + random_id(16), true, error).ok; };
    operations.restore = [request](const Json& row, const Json& source, const Json& safety, const std::string& transaction, std::string& error) {
        if (!safety["recovery_complete"].as_bool()) { error = "receiving archive lacks consistent recovery material"; return false; }
        Json receiving = row; receiving.set("expected_receiving_state", safety["receiving_state"]);
        return request(receiving, source, transaction, false, error).ok;
    };
    operations.recover_verification_failure = [this, authority](const Json& row, const std::string& token, std::string& error) {
        saves::RestoreTransaction transaction(fs::join(dir_, "restore-transactions/" + token));
        if (!transaction.load(error) || !transaction.verification_failed(error)) return false;
        if (!authority() || !idle()) { error = "recovery waits for an idle incoming-sync window"; return false; }
        saves::RestoreSaveRequest recovery; recovery.state_dir = dir_; recovery.user_id = row["user_id"].as_string(); recovery.title_id = row["title_id"].as_string(); recovery.transaction_id = token; recovery.window_valid = authority;
        const auto result = saves::recover_verified_restore(recovery); error = result.error; return result.ok;
    };
    return operations;
}

bool Engine::native_sync_reconcile(const Json& config, const Json& active, const std::function<bool()>& window,
                                   const native_sync::Depot::Observation& observed, std::string& error) {
    const auto authority = destination_window(*remotes_, config, window);
    const auto token = active["owner_token"].as_string();
    if (token.size() != 32 || token.find_first_not_of("0123456789abcdef") != std::string::npos || active["console_id"].as_string() != link_id_) { error = "invalid durable native sync owner"; return false; }
    auto storage = native_storage(*remotes_, config, error); if (!storage) return false;
    native_sync::Depot depot(*storage, config["depot_root"].as_string(), observed); if (!depot.initialize(error)) return false;
    std::vector<fs::Entry> entries; if (!storage->list(config["depot_root"].as_string(), entries)) { error = "native depot ownership unavailable"; return false; }
    bool lock_exists = false; for (const auto& entry : entries) if (entry.name == ".owner-lock") lock_exists = true;
    auto release_owned = [&] {
        if (!lock_exists) return true;
        std::string text; Json owner;
        if (!storage->read_small(fs::join(config["depot_root"].as_string(), ".owner-lock"), text, 4096) || !Json::parse(text, owner)) { error = "native depot owner unreadable"; return false; }
        if (owner["token"].as_string() != token) return true;
        return depot.adopt_reconciled(token, link_id_, error) && depot.release(error);
    };
    const auto phase = active["state"].as_string();
    if (phase == "metadata" || phase == "acquiring" || phase == "prepared") {
        // These phases precede every live restore. Foreign ownership is untouched.
        return release_owned();
    }
    if (phase == "completed" && active["row"]["action"].as_string() != "pull" &&
        depot.snapshot()["baselines"][link_id_][active["selected_key"].as_string()]["fingerprint"].as_string() == active["row"]["local"]["fingerprint"].as_string()) return release_owned();
    if (!authority() || !idle()) { error = "Interrupted restore waits for Sync before playing"; return false; }
    const auto path = fs::join(dir_, "restore-transactions/" + token);
    struct stat live_journal{};
    if (::lstat(fs::host(path).c_str(), &live_journal) != 0) {
        if (errno != ENOENT || phase != "restoring") { error = "restore transaction state unreadable"; return false; }
        // The verified core persists its transaction before its first live write.
        return release_owned();
    }
    saves::RestoreTransaction transaction(path);
    if (!transaction.load(error)) return false;
    const auto state = transaction.journal()["state"].as_string();
    if (state == "verified" || state == "archived") {
        const auto key = active["selected_key"].as_string();
        const auto expected = active["source"]["fingerprint"].as_string();
        const auto& current = depot.snapshot();
        if (!native_sync::content_hash(expected) || active["row"]["action"].as_string() != "pull") { error = "restore reconciliation source mismatch"; return false; }
        const bool baseline_done = current["baselines"][link_id_][key]["fingerprint"].as_string() == expected;
        if (phase == "completed" && baseline_done) {
            if (!lock_exists) return true;
            std::string owner_text; Json owner;
            if (!storage->read_small(fs::join(config["depot_root"].as_string(), ".owner-lock"), owner_text, 4096) || !Json::parse(owner_text, owner)) { error = "native owner read failed"; return false; }
            if (owner["token"].as_string() != token) return true;
            return depot.adopt_reconciled(token, link_id_, error) && depot.release(error);
        }
        if (!depot.adopt_reconciled(token, link_id_, error)) return false;
        const auto generation = depot.snapshot()["generation"].as_int();
        const auto original = active["expected_generation"].as_int(-1);
        if (generation != original && !(generation == original + 1 && baseline_done && depot.snapshot()["history"][0]["owner_token"].as_string() == token)) {
            error = "NAS changed after interrupted restore; review required"; return false;
        }
        const std::atomic<bool> stop{false}; Json observed;
        if (!native_sync_inspect(config, observed, stop, error)) return false;
        unsigned matches = 0;
        for (const auto& save : observed["saves"].items()) if (save["user_id"].as_string() == active["row"]["user_id"].as_string() &&
            save["platform"].as_string() == active["row"]["platform"].as_string() && save["title_id"].as_string() == active["row"]["title_id"].as_string() &&
            save["ownership_verified"].as_bool() && save["database_verified"].as_bool() && save["fingerprint"].as_string() == expected) ++matches;
        if (matches != 1 || !authority() || !idle()) { error = "receiving save changed after interruption; review required"; return false; }
        auto ops = native_sync_operations(config, authority, stop);
        if (!ops.verify_archive(active["source"], error) || !ops.verify_archive(active["receiving_safety"], error)) return false;
        if (!baseline_done) {
            auto value = depot.snapshot(), baselines = value["baselines"], own = baselines[link_id_];
            if (!own.is_object()) own = Json::object();
            Json common = Json::object(); common.set("fingerprint", expected); common.set("fingerprint_version", native_sync::fingerprint_version);
            own.set(key, common); baselines.set(link_id_, own); value.set("baselines", baselines);
            Json history = Json::array(), record = active;
            record.set("action", active["row"]["action"]);
            record.set("state", "reconciled_verified"); history.push(record); value.set("history", history);
            if (!depot.commit(value, error)) return false;
        }
        return depot.release(error);
    }
    if (state == "committing") {
        saves::RestoreSaveRequest request; request.state_dir = dir_; request.user_id = active["row"]["user_id"].as_string(); request.title_id = active["row"]["title_id"].as_string(); request.transaction_id = token; request.window_valid = authority;
        const auto recovered = saves::recover_verified_restore(request); if (!recovered.ok) { error = recovered.error; return false; }
    } else if (state != "recovered" && state != "prepared") {
        error = "Restore recovery requires review; incoming saves remain paused"; return false;
    }
    return release_owned();
}

}  // namespace pbc
