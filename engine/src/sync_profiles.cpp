#include "sync_profiles.hpp"

#include <algorithm>
#include <cctype>
#include <map>
#include <set>
#include <vector>

namespace pbc::sync_profiles {

bool valid_user(const std::string& user) {
    return user.size() == 8 && user.find_first_not_of("0123456789abcdefABCDEF") == std::string::npos;
}

namespace {
std::string lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

struct Account {
    std::string key, user, id, platform;
};

std::map<std::string, Account> inventory(const Json& ov, std::string& error) {
    std::map<std::string, Account> out;
    std::set<std::string> users;
    if (!ov["accounts"].is_array() || !ov["entries"].is_array()) {
        error = "inventaire des comptes indisponible";
        return out;
    }
    for (const auto& a : ov["accounts"].items()) {
        if (!a["on_console"].as_bool()) continue;
        Account x{a["key"].as_string(), a["user_id"].as_string(), normalized_account(a["account_id"].as_string()), a["platform"].as_string()};
        const std::string prefix = x.platform == "PS5" ? "ps5:" : x.platform == "PS4" ? "ps4:" : "";
        if (prefix.empty()) continue;
        if (!valid_user(x.user) || lower(x.key) != prefix + lower(x.user) || out.count(x.key) ||
            !users.insert(prefix + lower(x.user)).second) {
            error = "compte invalide ou ambigu : rien n'a ete modifie";
            return {};
        }
        const std::string key = x.key;
        out.emplace(key, std::move(x));
    }
    return out;
}
}  // namespace

std::string normalized_account(std::string id) {
    if (id.rfind("0x", 0) == 0 || id.rfind("0X", 0) == 0) id.erase(0, 2);
    if (id.empty() || id.size() > 16 || id.find_first_not_of("0123456789abcdefABCDEF") != std::string::npos) return {};
    id = lower(std::move(id));
    const auto first = id.find_first_not_of('0');
    return first == std::string::npos ? std::string() : id.substr(first);
}

Json with_local_accounts(Json overview, const Json& accounts) {
    if (!accounts.is_array()) return overview;
    Json list = overview["accounts"].is_array() ? overview["accounts"] : Json::array();
    for (const auto& a : accounts.items()) {
        const std::string user = a["user_id"].as_string();
        if (!valid_user(user)) continue;
        for (const char* platform : {"PS4", "PS5"}) {
            const std::string key = std::string(std::string(platform) == "PS4" ? "ps4:" : "ps5:") + user;
            bool have = false;
            for (const auto& x : list.items()) if (x["on_console"].as_bool() && lower(x["key"].as_string()) == lower(key)) have = true;
            if (have) continue;
            Json x = Json::object();
            x.set("key", key); x.set("user_id", user); x.set("account_id", a["account_id"]);
            x.set("name", a["name"]); x.set("platform", platform); x.set("on_console", true);
            list.push(std::move(x));
        }
    }
    overview.set("accounts", std::move(list));
    return overview;
}

Json account_choices(const Json& overview) {
    Json out = Json::array();
    std::map<std::string, Json> choices;
    for (const auto& a : overview["accounts"].items()) {
        if (!a["on_console"].as_bool() || !valid_user(a["user_id"].as_string())) continue;
        const std::string platform = a["platform"].as_string();
        if (platform != "PS4" && platform != "PS5") continue;
        const std::string user = lower(a["user_id"].as_string());
        if (!choices.count(user) || platform == "PS5") choices[user] = a;
    }
    for (const auto& [user, a] : choices) {
        (void)user;
        Json x = Json::object();
        for (const char* k : {"key", "name", "user_id"}) x.set(k, a[k]);
        out.push(std::move(x));
    }
    return out;
}

Json peer_rows(const Json& here, const Json& there, const Json& prefs, std::string& error) {
    error.clear();
    const auto ha = inventory(here, error);
    if (!error.empty()) return Json::array();
    const auto ta = inventory(there, error);
    if (!error.empty()) return Json::array();
    const std::string hp = prefs["parties_here_account"].as_string(), tp = prefs["parties_there_account"].as_string();
    const bool explicit_pair = !hp.empty() || !tp.empty();
    if (explicit_pair && (hp.empty() || tp.empty() || !ha.count(hp) || !ta.count(tp))) {
        error = "selection de comptes invalide : choisissez les deux comptes";
        return Json::array();
    }
    struct Pair { Account h, t; };
    std::map<std::string, Pair> pairs;
    for (const char* platform : {"PS4", "PS5"}) {
        std::vector<Account> hs, ts;
        for (const auto& [key, a] : ha) {
            (void)key;
            if (a.platform == platform && (!explicit_pair || lower(a.user) == lower(ha.at(hp).user))) hs.push_back(a);
        }
        for (const auto& [key, a] : ta) {
            (void)key;
            if (a.platform == platform && (!explicit_pair || lower(a.user) == lower(ta.at(tp).user))) ts.push_back(a);
        }
        for (const auto& h : hs) {
            if (!explicit_pair && h.id.empty()) continue;
            std::vector<Account> matches;
            unsigned same_here = 0;
            for (const auto& a : hs) if (explicit_pair || a.id == h.id) ++same_here;
            for (const auto& t : ts) if (explicit_pair || t.id == h.id) matches.push_back(t);
            if (matches.size() > 1 || same_here > 1) {
                error = "plusieurs comptes correspondent : choisissez les deux comptes";
                return Json::array();
            }
            if (matches.size() == 1) pairs.emplace(std::string(platform) + "|" + h.key, Pair{h, matches.front()});
        }
    }
    std::map<std::string, Json> rows;
    auto take = [&](const Json& ov, const std::string& pair_key, const Pair& pair, bool is_here) {
        const Account& selected = is_here ? pair.h : pair.t;
        std::set<std::string> seen;
        for (const auto& e : ov["entries"].items()) {
            if (e["account"].as_string() != selected.key || !e["console"].is_object() || e["status"].as_string() == "system") continue;
            const std::string tid = e["title_id"].as_string();
            if (tid.empty() || !seen.insert(tid).second) { error = "partie invalide ou ambigue"; return; }
            Json& r = rows[pair_key + "|" + tid];
            if (!r.is_object()) {
                r = Json::object();
                r.set("title_id", tid); r.set("platform", selected.platform);
                r.set("here_account", pair.h.key); r.set("there_account", pair.t.key);
                r.set("here_user", pair.h.user); r.set("there_user", pair.t.user);
                r.set("here_at", 0); r.set("there_at", 0); r.set("here_play", -1); r.set("there_play", -1);
            }
            if (r["title"].as_string().empty()) r.set("title", e["title"]);
            r.set(is_here ? "here_at" : "there_at", e["console"]["mtime"]);
            r.set(is_here ? "here_play" : "there_play", e["console"]["progress"]["play_time_seconds"].as_int(-1));
            r.set(is_here ? "here_item" : "there_item", e["item"]);
        }
    };
    for (const auto& entry : pairs) {
        take(here, entry.first, entry.second, true); if (!error.empty()) return Json::array();
        take(there, entry.first, entry.second, false); if (!error.empty()) return Json::array();
    }
    Json out = Json::array();
    for (auto& [key, row] : rows) { (void)key; out.push(std::move(row)); }
    return out;
}

Json nas_rows(const Json& here, const Json& summary, const Json& installed, const std::string& nas, std::string& error) {
    error.clear();
    const auto accounts = inventory(here, error);
    if (!error.empty()) return Json::array();
    std::map<std::string, Account> owners;
    for (const auto& [key, a] : accounts) {
        (void)key;
        if (a.id.empty()) continue;
        if (!owners.emplace(a.platform + "|" + a.id, a).second) {
            error = "plusieurs comptes correspondent : choisissez les deux comptes";
            return Json::array();
        }
    }
    std::map<std::string, Json> rows;
    for (const auto& e : here["entries"].items()) {
        const auto found = accounts.find(e["account"].as_string());
        if (found == accounts.end() || found->second.id.empty() || !e["console"].is_object() || e["status"].as_string() == "system") continue;
        const Account& a = found->second;
        const std::string key = a.platform + "|" + a.id + "|" + e["title_id"].as_string();
        if (rows.count(key)) { error = "partie invalide ou ambigue"; return Json::array(); }
        Json row = Json::object();
        row.set("title_id", e["title_id"]); row.set("title", e["title"]); row.set("platform", a.platform);
        row.set("here_account", a.key); row.set("here_user", a.user); row.set("here_item", e["item"]);
        row.set("here_at", e["console"]["mtime"]); row.set("here_play", e["console"]["progress"]["play_time_seconds"].as_int(-1));
        row.set("there_at", 0); row.set("there_play", -1);
        rows.emplace(key, std::move(row));
    }
    for (const auto& g : summary["games"].items()) {
        const std::string tid = g["title_id"].as_string();
        const std::string platform = g["account"].as_string().rfind("ps4:", 0) == 0 ? "PS4" :
                                     g["account"].as_string().rfind("ps5:", 0) == 0 ? "PS5" : "";
        if (platform.empty() || tid.empty()) continue;
        for (const auto& c : g["copies"].items()) {
            if (c["place"].as_string() != nas || !c["complete"].as_bool(true)) continue;
            const auto owner = owners.find(platform + "|" + normalized_account(c["owner"].as_string()));
            const std::int64_t at = std::max(c["game_saved_at"].as_int(), c["save_mtime"].as_int());
            if (owner == owners.end() || at <= 0 || c["bundle"].as_string().empty()) continue;
            const std::string key = platform + "|" + owner->second.id + "|" + tid;
            if (!rows.count(key)) {
                for (const auto& it : installed.items()) {
                    if (it["title_id"].as_string() != tid || it["platform"].as_string() != platform) continue;
                    Json row = Json::object();
                    row.set("title_id", tid); row.set("title", it["title"].as_string().empty() ? g["title"] : it["title"]);
                    row.set("platform", platform); row.set("here_account", owner->second.key); row.set("here_user", owner->second.user);
                    row.set("here_item", it["key"]); row.set("here_at", 0); row.set("here_play", -1);
                    rows.emplace(key, std::move(row));
                    break;
                }
            }
            const auto row = rows.find(key);
            if (row != rows.end() && at > row->second["there_at"].as_int()) {
                row->second.set("there_at", at); row->second.set("there_play", c["play_time_seconds"].as_int(-1));
                row->second.set("there_bundle", c["bundle"]);
            }
        }
    }
    Json out = Json::array();
    for (auto& [key, row] : rows) { (void)key; out.push(std::move(row)); }
    return out;
}

Json backup_request(const Json& row, bool there, const std::string& place) {
    Json out = Json::object(), parts = Json::array();
    parts.push("save");
    out.set("type", "backup"); out.set("parts", parts); out.set("place", place);
    out.set("item", row[there ? "there_item" : "here_item"]);
    out.set("account", row[there ? "there_user" : "here_user"]);
    return out;
}

Json send_request(const Json& row, const std::string& place, bool from_here) {
    Json out = Json::object();
    out.set("place", place); out.set("item", row[from_here ? "here_item" : "there_item"]);
    out.set("account", row[from_here ? "here_user" : "there_user"]);
    out.set("user_id", row[from_here ? "there_user" : "here_user"]);
    return out;
}

bool transfer_users_valid(const Json& row, bool peer) {
    return valid_user(row["here_user"].as_string()) && (!peer || valid_user(row["there_user"].as_string()));
}

}  // namespace pbc::sync_profiles
