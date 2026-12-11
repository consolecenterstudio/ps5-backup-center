#include "native_sync/model.hpp"

#include <algorithm>
#include <map>
#include <set>

#include "core/util.hpp"
#include "sync_profiles.hpp"

namespace pbc::native_sync {
const char* blocker_message(const std::string& blocker) {
    if (blocker == "initial_difference_review") return "Existing copies differ. Choose a source for this title.";
    if (blocker == "both_changed") return "Both copies changed. Both versions are preserved; choose a source.";
    if (blocker == "extra_slots_review") return "Incoming copy omits receiving slots. Reviewed replacement is required.";
    if (blocker == "platform_validation_required") return "Incoming saves await ownership, database and gameplay validation.";
    if (blocker == "replacement_recovery_validation_required") return "Full-set replacement awaits recovery validation.";
    if (blocker == "sync_window_required") return "Enter Sync before playing to apply this save.";
    if (blocker == "incoming_recovery_paused") return "Incoming saves are paused for recovery. Verified backups remain preserved.";
    if (blocker == "game_not_confirmed_idle") return "Close the game and wait for a confirmed idle state.";
    if (blocker == "source_ownership_or_database_unverified") return "Private backup only. Source ownership or database is not verified.";
    if (blocker == "receiving_repair_review") return "Local ownership or database registration is not verified. Review repair from the NAS depot.";
    if (blocker == "receiving_identity_unreadable") return "The destination profile identity is unreadable. Incoming repair is blocked.";
    if (blocker == "unexpected_disappearance") return "A previously confirmed save is missing. Review before syncing.";
    if (blocker == "incompatible_format") return "The save formats are incompatible.";
    if (blocker == "profile_mapping_uncertain" || blocker == "profile_unmapped_or_title_invalid") return "Confirm the correct profile pairing before syncing.";
    if (blocker == "inspection_uncertain") return "This save could not be inspected. Incoming writes are blocked.";
    return "Review this blocked save before syncing.";
}
namespace {
std::string digest(const std::string& text) { Sha256 hash; hash.add(text.data(), text.size()); return hash.hex(); }
bool boolean(const Json& value) { return value.type() == Json::Type::boolean; }
bool exact_version(const Json& value, std::int64_t expected) {
    return value.is_number() && value.as_int(-1) == expected && value.as_number(-1) == static_cast<double>(expected);
}
bool account_id(const Json& value, const std::string& status) {
    const std::string raw = value.as_string();
    if (status == "unknown") return raw.empty();
    std::string id = raw;
    if (id.starts_with("0x") || id.starts_with("0X")) id.erase(0, 2);
    if (id.size() != 16 || id.find_first_not_of("0123456789abcdefABCDEF") != std::string::npos) return false;
    const bool zero = id.find_first_not_of('0') == std::string::npos;
    return status == "confirmed_zero" ? zero : status == "known_nonzero" && !zero;
}
bool valid_inventory(const Json& inventories) {
    if (!inventories.is_object()) return false;
    for (const auto& [console, inventory] : inventories.members()) {
        if (!opaque_id(console) || !inventory.is_object() || !boolean(inventory["complete"]) || !inventory["complete"].as_bool() || !inventory["accounts"].is_array()) return false;
        std::set<std::string> users;
        for (const auto& account : inventory["accounts"].items()) {
            const auto user = account["user_id"].as_string(), status = account["account_status"].as_string();
            if (!account.is_object() || !sync_profiles::valid_user(user) || !users.insert(user).second ||
                (status != "known_nonzero" && status != "confirmed_zero" && status != "unknown") || !account_id(account["account_id"], status)) return false;
        }
    }
    return true;
}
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
    if (!value.is_object() || value["inspection"].as_string() != "ok" || !exact_version(value["fingerprint_version"], fingerprint_version) ||
        !sync_profiles::valid_user(value["user_id"].as_string()) || save_key("profile-validation-000000", value["platform"].as_string(), value["title_id"].as_string()).empty() ||
        !content_hash(value["fingerprint"].as_string()) || value["format"].as_string().empty() || !value["slots"].is_array() || !value["slots"].size() ||
        !boolean(value["ownership_verified"]) || !boolean(value["database_verified"])) return false;
    std::set<std::string> slots;
    for (const auto& slot : value["slots"].items()) if (slot.as_string().empty() || !slots.insert(slot.as_string()).second) return false;
    return true;
}
bool split_key(const std::string& key, std::string& profile, std::string& platform, std::string& title) {
    const auto first = key.find(':'), second = first == std::string::npos ? std::string::npos : key.find(':', first + 1);
    if (first == std::string::npos || second == std::string::npos || key.find(':', second + 1) != std::string::npos) return false;
    profile = key.substr(0, first); platform = key.substr(first + 1, second - first - 1); title = key.substr(second + 1);
    return save_key(profile, platform, title) == key;
}
bool profile_member(const Json& profiles, const std::string& profile, const std::string& console, const std::string& user) {
    unsigned matches = 0;
    for (const auto& mapping : profiles.items()) if (mapping["id"].as_string() == profile)
        for (const auto& member : mapping["members"].items()) if (member["console_id"].as_string() == console && member["user_id"].as_string() == user) ++matches;
    return matches == 1;
}
bool archive_binding(const Json& archive, const Json& profiles, const std::string& profile, const Json& save) {
    if (!archive.is_object() || !boolean(archive["verified"]) || !archive["verified"].as_bool() ||
        (archive.has("absent") && (!boolean(archive["absent"]) || archive["absent"].as_bool())) ||
        !opaque_id(archive["console_id"].as_string()) || !sync_profiles::valid_user(archive["source_user_id"].as_string()) ||
        archive["source_user_id"].as_string() != save["user_id"].as_string() || archive["platform"].as_string() != save["platform"].as_string() ||
        archive["title_id"].as_string() != save["title_id"].as_string() || !exact_version(archive["fingerprint_version"], fingerprint_version) ||
        archive["fingerprint"].as_string() != save["fingerprint"].as_string() || !content_hash(archive["archive_sha256"].as_string()) ||
        archive["path"].as_string().empty() || !archive["path"].as_string().starts_with("/") || archive["path"].as_string().find("..") != std::string::npos) return false;
    return profile_member(profiles, profile, archive["console_id"].as_string(), archive["source_user_id"].as_string());
}
bool owner_token(const std::string& token) {
    return token.size() == 32 && token.find_first_not_of("0123456789abcdef") == std::string::npos;
}
bool nonnegative_integer(const Json& value) {
    return value.is_number() && value.as_int(-1) >= 0 && value.as_number(-1) == static_cast<double>(value.as_int(-1));
}
bool history_record(const Json& record, const Json& depot) {
    std::string profile, platform, title;
    const auto action = record["action"].as_string(), state = record["state"].as_string();
    const auto generation = depot["generation"].as_int(-1), expected = record["expected_generation"].as_int(-1);
    const auto& row = record["row"];
    const auto& save = depot["saves"][record["selected_key"].as_string()];
    const auto& baseline = depot["baselines"][record["console_id"].as_string()][record["selected_key"].as_string()];
    return record.is_object() && exact_version(record["version"], 1) && owner_token(record["owner_token"].as_string()) &&
           opaque_id(record["console_id"].as_string()) && nonnegative_integer(record["expected_generation"]) && expected < generation &&
           (action == "publish" || action == "pull" || action == "confirm_baseline") &&
           (state == "verified" || state == "reconciled_verified") && row.is_object() &&
           split_key(record["selected_key"].as_string(), profile, platform, title) &&
           row["key"].as_string() == record["selected_key"].as_string() && row["profile_id"].as_string() == profile &&
           row["platform"].as_string() == platform && row["title_id"].as_string() == title && row["action"].as_string() == action &&
           profile_member(depot["profiles"], profile, record["console_id"].as_string(), row["user_id"].as_string()) &&
           save.is_object() && save["profile_id"].as_string() == profile && save["platform"].as_string() == platform && save["title_id"].as_string() == title &&
           baseline.is_object() && exact_version(baseline["fingerprint_version"], fingerprint_version) && content_hash(baseline["fingerprint"].as_string());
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
std::string semantic_fingerprint(const Json& images) {
    if (!images.is_array() || !images.size()) return {};
    std::map<std::string, Json> sorted;
    for (const auto& image : images.items()) {
        const auto name = image["name"].as_string();
        if (!name.starts_with("sdimg_") || !content_hash(image["fingerprint"].as_string()) || sorted.count(name)) return {};
        Json semantic = Json::object();
        for (const char* key : {"fingerprint", "platform", "title_id", "subtitle", "detail", "user_param", "save_format", "app_version"}) semantic.set(key, image[key]);
        sorted.emplace(name, semantic);
    }
    Json record = Json::object(); record.set("version", fingerprint_version); Json entries = Json::object();
    for (const auto& [name, content] : sorted) entries.set(name, content);
    record.set("images", entries); return digest(record.dump());
}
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
        if (!profile.is_object() || !opaque_id(profile["id"].as_string()) || !ids.insert(profile["id"].as_string()).second ||
            !boolean(profile["confirmed"]) || !profile["confirmed"].as_bool() || !profile["members"].is_array() || profile["members"].size() != 2) { error = "each logical profile needs a unique ID and two confirmed endpoints"; return false; }
        std::set<std::string> consoles;
        for (const auto& member : profile["members"].items()) {
            const auto console = member["console_id"].as_string(), user = member["user_id"].as_string();
            if (!member.is_object() || !endpoint_present(inventories, console, user) || !consoles.insert(console).second || !endpoints.insert(console + ":" + user).second) {
                error = "profile endpoint is missing, duplicated, or has an incomplete inventory"; return false;
            }
        }
    }
    return true;
}
bool validate_depot(const Json& depot, std::string& error) {
    error.clear();
    const auto generation = depot["generation"];
    if (!depot.is_object() || depot["format"].as_string() != "pbc-native-save-sync" || !exact_version(depot["version"], 1) ||
        !generation.is_number() || generation.as_int(-1) < 0 || generation.as_int(-1) >= 1000000000 || generation.as_number(-1) != static_cast<double>(generation.as_int(-1)) ||
        !depot["saves"].is_object() || !depot["baselines"].is_object() || !valid_inventory(depot["inventories"]) ||
        (generation.as_int() != 0 && !content_hash(depot["previous_hash"].as_string())) ||
        (depot.has("history") && (!depot["history"].is_array() || depot["history"].size() > 1))) { error = "native depot metadata shape is invalid"; return false; }
    if (!validate_profiles(depot["profiles"], depot["inventories"], error)) return false;
    for (const auto& [key, save] : depot["saves"].members()) {
        std::string profile, platform, title;
        if (!split_key(key, profile, platform, title) || !save.is_object() || save["profile_id"].as_string() != profile || !observation(save) ||
            save["platform"].as_string() != platform || save["title_id"].as_string() != title || !archive_binding(save["archive"], depot["profiles"], profile, save)) {
            error = "native depot save binding is invalid"; return false;
        }
    }
    for (const auto& [console, entries] : depot["baselines"].members()) {
        if (!opaque_id(console) || !depot["inventories"][console].is_object() || !entries.is_object()) { error = "native depot baseline scope is invalid"; return false; }
        for (const auto& [key, baseline] : entries.members()) {
            std::string profile, platform, title;
            if (!split_key(key, profile, platform, title)) { error = "native depot baseline is invalid"; return false; }
            const auto user = local_user(depot["profiles"], profile, console);
            const auto& save = depot["saves"][key];
            if (user.empty() || !profile_member(depot["profiles"], profile, console, user) || !save.is_object() ||
                save["profile_id"].as_string() != profile || save["platform"].as_string() != platform || save["title_id"].as_string() != title ||
                !baseline.is_object() || !exact_version(baseline["fingerprint_version"], fingerprint_version) || !content_hash(baseline["fingerprint"].as_string())) {
                error = "native depot baseline is invalid"; return false;
            }
        }
    }
    for (const auto& record : depot["history"].items()) if (!history_record(record, depot)) { error = "native depot transfer history is invalid"; return false; }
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
            Json row = save; row.set("action", "blocked"); row.set("blocker", "profile_unmapped_or_title_invalid"); row.set("message", blocker_message("profile_unmapped_or_title_invalid")); rows.push(row); continue;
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
            const bool trial = capability["trial_profile"].as_bool() && capability["official_prerelease"].as_bool();
            const bool removal = have_local && omits_slots(local_save, remote);
            const bool permission = preferences["replacement_permissions"][key].as_bool() && capability["full_set_titles"][item["title_id"].as_string()].as_bool();
            const bool reviewed = reviewed_choice && decision["reviewed_replacement"].as_bool();
            row.set("validation_mode", trial ? "fresh_profile_trial" : "validated_profile");
            row.set("replace_complete_set", (removal && permission) || reviewed);
            if (preferences["recovery"]["incoming_paused"].as_bool() || preferences["recovery"]["reconciliation_required"].as_bool()) blocker = "incoming_recovery_paused";
            else if ((!trial && (!capability["ownership"].as_bool() || !capability["database"].as_bool() || !capability["gameplay"].as_bool())) ||
                (capability.has("user_id") && capability["user_id"].as_string() != user)) blocker = "platform_validation_required";
            else if (removal && !(capability["recovery"].as_bool() || trial)) blocker = "replacement_recovery_validation_required";
            else if (removal && !permission && !reviewed) blocker = "extra_slots_review";
            else if (local["game_state"].as_string() != "idle") blocker = "game_not_confirmed_idle";
            else if (!window) blocker = "sync_window_required";
        }
        if (blocker.empty() && action == "publish" && local["game_state"].as_string() != "idle") blocker = "game_not_confirmed_idle";
        if (blocker.empty() && action == "publish" && (!local_save["ownership_verified"].as_bool() || !local_save["database_verified"].as_bool())) blocker = "source_ownership_or_database_unverified";
        if (!blocker.empty()) { row.set("pending_action", action); action = "blocked"; row.set("blocker", blocker); }
        if (!blocker.empty()) row.set("message", blocker_message(blocker));
        row.set("action", action); rows.push(row);
    }
    for (const auto& profile : depot["profiles"].items()) {
        const auto user = local_user(depot["profiles"], profile["id"].as_string(), console);
        bool represented = false;
        for (const auto& row : rows.items()) if (row["user_id"].as_string() == user) represented = true;
        if (!user.empty() && !represented && !complete_user(local, user)) {
            Json row = Json::object(); row.set("profile_id", profile["id"]); row.set("user_id", user); row.set("action", "blocked"); row.set("blocker", "inspection_uncertain"); row.set("message", blocker_message("inspection_uncertain")); rows.push(row);
        }
    }
    result.set("rows", rows); result.set("revision", digest(result.dump()));
    return result;
}
bool plan_matches(const Json& reviewed, const Json& current) {
    return !reviewed["revision"].as_string().empty() && reviewed["revision"].as_string() == current["revision"].as_string() &&
           reviewed["generation"].as_int(-1) == current["generation"].as_int(-2);
}

}  // namespace pbc::native_sync
