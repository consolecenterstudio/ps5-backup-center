#include <atomic>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>

#include "gfx.hpp"
#include "window_kit.hpp"
#include "i18n.hpp"
#include "model.hpp"

// Inspect the TV view's captured confirmations without starting networking.
#define private public
#include "ui.hpp"
#undef private

#include <cstdlib>
#include <algorithm>
#include <iostream>

using pbc::Json;
namespace {
std::vector<std::function<void()>> actions;
std::vector<std::pair<std::string, Json>> requests;
std::vector<std::function<void(const std::string&, const std::string&)>> callbacks;
std::string message;
void check(bool ok, const char* why) { if (!ok) { std::cerr << why << '\n'; std::exit(1); } }
Json parse(const char* text) { Json value; check(Json::parse(text, value), "TV fixture JSON"); return value; }
}
namespace app {
const char* tr(const char* text) { return text; }
void Model::stop() {}
void Covers::stop() {}
void Model::command(std::string, std::string path, std::string body,
                    std::function<void(const std::string&, const std::string&)> done) {
    Json value; if (!body.empty()) check(Json::parse(body, value), "TV request JSON");
    requests.emplace_back(std::move(path), std::move(value));
    callbacks.push_back(std::move(done));
}
void Ui::open_actions(std::string, std::vector<std::pair<std::string, std::function<void()>>> items) {
    actions.clear(); for (auto& item : items) actions.push_back(std::move(item.second));
}
void Ui::toast(std::string text) { message = std::move(text); }
}
int main() {
    app::Model model({}); app::Covers covers({}, nullptr, 0); app::Ui ui(model, covers, {}, "fixture");
    ui.native_sync_plan_ = parse(R"({"revision":"reviewed-v1","generation":3,"rows":[{"key":"profile-00000001:PS5:PPSA00001","user_id":"00000001","title_id":"PPSA00001","platform":"PS5","action":"pull","local":{"fingerprint":"before"},"depot":{"fingerprint":"incoming"}}]})");
    ui.native_sync_window_ = "reviewed-window";
    ui.native_sync_row(); check(actions.size() == 2, "incoming TV row requires confirmation");
    auto confirm = actions[0];
    ui.native_sync_plan_.set("revision", "unreviewed-v2"); ui.native_sync_plan_.set("generation", 4); ui.native_sync_window_ = "new-window";
    confirm();
    check(requests.size() == 1 && requests.back().first == "/api/v2/sync/native/start", "TV only submits the confirmed native operation");
    const auto& reviewed = requests.back().second;
    check(reviewed["revision"].as_string() == "reviewed-v1" && reviewed["generation"].as_int() == 3 && reviewed["window_id"].as_string() == "reviewed-window", "TV refresh cannot substitute an unreviewed revision or new window");
    requests.clear(); ui.native_sync_window_.clear(); ui.native_sync_row();
    check(requests.empty() && !message.empty(), "TV cannot submit an incoming row without its own explicit window");
    Json row = ui.native_sync_plan_["rows"][0]; row.set("action", "blocked"); row.set("blocker", "initial_difference_review");
    Json rows = Json::array(); rows.push(row); ui.native_sync_plan_.set("rows", rows);
    ui.native_sync_prefs_ = parse(R"({"prefs_revision":"preferences-v1","decisions":{}})");
    ui.native_sync_row(); check(actions.size() == 4, "source and complete-set choices are title-specific");
    confirm = actions[1]; ui.native_sync_plan_.set("generation", 5); ui.native_sync_prefs_.set("prefs_revision", "preferences-v2"); confirm();
    check(requests.back().first == "/api/v2/sync/native/prefs", "TV saves a reviewed choice rather than restoring directly");
    const auto decision = requests.back().second["decisions"][row["key"].as_string()];
    check(decision["generation"].as_int() == 4 && decision["local_fingerprint"].as_string() == "before" && decision["reviewed_replacement"].as_bool(), "TV source review stays bound to its original generation and fingerprints");
    check(requests.back().second["prefs_revision"].as_string() == "preferences-v1", "TV source confirmation cannot erase settings accepted after its dialog opened");
    requests.clear(); row.set("blocker", "receiving_repair_review"); row.set("repair_required", true);
    row.set("local", parse(R"({"fingerprint":"same-content","ownership_verified":false,"database_verified":true})")); row.set("depot", parse(R"({"fingerprint":"same-content"})"));
    rows = Json::array(); rows.push(row); ui.native_sync_plan_.set("rows", rows); ui.native_sync_plan_.set("generation", 6);
    ui.native_sync_row(); check(actions.size() == 2 && requests.empty(), "TV repair offers only explicit depot confirmation and cancel");
    confirm = actions[0];
    auto changed = row; changed.set("local", parse(R"({"fingerprint":"changed-content"})")); changed.set("depot", parse(R"({"fingerprint":"changed-content"})"));
    rows = Json::array(); rows.push(changed); ui.native_sync_plan_.set("rows", rows); ui.native_sync_plan_.set("generation", 7);
    confirm();
    check(requests.size() == 1 && requests.back().first == "/api/v2/sync/native/prefs", "repair confirmation records a choice before any live write");
    const auto repair = requests.back().second["decisions"][row["key"].as_string()];
    check(repair["repair"].as_bool() && repair["source"].as_string() == "depot" && repair["generation"].as_int() == 6 &&
          repair["local_fingerprint"].as_string() == "same-content" && repair["depot_fingerprint"].as_string() == "same-content", "TV repair cannot substitute newer fingerprints or generation after review");
    requests.clear(); row.set("action", "pull"); rows = Json::array(); rows.push(row); ui.native_sync_plan_.set("rows", rows);
    ui.native_sync_row(); check(requests.empty(), "reviewed repair still cannot start without the TV's own incoming window");
    ui.native_sync_window_ = "repair-window"; ui.native_sync_row();
    check(actions.size() == 2 && ui.popup_note_.find("Repair local save ownership and registration") != std::string::npos, "TV apply confirmation identifies the live repair");
    actions[0](); check(requests.back().first == "/api/v2/sync/native/start" && requests.back().second["window_id"].as_string() == "repair-window", "repair starts through the ordinary reviewed incoming request");
    requests.clear(); actions.clear(); row.set("action", "blocked"); row.set("blocker", "receiving_identity_unreadable"); row.set("message", "identity unreadable");
    rows = Json::array(); rows.push(row); ui.native_sync_plan_.set("rows", rows); ui.native_sync_row();
    check(requests.empty() && actions.empty() && message == "identity unreadable", "unknown identity cannot offer a TV repair action");
    requests.clear(); ui.native_sync_window_ = "owned-window"; ui.native_sync_close();
    check(requests.size() == 1 && requests[0].second["action"].as_string() == "close" && requests[0].second["window_id"].as_string() == "owned-window", "leaving the TV flow revokes only its recorded window");
    ui.native_sync_close(); check(requests.size() == 1, "TV without an owned window cannot close another client's window");
    requests.clear(); callbacks.clear(); ui.pending_ui_.clear();
    const auto drain = [&] {
        while (!ui.pending_ui_.empty()) { auto work = std::move(ui.pending_ui_); ui.pending_ui_.clear(); for (auto& task : work) task(); }
    };
    ui.native_sync_status_ = parse(R"({"plan_revision":"same-plan","prefs_revision":"old-prefs","last_command":{"id":"old-command"},"last_command_result":"completed"})");
    ui.native_sync_prefs_ = parse(R"({"prefs_revision":"old-prefs","follow_all":true})"); ui.native_sync_plan_.set("revision", "same-plan");
    ui.native_sync_loading_ = false; ui.native_sync_at_ = 0; ui.native_sync_load();
    auto next = ui.native_sync_status_; next.set("prefs_revision", "new-prefs"); next.set("last_command", parse(R"({"id":"new-command"})"));
    callbacks.back()("", next.dump()); drain();
    check(requests.back().first == "/api/v2/sync/native/prefs", "asynchronous settings completion reloads preferences without a plan change");
    callbacks.back()("", R"({"prefs_revision":"new-prefs","follow_all":false})"); drain();
    check(!ui.native_sync_prefs_["follow_all"].as_bool(true), "TV controls use completed preference values");
    const auto stale_reply = callbacks.back();
    ui.native_sync_at_ = 0; ui.native_sync_load(); next.set("prefs_revision", "latest-prefs"); next.set("last_command", parse(R"({"id":"latest-command"})"));
    callbacks.back()("", next.dump()); drain(); callbacks.back()("", R"({"prefs_revision":"latest-prefs","follow_all":true})"); drain();
    stale_reply("", R"({"prefs_revision":"new-prefs","follow_all":false})"); drain();
    check(ui.native_sync_prefs_["prefs_revision"].as_string() == "latest-prefs" && ui.native_sync_prefs_["follow_all"].as_bool(), "an old preference response cannot replace newer completed settings");
    requests.clear(); callbacks.clear(); actions.clear(); ui.native_sync_prefs_ = Json();
    row.set("action", "blocked"); row.set("blocker", "initial_difference_review");
    rows = Json::array(); rows.push(row); ui.native_sync_plan_.set("rows", rows);
    ui.native_sync_at_ = 0; ui.native_sync_loading_ = false; ui.native_sync_row();
    check(actions.empty() && std::none_of(requests.begin(), requests.end(), [](const auto& request) { return request.second.is_object(); }),
          "TV cannot review settings-dependent choices before its preferences arrive");
    ui.native_sync_prefs_ = parse(R"({"prefs_revision":"new-preferences","decisions":{"another-title":{"source":"depot"}}})");
    auto unreviewed = Json::object(); unreviewed.set("decisions", Json::object()); ui.native_sync_post("prefs", unreviewed);
    check(std::none_of(requests.begin(), requests.end(), [](const auto& request) { return request.second.is_object(); }),
          "TV cannot substitute newly arrived preferences for a missing reviewed revision");
    requests.clear(); callbacks.clear(); actions.clear();
    auto snapshot = std::make_shared<app::Snapshot>(); app::Place place; place.id = "smb-old"; place.protocol = "smb"; place.label = "NAS";
    snapshot->places.push_back(place); ui.snap_ = snapshot;
    ui.native_sync_prefs_ = parse(R"({"prefs_revision":"setup-opened","remote_id":"smb-old","publish_enabled":true})");
    ui.native_sync_setup(); check(actions.size() == 1, "TV setup presents the reviewed SMB destination");
    auto choose_destination = actions[0]; choose_destination(); confirm = actions[0];
    ui.native_sync_prefs_ = parse(R"({"prefs_revision":"setup-newer","remote_id":"smb-new","publish_enabled":false})");
    confirm();
    check(requests.size() == 1 && requests.back().second["prefs_revision"].as_string() == "setup-opened" &&
          requests.back().second["remote_id"].as_string() == "smb-old", "TV setup retains its original settings revision through both dialogs");
    std::cout << "native TV reviewed-plan, repair and incoming-window tests passed\n";
}
