#include "native_sync/model.hpp"

#include <algorithm>
#include <map>
#include <set>

#include "core/util.hpp"
#include "sync_profiles.hpp"

namespace pbc::native_sync {
namespace {
std::string digest(const std::string& text) { Sha256 hash; hash.add(text.data(), text.size()); return hash.hex(); }
bool endpoint_present(const Json& inventories, const std::string& console, const std::string& user) {
    unsigned found = 0;
    for (const auto& account : inventories[console]["accounts"].items()) if (account["user_id"].as_string() == user) ++found;
    return opaque_id(console) && sync_profiles::valid_user(user) && found == 1 && inventories[console]["complete"].as_bool();
}
bool endpoint_identity_known(const Json& inventories, const std::string& console, const std::string& user) {
    for (const auto& account : inventories[console]["accounts"].items()) if (account["user_id"].as_string() == user) {
        const auto status = account["account_status"].as_string();
        return status == "known_nonzero" || status == "confirmed_zero";
    }
    return false;
}
std::string profile_for(const Json& profiles, const std::string& console, const std::string& user) {
    std::string found;
    for (const auto& profile : profiles.items()) if (profile["confirmed"].as_bool())
        for (const auto& member : profile["members"].items()) if (member["console_id"].as_string() == console && member["user_id"].as_string() == user) {
            if (!found.empty()) return {};
            found = profile["id"].as_string();
        }
    return found;
}
std::string local_user(const Json& profiles, const std::string& profile, const std::string& console) {
    std::string found;
    for (const auto& mapping : profiles.items()) if (mapping["id"].as_string() == profile && mapping["confirmed"].as_bool())
        for (const auto& member : mapping["members"].items()) if (member["console_id"].as_string() == console) {
            if (!found.empty()) return {};
            found = member["user_id"].as_string();
        }
    return found;
}
bool complete_user(const Json& local, const std::string& user) {
    for (const auto& value : local["complete_users"].items()) if (value.as_string() == user) return true;
    return false;
}
bool observation(const Json& value) {
    if (value["inspection"].as_string() != "ok" || value["fingerprint_version"].as_number(-1) != fingerprint_version ||
        !content_hash(value["fingerprint"].as_string()) || value["format"].as_string().empty() || !value["slots"].is_array() || !value["slots"].size()) return false;
    std::set<std::string> slots;
    for (const auto& slot : value["slots"].items()) if (slot.as_string().empty() || !slots.insert(slot.as_string()).second) return false;
    return true;
}
bool omits_slots(const Json& local, const Json& incoming) {
    for (const auto& slot : local["slots"].items()) {
        bool found = false;
        for (const auto& other : incoming["slots"].items()) if (slot.as_string() == other.as_string()) found = true;
        if (!found) return true;
    }
    return false;
}
}  // namespace

bool opaque_id(const std::string& id) {
    return id.size() >= 16 && id.size() <= 64 && id.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_") == std::string::npos;
}
bool content_hash(const std::string& hash) { return hash.size() == 64 && hash.find_first_not_of("0123456789abcdef") == std::string::npos; }
std::string save_key(const std::string& profile, const std::string& platform, const std::string& title) {
    const bool valid_title = title.size() == 9 && title.find_first_not_of("0123456789", 4) == std::string::npos &&
                             ((platform == "PS4" && title.starts_with("CUSA")) || (platform == "PS5" && title.starts_with("PPSA")));
    return opaque_id(profile) && valid_title ? profile + ":" + platform + ":" + title : "";
}
Json initial_depot() {
    Json value = Json::object(); value.set("format", "pbc-native-save-sync"); value.set("version", 1); value.set("generation", 0);
    value.set("profiles", Json::array()); value.set("inventories", Json::object()); value.set("saves", Json::object()); value.set("baselines", Json::object());
    return value;
}
Json propose_profiles(const Json& inventories) {
    std::map<std::string, Json> groups;
    for (const auto& [console, inventory] : inventories.members()) if (opaque_id(console) && inventory["complete"].as_bool())
        for (const auto& account : inventory["accounts"].items()) {
            if (account["account_status"].as_string() != "known_nonzero" || !sync_profiles::valid_user(account["user_id"].as_string())) continue;
            const auto id = sync_profiles::normalized_account(account["account_id"].as_string());
            if (id.empty()) continue;
            Json member = Json::object(); member.set("console_id", console); member.set("user_id", account["user_id"]);
            groups[id].push(member);
        }
    Json out = Json::array();
    for (const auto& [account, members] : groups) {
        (void)account;
        std::set<std::string> consoles;
        for (const auto& member : members.items()) consoles.insert(member["console_id"].as_string());
        if (members.size() != 2 || consoles.size() != 2) continue;
        Json mapping = Json::object(); mapping.set("id", random_id(32)); mapping.set("members", members); mapping.set("confirmed", false);
        mapping.set("proposal", "unique_account_id"); out.push(mapping);
    }
    return out;
}
bool validate_profiles(const Json& profiles, const Json& inventories, std::string& error) {
    if (!profiles.is_array()) { error = "profile mappings must be an array"; return false; }
    std::set<std::string> ids, endpoints;
    for (const auto& profile : profiles.items()) {
        if (!opaque_id(profile["id"].as_string()) || !ids.insert(profile["id"].as_string()).second ||
            !profile["confirmed"].as_bool() || profile["members"].size() != 2) { error = "each logical profile needs a unique ID and two confirmed endpoints"; return false; }
        std::set<std::string> consoles;
        for (const auto& member : profile["members"].items()) {
            const auto console = member["console_id"].as_string(), user = member["user_id"].as_string();
            if (!endpoint_present(inventories, console, user) || !consoles.insert(console).second || !endpoints.insert(console + ":" + user).second) {
                error = "profile endpoint is missing, duplicated, or has an incomplete inventory"; return false;
            }
        }
    }
    return true;
}
Json make_plan(const std::string& console, const Json& depot, const Json& local,
               const Json& preferences, const Json& decisions, bool window) {
    Json result = Json::object(), rows = Json::array();
    result.set("generation", depot["generation"]); result.set("console_id", console);
    result.set("fingerprint_version", fingerprint_version);
    result.set("offline_uncertainty", "NAS checked; other PS5 may have unpublished changes");
    std::map<std::string, Json> observations;
    std::map<std::string, unsigned> counts;
    for (const auto& save : local["saves"].items()) {
        const auto user = save["user_id"].as_string();
        const auto profile = profile_for(depot["profiles"], console, user);
        const auto key = save_key(profile, save["platform"].as_string(), save["title_id"].as_string());
        if (key.empty()) {
            Json row = save; row.set("action", "blocked"); row.set("blocker", "profile_unmapped_or_title_invalid"); rows.push(row); continue;
        }
        observations[key] = save; ++counts[key];
    }
    std::set<std::string> keys;
    for (const auto& [key, value] : observations) { (void)value; keys.insert(key); }
    for (const auto& [key, value] : depot["saves"].members()) if (!local_user(depot["profiles"], value["profile_id"].as_string(), console).empty()) keys.insert(key);
    for (const auto& [key, value] : depot["baselines"][console].members()) { (void)value; keys.insert(key); }
    for (const auto& key : keys) {
        const Json local_save = observations.count(key) ? observations.at(key) : Json();
        const Json remote = depot["saves"][key];
        const Json item = !local_save.is_null() ? local_save : remote;
        const auto profile = !local_save.is_null() ? profile_for(depot["profiles"], console, local_save["user_id"].as_string()) : remote["profile_id"].as_string();
        const auto user = local_user(depot["profiles"], profile, console);
        Json row = Json::object();
        row.set("key", key); row.set("profile_id", profile); row.set("user_id", user); row.set("platform", item["platform"]); row.set("title_id", item["title_id"]);
        row.set("local", local_save); row.set("depot", remote); row.set("baseline", depot["baselines"][console][key]);
        std::string action = "none", blocker;
        const bool have_local = !local_save.is_null(), have_remote = !remote.is_null();
        const auto baseline = row["baseline"]["fingerprint"].as_string();
        const auto here = local_save["fingerprint"].as_string(), there = remote["fingerprint"].as_string();
        const Json decision = decisions[key];
        const bool reviewed_choice = decision["generation"].as_int(-1) == depot["generation"].as_int() &&
            decision["local_fingerprint"].as_string() == here && decision["depot_fingerprint"].as_string() == there &&
            (decision["source"].as_string() == "local" || decision["source"].as_string() == "depot");
        if (user.empty() || !endpoint_present(depot["inventories"], console, user)) blocker = "profile_mapping_uncertain";
        else if (save_key(profile, item["platform"].as_string(), item["title_id"].as_string()) != key || counts[key] > 1) blocker = "ambiguous_save_identity";
        else if (!complete_user(local, user) || (have_local && !observation(local_save)) || (have_remote && !observation(remote))) blocker = "inspection_uncertain";
        else if (have_local && have_remote && local_save["format"].as_string() != remote["format"].as_string()) blocker = "incompatible_format";
        else if (!baseline.empty() && (!content_hash(baseline) || row["baseline"]["fingerprint_version"].as_number(-1) != fingerprint_version)) blocker = "baseline_incompatible";
        else if (!baseline.empty() && (!have_local || !have_remote)) blocker = "unexpected_disappearance";
        else if (have_local && have_remote && here == there) {
            if (local_save["ownership_verified"].as_bool() && local_save["database_verified"].as_bool()) action = here == baseline ? "none" : "confirm_baseline";
            else {
                // Content equality cannot establish that the receiving profile can use the save.
                row.set("repair_required", true);
                if (!endpoint_identity_known(depot["inventories"], console, user)) blocker = "receiving_identity_unreadable";
                else if (reviewed_choice && decision["source"].as_string() == "depot" && decision["repair"].as_bool()) action = "pull";
                else blocker = "receiving_repair_review";
            }
        }
        else if (baseline.empty()) {
            if (have_local && have_remote) {
                if (reviewed_choice) action = decision["source"].as_string() == "local" ? "publish" : "pull";
                else blocker = "initial_difference_review";
            } else if (have_local) action = "publish";
            else if (have_remote) action = "pull";
        } else if (here != baseline && there != baseline) {
            if (reviewed_choice) action = decision["source"].as_string() == "local" ? "publish" : "pull";
            else blocker = "both_changed";
        }
        else if (here != baseline) action = "publish";
        else if (there != baseline) action = "pull";
        if (blocker.empty() && action == "pull") {
            const auto capability = preferences["validated"][profile][item["platform"].as_string()];
            if (preferences["recovery"]["incoming_paused"].as_bool() || preferences["recovery"]["reconciliation_required"].as_bool()) blocker = "incoming_recovery_paused";
            else if (!capability["ownership"].as_bool() || !capability["database"].as_bool() || !capability["gameplay"].as_bool() ||
                (capability.has("user_id") && capability["user_id"].as_string() != user)) blocker = "platform_validation_required";
            else if (have_local && omits_slots(local_save, remote) && !preferences["replacement_permissions"][key].as_bool() && !(reviewed_choice && decision["reviewed_replacement"].as_bool())) blocker = "extra_slots_review";
            else if (local["game_state"].as_string() != "idle") blocker = "game_not_confirmed_idle";
            else if (!window) blocker = "sync_window_required";
        }
        if (blocker.empty() && action == "publish" && local["game_state"].as_string() != "idle") blocker = "game_not_confirmed_idle";
        if (blocker.empty() && action == "publish" && (!local_save["ownership_verified"].as_bool() || !local_save["database_verified"].as_bool())) blocker = "source_ownership_or_database_unverified";
        if (!blocker.empty()) { row.set("pending_action", action); action = "blocked"; row.set("blocker", blocker); }
        row.set("action", action); rows.push(row);
    }
    result.set("rows", rows); result.set("revision", digest(result.dump()));
    return result;
}
bool plan_matches(const Json& reviewed, const Json& current) {
    return !reviewed["revision"].as_string().empty() && reviewed["revision"].as_string() == current["revision"].as_string() &&
           reviewed["generation"].as_int(-1) == current["generation"].as_int(-2);
}

}  // namespace pbc::native_sync
