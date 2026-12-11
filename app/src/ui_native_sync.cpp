#include "ui.hpp"
#include "ui_util.hpp"

#include <algorithm>

namespace app {
using pbc::Json;
using namespace ui_util;
namespace {
bool eligible(const Json& row) { const auto action = row["action"].as_string(); return action == "pull" || action == "publish" || action == "confirm_baseline"; }
Json reviewed_preferences(Json body, const Json& prefs) {
    if (!prefs["prefs_revision"].as_string().empty()) body.set("prefs_revision", prefs["prefs_revision"]);
    return body;
}
std::string endpoint_name(const Json& inventories, const Json& member) {
    const auto inventory = inventories[member["console_id"].as_string()];
    const auto user = member["user_id"].as_string(); std::string name;
    for (const auto& account : inventory["accounts"].items()) if (account["user_id"].as_string() == user) name = account["name"].as_string();
    return inventory["name"].as_string() + " / " + (name.empty() ? user : name) + " (" + user + ")";
}
}  // namespace

void Ui::native_sync_get(const std::string& operation, std::function<void(const Json&)> done) {
    model_.command("GET", "/api/v2/sync/native/" + operation, "", [this, done](const std::string& error, const std::string& body) {
        Json result;
        if (!error.empty() || !Json::parse(body, result)) { post_toast(error.empty() ? tr("Unreadable native sync response") : error); return; }
        post_ui([done, result] { if (done) done(result); });
    });
}
void Ui::native_sync_post(const std::string& operation, const Json& body, const std::function<void()>& done) {
    if (operation == "prefs" && body["prefs_revision"].as_string().empty()) {
        toast(tr("Sync settings are still loading. Try again after they finish."));
        native_sync_at_ = 0; native_sync_load(); return;
    }
    model_.command("POST", "/api/v2/sync/native/" + operation, body.dump(), [this, done](const std::string& error, const std::string&) {
        if (!error.empty()) { post_toast(error); post_ui([this] { native_sync_prefs_ = Json(); native_sync_at_ = 0; }); return; }
        post_ui([this, done] { native_sync_at_ = 0; if (done) done(); });
    });
}
void Ui::native_sync_load(bool refresh) {
    if (refresh) native_sync_get("plan?refresh=1", [](const Json&) {});
    if (native_sync_loading_ || (native_sync_at_ && now_ - native_sync_at_ < 2000)) return;
    native_sync_at_ = now_ ? now_ : 1; native_sync_loading_ = true;
    model_.command("GET", "/api/v2/sync/native/status", "", [this](const std::string& error, const std::string& body) {
        Json result;
        if (!error.empty() || !Json::parse(body, result)) {
            post_ui([this, error] { native_sync_loading_ = false; native_sync_status_.set("error", error); native_sync_status_.set("sync_ready", false); native_sync_window_.clear(); }); return;
        }
        post_ui([this, result] {
            const bool changed = result["plan_revision"].as_string() != native_sync_status_["plan_revision"].as_string() || native_sync_plan_.is_null();
            const bool preferences_changed = result["prefs_revision"].as_string() != native_sync_status_["prefs_revision"].as_string() ||
                result["last_command"]["id"].as_string() != native_sync_status_["last_command"]["id"].as_string() ||
                result["last_command_result"].as_string() != native_sync_status_["last_command_result"].as_string();
            native_sync_status_ = result; native_sync_loading_ = false;
            if (changed) native_sync_get("plan", [this](const Json& plan) { native_sync_plan_ = plan; });
            if (preferences_changed) native_sync_prefs_ = Json();
            if (native_sync_prefs_.is_null()) native_sync_get("prefs", [this](const Json& prefs) {
                if (native_sync_status_["prefs_revision"].as_string().empty() || prefs["prefs_revision"].as_string() == native_sync_status_["prefs_revision"].as_string()) native_sync_prefs_ = prefs;
                else native_sync_at_ = 0;
            });
        });
    });
}
void Ui::native_sync_close() {
    if (native_sync_window_.empty()) return;
    Json body = Json::object(); body.set("action", "close"); body.set("window_id", native_sync_window_); native_sync_window_.clear(); native_sync_status_.set("sync_ready", false);
    native_sync_post("window", body);
}
void Ui::native_sync_menu() {
    const auto reviewed_prefs = native_sync_prefs_;
    std::vector<std::pair<std::string, std::function<void()>>> choices{
        {tr("Sync before playing"), [this] {
            open_actions(tr("Sync before playing"), {{tr("Acknowledge and check NAS"), [this] {
                Json body = Json::object(); body.set("action", "enter"); body.set("acknowledge_offline_uncertainty", true);
                model_.command("POST", "/api/v2/sync/native/window", body.dump(), [this](const std::string& error, const std::string& response) {
                    Json result; if (!error.empty() || !Json::parse(response, result)) { post_toast(error); return; }
                    post_ui([this, result] { native_sync_window_ = result["window_id"].as_string(); native_sync_at_ = 0; native_sync_load(true); });
                });
            }}, {tr("Cancel"), [] {}}});
            popup_note_ = tr("Wait for completion before launching a game. This window cannot block home-screen launches. The other PS5 may have unpublished changes even after checking the NAS. If the NAS is unavailable, local play is allowed with changes kept pending.");
        }},
        {tr("Refresh plan"), [this] { native_sync_at_ = 0; native_sync_prefs_ = Json(); native_sync_load(true); }},
        {tr("Profile mappings"), [this] { native_sync_profiles(); }},
        {tr("Setup"), [this] { native_sync_setup(); }},
        {tr("Close sync window"), [this] { native_sync_close(); }}
    };
    if (!native_sync_prefs_["remote_id"].as_string().empty()) {
        const bool enabled = native_sync_status_["enabled"].as_bool();
        choices.push_back({tr(enabled ? "Pause backups and publishing" : "Resume backups and publishing"), [this, enabled, reviewed_prefs] {
            if (enabled) native_sync_close();
            Json body = Json::object(); body.set("enabled", !enabled); native_sync_post("prefs", reviewed_preferences(body, reviewed_prefs), [this] { native_sync_prefs_ = Json(); native_sync_load(true); });
        }});
        choices.push_back({tr(reviewed_prefs["publish_enabled"].as_bool() ? "Pause automatic publishing" : "Enable automatic publishing"), [this, reviewed_prefs] {
            Json body = Json::object(); body.set("publish_enabled", !reviewed_prefs["publish_enabled"].as_bool()); native_sync_post("prefs", reviewed_preferences(body, reviewed_prefs), [this] { native_sync_prefs_ = Json(); });
        }});
        choices.push_back({tr("Follow all mapped saves"), [this, reviewed_prefs] {
            Json body = Json::object(); body.set("follow_all", true); native_sync_post("prefs", reviewed_preferences(body, reviewed_prefs), [this] { native_sync_prefs_ = Json(); });
        }});
        const auto row = native_sync_plan_["rows"][static_cast<std::size_t>(native_sync_selected_)];
        if (!row["key"].as_string().empty()) {
            const bool followed = native_sync_prefs_["follow_all"].as_bool() || native_sync_prefs_["followed_saves"][row["key"].as_string()].as_bool();
            choices.push_back({tr(followed ? "Stop following this save" : "Follow this save"), [this, row, followed, reviewed_prefs] {
                Json saves = reviewed_prefs["followed_saves"], body = Json::object(); if (!saves.is_object()) saves = Json::object();
                if (reviewed_prefs["follow_all"].as_bool()) for (const auto& candidate : native_sync_plan_["rows"].items()) if (!candidate["key"].as_string().empty()) saves.set(candidate["key"].as_string(), true);
                saves.set(row["key"].as_string(), !followed); body.set("follow_all", false); body.set("followed_saves", saves);
                native_sync_post("prefs", reviewed_preferences(body, reviewed_prefs), [this] { native_sync_prefs_ = Json(); });
            }});
            const auto proof = native_sync_prefs_["validated"][row["profile_id"].as_string()][row["platform"].as_string()];
            if (proof["recovery"].as_bool() && proof["gameplay"].as_bool() && proof["full_set_titles"][row["title_id"].as_string()].as_bool()) {
                const bool allow = !native_sync_prefs_["replacement_permissions"][row["key"].as_string()].as_bool();
                choices.push_back({tr(allow ? "Allow validated automatic slot replacement" : "Require reviewed slot replacement"), [this, row, allow, reviewed_prefs] {
                    open_actions(tr("Allow validated automatic slot replacement"), {{tr("Allow for this profile and title"), [this, row, allow, reviewed_prefs] {
                        Json permissions = reviewed_prefs["replacement_permissions"], body = Json::object(); if (!permissions.is_object()) permissions = Json::object();
                        permissions.set(row["key"].as_string(), allow); body.set("replacement_permissions", permissions); native_sync_post("prefs", reviewed_preferences(body, reviewed_prefs), [this] { native_sync_prefs_ = Json(); });
                    }}, {tr("Cancel"), [] {}}});
                    popup_note_ = row["title_id"].as_string() + " / " + row["user_id"].as_string() + ". " + tr("Both pre-transfer backups are retained indefinitely");
                }});
            }
        }
    }
    choices.push_back({tr("Back"), [] {}});
    open_actions(tr("Native save sync"), std::move(choices));
    popup_note_ = native_sync_status_["message"].as_string() + " " + native_sync_status_["error"].as_string();
}
void Ui::native_sync_setup() {
    const auto reviewed_prefs = native_sync_prefs_;
    if (reviewed_prefs["prefs_revision"].as_string().empty()) {
        toast(tr("Sync settings are still loading. Try again after they finish."));
        native_sync_at_ = 0; native_sync_load(); return;
    }
    std::vector<std::pair<std::string, std::function<void()>>> choices;
    for (const auto& place : snap_->places) if (place.protocol == "smb") {
        choices.push_back({place.label, [this, id = place.id, reviewed_prefs] {
            open_actions(tr("Setup native save sync"), {{tr("Enable backups and publishing"), [this, id, reviewed_prefs] {
                Json body = Json::object(); body.set("enabled", true); body.set("remote_id", id); body.set("publish_enabled", true); body.set("follow_all", true);
                native_sync_post("prefs", reviewed_preferences(body, reviewed_prefs), [this] { native_sync_prefs_ = Json(); native_sync_load(true); });
            }}, {tr("Cancel"), [] {}}});
            popup_note_ = tr("Use the existing private archive folder. The shared native-save-sync folder stays separate. All completed versions are retained; incoming saves still require validation.");
        }});
    }
    if (choices.empty()) { toast(tr("Add an authenticated SMB backup destination first.")); return; }
    open_actions(tr("SMB destination"), std::move(choices));
}
void Ui::native_sync_pair(const Json& data, const Json& first) {
    std::vector<std::pair<std::string, std::function<void()>>> choices;
    for (const auto& [console, inventory] : data["inventories"].members()) for (const auto& account : inventory["accounts"].items()) {
        if (!first.is_null() && console == first["console_id"].as_string()) continue;
        Json member = Json::object(); member.set("console_id", console); member.set("user_id", account["user_id"]);
        choices.push_back({endpoint_name(data["inventories"], member), [this, data, first, member] {
            if (first.is_null()) { native_sync_pair(data, member); return; }
            open_actions(tr("Confirm profile pairing"), {{tr("Confirm selected pair"), [this, data, first, member] {
                Json members = Json::array(), mapping = Json::object(), body = Json::object(), profiles = data["profiles"];
                if (!profiles.is_array()) profiles = Json::array();
                members.push(first); members.push(member); mapping.set("id", data["new_profile_id"]); mapping.set("confirmed", true); mapping.set("members", members); profiles.push(mapping);
                body.set("generation", data["generation"]); body.set("profiles", profiles); native_sync_post("profiles", body);
            }}, {tr("Cancel"), [] {}}});
            popup_note_ = endpoint_name(data["inventories"], first) + " -> " + endpoint_name(data["inventories"], member) + ". " + tr("Choose the same person on each console. Names and zero account IDs do not prove a pairing.");
        }});
    }
    if (choices.empty()) { toast(tr("Both consoles must publish an account inventory before profiles can be paired.")); return; }
    open_actions(first.is_null() ? tr("First profile") : tr("Second profile"), std::move(choices));
}
void Ui::native_sync_profiles() {
    native_sync_get("profiles", [this](const Json& data) {
        std::vector<std::pair<std::string, std::function<void()>>> choices;
        for (const auto& proposal : data["proposals"].items()) {
            const auto label = endpoint_name(data["inventories"], proposal["members"][0]) + " -> " + endpoint_name(data["inventories"], proposal["members"][1]);
            choices.push_back({label, [this, data, proposal, label] {
                open_actions(tr("Confirm profile pairing"), {{tr("Confirm selected pair"), [this, data, proposal] {
                    Json mapping = proposal, body = Json::object(), profiles = data["profiles"]; if (!profiles.is_array()) profiles = Json::array();
                    mapping.set("confirmed", true); profiles.push(mapping); body.set("generation", data["generation"]); body.set("profiles", profiles); native_sync_post("profiles", body);
                }}, {tr("Cancel"), [] {}}}); popup_note_ = label;
            }});
        }
        choices.push_back({tr("Choose profiles manually"), [this, data] { native_sync_pair(data, Json()); }});
        open_actions(tr("Profile mappings"), std::move(choices));
        std::string note;
        for (const auto& profile : data["profiles"].items()) {
            if (!note.empty()) note += " | ";
            for (const auto& member : profile["members"].items()) note += endpoint_name(data["inventories"], member) + " ";
        }
        popup_note_ = note.empty() ? tr("Confirm the correct profile pairing before syncing.") : note;
    });
}
void Ui::native_sync_row() {
    const auto reviewed_prefs = native_sync_prefs_;
    const auto& row = native_sync_plan_["rows"][static_cast<std::size_t>(native_sync_selected_)];
    if (eligible(row)) {
        if (row["action"].as_string() == "pull" && native_sync_window_.empty()) { toast(tr("Enter Sync before playing to apply this save.")); return; }
        Json body = Json::object(), keys = Json::array(); keys.push(row["key"]); body.set("keys", keys); body.set("revision", native_sync_plan_["revision"]);
        body.set("generation", native_sync_plan_["generation"]); body.set("window_id", native_sync_window_);
        open_actions(tr("Apply reviewed saves"), {{tr("Apply selected saves"), [this, body] { native_sync_post("start", body); }}, {tr("Cancel"), [] {}}});
        popup_note_ = row["repair_required"].as_bool() ? std::string(tr("Repair local save ownership and registration from the NAS copy.")) + " " : "";
        popup_note_ += tr("Verified receiving safety copies are created before any live write. Keep this window open and wait before launching a game.");
        return;
    }
    const auto blocker = row["blocker"].as_string();
    if ((blocker == "receiving_repair_review" || blocker == "both_changed" || blocker == "initial_difference_review" || blocker == "extra_slots_review") &&
        reviewed_prefs["prefs_revision"].as_string().empty()) {
        toast(tr("Sync settings are still loading. Try again after they finish."));
        native_sync_at_ = 0; native_sync_load(); return;
    }
    if (blocker == "receiving_repair_review") {
        const auto generation = native_sync_plan_["generation"];
        open_actions(tr("Review save repair"), {{tr("Use NAS copy to repair"), [this, row, generation, reviewed_prefs] {
            Json decision = Json::object(), decisions = reviewed_prefs["decisions"], body = Json::object(); if (!decisions.is_object()) decisions = Json::object();
            decision.set("source", "depot"); decision.set("repair", true); decision.set("generation", generation);
            decision.set("local_fingerprint", row["local"]["fingerprint"]); decision.set("depot_fingerprint", row["depot"]["fingerprint"]);
            decisions.set(row["key"].as_string(), decision); body.set("decisions", decisions);
            native_sync_post("prefs", reviewed_preferences(body, reviewed_prefs), [this] { native_sync_prefs_ = Json(); native_sync_load(true); });
        }}, {tr("Cancel"), [] {}}});
        popup_note_ = tr("Local ownership or database registration is not verified. Repair uses the NAS copy after safety backups and compatibility checks. Both versions are retained.");
        return;
    }
    if (blocker != "both_changed" && blocker != "initial_difference_review" && blocker != "extra_slots_review") { toast(row["message"].as_string()); return; }
    std::vector<std::pair<std::string, std::function<void()>>> choices;
    const auto generation = native_sync_plan_["generation"];
    for (const auto& source : {std::string("local"), std::string("depot")}) for (const bool replace : {false, true}) choices.push_back({std::string(source == "local" ? tr("This PS5") : tr("NAS depot")) + (replace ? " / " + std::string(tr("Reviewed complete-set replacement")) : " / " + std::string(tr("Preserve receiving slots"))), [this, row, source, replace, generation, reviewed_prefs] {
        Json decision = Json::object(), decisions = reviewed_prefs["decisions"], body = Json::object(); if (!decisions.is_object()) decisions = Json::object();
        decision.set("source", source); decision.set("generation", generation); decision.set("local_fingerprint", row["local"]["fingerprint"]);
        decision.set("depot_fingerprint", row["depot"]["fingerprint"]); decision.set("reviewed_replacement", replace); decisions.set(row["key"].as_string(), decision); body.set("decisions", decisions);
        native_sync_post("prefs", reviewed_preferences(body, reviewed_prefs), [this] { native_sync_prefs_ = Json(); native_sync_load(true); });
    }});
    open_actions(tr("Review save source"), std::move(choices)); popup_note_ = tr("Both versions are retained. Choose a source for this title only.");
}
void Ui::native_sync_input(std::uint32_t k) {
    if (k & key::circle) { native_sync_close(); native_sync_view_ = false; return; }
    if (k & key::square) { native_sync_menu(); return; }
    const int count = static_cast<int>(native_sync_plan_["rows"].size());
    if (!count) { if (k & key::cross) native_sync_menu(); return; }
    if (k & key::up) native_sync_selected_ = (native_sync_selected_ + count - 1) % count;
    if (k & key::down) native_sync_selected_ = (native_sync_selected_ + 1) % count;
    native_sync_selected_ = std::clamp(native_sync_selected_, 0, count - 1);
    if (k & (key::cross | key::triangle)) native_sync_row();
}
void Ui::native_sync_draw(Surface& s) {
    native_sync_load();
    if (!native_sync_window_.empty() && !native_sync_heartbeat_ && (!native_sync_beat_at_ || now_ - native_sync_beat_at_ >= 3000)) {
        native_sync_beat_at_ = now_; native_sync_heartbeat_ = true;
        Json body = Json::object(); body.set("action", "heartbeat"); body.set("window_id", native_sync_window_);
        model_.command("POST", "/api/v2/sync/native/window", body.dump(), [this](const std::string& error, const std::string&) { post_ui([this, error] { native_sync_heartbeat_ = false; if (!error.empty()) native_sync_window_.clear(); }); });
    }
    draw_page_head(s, tr("Native save sync"), tr("Wait for completion before launching a game. This window cannot block home-screen launches."));
    const int x = margin, w = 1920 - 2 * margin;
    s.text(font_, x, 195, tr(native_sync_status_["sync_ready"].as_bool() ? "Sync ready" : "Sync before playing"), body, color::accent, w);
    const auto recovery = native_sync_status_["recovery"];
    const bool paused = recovery["incoming_paused"].as_bool() || recovery["reconciliation_required"].as_bool();
    s.text(font_, x, 237, paused ? tr("Incoming saves are paused for recovery. Verified backups remain preserved.") : native_sync_status_["message"].as_string(), small, color::text, w);
    s.text(font_, x, 274, native_sync_status_["error"].as_string(), small, color::warn, w);
    s.text(font_, x, 306, std::string(tr("Pending uploads")) + ": " + tr(native_sync_status_["runtime"]["pending_uploads"].as_bool() ? "Yes" : "No") + " / " + tr("Incoming window") + ": " + tr(native_sync_status_["window_open"].as_bool() ? "Open" : "Closed"), small, color::muted, w);
    const auto& rows = native_sync_plan_["rows"];
    if (!rows.size()) {
        para(s, font_, x, 345, tr("Enable the SMB destination and confirm profile mappings on both consoles. Unvalidated incoming saves remain pending."), body, color::muted, w, 4, 45);
        draw_footer(s, {{0, tr("Setup / Status")}, {2, tr("Menu")}, {1, tr("Back")}}); return;
    }
    native_sync_selected_ = std::clamp(native_sync_selected_, 0, static_cast<int>(rows.size()) - 1);
    const int first = std::max(0, native_sync_selected_ - 2);
    for (int i = first, y = 333; i < static_cast<int>(rows.size()) && i < first + 4; ++i, y += 54) {
        const auto& row = rows[static_cast<std::size_t>(i)];
        const auto title = row["local"]["title"].as_string().empty() ? row["depot"]["title"].as_string() : row["local"]["title"].as_string();
        s.text(font_, x, y, (i == native_sync_selected_ ? "> " : "  ") + (title.empty() ? row["title_id"].as_string() : title) + " / " + row["user_id"].as_string() + " / " + row["action"].as_string(), body, i == native_sync_selected_ ? color::accent : color::muted, w);
    }
    const auto& row = rows[static_cast<std::size_t>(native_sync_selected_)];
    s.text(font_, x, 565, row["message"].as_string(), small, color::warn, w);
    s.text(font_, x, 607, "This PS5: " + row["local"]["fingerprint"].as_string(), small, color::text, w);
    s.text(font_, x, 650, "NAS depot: " + row["depot"]["fingerprint"].as_string(), small, color::text, w);
    s.text(font_, x, 693, "Destination profile: " + row["user_id"].as_string() + " / " + row["platform"].as_string() + " / " + row["title_id"].as_string(), small, color::text, w);
    s.text(font_, x, 736, "Source: " + std::string(row["repair_required"].as_bool() || row["action"].as_string() == "pull" || row["pending_action"].as_string() == "pull" ? "NAS depot / " + row["depot"]["archive"]["source_user_id"].as_string() : "This PS5"), small, color::text, w);
    s.text(font_, x, 779, "Source archive: " + row["depot"]["archive"]["path"].as_string(), small, color::muted, w);
    s.text(font_, x, 822, "Receiving safety archive: " + native_sync_prefs_["private_root"].as_string(), small, color::muted, w);
    s.text(font_, x, 865, tr(row["replace_complete_set"].as_bool() ? "Replace complete receiving save set" : row["action"].as_string() == "pull" ? row["repair_required"].as_bool() ? "Repair local save ownership and registration" : "Install incoming save" : "No live write") + std::string(" / ") + tr("Generation") + ": " + std::to_string(native_sync_plan_["generation"].as_int()), small, color::text, w);
    s.text(font_, x, 907, tr("Both pre-transfer backups are retained indefinitely"), small, color::muted, w);
    draw_footer(s, {{0, tr("Review selected save")}, {2, tr("Menu")}, {1, tr("Back")}});
}

}  // namespace app
