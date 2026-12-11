#include "sync_profiles.hpp"

#include <cstdlib>
#include <iostream>

using pbc::Json;
namespace sync = pbc::sync_profiles;

namespace {
void check(bool condition, const char* message) {
    if (!condition) { std::cerr << message << '\n'; std::exit(1); }
}

Json overview() {
    Json out = Json::object();
    out.set("accounts", Json::array()); out.set("entries", Json::array());
    return out;
}

void account(Json& ov, const std::string& user, const std::string& id, const std::string& platform = "PS5") {
    Json a = Json::object(), all = ov["accounts"];
    a.set("key", std::string(platform == "PS4" ? "ps4:" : "ps5:") + user);
    a.set("user_id", user); a.set("account_id", id); a.set("name", "Same name");
    a.set("on_console", true); a.set("platform", platform);
    all.push(a); ov.set("accounts", all);
}

void save(Json& ov, const std::string& key, const std::string& tid, int at = 100) {
    Json e = Json::object(), c = Json::object(), entries = ov["entries"];
    e.set("account", key); e.set("title_id", tid); e.set("title", tid);
    e.set("item", "tid:" + key.substr(0, 3) + ":" + tid);
    c.set("mtime", at); e.set("console", c); entries.push(e); ov.set("entries", entries);
}

Json choose(const std::string& h, const std::string& t) {
    Json p = Json::object(); p.set("parties_here_account", h); p.set("parties_there_account", t); return p;
}

void peer_profile_tests() {
    Json h = overview(), t = overview();
    account(h, "00000001", "0x12"); account(h, "00000002", "");
    account(t, "00000009", "0000000000000012"); account(t, "0000000a", "");
    save(h, "ps5:00000001", "PPSA00001"); save(h, "ps5:00000002", "PPSA00001");
    save(t, "ps5:00000009", "PPSA00001"); save(t, "ps5:0000000a", "PPSA00001");
    std::string error;
    Json rows = sync::peer_rows(h, t, Json(), error);
    check(error.empty() && rows.size() == 1, "same PSN matches only activated pair");
    check(rows[0]["there_user"].as_string() == "00000009", "remote user is console-specific");

    rows = sync::peer_rows(h, t, choose("ps5:00000002", "ps5:0000000a"), error);
    check(error.empty() && rows.size() == 1, "explicit unactivated pair remains selectable");
    check(rows[0]["here_user"].as_string() == "00000002" && rows[0]["there_user"].as_string() == "0000000a", "selected users do not leak other profiles");
    check(sync::transfer_users_valid(rows[0], true), "selected transfer has valid raw IDs");
    for (bool there : {false, true}) {
        const Json request = sync::backup_request(rows[0], there, "remote:test");
        const std::string expected = there ? "0000000a" : "00000002";
        check(request["account"].as_string() == expected, "backup filter must match component meta.user_id");
        check(request["account"].as_string() != rows[0][there ? "there_account" : "here_account"].as_string(), "regression: overview key is not a backup filter");
        check(request["parts"].size() == 1 && request["parts"][0].as_string() == "save", "sync cannot back up games");
    }
    const Json push = sync::send_request(rows[0], "peer:test:internal", true);
    const Json pull = sync::send_request(rows[0], "peer:test:internal", false);
    check(push["account"].as_string() == "00000002" && push["user_id"].as_string() == "0000000a", "push source and destination differ");
    check(pull["account"].as_string() == "0000000a" && pull["user_id"].as_string() == "00000002", "pull source and destination differ");

    rows = sync::peer_rows(h, t, choose("ps5:00000002", ""), error);
    check(!error.empty() && rows.size() == 0, "partial choice must not revert to same PSN");
    rows = sync::peer_rows(h, t, choose("ps5:ffffffff", "ps5:00000009"), error);
    check(!error.empty() && rows.size() == 0, "stale choice must not revert to another profile");
    account(t, "0000000b", "0x12");
    rows = sync::peer_rows(h, t, Json(), error);
    check(!error.empty() && rows.size() == 0, "ambiguous PSN match stops");
    rows = sync::peer_rows(h, t, choose("ps5:00000001", "ps5:00000009"), error);
    check(error.empty() && rows.size() == 1, "explicit choice resolves duplicate PSN identities");
}

void empty_and_ps4_tests() {
    Json h = overview(), t = overview();
    account(h, "00000001", "0x12", "PS4"); account(t, "00000009", "0x12", "PS4");
    save(h, "ps4:00000001", "CUSA00001");
    std::string error;
    Json rows = sync::peer_rows(h, t, Json(), error);
    check(error.empty() && rows.size() == 1, "PS4-only profiles match");
    check(rows[0]["there_at"].as_int() == 0 && rows[0]["there_user"].as_string() == "00000009", "missing save does not lose destination user");
    check(rows[0]["there_account"].as_string() == "ps4:00000009", "missing save keeps platform-specific identity");
    check(sync::account_choices(h).size() == 1, "PS4-only profile is offered in selectors");
    account(h, "00000001", "0x12"); account(t, "00000009", "0x12");
    save(h, "ps5:00000001", "PPSA00001");
    rows = sync::peer_rows(h, t, choose("ps5:00000001", "ps5:00000009"), error);
    check(error.empty() && rows.size() == 2, "selected local user covers PS4 and PS5 separately");
    check(sync::account_choices(h).size() == 1, "mixed platform profile is offered only once");
    Json empty = overview(), accounts = Json::array(), a = Json::object();
    a.set("user_id", "00000009"); a.set("account_id", "0x12"); a.set("name", "Empty"); accounts.push(a);
    empty = sync::with_local_accounts(empty, accounts);
    rows = sync::peer_rows(h, empty, Json(), error);
    check(error.empty() && rows.size() == 2, "account inventory includes users with no saves at all");
    for (const auto& row : rows.items()) check(row["there_user"].as_string() == "00000009", "empty destination user comes from inventory");
    save(h, "ps5:00000001", "PPSA00001");
    rows = sync::peer_rows(h, t, Json(), error);
    check(!error.empty() && rows.size() == 0, "duplicate save entries stop instead of selecting last");
}

void nas_tests() {
    Json h = overview(), summary = Json::object(), games = Json::array(), installed = Json::array();
    account(h, "00000001", "0x12"); account(h, "00000002", ""); account(h, "00000001", "0x12", "PS4");
    save(h, "ps4:00000001", "CUSA00001"); save(h, "ps5:00000002", "PPSA00001");
    for (const auto& platform : {"PS4", "PS5"}) {
        const std::string tid = std::string(platform) == "PS4" ? "CUSA00001" : "PPSA00001";
        Json game = Json::object(), copies = Json::array(), copy = Json::object(), item = Json::object();
        game.set("account", std::string(platform) == "PS4" ? "ps4:000000ff" : "ps5:000000ff");
        game.set("title_id", tid); game.set("title", tid);
        copy.set("place", "remote:test"); copy.set("owner", "0x12"); copy.set("complete", true);
        copy.set("save_mtime", 200); copy.set("bundle", tid + ".pbck"); copies.push(copy);
        game.set("copies", copies); games.push(game);
        item.set("title_id", tid); item.set("platform", platform); item.set("key", "save:" + tid); installed.push(item);
    }
    summary.set("games", games);
    std::string error;
    const Json rows = sync::nas_rows(h, summary, installed, "remote:test", error);
    check(error.empty() && rows.size() == 2, "NAS includes PS4 and empty PS5 destination without combining formats");
    for (const auto& row : rows.items()) {
        check(row["here_user"].as_string() == "00000001", "NAS does not treat zero/empty IDs as a shared identity");
        check(sync::backup_request(row, false)["account"].as_string() == "00000001", "NAS backups use raw local user");
        check(sync::transfer_users_valid(row, false), "NAS user is validated");
    }
    check(!sync::valid_user("ps5:00000001") && !sync::valid_user("") && !sync::valid_user("0000000z"), "malformed backup filters rejected");
    check(sync::normalized_account("0x00000000").empty() && sync::normalized_account("not-an-id").empty(), "unknown IDs are never shared identities");
    Json corrupt = h["accounts"], bad = corrupt[0]; bad.set("user_id", "0000000z"); corrupt.push(bad); h.set("accounts", corrupt);
    check(sync::nas_rows(h, summary, installed, "remote:test", error).size() == 0 && !error.empty(), "malformed NAS identity stops");
}
}  // namespace

int main() {
    peer_profile_tests(); empty_and_ps4_tests(); nas_tests();
    std::cout << "sync profile regression tests passed\n";
}
