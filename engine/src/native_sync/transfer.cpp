#include "native_sync/transfer.hpp"

#include "native_sync/model.hpp"
#include "saves/operations.hpp"
#include "sync_profiles.hpp"

namespace pbc::native_sync {
namespace {
bool archive_shape(const Json& archive, const Json& row, bool absent_allowed) {
    if (!archive["verified"].as_bool() || !content_hash(archive["archive_sha256"].as_string()) || archive["path"].as_string().empty() ||
        archive["source_user_id"].as_string() != row["user_id"].as_string() || archive["platform"].as_string() != row["platform"].as_string() ||
        archive["title_id"].as_string() != row["title_id"].as_string()) return false;
    if (archive["absent"].as_bool()) return absent_allowed && row["local"].is_null();
    return archive["fingerprint_version"].as_number(-1) == fingerprint_version &&
           archive["fingerprint"].as_string() == row["local"]["fingerprint"].as_string();
}
bool archive_member(const Json& profiles, const Json& archive, const std::string& profile_id) {
    if (!opaque_id(archive["console_id"].as_string()) || !sync_profiles::valid_user(archive["source_user_id"].as_string()) ||
        !archive["verified"].as_bool() || !content_hash(archive["archive_sha256"].as_string())) return false;
    unsigned matches = 0;
    for (const auto& mapping : profiles.items()) if (mapping["id"].as_string() == profile_id && mapping["confirmed"].as_bool())
        for (const auto& member : mapping["members"].items()) if (member["console_id"].as_string() == archive["console_id"].as_string() &&
            member["user_id"].as_string() == archive["source_user_id"].as_string()) ++matches;
    return matches == 1;
}
void baseline(Json& metadata, const std::string& console, const std::string& key, const Json& observation) {
    Json value = Json::object(); value.set("fingerprint_version", fingerprint_version); value.set("fingerprint", observation["fingerprint"]);
    Json all = metadata["baselines"], own = all[console]; if (!own.is_object()) own = Json::object();
    own.set(key, value); all.set(console, own); metadata.set("baselines", all);
}
}  // namespace

bool execute_row(Depot& depot, const std::string& console, const std::string& token,
                 const Json& reviewed, const std::string& selected_key, const Json& preferences,
                 const Json& decisions, const TransferOps& ops, Json& result, std::string& error) {
    std::lock_guard<std::recursive_mutex> operation(saves::operation_mutex());
    result = Json::object();
    if (!ops.idle || !ops.window || !ops.inspect || !ops.archive || !ops.verify_archive || !ops.publish_archive ||
        !ops.preflight || !ops.restore || !ops.recover_verification_failure || !ops.journal || !ops.idle()) { error = "native transfer operations unavailable or game state uncertain"; return false; }
    Json journal = Json::object(); journal.set("version", 1); journal.set("owner_token", token); journal.set("console_id", console);
    journal.set("selected_key", selected_key); journal.set("plan_revision", reviewed["revision"]); journal.set("state", "acquiring");
    journal.set("expected_generation", reviewed["generation"]);
    if (!ops.journal(journal, error) || !depot.acquire(token, console, reviewed["generation"].as_int(-1), error)) return false;
    Json current;
    if (!ops.inspect(current, error)) return false;
    auto current_plan = make_plan(console, depot.snapshot(), current, preferences, decisions, ops.window());
    if (!plan_matches(reviewed, current_plan)) { error = "native save plan changed; preview again"; return false; }
    Json row; unsigned matches = 0;
    for (const auto& candidate : current_plan["rows"].items()) if (candidate["key"].as_string() == selected_key) { row = candidate; ++matches; }
    const auto action = row["action"].as_string();
    if (matches != 1 || (action != "publish" && action != "pull" && action != "confirm_baseline")) { error = "selected native row is blocked or ambiguous"; return false; }
    const bool pull = action == "pull";
    if (!ops.idle() || (pull && !ops.window())) { error = "incoming window closed or game state changed"; return false; }
    Json source, safety;
    if (!pull) {
        if (!ops.archive(row, "source", token, source, error) || source["console_id"].as_string() != console ||
            !archive_shape(source, row, false) || !ops.verify_archive(source, error)) {
            if (error.empty()) error = "source archive verification failed";
            return false;
        }
        if (action == "publish") {
            Json shared;
            if (!ops.publish_archive(source, token, shared, error) || shared["console_id"].as_string() != console || !archive_shape(shared, row, false) || !ops.verify_archive(shared, error)) {
                if (error.empty()) error = "depot upload verification failed";
                return false;
            }
            journal.set("source_private", source); source = shared;
        } else if (!archive_member(depot.snapshot()["profiles"], row["depot"]["archive"], row["profile_id"].as_string()) || !ops.verify_archive(row["depot"]["archive"], error)) return false;
    } else {
        source = row["depot"]["archive"];
        if (!archive_member(depot.snapshot()["profiles"], source, row["profile_id"].as_string()) || source["fingerprint_version"].as_number(-1) != fingerprint_version ||
            source["fingerprint"].as_string() != row["depot"]["fingerprint"].as_string() ||
            source["platform"].as_string() != row["platform"].as_string() || source["title_id"].as_string() != row["title_id"].as_string() ||
            !ops.verify_archive(source, error)) { if (error.empty()) error = "incoming archive invalid"; return false; }
        if (!ops.archive(row, "receiving-safety", token, safety, error) || safety["console_id"].as_string() != console || !archive_shape(safety, row, true) || !ops.verify_archive(safety, error)) {
            if (error.empty()) error = "receiving safety archive verification failed";
            return false;
        }
        if (!ops.idle() || !ops.window()) { error = "incoming window closed or game state changed before preflight"; return false; }
        if (!ops.preflight(row, source, error)) { if (error.empty()) error = "incoming compatibility check failed"; return false; }
    }
    // Preparation can take minutes. Re-inspect, then compare the full reviewed revision.
    Json refreshed;
    if (!ops.inspect(refreshed, error) || !plan_matches(reviewed, make_plan(console, depot.snapshot(), refreshed, preferences, decisions, ops.window()))) {
        if (error.empty()) error = "save changed after archive preparation";
        return false;
    }
    journal.set("row", row); journal.set("source", source); journal.set("receiving_safety", safety); journal.set("state", "prepared");
    if (!ops.journal(journal, error)) return false;
    if (!ops.idle() || (pull && !ops.window())) { error = "game state changed or sync window closed before commit"; return false; }
    if (pull) {
        journal.set("state", "restoring"); if (!ops.journal(journal, error)) return false;
        if (!ops.restore(row, source, safety, token, error)) return false;
        Json installed;
        if (!ops.idle() || !ops.window() || !ops.inspect(installed, error)) {
            if (error.empty()) error = "post-install inspection is unavailable; recovery waits for an idle sync window";
            std::string recovery_error; ops.recover_verification_failure(row, token, recovery_error); return false;
        }
        unsigned verified = 0;
        for (const auto& save : installed["saves"].items()) if (save["user_id"].as_string() == row["user_id"].as_string() &&
            save["platform"].as_string() == row["platform"].as_string() && save["title_id"].as_string() == row["title_id"].as_string() &&
            save["inspection"].as_string() == "ok" && save["ownership_verified"].as_bool() && save["database_verified"].as_bool() &&
            save["fingerprint_version"].as_number(-1) == fingerprint_version && save["fingerprint"].as_string() == source["fingerprint"].as_string()) ++verified;
        if (verified != 1) {
            error = "installed save ownership/database/content verification failed";
            std::string recovery_error; ops.recover_verification_failure(row, token, recovery_error); return false;
        }
        journal.set("state", "installed"); if (!ops.journal(journal, error)) return false;
    }
    Json metadata = depot.snapshot();
    if (action == "publish") {
        Json saves = metadata["saves"], value = row["local"];
        value.set("profile_id", row["profile_id"]); value.set("archive", source); saves.set(selected_key, value); metadata.set("saves", saves);
    }
    baseline(metadata, console, selected_key, pull ? row["depot"] : row["local"]);
    // Older transfer records remain in immutable older generations, without an
    // ever-growing copy of the entire history in each new metadata document.
    Json history = Json::array();
    Json record = journal; record.set("action", action); record.set("state", "verified"); history.push(record); metadata.set("history", history);
    if (!ops.idle() || (pull && !ops.window())) { error = "game state changed or sync window closed before metadata commit"; return false; }
    if (!depot.commit(metadata, error)) return false;
    journal.set("state", "completed"); journal.set("generation", depot.snapshot()["generation"]);
    if (!ops.journal(journal, error) || !depot.release(error)) return false;
    result = journal; return true;
}

}  // namespace pbc::native_sync
