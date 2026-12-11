#include "saves/verified_restore.hpp"

#include <cinttypes>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <dirent.h>
#include <mutex>
#include <set>
#include <sys/stat.h>

#include "accounts/accounts.hpp"
#include "accounts/identity.hpp"
#include "core/fs.hpp"
#include "core/ours.hpp"
#include "core/util.hpp"
#include "saves/garlic_core.h"
#include "saves/inspect.hpp"
#include "saves/operations.hpp"
#include "saves/restore_database.hpp"
#include "saves/restore_transaction.hpp"
#include "saves/restore_state.hpp"
#include "saves/source_selection.hpp"
#include "sync_profiles.hpp"
#include "native_sync/model.hpp"

namespace pbc::saves {
namespace {
struct CheckCleanup {
    std::string path;
    bool active;
    ~CheckCleanup() { if (active) fs::remove_tree(fs::host(path)); }
};
std::string account_hex(std::uint64_t id) {
    char value[17]; std::snprintf(value, sizeof value, "%016" PRIX64, id); return value;
}
bool native_title_matches(const std::string& title, bool ps4) {
    if (!title.starts_with("CUSA") && !title.starts_with("PPSA")) return true;
    return title.size() == 9 && title.find_first_not_of("0123456789", 4) == std::string::npos &&
           title.starts_with(ps4 ? "CUSA" : "PPSA");
}
bool import_matches(const gc_import_info& pre, const RestoreSaveRequest& req, const std::string& slot,
                    bool ps4, const std::string& account) {
    return !pre.sfo_zeroed && pre.ps4 == static_cast<int>(ps4) && native_title_matches(req.title_id, ps4) &&
           std::string(pre.title_id) == req.title_id && std::string(pre.dir_name) == slot && pre.user_account_known &&
           sync_profiles::normalized_account(account_hex(pre.user_account_id)) == account && (pre.match || req.allow_resign);
}
bool idle() {
    char title[16] = {};
    const int state = gc_probe_running_title(title);
    return state == 0 || (state == 1 && is_ours(title));
}
std::string database(const std::string& uid, bool ps4) {
    return "/system_data/" + std::string(ps4 ? "savedata/" : "savedata_prospero/") + uid + "/db/user/savedata.db";
}
std::string save_dir(const std::string& uid, const std::string& tid, bool ps4) {
    return "/user/home/" + uid + "/" + (ps4 ? "savedata/" : "savedata_prospero/") + tid;
}
std::string meta_dir(const std::string& uid, const std::string& tid, bool ps4) {
    return "/user/home/" + uid + "/" + (ps4 ? "savedata_meta/user/" : "savedata_prospero_meta/user/") + tid;
}
bool collect_images(const std::string& directory, std::vector<std::string>& paths) {
    std::vector<fs::Entry> entries;
    if (!fs::list(fs::host(directory), entries)) return false;
    for (const auto& entry : entries) if (!entry.dir && entry.name.rfind("sdimg_", 0) == 0 && entry.name.rfind("sdimg_sce_bu_", 0) != 0) paths.push_back(fs::join(directory, entry.name));
    return !paths.empty();
}
bool files_for(const std::string& prepared, const std::string& target, std::vector<RestoreFile>& files) {
    std::vector<fs::Entry> entries;
    if (!fs::list(fs::host(prepared), entries)) return false;
    for (const auto& e : entries) {
        if (e.dir || !valid_save_component(e.name)) return false;
        files.push_back({fs::join(target, e.name), fs::join(prepared, e.name)});
    }
    return true;
}
bool same_rows(const std::string& db, const std::string& title, const Json& expected) {
    Json current; std::string error;
    return restore_database_rows(db, title, current, error) && current.dump() == expected.dump();
}
bool content_matches(const std::vector<std::string>& paths, const std::string& expected) {
    std::string error;
    const Json images = inspect_images(paths, error);
    return error.empty() && !images.items().empty() && native_sync::semantic_fingerprint(images) == expected;
}
bool protected_unchanged(const RestoreTransaction& transaction, bool ignore_targets) {
    const Json& journal = transaction.journal();
    const Json protected_files = journal["content"]["protected_files"];
    if (!protected_files.is_array()) return false;
    std::set<std::string> targets, expected;
    for (const auto& entry : journal["files"].items()) targets.insert(entry["target"].as_string());
    for (const auto& entry : protected_files.items()) {
        const std::string path = entry["target"].as_string(); expected.insert(path);
        if (restore_file_hash(entry["snapshot"].as_string()) != entry["sha256"].as_string() ||
            ((!ignore_targets || !targets.count(path)) && restore_file_hash(path) != entry["sha256"].as_string())) return false;
    }
    for (const char* key : {"images_directory", "metadata_directory"}) {
        const std::string directory = journal["content"][key].as_string();
        struct stat st{};
        if (::lstat(fs::host(directory).c_str(), &st) != 0) { if (errno == ENOENT) continue; return false; }
        if (!S_ISDIR(st.st_mode)) return false;
        std::vector<fs::Entry> entries;
        if (!fs::list(fs::host(directory), entries)) return false;
        for (const auto& entry : entries) {
            const std::string path = fs::join(directory, entry.name);
            if (expected.count(path) || (ignore_targets && targets.count(path))) continue;
            bool temporary = false;
            if (ignore_targets) for (const auto& file : journal["files"].items()) {
                const std::string target = file["target"].as_string();
                const std::string auxiliary = fs::join(std::string(fs::dirname(target)), ".pbc-" + std::string(fs::basename(transaction.directory())) + "-" + std::string(fs::basename(target)));
                if (path == auxiliary && restore_file_hash(path) == file["after_hash"].as_string()) temporary = true;
                const std::string recovery = fs::join(std::string(fs::dirname(target)), ".pbc-recover-" + std::string(fs::basename(transaction.directory())) + "-" + std::string(fs::basename(target)));
                if (file["existed"].as_bool() && path == recovery && restore_file_hash(path) == file["before_hash"].as_string()) temporary = true;
                const std::string displaced = fs::join(std::string(fs::dirname(target)), ".pbc-displaced-" + std::string(fs::basename(transaction.directory())) + "-" + std::string(fs::basename(target)));
                const std::string displaced_hash = file["displace"].as_bool() ? file["before_hash"].as_string() :
                                                   !file["existed"].as_bool() ? file["after_hash"].as_string() : "";
                if (!displaced_hash.empty() && path == displaced && restore_file_hash(path) == displaced_hash) temporary = true;
            }
            if (!temporary) return false;
        }
    }
    return true;
}
}  // namespace

RestoreSaveResult verified_restore_save(const RestoreSaveRequest& req,
                                      const backup::ProgressFn& progress, const std::atomic<bool>& stop) {
    std::lock_guard<std::recursive_mutex> guard(operation_mutex());
    RestoreSaveResult result;
    auto fail = [&](const std::string& code, const std::string& error) { result.code = code; result.error = error; return result; };
    if (!sync_profiles::valid_user(req.user_id) || !valid_save_component(req.title_id) ||
        !valid_save_component(req.transaction_id) || !req.window_valid || !req.window_valid() || !idle() || stop)
        return fail("restore_window", "an idle incoming-sync window is required");
    std::string gate_error;
    if (!req.check_only && !restore_incoming_allowed(req.state_dir, gate_error)) return fail("restore_reconciliation_required", gate_error);
    std::string account;
    unsigned found = 0;
    for (const auto& a : accounts::list()) if (a.user_id == req.user_id) { account = sync_profiles::normalized_account(a.account_id); ++found; }
    const auto identity_read = accounts::read_identity(req.user_id);
    const bool confirmed_zero = identity_read.status == PBC_ID_CONFIRMED_ZERO;
    if (found != 1 || identity_read.status == PBC_ID_UNKNOWN ||
        (confirmed_zero && !req.allow_confirmed_zero) ||
        (!confirmed_zero && account != sync_profiles::normalized_account(account_hex(identity_read.account_id))))
        return fail("ownership_unavailable", "destination identity is unreadable or unactivated ownership has not been validated");

    const std::string work = fs::join(req.state_dir, "restore-prepared/" + req.transaction_id);
    const std::string transaction_dir = fs::join(req.state_dir, "restore-transactions/" + req.transaction_id);
    if (fs::exists(fs::host(work)) || fs::exists(fs::host(transaction_dir))) return fail("restore_reconciliation_required", "transaction already exists");
    CheckCleanup check_cleanup{work, req.check_only};
    std::vector<std::string> images;
    if (!req.images_dir.empty()) {
        if (!collect_images(req.images_dir, images)) return fail("source", "prepared source images unavailable");
    } else {
        auto source = store::local(); std::string error;
        images = fetch_images(*source, req.bundle, fs::join(work, "source"), req.title_id, "", progress, stop, error, true, req.source_user_id);
        if (images.empty()) return fail("source", error);
    }
    bool ps4 = false, have_format = false;
    std::set<std::string> names;
    std::string error;
    std::uint64_t required = 0;
    for (const bool format : {false, true}) {
        if (!restore_tree_bytes(save_dir(req.user_id, req.title_id, format), required, error) ||
            !restore_tree_bytes(meta_dir(req.user_id, req.title_id, format), required, error)) return fail("workspace", error);
    }
    for (const auto& image : images) {
        fs::Entry file;
        if (!fs::stat(fs::host(image), file) || file.dir || file.size > (1ull << 50) || required > (1ull << 50) - file.size) return fail("workspace", "invalid source image size");
        required += file.size;
    }
    if (!restore_workspace(req.state_dir, required, error)) return fail("workspace", error);
    const Json source_inspection = inspect_images(images, error, &stop, progress);
    if (!error.empty() || source_inspection.size() != images.size()) return fail("inspect", error.empty() ? "incomplete source inspection" : error);
    const std::string expected_fp = native_sync::semantic_fingerprint(source_inspection);
    if (expected_fp.empty()) return fail("inspect", "source content fingerprint unavailable");

    // All input images receive a non-writing compatibility check before preparation.
    for (const auto& image : images) {
        if (!req.window_valid() || !idle() || stop) return fail("game_running", "restore deferred");
        const std::string name(fs::basename(image)), key = fs::join(std::string(fs::dirname(image)), name.substr(6) + ".bin");
        if (!valid_save_component(name) || !names.insert(name).second) return fail("source", "ambiguous image set");
        const bool is_ps4 = fs::exists(fs::host(key));
        if (have_format && ps4 != is_ps4) return fail("format", "mixed PS4 and PS5 images");
        ps4 = is_ps4; have_format = true;
        gc_import_info pre{}; char detail[512] = {};
        const bool ok = gc_import_encrypted(fs::host(image).c_str(), is_ps4 ? fs::host(key).c_str() : nullptr, is_ps4, req.user_id.c_str(), &pre, detail, sizeof detail) == 0;
        const bool unmounted = gc_unmount() == 0;
        if (!ok || !unmounted || !import_matches(pre, req, name.substr(6), is_ps4, account))
            return fail("preflight", "source platform, ownership or title verification failed");
    }

    Json reviewed_state;
    if (!restore_save_state(req.user_id, req.title_id, ps4, reviewed_state, error) ||
        ((!req.check_only || !req.expected_receiving_state.empty()) && reviewed_state["fingerprint"].as_string() != req.expected_receiving_state))
        return fail("receiving_changed", "receiving save no longer matches its verified safety snapshot");

    const std::string db = database(req.user_id, ps4), initial_db = fs::join(work, "before.db");
    Json before_rows;
    if (!restore_database_snapshot(db, initial_db, error) || !restore_database_preflight(initial_db, error) || !restore_database_rows(initial_db, req.title_id, before_rows, error)) return fail("database", error);
    Json protected_files = Json::array();
    const std::string live_images = save_dir(req.user_id, req.title_id, ps4), live_meta = meta_dir(req.user_id, req.title_id, ps4);
    if (!restore_snapshot_tree(live_images, fs::join(work, "before/images"), protected_files, error) ||
        !restore_snapshot_tree(live_meta, fs::join(work, "before/meta"), protected_files, error)) return fail("safety", error);
    const std::string staged = fs::join(work, "install"), staged_db = fs::join(staged, "db/savedata.db");
    if (!restore_database_snapshot(initial_db, staged_db, error)) return fail("database", error);

    // Ownership changes and database updates happen against private prepared copies.
    for (const auto& image : images) {
        if (!req.window_valid() || !idle() || stop) return fail("game_running", "restore deferred before commit");
        const std::string key = fs::join(std::string(fs::dirname(image)), std::string(fs::basename(image)).substr(6) + ".bin");
        gc_import_info pre{}; gc_finish_info finish{}; char detail[512] = {};
        if (gc_import_encrypted(fs::host(image).c_str(), ps4 ? fs::host(key).c_str() : nullptr, ps4, req.user_id.c_str(), &pre, detail, sizeof detail) != 0) {
            gc_unmount(); return fail("prepare", detail);
        }
        if (!import_matches(pre, req, std::string(fs::basename(image)).substr(6), ps4, account)) {
            gc_unmount(); return fail("prepare", "source platform, ownership or title changed before private preparation");
        }
        gc_finish_options options{}; const std::string host_stage = fs::host(staged);
        options.stage_root = host_stage.c_str(); options.strict_owner = 1; options.allow_confirmed_zero = confirmed_zero && req.allow_confirmed_zero;
        const bool ok = gc_import_finish(req.user_id.c_str(), &options, &finish, detail, sizeof detail) == 0;
        const bool unmounted = gc_unmount() == 0;
        if (!ok || !unmounted || finish.owner_result || finish.account_id != identity_read.account_id || !finish.db_ok || finish.warning[0])
            return fail(ps4 && finish.owner_result ? "destination_game_setup_required" : "prepare", detail[0] ? detail : "ownership or database preparation failed");
    }
    std::vector<std::string> prepared_images;
    if (!collect_images(fs::join(staged, "images"), prepared_images) || !content_matches(prepared_images, expected_fp)) return fail("prepare", "prepared content changed");
    Json after_rows;
    const auto raw_user = static_cast<std::uint32_t>(std::strtoul(req.user_id.c_str(), nullptr, 16));
    if (!restore_database_rows(staged_db, req.title_id, after_rows, error) || !restore_database_owner(after_rows, identity_read.account_id, raw_user))
        return fail("database", error.empty() ? "prepared database ownership does not match the selected profile" : error);
    std::set<std::string> slots;
    for (const auto& name : names) {
        std::string encoded; constexpr char hex[] = "0123456789abcdef";
        for (const unsigned char c : name.substr(6)) { encoded += hex[c >> 4]; encoded += hex[c & 15]; }
        slots.insert(encoded);
    }
    Json selected_rows = Json::array(); std::set<std::string> prepared_slots;
    for (const auto& row : after_rows.items()) if (slots.count(row["dir_name"]["value"].as_string())) {
        if (!prepared_slots.insert(row["dir_name"]["value"].as_string()).second) return fail("database", "prepared database slots are duplicated");
        selected_rows.push(row);
    }
    if (prepared_slots != slots) return fail("database", "prepared database slots are incomplete");
    if (selected_rows.size() != after_rows.size()) {
        if (!req.replace_complete_set) return fail("extra_slots", "receiving database has extra slots requiring reviewed replacement");
        if (!restore_database_apply(staged_db, req.title_id, after_rows, selected_rows, error)) return fail("database", error);
        after_rows = selected_rows;
    }
    std::vector<RestoreFile> files;
    if (!files_for(fs::join(staged, "images"), save_dir(req.user_id, req.title_id, ps4), files)) return fail("prepare", "prepared image set unreadable");
    if (fs::exists(fs::host(fs::join(staged, "meta"))) && !files_for(fs::join(staged, "meta"), meta_dir(req.user_id, req.title_id, ps4), files)) return fail("prepare", "prepared metadata unreadable");
    std::vector<std::string> current_images;
    collect_images(save_dir(req.user_id, req.title_id, ps4), current_images);
    for (const auto& image : current_images) if (!names.count(std::string(fs::basename(image)))) {
        if (!req.replace_complete_set) return fail("extra_slots", "receiving-only save slots require review");
        files.push_back({image, "", true});
        const auto slot = std::string(fs::basename(image)).substr(6);
        for (const auto& companion : {fs::join(live_images, slot + ".bin"), fs::join(live_images, "sdimg_sce_bu_" + slot), fs::join(live_images, "sce_bu_" + slot + ".bin"), fs::join(live_meta, slot + "_icon0.png")}) {
            struct stat st{};
            if (::lstat(fs::host(companion).c_str(), &st) == 0) files.push_back({companion, "", true});
            else if (errno != ENOENT) return fail("safety", "receiving slot companion unreadable");
        }
    }
    if (req.check_only) {
        if (!req.window_valid() || !idle() || stop) return fail("restore_window", "restore deferred after preparation");
        Json current;
        if (!restore_save_state(req.user_id, req.title_id, ps4, current, error) || current.dump() != reviewed_state.dump()) return fail("receiving_changed", "receiving save changed during preparation");
        result.ok = true; result.report.set("checked", static_cast<std::uint64_t>(images.size())); return result;
    }

    RestoreTransaction transaction(transaction_dir);
    if (!transaction.prepare(files, error)) return fail("safety", error);
    Json database_state = Json::object(), identity = Json::object(), content = Json::object();
    database_state.set("path", db); database_state.set("before", before_rows); database_state.set("after", after_rows); database_state.set("snapshot", initial_db);
    identity.set("user_id", req.user_id); identity.set("title_id", req.title_id); identity.set("platform", ps4 ? "PS4" : "PS5"); identity.set("account_id", account);
    identity.set("raw_account_id", account_hex(identity_read.account_id)); identity.set("account_status", accounts::identity_status(identity_read.status));
    content.set("source_fingerprint", expected_fp); content.set("protected_files", protected_files);
    content.set("images_directory", live_images); content.set("metadata_directory", live_meta);
    if (!transaction.annotate("database", database_state, error) || !transaction.annotate("identity", identity, error) || !transaction.annotate("content", content, error)) return fail("journal", error);
    result.report.set("transaction", transaction_dir);
    RestoreGuards guards;
    guards.idle = [&] { return !stop && idle(); }; guards.window = req.window_valid;
    Json current_state;
    if (!restore_save_state(req.user_id, req.title_id, ps4, current_state, error) || current_state.dump() != reviewed_state.dump() ||
        !protected_unchanged(transaction, false) || !same_rows(db, req.title_id, before_rows)) return fail("source_changed", "receiving save changed during preparation");
    guards.commit_database = [&] { return restore_database_apply(db, req.title_id, before_rows, after_rows, error); };
    guards.recover_database = [&] {
        if (same_rows(db, req.title_id, before_rows)) return true;
        return restore_database_apply(db, req.title_id, after_rows, before_rows, error);
    };
    guards.recovery_eligible = [&] { return protected_unchanged(transaction, true) && (same_rows(db, req.title_id, before_rows) || same_rows(db, req.title_id, after_rows)); };
    guards.verify = [&] {
        std::vector<std::string> live;
        if (!same_rows(db, req.title_id, after_rows) || !collect_images(save_dir(req.user_id, req.title_id, ps4), live)) return false;
        for (const auto& image : live) {
            gc_mount_info mounted{}; char detail[512] = {};
            const bool ok = gc_mount_save(fs::host(image).c_str(), &mounted, detail, sizeof detail) == 0;
            const bool unmounted = gc_unmount() == 0;
            if (!ok || !unmounted || mounted.ps4 != static_cast<int>(ps4) || std::string(mounted.title_id) != req.title_id ||
                !mounted.sfo_ok || mounted.sfo_zeroed || !mounted.owner_fields_known || !mounted.owner_parameters_valid ||
                mounted.user_id != static_cast<std::uint32_t>(std::strtoul(req.user_id.c_str(), nullptr, 16)) ||
                sync_profiles::normalized_account(account_hex(mounted.account_id)) != account) return false;
        }
        return content_matches(live, expected_fp);
    };
    if (!transaction.commit(guards, error)) {
        result.report.set("requires_recovery", transaction.journal()["state"].as_string() == "committing");
        result.report.set("commit_error", error);
        if (transaction.journal()["state"].as_string() == "committing" && req.window_valid() && idle() && !stop) {
            guards.verify = [&] { return same_rows(db, req.title_id, before_rows); };
            std::string recovery_error;
            const bool recovered = transaction.recover(guards, recovery_error);
            result.report.set("recovered", recovered); result.report.set("requires_recovery", !recovered);
            if (!recovered) {
                const bool attempted = transaction.journal()["recovery_attempted"].as_bool();
                result.report.set("pause_incoming", attempted); result.report.set("recovery_error", recovery_error);
                if (attempted) { std::string pause_error; if (!restore_pause_incoming(req.state_dir, req.transaction_id, recovery_error, pause_error)) result.report.set("pause_error", pause_error); }
            }
        }
        return fail("restore_verification", error);
    }
    result.ok = true; result.report.set("fingerprint", expected_fp); result.report.set("verified", static_cast<std::uint64_t>(images.size()));
    return result;
}

RestoreSaveResult recover_verified_restore(const RestoreSaveRequest& req) {
    std::lock_guard<std::recursive_mutex> guard(operation_mutex());
    RestoreSaveResult result; result.code = "restore_reconciliation_required";
    if (!sync_profiles::valid_user(req.user_id) || !valid_save_component(req.title_id) || !valid_save_component(req.transaction_id) || !req.window_valid) { result.error = "invalid recovery request"; return result; }
    RestoreTransaction transaction(fs::join(req.state_dir, "restore-transactions/" + req.transaction_id));
    if (!transaction.load(result.error)) return result;
    const Json db = transaction.journal()["database"], identity = transaction.journal()["identity"];
    const std::string path = db["path"].as_string(), title = identity["title_id"].as_string();
    const bool ps4 = identity["platform"].as_string() == "PS4";
    const auto current_identity = accounts::read_identity(req.user_id);
    if (identity["user_id"].as_string() != req.user_id || title != req.title_id ||
        current_identity.status == PBC_ID_UNKNOWN || identity["raw_account_id"].as_string() != account_hex(current_identity.account_id) ||
        identity["account_status"].as_string() != accounts::identity_status(current_identity.status) ||
        (identity["platform"].as_string() != "PS4" && identity["platform"].as_string() != "PS5") ||
        path != database(req.user_id, ps4) || !db["before"].is_array() || !db["after"].is_array() ||
        transaction.journal()["content"]["images_directory"].as_string() != save_dir(req.user_id, title, ps4) ||
        transaction.journal()["content"]["metadata_directory"].as_string() != meta_dir(req.user_id, title, ps4)) {
        result.error = "recovery identity mismatch"; return result;
    }
    for (const auto& entry : transaction.journal()["files"].items()) {
        const auto target = entry["target"].as_string();
        const auto parent = std::string(fs::dirname(target));
        if (!valid_save_component(std::string(fs::basename(target))) ||
            (parent != save_dir(req.user_id, title, ps4) && parent != meta_dir(req.user_id, title, ps4))) {
            result.error = "invalid recovery target"; return result;
        }
    }
    RestoreGuards guards;
    guards.idle = idle; guards.window = req.window_valid;
    guards.recovery_eligible = [&] {
        return protected_unchanged(transaction, true) && (same_rows(path, title, db["before"]) || same_rows(path, title, db["after"]));
    };
    guards.recover_database = [&] { return same_rows(path, title, db["before"]) || restore_database_apply(path, title, db["after"], db["before"], result.error); };
    guards.verify = [&] { return same_rows(path, title, db["before"]); };
    result.ok = transaction.recover(guards, result.error);
    const bool failed_attempt = !result.ok && transaction.journal()["recovery_attempted"].as_bool();
    result.report.set("pause_incoming", failed_attempt); result.report.set("requires_recovery", !result.ok);
    if (failed_attempt) { std::string error; if (!restore_pause_incoming(req.state_dir, req.transaction_id, result.error, error)) result.report.set("pause_error", error); }
    if (result.ok) result.code.clear();
    return result;
}

}  // namespace pbc::saves
