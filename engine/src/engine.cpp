#include "update/autostart.hpp"
#include "core/ours.hpp"
#include "engine.hpp"
#include "sync_profiles.hpp"
#include <mutex>
#include <memory>
#include <deque>
#include "core/listener.hpp"
#include "store/peer.hpp"
#include "core/memory.hpp"
#include "store/smb.hpp"
#include "store/cloud.hpp"
#include "store/drives.hpp"
#include "store/s3.hpp"
#include "store/webdav.hpp"
#include "store/sftp.hpp"

#include <algorithm>
#include <strings.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <poll.h>
#include <fcntl.h>
#include <cerrno>
#include <arpa/inet.h>
#include <cctype>
#include <chrono>
#include <ctime>
#include <map>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <set>
#include <functional>
#include <thread>
#include <sys/stat.h>
#include <unistd.h>

#include "accounts/accounts.hpp"
#include "accounts/activation.hpp"
#include "backup/backup.hpp"
#include "backup/full.hpp"
#include "saves/garlic_core.h"
#include "core/appdb.hpp"
#include "core/http_client.hpp"
#include "core/image.hpp"
#include "core/titles.hpp"
#include "core/zip.hpp"
#include "core/notify.hpp"
#include "core/power.hpp"
#include "files/files.hpp"
#include "http/web_assets.hpp"
#include "saves/console_saves.hpp"
#include "saves/inspect.hpp"
#include "saves/restore.hpp"
#include "saves/switch_import.hpp"
#include "core/fs.hpp"
#include "core/perms.hpp"
#include "core/util.hpp"
#include "places/places.hpp"
#include "images/identify.hpp"
#include "images/images.hpp"
#include "images/kraken_bridge.h"
#include "images/pkg_install.hpp"
#include "scan/recognizers/title_dir.hpp"
#include "native_sync/legacy_handoff.hpp"

#if defined(PBCK_PS5)
extern "C" int sceSystemServiceParamGetString(int param_id, char* buf, std::size_t size);  // 6 : nom de la console
#endif
namespace pbc {

// Diagnostic : dernière opération longue commencée (scan, disques, liaison…) et depuis quand. Lue par l'état du
// moteur et par la sentinelle quand le verrou principal reste bloqué (accès disque coincé…).
std::atomic<const char*> g_engine_op{"idle"};
std::atomic<std::int64_t> g_engine_op_since{0};
namespace {
std::mutex g_slow_mu;
struct SlowLock { std::string where; std::int64_t ms = 0, at = 0; };
std::vector<SlowLock> g_slow;  // les 10 dernières
}  // namespace

// 2/12 : les écrans de départ connus (welcome, sister, phone ; essentials:<appli>), rien d'autre dans les réglages.
static bool first_screen_id(const std::string& id) {
    return id == "welcome" || id == "sister" || id == "phone" || id == std::string("essentials:") + kBackupCenterTid || id == std::string("essentials:") + kPs5CenterTid;
}

void note_slow_lock(const char* file, int line, std::int64_t ms) {
    const char* base = std::strrchr(file, '/');
    const std::string where = std::string(base ? base + 1 : file) + ":" + std::to_string(line);
    log("verrou principal tenu %lld ms : %s", static_cast<long long>(ms), where.c_str());
    std::lock_guard<std::mutex> l(g_slow_mu);
    g_slow.push_back({where, ms, now_unix()});
    if (g_slow.size() > 10) g_slow.erase(g_slow.begin());
}

Json slow_locks_json() {
    std::lock_guard<std::mutex> l(g_slow_mu);
    Json a = Json::array();
    for (const auto& s : g_slow) { Json j = Json::object(); j.set("where", s.where); j.set("ms", s.ms); j.set("at", s.at); a.push(j); }
    return a;
}

struct OpMark {
    const char* prev;
    std::int64_t prev_since;
    const char* name;
    std::uint64_t peak0;
    explicit OpMark(const char* n) : prev(g_engine_op.load()), prev_since(g_engine_op_since.load()), name(n), peak0(memory::peak_inuse()) { g_engine_op = n; g_engine_op_since = now_unix(); }
    ~OpMark() { memory::note_peak(name, peak0); g_engine_op = prev; g_engine_op_since = prev_since; }
};

Json Settings::to_json() const {
    Json j = Json::object();
    j.set("default_place", default_place);
    j.set("send_place", send_place);
    j.set("ask_where", ask_where);
    j.set("transfers_expert", transfers_expert);
    j.set("custom_folder", custom_folder);
    j.set("update_source", update_source);
    j.set("update_auto_check", update_auto_check);
    j.set("update_auto_install", update_auto_install);
    j.set("center_start_tab", center_start_tab);
    j.set("center_show_offline", center_show_offline);
    j.set("center_covers", center_covers);
    j.set("center_compact", center_compact);
    j.set("center_games_list", center_games_list);
    j.set("center_refresh", static_cast<std::int64_t>(center_refresh));
    j.set("center_task_toast", center_task_toast);
    j.set("center_showcase", static_cast<std::int64_t>(center_showcase));
    j.set("center_play_q", static_cast<std::int64_t>(center_play_q));
    j.set("center_ingame_alerts", center_ingame_alerts);
    j.set("center_ingame_heat", static_cast<std::int64_t>(center_ingame_heat));
    j.set("center_ingame_fan", center_ingame_fan);
    j.set("center_ingame_minutes", static_cast<std::int64_t>(center_ingame_minutes));
    j.set("suite_suggest_off", suite_suggest_off);
    j.set("update_channel", update_channel);
    j.set("covers_online", covers_online);
    j.set("tv_seen_version", tv_seen_version);
    j.set("theme", theme);
    j.set("sound_ui", sound_ui);
    j.set("music", music);
    j.set("volume", static_cast<std::int64_t>(volume));
    j.set("language", language);
    j.set("system_language", system_language);
    Json ig = Json::array();
    for (const auto& t : ignored) ig.push(t);
    j.set("ignored", ig);
    Json ma = Json::array();
    for (const auto& t : my_accounts) ma.push(t);
    j.set("my_accounts", ma);
    Json an = Json::object();
    for (const auto& [k, v] : account_names) an.set(k, v);
    j.set("account_names", an);
    j.set("wan_enabled", wan_enabled);
    j.set("wan_port", static_cast<std::int64_t>(wan_port));
    j.set("wan_public_host", wan_public_host);
    j.set("wan_upnp", wan_upnp);
    j.set("bt_proto", bt_proto);
    j.set("bt_port_from", static_cast<std::int64_t>(bt_port_from));
    j.set("bt_port_to", static_cast<std::int64_t>(bt_port_to));
    j.set("bt_incoming", bt_incoming);
    j.set("bt_accept_in", bt_accept_in);
    j.set("bt_upnp", bt_upnp);
    j.set("bt_dht", bt_dht);
    j.set("bt_rate_max", static_cast<std::int64_t>(bt_rate_max));
    j.set("bt_rate_game", static_cast<std::int64_t>(bt_rate_game));
    j.set("bt_upload_max", static_cast<std::int64_t>(bt_upload_max));
    j.set("bt_active", static_cast<std::int64_t>(bt_active));
    j.set("bt_connections", static_cast<std::int64_t>(bt_connections));
    j.set("bt_seed_ratio", static_cast<std::int64_t>(bt_seed_ratio));
    j.set("bt_seed_hours", static_cast<std::int64_t>(bt_seed_hours));
    j.set("bt_prealloc", bt_prealloc);
    j.set("bt_space_check", bt_space_check);
    j.set("bt_night", bt_night);
    j.set("bt_night_from", static_cast<std::int64_t>(bt_night_from));
    j.set("bt_night_to", static_cast<std::int64_t>(bt_night_to));
    j.set("bt_done_copy", bt_done_copy);
    j.set("bt_done_move", bt_done_move);
    j.set("bt_watch", bt_watch);
    j.set("bt_encrypt", bt_encrypt);
    {
        Json bl = Json::array();
        for (const auto& e : bt_blocklist) bl.push(e);
        j.set("bt_blocklist", bl);
    }
    j.set("dl_place", dl_place);
    j.set("pkg_mount", pkg_mount);
    j.set("img_mount", img_mount);
    Json la = Json::array();
    for (const auto& id : launchers) la.push(id);
    j.set("launchers", la);
    Json ack = Json::object();
    for (const auto& [card, keys] : home_ack) { Json a = Json::array(); for (const auto& k : keys) a.push(k); ack.set(card, a); }
    j.set("home_ack", ack);
    j.set("center_console_names", center_console_names);
    j.set("center_console_groups", center_console_groups);
    j.set("center_welcome_seen", center_welcome_seen);
    j.set("center_seen_version", center_seen_version);
    j.set("first_screen", first_screen);
    Json fs1 = Json::array();
    for (const auto& id : first_seen) fs1.push(id);
    j.set("first_seen", fs1);
    return j;
}
// Lot 77 : les options de PS5 Center › Paramètres n'acceptent que leurs valeurs (une autre est refusée par
// /api/v2/settings). Les autres clés (center_console_names, center_console_groups…) ne sont pas concernées : vrai.
bool Settings::center_valid(const std::string& key, const Json& v) {
    if (key == "center_start_tab") return v.is_string() && (v.as_string() == "consoles" || v.as_string() == "games");
    if (key == "center_seen_version")  // un numéro de version (« 0.5.8 », « 1.0.0-beta1 »), vide permis
        return v.is_string() && v.as_string().size() <= 24 && v.as_string().find_first_not_of("0123456789.abcdefghijklmnopqrstuvwxyz-") == std::string::npos;
    if (key == "center_refresh") return v.is_number() && (v.as_int() == 15 || v.as_int() == 60);
    if (key == "center_showcase") return v.is_number() && (v.as_int() == 0 || v.as_int() == 3 || v.as_int() == 10);
    if (key == "center_play_q") return v.is_number() && (v.as_int() == 1080 || v.as_int() == 720 || v.as_int() == 540);
    if (key == "center_ingame_heat") return v.is_number() && (v.as_int() == 0 || v.as_int() == 80 || v.as_int() == 85 || v.as_int() == 90);
    if (key == "center_ingame_minutes") return v.is_number() && (v.as_int() == 0 || v.as_int() == 60 || v.as_int() == 90 || v.as_int() == 120 || v.as_int() == 180);
    if (key == "center_ingame_alerts" || key == "center_ingame_fan") return v.as_bool(true) == v.as_bool(false);
    if (key == "center_show_offline" || key == "center_covers" || key == "center_compact" || key == "center_games_list" || key == "center_task_toast" || key == "suite_suggest_off")
        return v.as_bool(true) == v.as_bool(false);  // vrai ou faux, pas autre chose
    return true;
}

Settings Settings::from_json(const Json& j) {
    Settings s;
    if (!j["default_place"].as_string().empty()) s.default_place = j["default_place"].as_string();
    s.send_place = j["send_place"].as_string();
    s.ask_where = j["ask_where"].as_bool(true);
    s.transfers_expert = j["transfers_expert"].as_bool(false);
    s.custom_folder = j["custom_folder"].as_string();
    s.update_source = j["update_source"].as_string();
    s.update_auto_check = j["update_auto_check"].as_bool(true);
    s.update_auto_install = j["update_auto_install"].as_bool(false);
    if (center_valid("center_start_tab", j["center_start_tab"])) s.center_start_tab = j["center_start_tab"].as_string();
    s.center_show_offline = j["center_show_offline"].as_bool(true);
    s.center_covers = j["center_covers"].as_bool(true);
    s.center_compact = j["center_compact"].as_bool(false);
    s.center_games_list = j["center_games_list"].as_bool(false);
    if (center_valid("center_refresh", j["center_refresh"])) s.center_refresh = static_cast<int>(j["center_refresh"].as_int());
    s.center_task_toast = j["center_task_toast"].as_bool(true);
    if (center_valid("center_showcase", j["center_showcase"])) s.center_showcase = static_cast<int>(j["center_showcase"].as_int());
    if (center_valid("center_play_q", j["center_play_q"])) s.center_play_q = static_cast<int>(j["center_play_q"].as_int());
    s.center_ingame_alerts = j["center_ingame_alerts"].as_bool(false);
    if (center_valid("center_ingame_heat", j["center_ingame_heat"])) s.center_ingame_heat = static_cast<int>(j["center_ingame_heat"].as_int());
    s.center_ingame_fan = j["center_ingame_fan"].as_bool(true);
    if (center_valid("center_ingame_minutes", j["center_ingame_minutes"])) s.center_ingame_minutes = static_cast<int>(j["center_ingame_minutes"].as_int());
    s.suite_suggest_off = j["suite_suggest_off"].as_bool(false);
    s.update_channel = j["update_channel"].as_string() == "beta" ? "beta" : "stable";
    s.covers_online = j["covers_online"].as_bool(true);
    s.tv_seen_version = j["tv_seen_version"].as_string();
    // Identifiant court en minuscules ; la télé et le web retombent sur « nuit » s'ils ne le connaissent pas.
    const std::string th = j["theme"].as_string();
    if (!th.empty() && th.size() <= 32 && th.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789-") == std::string::npos) s.theme = th;
    s.sound_ui = j["sound_ui"].as_bool(true);
    s.music = j["music"].as_bool(false);
    s.volume = static_cast<int>(std::clamp<std::int64_t>(j["volume"].as_int(70), 0, 100));
    if (const std::string& l = j["language"].as_string(); !l.empty() && l.size() <= 16) s.language = l;
    if (const std::string& l = j["system_language"].as_string(); l.size() <= 16) s.system_language = l;
    for (const auto& t : j["ignored"].items())  // numéros de jeux ou clés d'éléments (applis, homebrews, ROM) : identifiants seulement
        if (const std::string& id = t.as_string(); !id.empty() && id.size() <= 512) s.ignored.push_back(id);
    for (const auto& t : j["my_accounts"].items()) {  // identifiants hexadécimaux (16 chiffres), sans « 0x »
        std::string id = t.as_string();
        if (id.rfind("0x", 0) == 0 || id.rfind("0X", 0) == 0) id = id.substr(2);
        if (!id.empty() && id.size() <= 16 && id.find_first_not_of("0123456789abcdefABCDEF") == std::string::npos) s.my_accounts.push_back(id);
    }
    for (const auto& [k, v] : j["account_names"].members())
        if (k.size() <= 16 && v.is_string() && !v.as_string().empty() && v.as_string().size() <= 64) s.account_names[k] = v.as_string();
    s.wan_enabled = j["wan_enabled"].as_bool(false);
    s.wan_upnp = j["wan_upnp"].as_bool(true);
    s.wan_port = static_cast<int>(std::clamp<std::int64_t>(j["wan_port"].as_int(52373), 1024, 65535));
    if (const std::string& h = j["wan_public_host"].as_string(); h.size() <= 120 && h.find_first_of(" /:@") == std::string::npos) s.wan_public_host = h;
    if (const std::string& p = j["bt_proto"].as_string(); p == "both" || p == "tcp" || p == "udp") s.bt_proto = p;
    s.bt_port_from = static_cast<int>(std::clamp<std::int64_t>(j["bt_port_from"].as_int(6891), 1024, 65535));
    s.bt_port_to = static_cast<int>(std::clamp<std::int64_t>(j["bt_port_to"].as_int(s.bt_port_from + 8), s.bt_port_from, std::min<std::int64_t>(65535, s.bt_port_from + 1000)));
    // Jamais sur nos ports à nous (52370 web et liaison, 52371 découverte, 52373 PS5 à distance, et celui choisi pour elle) :
    // une plage qui en touche un revient à la plage par défaut.
    auto hits = [&](int port) { return port >= s.bt_port_from && port <= s.bt_port_to; };
    if (hits(52370) || hits(52371) || hits(52372) || hits(52373) || hits(s.wan_port)) { s.bt_port_from = 6891; s.bt_port_to = 6899; }
    s.bt_incoming = j["bt_incoming"].as_bool(false);
    s.bt_accept_in = j["bt_accept_in"].as_bool(true);
    s.bt_upnp = j["bt_upnp"].as_bool(false);
    s.bt_dht = j["bt_dht"].as_bool(true);
    s.bt_rate_max = static_cast<int>(std::clamp<std::int64_t>(j["bt_rate_max"].as_int(0), 0, 1000000));
    s.bt_rate_game = static_cast<int>(std::clamp<std::int64_t>(j["bt_rate_game"].as_int(2048), 0, 1000000));
    s.bt_upload_max = static_cast<int>(std::clamp<std::int64_t>(j["bt_upload_max"].as_int(1024), 0, 1000000));
    s.bt_active = static_cast<int>(std::clamp<std::int64_t>(j["bt_active"].as_int(3), 1, 20));
    s.bt_connections = static_cast<int>(std::clamp<std::int64_t>(j["bt_connections"].as_int(200), 20, 1000));
    s.bt_seed_ratio = static_cast<int>(std::clamp<std::int64_t>(j["bt_seed_ratio"].as_int(0), 0, 10000));
    s.bt_seed_hours = static_cast<int>(std::clamp<std::int64_t>(j["bt_seed_hours"].as_int(0), 0, 24 * 365));
    s.bt_prealloc = j["bt_prealloc"].as_bool(false);
    s.bt_space_check = j["bt_space_check"].as_bool(true);
    s.bt_night = j["bt_night"].as_bool(false);
    s.bt_night_from = static_cast<int>(std::clamp<std::int64_t>(j["bt_night_from"].as_int(1), 0, 23));
    s.bt_night_to = static_cast<int>(std::clamp<std::int64_t>(j["bt_night_to"].as_int(7), 0, 23));
    if (const std::string& d = j["bt_done_copy"].as_string(); d.size() <= 200) s.bt_done_copy = d;
    if (const std::string& d = j["bt_done_move"].as_string(); d.size() <= 200) s.bt_done_move = d;
    if (const std::string& d = j["bt_watch"].as_string(); d.size() <= 200) s.bt_watch = d;
    if (const std::string& m = j["bt_encrypt"].as_string(); m == "prefer" || m == "force" || m == "off") s.bt_encrypt = m;
    if (j.has("bt_blocklist") && j["bt_blocklist"].is_array()) {
        s.bt_blocklist.clear();
        for (const auto& e : j["bt_blocklist"].items()) {
            std::string err;
            const std::string v = e.as_string();
            if (v.size() <= 40 && s.bt_blocklist.size() < 200 && bt::Session::valid_block(v, err)) s.bt_blocklist.push_back(v);
        }
    }
    if (const std::string& d = j["dl_place"].as_string(); d.size() <= 200) s.dl_place = d;
    if (const std::string& m = j["pkg_mount"].as_string(); m == "theirs" || m == "ours") s.pkg_mount = m;
    if (j["img_mount"].as_string() == "theirs") s.img_mount = "theirs";  // sinon « auto » (on n'arrête jamais le sien)
    if (j.has("launchers") && j["launchers"].is_array()) s.launchers = autostart::clean_order(j["launchers"]);
    {   // PS5 Center : 64 consoles au plus, nom de 40 caractères au plus, couleur parmi celles de l'appli.
        static const char* colors[] = {"violet", "blue", "green", "orange", "pink", "grey", ""};
        Json names = Json::object();
        int n = 0;
        for (const auto& [id, v] : j["center_console_names"].members()) {
            if (id.empty() || id.size() > 64 || !v.is_object() || ++n > 64) continue;
            const std::string name = v["name"].as_string(), color = v["color"].as_string();
            bool ok_color = false;
            for (const char* c : colors) if (color == c) ok_color = true;
            if (name.size() > 40 || !ok_color || (name.empty() && color.empty())) continue;
            Json x = Json::object();
            x.set("name", name);
            x.set("color", color);
            names.set(id, x);
        }
        s.center_console_names = names;
    }
    {   // Groupes : 16 au plus (nom de 1 à 24 caractères, id de 1 à 16), 64 consoles ; ce qui ne va pas est écarté.
        const Json& g = j["center_console_groups"];
        Json groups = Json::array(), members = Json::object(), out = Json::object();
        std::vector<std::string> ids;
        for (const auto& x : g["groups"].items()) {
            const std::string id = x["id"].as_string(), name = x["name"].as_string();
            if (id.empty() || id.size() > 16 || name.empty() || name.size() > 24 || ids.size() >= 16 || std::find(ids.begin(), ids.end(), id) != ids.end()) continue;
            ids.push_back(id);
            Json y = Json::object();
            y.set("id", id);
            y.set("name", name);
            groups.push(y);
        }
        int n = 0;
        for (const auto& [console, gid] : g["members"].members()) {
            if (console.empty() || console.size() > 64 || ++n > 64 || std::find(ids.begin(), ids.end(), gid.as_string()) == ids.end()) continue;
            members.set(console, gid.as_string());
        }
        out.set("groups", groups);
        out.set("members", members);
        s.center_console_groups = out;
    }
    s.center_welcome_seen = j["center_welcome_seen"].as_bool(false);
    if (center_valid("center_seen_version", j["center_seen_version"])) s.center_seen_version = j["center_seen_version"].as_string();
    s.first_screen = j["first_screen"].as_bool(false);  // absent : un moteur d'avant (mise à jour), jamais l'écran de départ
    for (const auto& x : j["first_seen"].items())
        if (x.is_string() && first_screen_id(x.as_string()) && s.first_seen.size() < 8 && std::find(s.first_seen.begin(), s.first_seen.end(), x.as_string()) == s.first_seen.end())
            s.first_seen.push_back(x.as_string());
    for (const auto& [card, keys] : j["home_ack"].members()) {  // quelques cartes, quelques centaines de lignes au plus
        if (card.empty() || card.size() > 32 || !keys.is_array() || s.home_ack.size() >= 16) continue;
        auto& v = s.home_ack[card];
        for (const auto& k : keys.items()) if (k.is_string() && !k.as_string().empty() && k.as_string().size() <= 200 && v.size() < 500) v.push_back(k.as_string());
        if (v.empty()) s.home_ack.erase(card);
    }
    return s;
}

Engine::Engine(std::string state_dir, std::string app_dir) : dir_(std::move(state_dir)) {
    app_dir_ = app_dir;
    // Dès la construction : le service HTTP ouvre avant start(), et /status ne doit jamais montrer 0 puis une autre date
    // (l'appli croirait à un nouveau moteur, et deux lectures ne se disputent pas la valeur).
    started_at_ = now_unix();
    titles::set_app_dir(app_dir);
    {   // Chaque appli a sa mise à jour, attachée à SON dossier (jamais Backup Center dans celui de PS5 Center).
        const std::string base(fs::dirname(app_dir));
        const std::string bc_dir = fs::basename(app_dir) == kPs5CenterTid ? fs::join(base, kBackupCenterTid) : app_dir;
        const std::string pc_dir = fs::join(base, kPs5CenterTid);
        std::string text, pc_version;
        Json v;
        if (fs::read(fs::host(fs::join(pc_dir, "version.json")), text, 65536) && Json::parse(text, v)) pc_version = v["version"].as_string();
        updater_ = std::make_unique<Updater>(dir_, bc_dir, engine_version);
        fs::mkdirs(fs::host(fs::join(dir_, "center")));
        center_updater_ = std::make_unique<Updater>(fs::join(dir_, "center"), pc_dir, pc_version.empty() ? std::string("0.0.0") : pc_version);
        center_updater_->set_product("center");
    }
    fetcher_ = std::make_unique<covers::Fetcher>(dir_);
    remotes_ = std::make_unique<store::Remotes>(fs::host(fs::join(dir_, "remotes.json")));
    store::set_share_cache(fs::host(fs::join(dir_, "share-cache")));  // archives des dossiers Dropbox partagés
    store::set_kept_dir(fs::host(fs::join(dir_, "upload-sessions")));  // envois vers le nuage arrêtés : sessions gardées pour la reprise
    plans_ = std::make_unique<plans::Store>(fs::host(fs::join(dir_, "plans.json")));
    notices_start();  // journal des notifications (aucune lecture avant la première)
    playtime_ = std::make_unique<progress::Tracker>(fs::host(fs::join(dir_, "playtime.json")));
    identities_ = std::make_unique<accounts::Identities>(fs::host(fs::join(dir_, "identities.json")));
    queue_ = std::make_unique<tasks::Queue>(fs::host(fs::join(dir_, "tasks")));
    auto title = std::make_unique<scan::TitleDirRecognizer>();
    titles_ = title.get();
    scanner_.add(std::move(title));
    auto roms = std::make_unique<scan::RomRecognizer>(catalog_);
    roms_ = roms.get();
    scanner_.add(std::move(roms));
}

Engine::~Engine() { notify::set_filter(nullptr); stop(); store::cloud::set_rotation_hook(nullptr); }

bool Engine::start() {
    {   // Démarrage : fichier des chargeurs pour l'appli ; copie chez Payload Manager à jour si l'option est active.
        Settings s0;
        { MuGuard l(mu_, __FILE__, __LINE__); s0 = settings_; }
        autostart::write_launchers_file(dir_, s0.launchers);
        autostart::refresh_pldmgr_copy(app_dir_);
    }
    // Sauvegardes restées montées par une exécution précédente (plantage, arrêt brutal) : démontées tout de suite.
    gc_startup_cleanup();
    // Sentinelle : si le verrou principal reste pris plus de 10 s, le journal dit depuis quand et dans quelle opération
    // (sans rien bloquer elle-même). Sert à diagnostiquer un accès disque coincé.
    std::thread([this] {
        int stuck = 0;
        while (!quit_) {
            ::sleep(5);
            if (mu_.try_lock()) { mu_.unlock(); stuck = 0; continue; }
            if (++stuck >= 2) log("sentinelle : verrou principal pris depuis ~%d s, opération : %s (depuis %lld s)", stuck * 5, g_engine_op.load(),
                                  static_cast<long long>(now_unix() - g_engine_op_since.load()));
        }
    }).detach();
    vault_recover();
    instance_ = random_id(4);
    if (!fs::mkdirs(fs::host(dir_))) { log("engine state dir unavailable dir=%s errno=%d uid=%d", dir_.c_str(), fs::last_error(), static_cast<int>(::getuid())); return false; }
    // Dossiers de travail d'une comparaison coupée en route (arrêt, redémarrage) : rien à garder, on vide.
    fs::remove_tree(fs::host(fs::join(dir_, "inspect")));
    // Jeton d'accès de l'API (l'app et les appareils appairés le reçoivent).
    std::string text;
    if (fs::read(fs::host(fs::join(dir_, "token")), text, 256) && text.size() >= 32) token_ = text.substr(0, 32);
    else { token_ = random_id(16); fs::write_atomic(fs::host(fs::join(dir_, "token")), token_); }
    Json j;
    if (fs::read(fs::host(fs::join(dir_, "settings.json")), text) && Json::parse(text, j)) settings_ = Settings::from_json(j);
    // Nom de la console (celui des Réglages de la PS5, montré par Remote Play) : lu une fois, ici, sur le fil principal.
#if defined(PBCK_PS5)
    {
        char nm[72] = {0};
        if (sceSystemServiceParamGetString(6, nm, sizeof nm) == 0 && nm[0]) { std::lock_guard<std::mutex> l(console_name_mu_); console_name_ = nm; console_name_system_ = true; }
    }
#else
    if (const char* n = std::getenv("PBC_CONSOLE_NAME")) { std::lock_guard<std::mutex> l(console_name_mu_); console_name_ = n; console_name_system_ = true; }  // banc de test
#endif
    vault_init();  // coffre : identité remise à la demande (avant la liaison), clé du coffre s'il existe
    // Liaison entre consoles : identifiant stable, annonce sur le réseau local, pairs jumelés.
    if (fs::read(fs::host(fs::join(dir_, "link-id")), text, 64) && text.size() >= 16) link_id_ = text.substr(0, 16);
    else { link_id_ = random_id(8); fs::write_atomic(fs::host(fs::join(dir_, "link-id")), link_id_); }
    {
        link::Self self;
        self.app = "PS5 Backup Center";
        self.version = engine_version;
        self.installed = [this] { return updater_ ? updater_->installed_version() : std::string(); };
        self.instance = link_id_;
        self.port = http_port_;
        self.caps = Json::array();
        for (const char* c : {"backups", "saves", "games", "tasks", "full_restore"}) self.caps.push(c);
        // Nom de la console : noté par la boucle de relevé (qui lit déjà les comptes) ; jamais d'appel aux services
        // système des comptes depuis le fil de l'annonce (ils ne sont pas faits pour être appelés en parallèle).
        self.name = [this] { return console_name(); };
        self.mint_token = [this](const std::string& peer) { return issue_device_token(peer + " (console jumelée)"); };
        self.issued_tokens = [this] {  // seulement ceux délivrés à d'autres consoles (jamais ceux des navigateurs)
            std::vector<std::string> t;
            MuGuard l(mu_, __FILE__, __LINE__);
            for (const auto& d : devices_.items()) if (d["console"].as_bool() && !d["token"].as_string().empty()) t.push_back(d["token"].as_string());
            return t;
        };
        const char* lp = std::getenv("PBC_LINK_PORT");  // tests : un autre port pour ne pas gêner une vraie console
        link_ = std::make_shared<link::Link>(dir_, std::move(self), lp ? static_cast<std::uint16_t>(std::atoi(lp)) : link::kDiscoveryPort);
        link_->start();
    }
    if (fs::read(fs::host(fs::join(dir_, "settings.json")), text) && Json::parse(text, j)) {  // liaison par Internet, si activée
        const Settings s0 = Settings::from_json(j);
        link_->wan_configure(s0.wan_enabled, static_cast<std::uint16_t>(s0.wan_port), s0.wan_public_host, s0.wan_upnp);
    }
    {   // BitTorrent : la session reprend les torrents connus (données de reprise dans <état>/bt).
        bt_ = std::make_unique<bt::Session>();
        bt_->on_done = [this](const std::string& name, const std::string& dir) { bt_after(name, dir); };
        if (bt_->available()) { std::string berr; if (!bt_->start(bt_config(settings_), berr)) log("bt: pas démarré : %s", berr.c_str()); }
    }
    if (fs::read(fs::host(fs::join(dir_, "devices.json")), text) && Json::parse(text, j) && j.is_array()) devices_ = j;
    {   // Nouveau code à chaque démarrage ; les appareils déjà appairés le restent.
        const std::string r = random_id(4);
        unsigned v = static_cast<unsigned>(std::strtoul(r.c_str(), nullptr, 16)) % 1000000u;
        char b[8];
        std::snprintf(b, sizeof b, "%06u", v);
        pair_code_ = b;
        fs::write_atomic(fs::host(fs::join(dir_, "pair-code")), pair_code_ + "\n");
    }
    load_items();
    places_ = places::detect();
    catalog_.load(fs::host(fs::join(dir_, "emulators.json")));
    catalog_.load_manual(fs::host(fs::join(dir_, "emulator-settings.json")));
    scanner_.load_cache(fs::host(fs::join(dir_, "scan-cache.json")));
    // Après une restauration de sauvegarde, la console a changé : on relit l'inventaire.
    remotes_->load();
    store::cloud::set_rotation_hook([this](const std::string& o, const std::string& n) { remotes_->rotate_secret(o, n); });
    plans_->load();
    plans_->refresh_next(now_unix(), utc_offset());
    queue_->open_place = [this](const std::string& id, std::string& err) { return open_files_place(id, err); };
    queue_->folder_mu = [this](const std::string& place) { return &folder_write_mu(place); };  // 3.2.66
    queue_->open_remote = [this](const std::string& id, std::string& err) -> std::unique_ptr<store::Store> {
        std::string inst, place;
        if (store::parse_peer_id(id, inst, place)) {  // une autre PS5 jumelée
            if (!link_) { err = "liaison indisponible"; return nullptr; }
            return store::peer(*link_, inst, place, "PS5 " + inst);
        }
        return remotes_->open(id, err);
    };
    queue_->download_limit_kbps = [this] { return dl_rate_kbps(settings()); };  // Paramètres › Réseau : maximum, la nuit, pendant une partie
    queue_->admit = [this](const tasks::Task& task, std::string& error) { return legacy_task_admitted(task, error); };
    queue_->on_finished = [this](const tasks::Task& t) {
        if (!t.request["remote"].as_string().empty()) { std::lock_guard<std::mutex> l(remote_index_mu_); remote_index_.erase(t.request["remote"].as_string()); }
        if (t.type == tasks::Type::import_switch && !t.request["check_only"].as_bool()) request_scan();
        // Rétention : garder les N dernières versions de cet élément sur ce disque (les versions protégées restent).
        // Rétention « garder N » d'un plan : sur le disque de la console comme sur le NAS et le nuage (règle 3).
        if (t.type == tasks::Type::backup && t.state == tasks::State::done && t.request["keep"].as_int() > 0 &&
            !native_archive_protected(t.request["remote"].as_string())) {
            const std::string place = !t.request["remote"].as_string().empty() ? t.request["remote"].as_string() : t.request["disk_id"].as_string();
            if (!place.empty() && place.rfind("peer:", 0) != 0)
            {
                // Parties réellement copiées (celles de la demande, sinon toutes celles de l'élément) : le genre de la copie.
                Json ps = Json::array();
                std::set<std::string> seen;
                for (const auto& c : t.request["item"]["components"].items()) {
                    const std::string part = c["part"].as_string();
                    bool w = !t.request["parts"].is_array() || t.request["parts"].size() == 0;
                    for (const auto& x : t.request["parts"].items()) if (x.as_string() == part) w = true;
                    if (w && seen.insert(part).second) ps.push(part);
                }
                apply_retention_at(place, t.request["item"]["key"].as_string(), static_cast<int>(t.request["keep"].as_int()), ps, t.request["item"]["title_id"].as_string());
            }
        }
        // Sauvegarde complète terminée : le bilan en notification (« si votre SSD est perdu… »), lu dans son manifeste.
        if (t.type == tasks::Type::backup && t.state == tasks::State::done && t.request["item"]["key"].as_string() == "system:full-backup") {
            const std::int64_t noted = full_last_note(t);  // « vérifiée » : faux jusqu'au bilan, lu juste en dessous
            const std::string place = !t.request["remote"].as_string().empty() ? t.request["remote"].as_string() : t.request["disk_id"].as_string();
            const std::string bundle = t.bundle.substr(t.bundle.rfind('/') + 1);
            std::thread([this, place, bundle, noted] {
                std::string err;
                const Json rep = full_report(place, bundle, err);
                if (!err.empty()) return;  // bilan illisible : « vérifiée » reste faux
                if (noted) full_last_verified(noted, rep["verified"].as_bool());
                full_write_report(place, bundle, rep);
                const int lost = static_cast<int>(rep["lost_games"].size());
                const std::string detail = lost ? ui_text("Si votre SSD est perdu : %s jeu(x) seulement sur l'interne. Tâches › Détails › Voir le bilan", std::to_string(lost))
                                                : ui_text("Si votre SSD est perdu, tout revient. Tâches › Détails › Voir le bilan");
                if (rep["verified"].as_bool()) notify::send(ui_text("Sauvegarde complète vérifiée"), detail);
                else notify::send_urgent(ui_text("Sauvegarde complète incomplète"), detail);  // alerte grave : passe le silencieux (règle « alertes graves »)
            }).detach();
        }
        ++revision_;
        if (t.state == tasks::State::done && (t.type == tasks::Type::backup || t.type == tasks::Type::restore_save || t.type == tasks::Type::inspect_save))
            notify_peers_later();
        if (t.type == tasks::Type::restore_save && !t.request["check_only"].as_bool()) {
            if (t.state == tasks::State::done) {
                const std::string tid = t.request["title_id"].as_string();
                Restored r;
                r.at = now_unix();
                r.place = !t.request["remote"].as_string().empty() ? t.request["remote"].as_string() : t.request["place"].as_string();
                r.bundle = std::string(fs::basename(t.request["bundle"].as_string()));
                restored_note(std::string(tid.rfind("CUSA", 0) == 0 ? "ps4:" : "ps5:") + t.request["user_id"].as_string() + "|" + tid, r);
            }
            request_scan();
        }
    };
    summary_memo_load();
    restored_load();
    if (!queue_->load()) return false;
    full_last_load();
    // Restaurations déjà faites (avant que l'heure en soit notée) : reprises de l'historique des tâches.
    for (const auto& t : queue_->list()) {
        if (t.type != tasks::Type::restore_save || t.state != tasks::State::done || t.request["check_only"].as_bool() || !t.finished) continue;
        const std::string tid = t.request["title_id"].as_string();
        const std::string key = std::string(tid.rfind("CUSA", 0) == 0 ? "ps4:" : "ps5:") + t.request["user_id"].as_string() + "|" + tid;
        bool known = false;
        { std::lock_guard<std::mutex> l(restored_mu_); for (const auto& r : restored_[key]) if (r.at >= t.finished - 120 && r.at <= t.finished + 120) known = true; }
        if (!known) {
            Restored r;
            r.at = t.finished;
            r.place = !t.request["remote"].as_string().empty() ? t.request["remote"].as_string() : t.request["place"].as_string();
            r.bundle = std::string(fs::basename(t.request["bundle"].as_string()));
            restored_note(key, r);
        }
    }
    native_sync_init();
    const std::size_t paused_legacy = queue_->pause_unadmitted();
    if (paused_legacy) log("native sync paused %zu queued legacy save restore(s) for local review", paused_legacy);
    queue_->start();
    fetcher_->set_enabled(settings_.covers_online);
    // Nouvelle jaquette téléchargée : on la pose sur l'élément et l'affichage se met à jour.
    fetcher_->on_found = [this] {
        {
            MuGuard l(mu_, __FILE__, __LINE__);
            for (auto& it : items_) if (it.kind == Kind::rom && it.cover.empty()) it.cover = fetcher_->lookup(it.key, it.platform, it.title);
            for (auto& it : items_) official_cover(it);
        }
        save_items();
        ++revision_;
    };
    fetcher_->start();
    scan_thread_ = std::thread([this] { scan_loop(); });
    plans_thread_ = std::thread([this] { plans_loop(); });
    gamelib_load();
    install_jobs_resume();  // installations par étapes interrompues par un redémarrage : elles reprennent
    shop_recover();  // boutique : un échange de dossiers coupé net est défait
    deploy_load();
    vault_start();  // aucun fil s'il n'y a pas de coffre
    deploy_thread_ = std::thread([this] { deploy_loop(); });  // déploiements : repris après un redémarrage
    gamelib_thread_ = std::thread([this] { gamelib_loop(); });  // bibliothèques de jeux : lues en fond
    kraken_start();  // jeux lancés depuis leur .pkg : la surveillance reprend
    fan_native_start();  // C39 : seulement si un seuil a été choisi (sinon aucun fil)
    health_history_start();  // C41 : une mesure par minute, seulement si « Lire les capteurs » est allumé
    updater_->set_channel(settings_.update_channel == "beta");
    updater_->set_source(settings_.update_source);
    center_updater_->set_channel(settings_.update_channel == "beta");
    center_updater_->set_source(settings_.update_source);
    // Mise à jour trouvée : notification système dans la langue de l'interface (même si l'appli est fermée).
    updater_->on_available = [this](const std::string& v) {
        notices_tag_update(kBackupCenterTid, v);  // 2/12 : vue d'elle-même une fois installée (ou dépassée)
        notify::send(ui_text("Backup Center : mise à jour %s disponible", v),
                     settings().update_auto_install ? ui_text("Installation automatique, jamais pendant une partie") : ui_text("Accueil de Backup Center : Croix pour l'installer"));
        notices_tag_update("", "");  // jamais reportée sur une autre notification de ce fil
    };
    // 1/12 : PS5 Center aussi (comme Backup Center) : une notification système, une fois par version trouvée.
    center_updater_->on_available = [this](const std::string& v) {
        notices_tag_update(kPs5CenterTid, v);  // 2/12 : vue d'elle-même une fois installée (ou dépassée)
        notify::send(ui_text("PS5 Center : mise à jour %s disponible", v),
                     settings().update_auto_install ? ui_text("Installation automatique, jamais pendant une partie") : ui_text("Accueil de PS5 Center : Croix pour l'installer"));
        notices_tag_update("", "");  // jamais reportée sur une autre notification de ce fil
    };
    if (settings_.update_auto_check) {
        updater_->check_auto(0);  // source réglée ou trouvée seule
        if (!center_updater_->installed_version().empty()) center_updater_->check_auto(0);  // lot 77 : PS5 Center aussi, s'il est installé
    }
    log("engine started version=%s items=%zu places=%zu", engine_version, items_.size(), places_.size());
    return true;
}

void Engine::stop() {
    if (quit_.exchange(true)) return;
    std::shared_ptr<native_sync::Controller> native;
    {
        std::unique_lock<std::mutex> lock(native_sync_mu_);
        // Block new API work before stopping the controller. Do not hold this
        // lock while joining: controller callbacks can finish queued work that
        // consults the archive-retention guard.
        native_sync_stopping_ = true;
        native_sync_ready_ = false;
        legacy_save_handoff_blocked_ = true;
        native = native_sync_;
        native_sync_cv_.wait(lock, [this] { return native_sync_calls_ == 0; });
    }
    if (native) native->stop();
    notify::set_filter(nullptr);
    writer_->stop();
    if (fetcher_) fetcher_->stop();
    if (link_) link_->stop();
    if (bt_) bt_->stop();
    if (scan_thread_.joinable()) scan_thread_.join();
    if (plans_thread_.joinable()) plans_thread_.join();
    if (gamelib_thread_.joinable()) gamelib_thread_.join();
    vault_stop();
    if (deploy_thread_.joinable()) deploy_thread_.join();
    if (shop_thread_.joinable()) shop_thread_.join();
    queue_->stop();
    { std::lock_guard<std::mutex> l(playtime_mu_); playtime_->save(); }
    // Aucune image de sauvegarde ne reste montée après nous (montages de Garlic intégré).
    gc_unmount();
    smp_shutdown();  // notre ShadowMount intégré : ses montages sont rendus proprement
    log("engine stopped");
}

void Engine::request_scan() { scan_requested_ = true; }

// Un texte de l'interface dans la langue réglée (« auto » : celle de la console), d'après les traductions du web
// incluses dans le moteur ; le premier %s est remplacé par `arg`. Pour les notifications système.
namespace {
std::mutex g_ui_mu;
std::map<std::string, std::unique_ptr<Json>> g_ui_cat;                    // 4/12 : un catalogue lu une fois par langue
std::map<std::string, std::pair<std::string, std::string>> g_ui_src;      // texte montré → (français, argument), 512 au plus
std::deque<std::string> g_ui_src_order;
}  // namespace

const Json* Engine::ui_catalog(const std::string& code) {
    if (code.empty() || code == "fr") return nullptr;
    std::lock_guard<std::mutex> l(g_ui_mu);
    if (auto it = g_ui_cat.find(code); it != g_ui_cat.end()) return it->second.get();
    auto j = std::make_unique<Json>();
    const std::string path = "/i18n/" + code + ".json";
    for (unsigned i = 0; i < web::asset_count; ++i)
        if (path == web::assets[i].path) { (void)Json::parse(std::string(reinterpret_cast<const char*>(web::assets[i].data), web::assets[i].size), *j); break; }
    if (!j->is_object()) j = nullptr;
    const Json* out = j.get();
    g_ui_cat[code] = std::move(j);  // nul aussi gardé : une langue sans catalogue n'est pas recherchée à chaque fois
    return out;
}

std::string Engine::ui_code() const {
    const Settings s = settings();
    return s.language == "auto" ? s.system_language : s.language;
}

bool Engine::ui_source(const std::string& shown, std::string& fr, std::string& arg) {
    std::lock_guard<std::mutex> l(g_ui_mu);
    const auto it = g_ui_src.find(shown);
    if (it == g_ui_src.end()) return false;
    fr = it->second.first; arg = it->second.second;
    return true;
}

std::string Engine::ui_text(const std::string& fr, const std::string& arg) const {
    std::string t = fr;
    if (const Json* j = ui_catalog(ui_code()); j && (*j)[fr].is_string() && !(*j)[fr].as_string().empty()) t = (*j)[fr].as_string();
    if (const auto p = t.find("%s"); p != std::string::npos) t.replace(p, 2, arg);
    {   // 4/12 : le français d'origine, pour la notification qui va porter ce texte (traduite ensuite dans la langue affichée)
        std::lock_guard<std::mutex> l(g_ui_mu);
        if (g_ui_src.emplace(t, std::make_pair(fr, arg)).second) {
            g_ui_src_order.push_back(t);
            if (g_ui_src_order.size() > 512) { g_ui_src.erase(g_ui_src_order.front()); g_ui_src_order.pop_front(); }
        }
    }
    return t;
}

// Disques des PS5 jumelées et en ligne : deviennent des destinations de backup comme le NAS (« PS5-149 · USB 1 »).
void Engine::refresh_peer_places() {
    OpMark op("disques des PS5 jumelées");
    if (!link_) return;
    Json out = Json::array();
    const Json peers = link_->peers();
    for (const auto& p : peers.items()) {
        if (!p["paired"].as_bool() || !p["online"].as_bool()) continue;
        Json pl;
        std::string err;
        if (!link_->call(p["instance"].as_string(), "GET", "/api/v2/places", Json(), pl, err)) continue;
        std::string fw;
        { Json st; std::string e2; if (link_->call(p["instance"].as_string(), "GET", "/api/v2/status", Json(), st, e2)) fw = st["firmware"].as_string(); }
        for (const auto& x : pl.items()) {
            const std::string t = x["type"].as_string();
            if (t != "usb" && t != "internal") continue;
            Json j = Json::object();
            j.set("id", "peer:" + p["instance"].as_string() + ":" + x["id"].as_string());
            j.set("type", "peer");
            j.set("mount", p["host"].as_string());
            // La version du système de la console cible reste sous les yeux : « PS5-Salon (3.21) · Interne ».
            j.set("label", (p["name"].as_string().empty() ? p["host"].as_string() : p["name"].as_string()) + (fw.empty() ? std::string() : " (" + fw + ")") + " · " + x["label"].as_string());
            j.set("firmware", fw);
            j.set("free", x["free"]);
            j.set("total", x["total"]);
            j.set("marked", true);
            j.set("remote", true);
            j.set("peer", p["instance"]);
            out.push(j);
        }
    }
    MuGuard l(mu_, __FILE__, __LINE__);
    // Disques d'une PS5 jumelée apparus, disparus ou changés : la révision change, l'app télé et le web relisent
    // la liste des endroits tout de suite (sinon une app ouverte avant leur arrivée ne les voyait jamais).
    auto sig = [](const Json& a) { std::string k; for (const auto& x : a.items()) k += x["id"].as_string() + "|" + x["label"].as_string() + ";"; return k; };
    if (sig(out) != sig(peer_places_)) ++revision_;  // la place libre seule ne compte pas (elle bouge tout le temps)
    peer_places_ = out;
    peer_places_at_ = now_unix();
}

// Backups rangés sur les PS5 jumelées : leur résumé (toutes leurs copies) et leurs comptes (pour reconnaître la même
// personne PSN). Lu dans le fil de fond : la page Backups ne fait jamais attendre un appel réseau.
void Engine::notify_peers_later() {
    if (!link_ || notify_pending_.exchange(true)) return;
    std::thread([this] {
        // Un moment pour que notre liste soit à jour (et pour regrouper plusieurs fins de tâche en un appel).
        for (int i = 0; i < 20 && !quit_; ++i) std::this_thread::sleep_for(std::chrono::seconds(1));
        notify_pending_ = false;
        if (quit_ || !link_) return;
        const Json peers = link_->peers();
        for (const auto& p : peers.items()) {
            if (!p["paired"].as_bool() || !p["online"].as_bool()) continue;
            Json out;
            std::string err;
            if (!link_->call(p["instance"].as_string(), "POST", "/api/v2/backups/peer-changed", Json::object(), out, err))
                log("peer-changed %s : %s", p["instance"].as_string().c_str(), err.c_str());
        }
    }).detach();
}

void Engine::refresh_peer_backups() {
    OpMark op("backups des PS5 jumelées");
    peer_backups_at_ = now_unix();
    if (!link_) return;
    Json all = Json::object();
    const Json peers = link_->peers();  // gardée : jamais de boucle sur un temporaire
    for (const auto& p : peers.items()) {
        if (!p["paired"].as_bool() || !p["online"].as_bool()) continue;
        const std::string inst = p["instance"].as_string();
        Json sum, accs;
        std::string err;
        if (!link_->call(inst, "GET", "/api/v2/backups/summary?account=&local=1", Json(), sum, err) || !sum.is_object()) continue;
        if (sum["updating"].as_bool()) peer_backups_at_ = now_unix() - 570;  // l'autre PS5 recomptait : on redemande dans 30 s
        link_->call(inst, "GET", "/api/v2/accounts", Json(), accs, err);
        Json items;
        link_->call(inst, "GET", "/api/v2/items", Json(), items, err);  // ses jeux installés (Accueil › « Sur … »)
        Json x = Json::object();
        x.set("items", items.is_array() ? items : Json::array());
        x.set("name", p["name"].as_string().empty() ? p["host"].as_string() : p["name"].as_string());
        x.set("summary", sum);
        x.set("accounts", accs);
        all.set(inst, x);
    }
    bool changed = false;
    {
        MuGuard l(mu_, __FILE__, __LINE__);
        // Une PS5 jumelée hors ligne garde sa dernière liste connue (Bibliothèque de l'autre console : affichée, sans actions).
        for (const auto& [inst, x] : peer_backups_.members())
            if (!all.has(inst)) all.set(inst, x);
        changed = all.dump() != peer_backups_.dump();
        peer_backups_ = all;
    }
    // Les plans de synchro calculés avec l'ancienne liste ne valent plus : sinon un plan vide (liste pas encore arrivée)
    // restait servi jusqu'à 5 min (« rien à synchroniser » à tort ; vu par le test « plan dans les deux sens »).
    if (changed) plans_invalidate();
}

// Jeux installés sur les PS5 jumelées et absents d'ici (Accueil › « Sur PS5-Salon »), depuis le cache de fond.
Json Engine::peer_games() {
    Json pb;
    std::set<std::string> here;
    {
        MuGuard l(mu_, __FILE__, __LINE__);
        pb = peer_backups_;
        for (const auto& it : items_) if (!it.title_id.empty() && it.key.rfind("save:", 0) != 0) here.insert(it.title_id);
    }
    Json out = Json::array();
    for (const auto& [inst, x] : pb.members()) {
        Json games = Json::array();
        for (const auto& it : x["items"].items()) {
            const std::string kind = it["kind"].as_string(), tid = it["title_id"].as_string(), key = it["key"].as_string();
            if ((kind != "game_ps5" && kind != "game_ps4") || tid.empty() || key.rfind("save:", 0) == 0 || here.count(tid)) continue;
            if (settings().is_ignored(tid)) continue;
            std::int64_t bytes = 0;
            for (const auto& c : it["components"].items()) bytes += c["bytes"].as_int();
            Json g = Json::object();
            g.set("key", key);
            g.set("title", it["title"]);
            g.set("title_id", tid);
            g.set("kind", kind);
            g.set("bytes", bytes);
            games.push(g);
        }
        Json p = Json::object();
        p.set("instance", inst);
        p.set("name", x["name"]);
        p.set("games", games);
        out.push(p);
    }
    return out;
}

Json Engine::plan_peek(const std::string& kind, const std::string& peer) {
    std::lock_guard<std::mutex> l(plans_mu_);
    const auto it = plans_cache_.find(kind + "|" + peer);
    return it == plans_cache_.end() ? Json() : it->second.plan;
}

// Identité d'un élément pour savoir s'il est « aussi ici » : le numéro du jeu, sinon la plateforme et le titre.
static std::string same_thing_key(const std::string& kind, const std::string& platform, const std::string& title_id, const std::string& title) {
    if (!title_id.empty()) return (kind == "rom" ? "rom:" + platform + ":" : std::string("id:")) + title_id;
    std::string t;
    for (char c : title) if (std::isalnum(static_cast<unsigned char>(c))) t += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return kind + ":" + platform + ":" + t;
}

Json Engine::peer_library(const std::string& instance, bool fresh) {
    Json out = Json::object();
    out.set("instance", instance);
    bool paired = false, online = false;
    std::string name;
    if (link_) {
        const Json ps = link_->peers();
        for (const auto& p : ps.items())
            if (p["instance"].as_string() == instance) {
                paired = p["paired"].as_bool(); online = p["online"].as_bool();
                name = p["name"].as_string().empty() ? p["host"].as_string() : p["name"].as_string();
                out.set("remote", p["remote"]);
            }
    }
    if (!paired) { out.set("error", "PS5 inconnue ou pas jumelée"); return out; }
    out.set("name", name);
    out.set("online", online);
    if (fresh && online) {  // Relire : ses éléments seulement (un appel), pas ses sauvegardes ni ses comptes
        Json items;
        std::string err;
        if (link_->call(instance, "GET", "/api/v2/items", Json(), items, err) && items.is_array()) {
            MuGuard l(mu_, __FILE__, __LINE__);
            Json x = peer_backups_[instance].is_object() ? peer_backups_[instance] : Json::object();
            x.set("items", items);
            x.set("items_at", now_unix());
            if (!x["name"].is_string()) x.set("name", name);
            peer_backups_.set(instance, x);
        } else out.set("read_error", err.empty() ? std::string("lecture impossible") : err);
    }
    Json cache;
    std::set<std::string> here;
    {
        MuGuard l(mu_, __FILE__, __LINE__);
        cache = peer_backups_[instance];
        for (const auto& it : items_)
            if (it.key.rfind("save:", 0) != 0) here.insert(same_thing_key(to_string(it.kind), it.platform, it.title_id, it.title));
    }
    out.set("read_at", cache["items_at"].is_number() ? cache["items_at"].as_int() : peer_backups_at_);
    // Parties : le plan déjà calculé (préparé en fond toutes les 15 s quand une synchro existe) ; jamais calculé ici.
    std::map<std::string, std::string> save_state;
    const Json plan = plan_peek("parties", instance);
    for (const auto& t : plan["titles"].items()) {
        const std::string st = t["state"].as_string();
        save_state[t["title_id"].as_string()] = st == "here_newer" || st == "only_here" ? "here" : st == "there_newer" || st == "only_there" ? "there" : st;
    }
    Json items = Json::array();
    int missing = 0;
    for (const auto& it : cache["items"].items()) {
        if (it["ignored"].as_bool()) continue;
        Json x = it;
        const std::string kind = it["kind"].as_string(), key = it["key"].as_string();
        const bool save_only = key.rfind("save:", 0) == 0;
        const bool both = here.count(same_thing_key(kind, it["platform"].as_string(), it["title_id"].as_string(), it["title"].as_string())) > 0;
        x.set("here", save_only ? "save_only" : both ? "both" : "missing");
        if (!save_only && !both) ++missing;
        const auto s = save_state.find(it["title_id"].as_string());
        if (s != save_state.end()) x.set("save", s->second);
        // Jaquette : par le numéro du jeu (cache d'ici, sinon chez elle) ; sinon la sienne, via elle.
        const std::string tid = it["title_id"].as_string();
        x.set("cover_key", !tid.empty() && (kind == "game_ps5" || kind == "app") ? "tid:ps5:" + tid
                           : !tid.empty() && kind == "game_ps4" ? "tid:ps4:" + tid
                           : !tid.empty() && it["platform"].as_string().rfind("Switch", 0) == 0 ? "tid:switch:" + tid
                           : "peer:" + instance + ":" + key);
        items.push(x);
    }
    out.set("items", items);
    out.set("missing_here", missing);
    return out;
}

Json Engine::peer_action(const Json& body, std::string& error) {
    const std::string inst = body["instance"].as_string(), action = body["action"].as_string();
    if (!link_) { error = "liaison indisponible"; return Json(); }
    Json req = Json::object(), out;
    if (action == "backup" || action == "backup_saves") {
        req.set("type", "backup");
        req.set("item", body["item"]);
        if (action == "backup_saves") { Json p = Json::array(); p.push("save"); req.set("parts", p); }
        if (!link_->call(inst, "POST", "/api/v2/tasks", req, out, error)) { if (error.empty()) error = "autre PS5 injoignable"; return Json(); }
        return out;
    }
    error = "action inconnue";
    return Json();
}

// ---- Synchro des copies avec une autre PS5 ------------------------------------------------------------------------
// Une copie = un dossier .pbck dont le nom porte un identifiant unique : même nom des deux côtés = même copie.
// Côté ici : chaque disque (interne, USB). Côté là-bas : ses disques (pas son NAS, qu'on lit déjà s'il est ajouté ici).
Json Engine::sync_copies_plan(const std::string& peer, bool include_full) {
    Json out = Json::object();
    out.set("peer", peer);
    // L'autre côté est une autre PS5 jumelée, ou un NAS de cette console (« remote:… ») : mêmes règles, même écran.
    const bool nas = peer.rfind("remote:", 0) == 0;
    Json pb;
    if (nas) {
        std::string label;
        const Json remotes = remotes_json();  // gardée en vie pendant la boucle
        for (const auto& r : remotes.items()) if (r["id"].as_string() == peer) label = r["name"].as_string();  // appareils enregistrés
        if (label.empty()) { out.set("error", "NAS inconnu"); return out; }
        out.set("name", label);
        out.set("nas", true);
    } else {
        { MuGuard l(mu_, __FILE__, __LINE__); pb = peer_backups_[peer]; }
        if (!pb.is_object()) { out.set("error", "autre PS5 pas encore lue (hors ligne ?)"); return out; }
        // L'autre PS5 recomptait ses copies quand on l'a lue : sa liste est incomplète, ne pas en conclure « rien à faire ».
        if (pb["summary"]["updating"].as_bool() && pb["summary"]["games"].size() == 0) { out.set("error", "l'autre PS5 compte encore ses copies : un instant"); return out; }
        out.set("name", pb["name"]);
    }
    auto is_full = [](const Json& parts) { for (const auto& p : parts.items()) if (p.as_string() != "save") return true; return false; };
    // Ici
    std::map<std::string, Json> here;  // bundle → copie
    std::vector<std::pair<std::string, std::string>> plist;
    { MuGuard l(mu_, __FILE__, __LINE__); for (const auto& p : places_) plist.push_back({p.id, p.label}); }
    auto collect = [&](const std::string& pid, const std::string& label, std::map<std::string, Json>& into) {
        const Json idx = backups_json(pid);
        for (const auto& b : idx["backups"].items()) {
            if (!b["complete"].as_bool() || b["legacy"].as_bool()) continue;
            Json c = Json::object();
            c.set("place", pid); c.set("place_label", label); c.set("bundle", b["bundle"]); c.set("title", b["title"]);
            c.set("title_id", b["title_id"]); c.set("bytes", b["bytes"]); c.set("full", is_full(b["parts"]));
            c.set("kind", b["kind"]);  // une appli reste une appli
            // Détails pour choisir : date de la copie, heure de la partie copiée, avancée et temps de jeu notés à la copie.
            c.set("created_unix", b["created_unix"]);
            for (const auto& a : b["accounts"].items()) {
                if (a["save_mtime"].as_int()) c.set("saved_at", a["save_mtime"]);
                if (a["progress"].is_object()) { c.set("progress_text", a["progress"]["text"]); c.set("play_time", a["progress"]["play_time_seconds"]); }
            }
            // Une copie se reconnaît par son nom, sans son dossier (sur un NAS : « PBC Backup/<nom> ») — sinon elle
            // repartirait à chaque synchro.
            into.emplace(std::string(fs::basename(b["bundle"].as_string())), c);
        }
    };
    for (const auto& [pid, label] : plist) if (!(nas && pid == peer) && pid.rfind("remote:", 0) != 0) collect(pid, label, here);  // ici : les disques de la console
    // Là-bas
    std::map<std::string, Json> there;
    if (nas) collect(peer, out["name"].as_string(), there);
    if (!nas) for (const auto& g : pb["summary"]["games"].items())
        for (const auto& c : g["copies"].items()) {
            const std::string pl = c["place"].as_string();
            if (pl.rfind("remote:", 0) == 0 || pl.rfind("peer:", 0) == 0 || !c["complete"].as_bool(true) || c["legacy"].as_bool()) continue;
            Json x = Json::object();
            x.set("place", pl); x.set("place_label", c["place_label"]); x.set("bundle", c["bundle"]); x.set("title", g["title"]);
            x.set("title_id", g["title_id"]); x.set("bytes", c["bytes"].as_int() ? c["bytes"] : c["content_bytes"]);
            x.set("full", g["full"].as_bool());
            x.set("kind", g["kind"]);
            x.set("created_unix", c["created_unix"]);
            if (const std::int64_t sv = std::max(c["save_mtime"].as_int(), c["game_saved_at"].as_int())) x.set("saved_at", sv);
            if (!c["progress_text"].as_string().empty()) x.set("progress_text", c["progress_text"]);
            if (c["play_time_seconds"].as_int()) x.set("play_time", c["play_time_seconds"]);
            there.emplace(c["bundle"].as_string(), x);
        }
    // Jeux et applis complets : JAMAIS de versions — la copie complète la plus récente part une
    // seule fois, si l'autre côté n'en a aucune. Les sauvegardes, elles, gardent leurs versions.
    auto newest_full = [](const std::map<std::string, Json>& side) {
        std::map<std::string, std::int64_t> m;  // title_id → date de la copie complète la plus récente
        for (const auto& [b, c] : side)
            if (c["full"].as_bool()) { auto& v = m[c["title_id"].as_string()]; v = std::max(v, c["created_unix"].as_int()); }
        return m;
    };
    const auto full_here = newest_full(here), full_there = newest_full(there);
    auto full_wanted = [](const Json& c, const std::map<std::string, std::int64_t>& mine, const std::map<std::string, std::int64_t>& other) {
        const std::string tid = c["title_id"].as_string();
        const auto me = mine.find(tid);
        if (me != mine.end() && c["created_unix"].as_int() < me->second) return false;  // une plus récente existe de ce côté
        // Envoi « une seule fois » : le jeu ne part que si l'autre côté n'en a AUCUNE copie complète. Une fois là-bas,
        // seules ses sauvegardes suivent — jamais 150 Go renvoyés parce qu'une partie a bougé.
        return other.find(tid) == other.end();
    };
    Json pull = Json::array(), push = Json::array();
    std::int64_t pull_b = 0, push_b = 0, pull_full = 0, push_full = 0;
    std::set<std::string> seen_full;  // une même copie complète rangée sur deux disques ne part qu'une fois
    for (const auto& [b, c] : there) if (!here.count(b)) {
        if (c["full"].as_bool()) { if (!full_wanted(c, full_there, full_here) || !seen_full.insert("p" + c["title_id"].as_string()).second) continue; ++pull_full; if (!include_full) continue; }
        pull.push(c); pull_b += c["bytes"].as_int();
    }
    for (const auto& [b, c] : here) if (!there.count(b)) {
        if (c["full"].as_bool()) { if (!full_wanted(c, full_here, full_there) || !seen_full.insert("h" + c["title_id"].as_string()).second) continue; ++push_full; if (!include_full) continue; }
        push.push(c); push_b += c["bytes"].as_int();
    }
    // Jeux suivis (préférences) : seuls ceux-là comptent pour la bulle et la synchro « des jeux suivis ».
    const Json prefs = sync_prefs(peer);
    std::int64_t fpull = 0, fpush = 0, fbytes = 0, ffull_skipped = 0;
    std::set<std::string> fgames;
    // Par défaut, les titres suivis n'envoient que leurs sauvegardes ; les copies complètes seulement si « with_full ».
    const bool with_full = prefs["with_full"].as_bool();
    std::set<std::string> full_titles;  // jeux dont le jeu complet part aussi (une seule fois), choisi jeu par jeu
    for (const auto& t : prefs["full_titles"].items()) full_titles.insert(t.as_string());
    auto mark = [&](Json& list, std::int64_t& n) {
        Json o = Json::array();
        for (const auto& c : list.items()) {
            Json x = c;
            bool f = sync_followed(prefs, c["title_id"].as_string());
            if (f && c["full"].as_bool() && !with_full && !full_titles.count(c["title_id"].as_string())) { f = false; ++ffull_skipped; }
            x.set("followed", f);
            if (f) { ++n; fbytes += c["bytes"].as_int(); fgames.insert(c["title_id"].as_string()); }
            o.push(x);
        }
        list = o;
    };
    mark(pull, fpull);
    mark(push, fpush);
    out.set("mode", prefs["mode"]);
    out.set("followed_games", static_cast<std::int64_t>(prefs["mode"].as_string() == "all" ? -1 : static_cast<std::int64_t>(prefs["games"].size())));
    out.set("followed_pull", fpull); out.set("followed_push", fpush);
    out.set("followed_bytes", fbytes); out.set("with_full", with_full); out.set("followed_full_skipped", ffull_skipped);
    out.set("auto_new", prefs["mode"].as_string() == "all");
    // Un jeu par ligne, même ceux déjà au même niveau : l'écran « Choisir les jeux » et la page Synchro partent de là.
    {
        struct T { Json t = Json::object(); std::int64_t here_at = 0, there_at = 0, pull = 0, push = 0, bytes = 0, full_push = 0, full_pull = 0; };
        std::map<std::string, T> by;
        auto when = [](const Json& c) { return c["saved_at"].as_int() ? c["saved_at"].as_int() : c["created_unix"].as_int(); };
        auto seen = [&](const Json& c, bool here_side) {
            const std::string tid = c["title_id"].as_string();
            if (tid.empty()) return;
            T& x = by[tid];
            if (!x.t.has("title")) { x.t.set("title_id", tid); x.t.set("title", c["title"]); x.t.set("kind", c["kind"]); }
            if (c["full"].as_bool()) return;  // les dates et le temps de jeu viennent des sauvegardes
            std::int64_t& at = here_side ? x.here_at : x.there_at;
            if (when(c) >= at) {
                at = when(c);
                if (c["play_time"].as_int()) x.t.set(here_side ? "here_play" : "there_play", c["play_time"]);
            }
        };
        for (const auto& [b, c] : here) seen(c, true);
        for (const auto& [b, c] : there) seen(c, false);
        for (const auto& c : pull.items()) {
            T& x = by[c["title_id"].as_string()];
            if (c["full"].as_bool()) x.full_pull = c["bytes"].as_int(); else { ++x.pull; x.bytes += c["bytes"].as_int(); }
        }
        for (const auto& c : push.items()) {
            T& x = by[c["title_id"].as_string()];
            if (c["full"].as_bool()) x.full_push = c["bytes"].as_int(); else { ++x.push; x.bytes += c["bytes"].as_int(); }
        }
        Json titles = Json::array();
        for (auto& [tid, x] : by) {
            if (!x.t.has("title")) continue;
            x.t.set("here_at", x.here_at); x.t.set("there_at", x.there_at);
            x.t.set("pull", x.pull); x.t.set("push", x.push); x.t.set("bytes", x.bytes);
            x.t.set("full_push_bytes", x.full_push); x.t.set("full_pull_bytes", x.full_pull);  // jeu complet absent de l'autre côté
            x.t.set("state", x.pull && x.push ? "both" : x.push ? "push" : x.pull ? "pull" : "same");
            x.t.set("followed", sync_followed(prefs, tid));
            x.t.set("send_full", with_full || full_titles.count(tid) > 0);
            titles.push(x.t);
        }
        out.set("titles", titles);
    }
    out.set("pull", pull); out.set("push", push);
    out.set("pull_bytes", pull_b); out.set("push_bytes", push_b);
    out.set("pull_full", pull_full); out.set("push_full", push_full);  // jeux complets non comptés (sauf include_full)
    // Disques proposés : ici, le premier USB sinon l'interne ; là-bas, son disque le plus libre.
    Place hp;
    std::string err;
    if (resolve_place("auto", hp, err)) { out.set("here_place", hp.id); out.set("here_label", hp.label); fs::Space sp; if (fs::space(fs::host(hp.mount), sp)) out.set("here_free", static_cast<std::int64_t>(sp.free)); }
    if (nas) { out.set("peer_place", peer); out.set("peer_label", out["name"]); }
    else {
        MuGuard l(mu_, __FILE__, __LINE__);
        std::int64_t best = -1;
        for (const auto& p : peer_places_.items())
            if (p["peer"].as_string() == peer && p["free"].as_int() > best) { best = p["free"].as_int(); out.set("peer_place", p["id"]); out.set("peer_label", p["label"]); out.set("peer_free", p["free"]); }
    }
    return out;
}

namespace {
// Copie récursive d'un dossier d'un stockage à l'autre ; « complete » en dernier (une copie interrompue reste incomplète).
bool copy_tree(store::Store& src, const std::string& from, store::Store& dst, const std::string& to, std::atomic<std::int64_t>& done,
               const std::atomic<bool>& stop, std::string& err) {
    std::vector<fs::Entry> es;
    if (!src.list(from, es)) { err = msgf("lecture impossible : %s", from); return false; }
    if (!dst.mkdirs(to)) { err = msgf("écriture impossible : %s", to); return false; }
    std::stable_sort(es.begin(), es.end(), [](const fs::Entry& a, const fs::Entry& b) { return (a.name == "complete") < (b.name == "complete"); });
    for (const auto& e : es) {
        if (stop) { err = "arrêtée"; return false; }
        const std::string a = fs::join(from, e.name), b = fs::join(to, e.name);
        if (e.dir) { if (!copy_tree(src, a, dst, b, done, stop, err)) return false; continue; }
        auto r = src.open(a, err);
        if (!r) return false;
        auto w = dst.create(b, err);
        if (!w) return false;
        w->size_hint(e.size);
        std::vector<char> buf(1u << 20);
        for (;;) {
            if (stop) { w->abort(); err = "arrêtée"; return false; }
            const long n = r->read(buf.data(), buf.size());
            if (n < 0) { w->abort(); err = msgf("lecture interrompue : %s", a); return false; }
            if (n == 0) break;
            if (!w->write(buf.data(), static_cast<std::size_t>(n))) { w->abort(); err = msgf("écriture interrompue : %s", b); return false; }
            done += n;
        }
        if (!w->commit(err)) return false;
    }
    return true;
}
}  // namespace

Json Engine::sync_prefs(const std::string& peer) {
    std::lock_guard<std::mutex> l(sync_mu_);
    std::string text;
    Json all;
    if (!fs::read(fs::host(fs::join(dir_, "sync-prefs.json")), text) || !Json::parse(text, all) || !all.is_object()) all = Json::object();
    Json p = all[peer];
    if (!p.is_object()) { p = Json::object(); p.set("mode", "chosen"); p.set("games", Json::array()); p.set("excluded", Json::array()); }
    return p;
}

// Une synchro est-elle configurée avec cet appareil (au moins un jeu, une partie ou une appli suivis, ou « tout ») ?
bool Engine::sync_configured(const std::string& peer) {
    const Json p = sync_prefs(peer);
    if (p["mode"].as_string() == "all") return true;
    for (const char* k : {"games", "parties_games", "apps_games", "emu_games"}) if (!p[k].items().empty()) return true;
    return false;
}

bool Engine::sync_followed(const Json& prefs, const std::string& title_id) const {
    auto in = [&](const char* k) { for (const auto& t : prefs[k].items()) if (t.as_string() == title_id) return true; return false; };
    return prefs["mode"].as_string() == "all" ? !in("excluded") : in("games");
}

Json Engine::set_sync_prefs(const Json& body, std::string& error) {
    const std::string peer = body["peer"].as_string();
    if (peer.empty()) { error = "PS5 inconnue"; return Json(); }
    Json p = sync_prefs(peer);
    if (body["mode"].as_string() == "all" || body["mode"].as_string() == "chosen") p.set("mode", body["mode"]);
    if (body["reset"].as_bool()) { p.set("games", Json::array()); p.set("excluded", Json::array()); }  // « Tout suivre » / « Ne rien suivre »
    if (body.has("with_full")) p.set("with_full", body["with_full"].as_bool());  // titres suivis : copies complètes aussi (non par défaut)
    for (const auto& [tid, on] : body["send_full"].members()) {  // jeu par jeu : envoyer aussi le jeu complet, une seule fois
        Json kept = Json::array();
        for (const auto& t : p["full_titles"].items()) if (t.as_string() != tid) kept.push(t);
        if (on.as_bool()) kept.push(tid);
        p.set("full_titles", kept);
    }
    if (body.has("auto_new") || body.has("follow_all")) {
        // Il faut la liste des jeux connus des deux côtés : « nouveaux jeux automatiquement » garde les choix actuels,
        // « tout choisir / tout retirer » s'applique à tous les jeux affichés.
        const Json plan = sync_copies_plan(peer, true);
        std::vector<std::pair<std::string, bool>> known;  // jeu → suivi aujourd'hui
        for (const auto& t : plan["titles"].items()) known.push_back({t["title_id"].as_string(), sync_followed(p, t["title_id"].as_string())});
        if (body.has("follow_all")) for (auto& k : known) k.second = body["follow_all"].as_bool();
        const bool auto_new = body.has("auto_new") ? body["auto_new"].as_bool() : p["mode"].as_string() == "all";
        Json games = Json::array(), excluded = Json::array();
        for (const auto& [tid, on] : known) (on ? games : excluded).push(tid);
        p.set("mode", auto_new ? "all" : "chosen");
        p.set("games", auto_new ? Json::array() : games);
        p.set("excluded", auto_new ? excluded : Json::array());
    }
    for (const auto& [tid, on] : body["follow"].members()) {
        // « chosen » : la liste des suivis ; « all » : la liste des exclus (l'inverse).
        const bool all = p["mode"].as_string() == "all";
        const char* key = all ? "excluded" : "games";
        const bool want_in = all ? !on.as_bool() : on.as_bool();
        Json kept = Json::array();
        for (const auto& t : p[key].items()) if (t.as_string() != tid) kept.push(t);
        if (want_in) kept.push(tid);
        p.set(key, kept);
    }
    std::lock_guard<std::mutex> l(sync_mu_);
    std::string text;
    Json all;
    if (!fs::read(fs::host(fs::join(dir_, "sync-prefs.json")), text) || !Json::parse(text, all) || !all.is_object()) all = Json::object();
    all.set(peer, p);
    fs::write_atomic(fs::host(fs::join(dir_, "sync-prefs.json")), all.dump(true));
    return p;
}

Json Engine::sync_copies_start(const Json& body, std::string& error) {
    if (!link_) { error = "liaison indisponible"; return Json(); }
    if (sync_running_.exchange(true)) { error = "une synchro des copies est déjà en cours"; return Json(); }
    const std::string peer = body["peer"].as_string();
    Json plan = sync_copies_plan(peer, body["include_full"].as_bool());
    if (plan.has("error")) { sync_running_ = false; error = plan["error"].as_string(); return Json(); }
    if (body["followed"].as_bool()) {  // « Synchroniser les jeux suivis » : seulement ceux-là
        for (const char* side : {"pull", "push"}) {
            Json kept = Json::array();
            std::int64_t bytes = 0;
            for (const auto& c : plan[side].items()) if (c["followed"].as_bool()) { kept.push(c); bytes += c["bytes"].as_int(); }
            plan.set(side, kept);
            plan.set(std::string(side) + "_bytes", bytes);
        }
    }
    if (body["bundles"].is_array() && body["bundles"].size()) {  // « Choisir les jeux » : seulement les copies cochées
        std::set<std::string> want;
        for (const auto& b : body["bundles"].items()) want.insert(b.as_string());
        for (const char* side : {"pull", "push"}) {
            Json kept = Json::array();
            std::int64_t bytes = 0;
            for (const auto& c : plan[side].items()) if (want.count(c["bundle"].as_string())) { kept.push(c); bytes += c["bytes"].as_int(); }
            plan.set(side, kept);
            plan.set(std::string(side) + "_bytes", bytes);
        }
    }
    const std::string here_place = body["here_place"].as_string().empty() ? plan["here_place"].as_string() : body["here_place"].as_string();
    const std::string peer_place = body["peer_place"].as_string().empty() ? plan["peer_place"].as_string() : body["peer_place"].as_string();
    std::string inst, ppl;
    const bool nas = peer.rfind("remote:", 0) == 0;  // le NAS de cette console : copies entre ses disques et lui
    if (here_place.empty() || (!nas && (!store::parse_peer_id(peer_place, inst, ppl) || inst != peer))) { sync_running_ = false; error = "disque de destination introuvable"; return Json(); }
    const std::size_t total = plan["pull"].size() + plan["push"].size();
    {
        std::lock_guard<std::mutex> l(sync_mu_);
        sync_status_ = Json::object();
        sync_status_.set("state", "running"); sync_status_.set("peer", peer); sync_status_.set("name", plan["name"]);
        sync_status_.set("total", static_cast<std::int64_t>(total)); sync_status_.set("done", static_cast<std::int64_t>(0));
        sync_status_.set("bytes_total", plan["pull_bytes"].as_int() + plan["push_bytes"].as_int()); sync_status_.set("bytes_done", static_cast<std::int64_t>(0));
        sync_status_.set("started", now_unix()); sync_status_.set("errors", Json::array());
    }
    sync_stop_ = false;
    std::thread([this, plan, peer, here_place, peer_place, ppl, nas] {
        OpMark op("synchro des copies");
        std::atomic<std::int64_t> bytes{0};
        std::int64_t done = 0, failed = 0;
        auto set = [&](const char* k, const Json& v) { std::lock_guard<std::mutex> l(sync_mu_); sync_status_.set(k, v); };
        auto one = [&](const Json& c, bool pulling) {
            std::string err, src_path, dst_path;
            std::unique_ptr<store::Store> src, dst;
            const std::string bundle = c["bundle"].as_string(), name(fs::basename(bundle));  // nom seul à l'arrivée
            if (pulling) {  // de là-bas vers ici
                if (nas) src = version_store(peer, bundle, src_path, err);
                else { src = store::peer(*link_, peer, c["place"].as_string(), "PS5"); src_path = "/" + bundle; }
                dst = version_store(here_place, name, dst_path, err);
            } else {
                src = version_store(c["place"].as_string(), bundle, src_path, err);
                if (nas) dst = version_store(peer, name, dst_path, err);
                else { dst = store::peer(*link_, peer, ppl, "PS5"); dst_path = "/" + bundle; }
            }
            fs::Entry x;
            if (src && dst && dst->stat(fs::join(dst_path, "complete"), x)) return true;  // déjà là (jamais écrasée)
            const bool ok = src && dst && copy_tree(*src, src_path, *dst, dst_path, bytes, sync_stop_, err);
            if (ok) {  // l'index du dossier d'arrivée la connaît tout de suite (Backups, état des parties)
                const std::string folder = dst_path.substr(0, dst_path.rfind('/'));
                backup::rebuild_index(*dst, folder.empty() ? std::string("/") : folder);
            }
            if (!ok) {
                log("sync copies %s %s : %s", pulling ? "pull" : "push", bundle.c_str(), err.c_str());
                std::lock_guard<std::mutex> l(sync_mu_);
                Json es = sync_status_["errors"];
                Json e = Json::object(); e.set("bundle", bundle); e.set("title", c["title"]); e.set("error", err);
                es.push(e);
                sync_status_.set("errors", es);
            }
            return ok;
        };
        for (const char* side : {"pull", "push"})
            for (const auto& c : plan[side].items()) {
                if (sync_stop_) break;
                set("current", c["title"]);
                set("direction", std::string(side));
                if (!one(c, std::string(side) == "pull")) ++failed;
                ++done;
                set("done", done);
                set("bytes_done", static_cast<std::int64_t>(bytes));
            }
        set("state", sync_stop_ ? std::string("cancelled") : failed ? std::string("failed") : std::string("done"));
        set("failed", failed);
        set("finished", now_unix());
        set("current", std::string());
        { std::lock_guard<std::mutex> l(remote_index_mu_); remote_index_.clear(); }
        peer_backups_at_ = 0;  // relire l'autre PS5 au prochain tour
        sync_running_ = false;
    }).detach();
    return sync_copies_status();
}

Json Engine::sync_copies_status() { std::lock_guard<std::mutex> l(sync_mu_); return sync_status_; }
void Engine::sync_copies_cancel() { sync_stop_ = true; }

// {peer, item, place, format, user_id} : demande à l'autre PS5 d'envoyer un de ses jeux ici et de l'y installer.
Json Engine::pull_peer_game(const Json& body, std::string& error) {
    if (!link_) { error = "liaison indisponible"; return Json(); }
    Json req = Json::object();
    req.set("place", "peer:" + link_id_ + ":" + body["place"].as_string());  // ce disque-ci, vu de l'autre PS5
    req.set("item", body["item"]);
    req.set("format", body["format"]);
    req.set("user_id", body["user_id"]);
    Json out;
    if (!link_->call(body["peer"].as_string(), "POST", "/api/v2/link/send-game", req, out, error)) return Json();
    return out;
}

Json Engine::pull_peer_save(const Json& body, std::string& error) {
    if (!link_) { error = "liaison indisponible"; return Json(); }
    const std::string peer = body["peer"].as_string();
    std::string place = body["place"].as_string();
    const std::string pre = "peer:" + peer + ":";
    if (place.rfind(pre, 0) == 0) place = place.substr(pre.size());
    Json req = Json::object();
    req.set("instance", link_id_);  // identifiant stable de liaison (celui que l'autre PS5 connaît)
    req.set("place", place);
    req.set("bundle", body["bundle"]);
    req.set("title_id", body["title_id"]);
    req.set("user_id", body["user_id"]);
    Json out;
    if (!link_->call(peer, "POST", "/api/v2/link/send-save", req, out, error)) return Json();
    return out;
}

// Copie d'un dossier entre deux appareils (disque, NAS, autre PS5), vérifiée, réutilisée par la synchro avec le NAS.
bool copy_store_tree(store::Store& src, const std::string& from, store::Store& dst, const std::string& to, std::atomic<std::int64_t>& done,
                     const std::atomic<bool>& stop, std::string& err) { return copy_tree(src, from, dst, to, done, stop, err); }

Json Engine::plan_cached(const std::string& kind, const std::string& peer, bool full, bool fresh) {
    const std::string key = kind + "|" + peer + (full ? "|full" : "");
    const std::uint64_t gen = plans_gen_.load(), rev = revision_.load();
    // Pendant une mise à niveau, l'état bouge : jamais de plan gardé, toujours le vrai.
    const bool busy = sync_running_.load() || parties_running_.load();
    if (busy) {
        Json j = kind == "copies" ? sync_copies_plan(peer, full) : kind == "parties" ? parties_plan(peer) : kind == "apps" ? apps_plan(peer) : kind == "emu" ? emu_plan(peer) : dlc_plan(peer);
        j.set("cached_at", now_unix());
        return j;
    }
    // Une PS5 jumelée hors ligne (éteinte, plantée) : réponse immédiate, sans essayer. Avant : chaque plan attendait la fin
    // des délais de connexion (jusqu'à 3 min), l'appli télé redemandait toutes les ~20 s, les demandes s'empilaient
    // jusqu'à remplir le serveur (« serveur occupé » tant que la PS5 jumelée restait éteinte).
    if (link_ && peer.rfind("remote:", 0) != 0) {
        const Json ps = link_->peers();
        for (const auto& p : ps.items())
            if (p["instance"].as_string() == peer && p["paired"].as_bool() && !p["online"].as_bool()) {
                Json j = Json::object();
                j.set("peer", peer);
                j.set("error", "autre PS5 injoignable : hors ligne");
                j.set("offline", true);
                j.set("cached_at", now_unix());
                return j;
            }
    }
    const bool configured = sync_configured(peer);
    std::unique_lock<std::mutex> l(plans_mu_);
    auto valid = [&](const CachedPlan& c) {
        // Un plan en erreur (appareil injoignable) ne sert que 5 s ; un plan long à calculer (NAS : 2 min) sert plus
        // longtemps, sinon on le recalculerait sans arrêt.
        // Sans synchro configurée avec cet appareil : rien ne bouge de notre fait, 5 min (refait dès qu'un choix change).
        const std::int64_t ttl = c.plan.has("error") ? std::max<std::int64_t>(5, c.took_s) : configured ? std::max<std::int64_t>(20, 3 * c.took_s) : std::max<std::int64_t>(300, 3 * c.took_s);
        return c.gen == gen && c.rev == rev && now_unix() - c.at < ttl;
    };
    if (!fresh) {
        auto it = plans_cache_.find(key);
        if (it != plans_cache_.end() && valid(it->second)) { Json j = it->second.plan; j.set("cached_at", it->second.at); return j; }
    }
    // Un seul calcul à la fois par plan. Avant : préparation d'avance (toutes les 15 s) + appli (toutes les 10 s) lançaient
    // le même calcul de 2 min avec le NAS en parallèle ; ils s'empilaient jusqu'à remplir le serveur (« serveur occupé »,
    // appli déconnectée). Si un calcul tourne : l'ancien plan s'il existe, sinon on attend celui-là.
    // L'ancien plan ne sert que s'il a été calculé avec les mêmes choix et le même état (seul son âge a expiré).
    auto same_inputs = [&](const CachedPlan& c) { return c.gen == gen && c.rev == rev; };
    if (plans_running_.count(key)) {
        auto it = plans_cache_.find(key);
        if (!fresh && it != plans_cache_.end() && same_inputs(it->second)) { Json j = it->second.plan; j.set("cached_at", it->second.at); j.set("refreshing", true); return j; }
        // Attente bornée : une demande ne bloque jamais un fil du serveur plus de 8 s pour un calcul déjà lancé.
        auto busy_answer = [&] {
            Json j = Json::object();
            j.set("peer", peer);
            j.set("error", "calcul en cours, réessayez dans un instant");
            j.set("computing", true);
            j.set("cached_at", now_unix());
            return j;
        };
        if (!plans_cv_.wait_for(l, std::chrono::seconds(8), [&] { return !plans_running_.count(key) || quit_.load(); })) return busy_answer();
        it = plans_cache_.find(key);
        if (it != plans_cache_.end() && same_inputs(it->second)) { Json j = it->second.plan; j.set("cached_at", it->second.at); return j; }
        if (plans_running_.count(key)) return busy_answer();  // un autre a déjà relancé entre-temps
    }
    plans_running_.insert(key);
    l.unlock();
    const std::int64_t t0 = now_unix();
    Json j = kind == "copies" ? sync_copies_plan(peer, full) : kind == "parties" ? parties_plan(peer) : kind == "apps" ? apps_plan(peer) : kind == "emu" ? emu_plan(peer) : dlc_plan(peer);
    l.lock();
    plans_cache_[key] = {j, now_unix(), gen, rev, now_unix() - t0};
    plans_running_.erase(key);
    l.unlock();
    plans_cv_.notify_all();
    j.set("cached_at", now_unix());
    return j;
}

void Engine::plans_loop() {
    // Laisse le moteur démarrer (scan, liaison), puis toutes les 15 s : les plans de chaque appareil en avance.
    for (int i = 0; i < 100 && !quit_; ++i) ::usleep(100 * 1000);
    while (!quit_) {
        const bool busy = sync_running_.load() || parties_running_.load();  // pendant une mise à niveau : pas de calcul en plus
        if (!busy && link_) {
            const Json peers = link_->peers();  // gardé : jamais de boucle sur un temporaire
            for (const auto& p : peers.items()) {
                if (quit_) break;
                if (!p["paired"].as_bool() || !p["online"].as_bool()) continue;
                const std::string inst = p["instance"].as_string();
                // Préparé d'avance seulement si une synchro est configurée avec cette PS5 ; sinon, à la demande.
                if (!sync_configured(inst)) continue;
                for (const char* k : {"copies", "parties", "dlc", "apps", "emu"}) { if (quit_) break; OpMark op("synchro préparée d'avance"); plan_cached(k, inst, std::string(k) == "copies"); }
            }
            for (const auto& r : remotes_->list()) {
                if (quit_) break;
                if (r.type == "switch" || !r.for_sync()) continue;  // NAS qui ne sert pas à la synchro
                if (!remotes_->same_as(r.id, "sync").empty()) continue;  // même NAS par un autre protocole : déjà préparé
                if (!sync_configured(r.id)) continue;  // NAS sans synchro configurée : à la demande
                for (const char* k : {"copies", "parties", "apps"}) { if (quit_) break; plan_cached(k, r.id, std::string(k) == "copies"); }  // NAS : sauvegardes, parties, dépôt d'applis
            }
        }
        memory::purge();  // la mémoire libérée retourne au système (jeux et applis doivent pouvoir se lancer)
        for (int i = 0; i < 150 && !quit_; ++i) ::usleep(100 * 1000);
    }
}

void Engine::scan_loop() {
    using namespace std::chrono;
    auto last = steady_clock::now();
    while (!quit_) {
        if (quiet_) { ::usleep(300 * 1000); continue; }  // la console se ferme ou se met en veille : aucun relevé, aucune tâche de plan
        // Disques des PS5 jumelées : toutes les 30 s, et tout de suite quand l'une d'elles apparaît ou disparaît
        // (démarrage, autre console rallumée) — Appareils la montre avec son stockage sans attendre.
        {
            std::string sig;
            if (link_) { const Json ps = link_->peers(); for (const auto& p : ps.items()) if (p["paired"].as_bool() && p["online"].as_bool()) sig += p["instance"].as_string() + ","; }
            const bool changed = sig != peer_online_sig_;
            // Pas d'appels pour rien : tout de suite quand une PS5 arrive ou part, sinon disques toutes les 2 min et
            // sauvegardes / comptes / jeux toutes les 10 min (avant : 30 s et 2 min, les deux PS5 se chargeaient l'une l'autre).
            if (changed || now_unix() - peer_places_at_ >= 120) { peer_online_sig_ = sig; refresh_peer_places(); }
            if (changed || now_unix() - peer_backups_at_ >= 600) refresh_peer_backups();
        }
        // Rescan à la demande, ou toutes les 60 s (le cache rend un scan sans changement quasi gratuit).
        const bool asked = scan_requested_.exchange(false);
        static const int scan_period = [] { const char* e = std::getenv("PBC_SCAN_PERIOD"); return e && std::atoi(e) > 0 ? std::atoi(e) : 60; }();  // Mac (essais) seulement
        if (asked || steady_clock::now() - last > seconds(scan_period)) {
            // 2/12 (passe de performance) : le relevé de chaque minute est silencieux. Avant, il montrait « Actualisation… »
            // et changeait la révision deux fois, même sans aucun changement : la télé et chaque page ouverte relisaient
            // toute la collection chaque minute. Seul un relevé demandé se montre ; la révision ne bouge que si le
            // résultat a changé (la place libre compte au Go près, comme pour les disques des autres PS5).
            if (asked) { { MuGuard l(mu_, __FILE__, __LINE__); scanning_ = true; } ++revision_; }
            OpMark op_places("détection des disques");
            auto places = places::detect();
            // Émulateurs installés et leurs dossiers de jeux (réglages d'abord, défauts ensuite).
            std::vector<std::string> usb, tids;
            for (const auto& p : places) if (p.type == Place::Type::usb) usb.push_back(p.mount);
            for (const char* d : {"/data/homebrew", "/user/app"}) {
                std::vector<fs::Entry> entries;
                if (fs::list(fs::host(d), entries)) for (const auto& e : entries) if (e.dir) tids.push_back(e.name);
            }
            scan::Stats st;
            std::vector<Item> items;
            {
                std::lock_guard<std::mutex> l(catalog_mu_);
                catalog_.resolve(usb, tids);
                titles_->clear_config();
                for (const auto& em : catalog_.all())
                    for (const auto& t : em.title_ids) titles_->set_config_files(t, em.config_files);
                OpMark op_scan("scan des jeux");
                items = scanner_.run(places, roms_->roots(), &st);
                if (st.reused < st.dirs) scanner_.save_cache(fs::host(fs::join(dir_, "scan-cache.json")));
            }
            // Sauvegardes PS5/PS4 de chaque compte : sur le jeu installé, ou « sauvegarde seule ».
            {
                const auto apps = appdb::read();
                // Titre installé mais type « application » dans la base système (YouTube, Netflix…) : pas un jeu.
                for (auto& it : items) {
                    auto a = apps.find(it.title_id);
                    // …sauf un jeu dont la fiche dit « jeu du commerce » : installé par un outil homebrew, la base le
                    // range en APP_TYPE 5 (vu : Beast of Reincarnation sur la PS5-02). Lu seulement pour ces rares titres.
                    if (it.kind == Kind::game_ps5 && a != apps.end() && a->second.is_app()
                        && !scan::is_retail(scan::installed_meta(it.title_id) + "/param.json")) it.kind = Kind::app;
                }
                const auto accs_now = accounts::list();
                saves::attach(items, accs_now, apps);
                // Registre des identités : les comptes de la console, puis les registres des disques USB (mis en commun,
                // et réécrits sur chaque disque pour qu'un formatage de la console ne fasse pas oublier les noms).
                for (const auto& a : accs_now) identities_->note(a.account_id, a.name, a.user_id, now_unix());
                for (const auto& a : accs_now) if (!a.name.empty()) { std::lock_guard<std::mutex> l(console_name_mu_); if (!console_name_system_) console_name_ = "PS5 · " + a.name; break; }
                for (const auto& pl : places)
                    if (pl.type == Place::Type::usb) {
                        std::string text;
                        const std::string folder = settings().custom_folder.empty() ? fs::join(pl.mount, places::default_folder) : settings().custom_folder;
                        Json other;
                        const std::string path = fs::host(fs::join(folder, "identities.json"));
                        if (fs::read(path, text) && Json::parse(text, other)) identities_->merge(other);
                    }
                const std::string reg = identities_->to_json().dump(true) + "\n";
                for (const auto& pl : places)
                    if (pl.type == Place::Type::usb) {
                        std::string text;
                        const std::string folder = settings().custom_folder.empty() ? fs::join(pl.mount, places::default_folder) : settings().custom_folder;
                        if (!fs::is_dir(fs::host(folder))) continue;  // jamais créer « PBC Backup » juste pour le registre
                        const std::string path = fs::host(fs::join(folder, "identities.json"));
                        if (!fs::read(path, text) || text != reg) fs::write_atomic(path, reg);
                    }
                identities_->save();
                for (auto& it : items) if (it.kind == Kind::rom && it.cover.empty()) it.cover = fetcher_->lookup(it.key, it.platform, it.title);
                for (auto& it : items) official_cover(it);
            }
            static std::string scan_sig;
            std::string sig;
            for (const auto& pl : places) sig += pl.id + "|" + pl.mount + "|" + pl.label + "|" + std::to_string(pl.total) + "|" + std::to_string(pl.free >> 30) + "\n";
            for (const auto& it : items) sig += it.to_json().dump() + "\n";
            const bool same = sig == scan_sig;
            scan_sig = std::move(sig);
            {
                MuGuard l(mu_, __FILE__, __LINE__);
                places_ = std::move(places);
                items_ = std::move(items);
                last_scan_ = st;
                scanned_at_ = now_unix();
                scanning_ = false;
            }
            if (!same) save_items();
            if (!same || asked) ++revision_;
            last = steady_clock::now();
        }
        // Plans dus : on crée leurs tâches (au plus une fois par minute de vérification).
        static std::int64_t last_plan_check = 0, last_play_tick = 0, last_update_check = 0;
        const std::int64_t now = now_unix();
        // Mises à jour : une recherche toutes les heures (si « Rechercher automatiquement » est à Oui).
        if (!last_update_check) last_update_check = now;  // celle du démarrage compte pour la première
        if (now - last_update_check >= 3600) {
            last_update_check = now;
            if (settings().update_auto_check) {
                updater_->check_auto(600);
                if (!center_updater_->installed_version().empty()) center_updater_->check_auto(600);  // lot 77
            }
        }
        // « Démarrer avec la console » : notre entrée chez Payload Manager, posée d'elle-même (après un premier relevé réussi, puis
        // toutes les 10 min : il peut être installé plus tard). Dans un fil à part, qui ne garde rien du moteur.
        static std::int64_t last_pm_check = 0;
        if (scanned_at_ > 0 && now - last_pm_check >= 600) {
            last_pm_check = now;
            std::thread([app = app_dir_, dir = dir_, done = ui_text("Ajouté au démarrage de Payload Manager")] {
                static std::mutex one;
                std::unique_lock<std::mutex> l(one, std::try_to_lock);
                if (l.owns_lock() && autostart::ensure_pldmgr(app, dir)) notify::send(done);
            }).detach();
        }
        // 29/11 : un jeu bloqué par le contrôle parental, fermé tout de suite (relevé toutes les 2 s, seulement s'il y en a un).
        static std::int64_t last_block_watch = 0;
        if (now - last_block_watch >= 2) { last_block_watch = now; family_block_watch(now); }
        // Temps de jeu : le jeu en cours, toutes les 30 s (sessions additionnées par jeu). Mac (essais) : PBC_PLAY_TICK secondes.
        static const std::int64_t play_tick = [] { const char* e = std::getenv("PBC_PLAY_TICK"); return e && std::atoi(e) > 0 ? std::atoi(e) : 30; }();
        if (now - last_play_tick >= play_tick) {
            last_play_tick = now;
            const std::string run = images::running_title_soon();
            {
                std::lock_guard<std::mutex> l(playtime_mu_);
                playtime_->tick(run == "?" ? std::string() : run, now, run == "?" ? std::string() : foreground_user_hex());
            }
            if (!run.empty() && run != "?" && !pbc::is_ours(run)) family_tick(now, run);  // rappels de temps de jeu (PS5 Center › Joueurs)
            if (run != "?") ingame_tick(run, now);  // C39b : la partie en cours, et les alertes en jeu si elles sont allumées
            const bool was = game_running_;
            game_running_ = !run.empty() && !pbc::is_ours(run);
            *in_game_ = game_running_.load();
            const bool was_night = night_;
            night_ = night_now(settings());
            if (bt_ && (was != game_running_ || was_night != night_)) bt_->configure(bt_config(settings()));  // pendant une partie, la nuit
            // Jamais pendant une partie ; Backup Center lui-même au premier plan n'est pas une partie.
            if ((run.empty() || pbc::is_ours(run)) && settings().update_auto_install) auto_install_step();
            events_tick(run, now);      // règles « quand… alors… » (PS5 Center) : de la mémoire seulement
            if (now - last_uptime_ >= std::min<std::int64_t>(60, 2 * play_tick)) { last_uptime_ = now; uptime_tick(now); }  // « allumée quand » : un repère par minute (Mac, PBC_PLAY_TICK court : plus souvent)
            parties_auto_tick(run, now);  // synchro automatique des parties : à la fermeture d'un jeu, la nuit
            plans_after_game_tick(run, now);  // B25 : plans « aussi après chaque partie »
            if (const unsigned ne = net_epoch().load(); ne != net_seen_) { net_seen_ = ne; if (bt_) bt_->network_changed(); }
            smp_tick(run);  // images et dossiers : notre ShadowMount intégré quand le ShadowMountPlus installé n'est pas là
        }
        ingame_due(now);  // C39b : un bandeau demandé avec un délai (mémoire seule)
        launch_save_tick();  // C29g : la copie d'avant le lancement (mémoire seule, une fois par seconde au plus)
        if (now - last_plan_check >= 20) {
            last_plan_check = now;
            for (const auto& p : plans_->due(now)) {
                if (p.kind == "maintenance") { maintenance_step(p, now); continue; }  // automatisations : leurs propres règles
                std::string err, holder;
                // L'un après l'autre : si une autre PS5 fait déjà ce plan vers la même destination, on attend (10 min),
                // puis le contrôle « déjà à jour » ne refait que ce qui manque.
                const std::string dkey = dest_key(p.place);
                if (dest_busy(dkey, holder) || !plan_lock(p, true, holder)) {  // une autre PS5 s'est annoncée, ou tient le verrou
                    plans_->postpone(p.id, now + 600);
                    log("plan due id=%s : %s fait déjà un plan vers cette destination, réessai dans 10 min", p.id.c_str(), holder.c_str());
                    continue;
                }
                const int n = run_plan(p.id, err);
                log("plan due id=%s queued=%d error=%s", p.id.c_str(), n, err.c_str());
                if (n > 0) { plan_locks_[p.id] = now; plan_note_peers("start", dkey, p.name); }
                else { std::string h; plan_lock(p, false, h); }  // rien lancé (tout déjà à jour) : verrou retiré tout de suite
            }
            // Verrous des plans dont toutes les tâches sont finies : retirés.
            for (auto it = plan_locks_.begin(); it != plan_locks_.end();) {
                plans::Plan p;
                if (!plans_->get(it->first, p)) { it = plan_locks_.erase(it); continue; }
                bool busy = false;
                for (const auto& t : queue_->list())
                    if ((t.state == tasks::State::queued || t.state == tasks::State::running || t.state == tasks::State::paused) &&
                        t.request["origin"].as_string() == "plan:" + p.name) busy = true;
                if (busy && now - it->second < 3 * 3600) { ++it; continue; }
                std::string h;
                plan_lock(p, false, h);
                plan_note_peers("done", dest_key(p.place), p.name);  // les autres relisent nos copies avant leur plan
                it = plan_locks_.erase(it);
            }
        }
        ::usleep(200 * 1000);
    }
}

// Alimentation : refusée pendant une partie ou une copie, sauf `force` (l'utilisateur a confirmé).
bool Engine::power(const std::string& action, bool force, std::string& error) {
    // Le mode repos plante les consoles débridées (réseau coupé, console à rallumer à la main).
    if (action == "rest") { error = "mode repos désactivé : il peut planter une console débridée (redémarrer ou éteindre)"; return false; }
    if (!force) {
        const std::string run = images::running_title_soon();
        if (!run.empty() && !pbc::is_ours(run)) { error = msgf("une partie est en cours (%s)", run); return false; }
        if (std::string tid, ttl; queue_->running(tid, ttl)) { error = "une copie est en cours"; return false; }
        const Json sends = link_sends();  // gardé : le parcours lit dedans
        for (const auto& [id, s] : sends.members()) if (s["state"].as_string() == "running") { error = "un envoi est en cours"; return false; }
    }
    // Une seule demande à la fois : Backup Center et PS5 Center (télé, web) peuvent la demander presque ensemble.
    static std::atomic<std::int64_t> last{0};
    const std::int64_t now = static_cast<std::int64_t>(std::time(nullptr));
    if (now - last.load() < 20) { error = "un redémarrage ou un arrêt est déjà demandé"; return false; }
    log("power request action=%s force=%d", action.c_str(), force ? 1 : 0);
    if (!power::request(action, 1500, error)) return false;
    last = now;
    return true;
}

// ---- « Fichiers » : copier / déplacer n'importe quels fichiers ou dossiers (files/files.hpp) ----------------------
namespace {
// Chemin sûr : absolu, sans « . » ni « .. », sans octet nul.
bool clean_abs(const std::string& p) {
    if (p.empty() || p[0] != '/' || p.size() > 2048 || p.find('\0') != std::string::npos) return false;
    for (std::size_t s = 1; s <= p.size();) {
        const auto e = p.find('/', s);
        const std::string seg = p.substr(s, e == std::string::npos ? std::string::npos : e - s);
        if (seg == ".." || seg == ".") return false;
        if (e == std::string::npos) break;
        s = e + 1;
    }
    return true;
}
// Dossier d'état du moteur (jetons, liaison) : jamais lu ni écrit par « Fichiers », ici ou depuis l'autre PS5.
bool forbidden_local(const std::string& p) {
    return p == "/data/pbc-backup-center" || p.rfind("/data/pbc-backup-center/", 0) == 0;
}
}  // namespace

Json Engine::files_places() {
    Json a = Json::array();
    std::vector<Place> ps;
    { MuGuard l(mu_, __FILE__, __LINE__); ps = places_; }
    for (const auto& p : ps) {
        Json j = Json::object();
        j.set("id", p.id); j.set("kind", "here"); j.set("label", p.label); j.set("root", p.mount);
        j.set("free", p.free); j.set("total", p.total);
        a.push(j);
    }
    for (const auto& r : remotes_->list()) {
        Json j = Json::object();
        j.set("id", r.id); j.set("kind", r.type == "switch" ? "switch" : r.type == "share" ? "share" : "nas"); j.set("label", r.name);
        j.set("root", r.ftp.root.empty() ? std::string("/") : r.ftp.root);
        if (r.read_only()) j.set("readonly", true);  // partage reçu : on y lit seulement
        a.push(j);
    }
    Json pp;
    { MuGuard l(mu_, __FILE__, __LINE__); pp = peer_places_; }
    for (const auto& p : pp.items()) {
        std::string inst, place;
        if (!store::parse_peer_id(p["id"].as_string(), inst, place)) continue;
        Json j = Json::object();
        j.set("id", "peerfiles:" + inst + ":" + place); j.set("kind", "peer"); j.set("label", p["label"]); j.set("root", "/");
        j.set("free", p["free"]); j.set("total", p["total"]);
        a.push(j);
    }
    return a;
}

// Partage reçu (lecture seule) : rien ne s'y crée, ne s'y copie ni ne s'y supprime.
bool Engine::read_only_place(const std::string& id) const {
    store::Remote r;
    return id.rfind("remote:", 0) == 0 && remotes_->find(id, r) && r.read_only();
}

std::unique_ptr<store::Store> Engine::open_files_place(const std::string& id, std::string& error) {
    if (id.rfind("peerfiles:", 0) == 0) {
        std::string inst, place;
        if (!store::parse_peer_id("peer:" + id.substr(10), inst, place) || !link_) { error = "PS5 inconnue"; return nullptr; }
        return store::peer(*link_, inst, "files:" + place, id);
    }
    if (id.rfind("remote:", 0) == 0) return remotes_->open(id, error);
    Place p;
    if (!resolve_place(id, p, error)) return nullptr;
    return store::local();
}

bool Engine::files_list(const std::string& place, const std::string& path, Json& out, std::string& error) {
    if (!clean_abs(path)) { error = "chemin invalide"; return false; }
    const bool here = place.rfind("peerfiles:", 0) != 0 && place.rfind("remote:", 0) != 0;
    if (here && forbidden_local(path)) { error = "dossier réservé au moteur"; return false; }
    auto st = open_files_place(place, error);
    if (!st) return false;
    std::vector<fs::Entry> es;
    if (!st->list(path, es)) { const std::string why = st->list_error(); error = why.empty() ? std::string("dossier illisible") : why; return false; }
    std::sort(es.begin(), es.end(), [](const fs::Entry& a, const fs::Entry& b) { return a.dir != b.dir ? a.dir : a.name < b.name; });
    Json a = Json::array();
    for (const auto& e : es) {
        if (!files::safe_name(e.name) || (e.name.size() > 5 && e.name.compare(e.name.size() - 5, 5, ".part") == 0)) continue;
        if (here && forbidden_local(fs::join(path, e.name))) continue;
        Json x = Json::object();
        x.set("name", e.name); x.set("dir", e.dir); x.set("size", static_cast<std::int64_t>(e.size)); x.set("mtime", e.mtime);
        a.push(x);
    }
    out = Json::object();
    out.set("path", path);
    out.set("entries", a);
    if (fs::Space sp; st->space(path, sp)) { out.set("free", static_cast<std::int64_t>(sp.free)); out.set("total", static_cast<std::int64_t>(sp.total)); }
    return true;
}

bool Engine::files_mkdir(const std::string& place, const std::string& path, std::string& error) {
    const bool here = place.rfind("peerfiles:", 0) != 0 && place.rfind("remote:", 0) != 0;
    if (!clean_abs(path) || (here && forbidden_local(path))) { error = "chemin invalide"; return false; }
    if (read_only_place(place)) { error = "partage en lecture seule"; return false; }
    auto st = open_files_place(place, error);
    if (!st) return false;
    if (!st->mkdirs(path)) { error = "dossier impossible à créer"; return false; }
    return true;
}

namespace {
// « Supprimer » sur cette PS5 : jamais le système, les jeux et sauvegardes gérés par la console, le moteur, la racine
// d'un disque ni un dossier de premier niveau (/data, /mnt/usb1…).
bool delete_protected_local(const std::string& p, const std::vector<std::string>& mounts) {
    if (forbidden_local(p) || std::count(p.begin(), p.end(), '/') < 2) return true;
    for (const char* bad : {"/system", "/system_ex", "/preinst", "/user", "/dev", "/proc", "/mnt/sandbox", "/data/homebrew", "/update"})
        if (p == bad || p.rfind(std::string(bad) + "/", 0) == 0) return true;  // /data/homebrew : les applis installées (dont celle-ci)
    for (const auto& m : mounts) if (!m.empty() && (p == m || m.rfind(p + "/", 0) == 0)) return true;  // un disque ou ce qui le contient
    return false;
}
}  // namespace

std::string Engine::files_delete(const Json& b, std::string& error) {
    const std::string place = b["place"].as_string(), dir = b["dir"].as_string();
    if (b["confirm"].as_string() != "SUPPRIMER") { error = "confirmation manquante"; return ""; }
    if (place.rfind("peerfiles:", 0) == 0) { error = "suppression sur l'autre PS5 : pas encore possible"; return ""; }
    if (read_only_place(place)) { error = "partage en lecture seule : rien n'y est supprimé"; return ""; }
    if (!clean_abs(dir)) { error = "chemin invalide"; return ""; }
    if (!b["names"].is_array() || b["names"].items().empty()) { error = "rien de choisi"; return ""; }
    const bool here = place.rfind("remote:", 0) != 0;
    std::vector<std::string> mounts;
    if (here) { MuGuard l(mu_, __FILE__, __LINE__); for (const auto& p : places_) mounts.push_back(p.mount); }
    for (const auto& n : b["names"].items()) {
        if (!files::safe_name(n.as_string())) { error = "nom invalide"; return ""; }
        const std::string path = fs::join(dir, n.as_string());
        if (here && delete_protected_local(path, mounts)) { error = msgf("élément protégé : %s", path); return ""; }
        if (!here && path.find('/', 1) == std::string::npos && dir == "/") { error = msgf("élément protégé (racine du partage) : %s", path); return ""; }
    }
    std::string e1;
    if (!open_files_place(place, e1)) { error = msgf("endroit injoignable : %s", e1); return ""; }
    Json r = Json::object();
    r.set("op", "delete");
    r.set("place", place);
    r.set("dir", dir);
    r.set("names", b["names"]);
    const std::size_t n = b["names"].items().size();
    const std::string title = "Supprimer · " + (n == 1 ? b["names"].items()[0].as_string() : std::to_string(n) + " éléments");
    log("files: suppression demandée place=%s dir=%s n=%d", place.c_str(), dir.c_str(), static_cast<int>(n));
    return queue_->add_files(r, title);
}

Json Engine::uninstall_status() const {
    std::lock_guard<std::mutex> l(uninstall_mu_);
    return uninstall_status_.is_object() ? uninstall_status_ : Json::object();
}

// Un .pkg lancé par Kraken (le nôtre) : noté dans notre liste ; à défaut (liste perdue), un jeu que ShadowMountPlus ne
// connaît pas, inscrit sans installation de la console (pas d'app.pkg), dont un .pkg portant le numéro est dans un
// dossier de jeux.
bool Engine::kraken_owns(const std::string& tid) {
    const Json kt = kraken_titles();
    if (kt.has(tid)) return kt[tid]["state"].as_string() == "registered";
    if (!images::smp_game_sources(tid).empty() || !images::manual_sources(tid).empty()) return false;
    if (!fs::is_dir(fs::host("/user/app/" + tid)) || fs::exists(fs::host("/user/app/" + tid + "/app.pkg"))) return false;
    std::vector<Place> ps;
    { MuGuard l(mu_, __FILE__, __LINE__); ps = places_; }
    for (const auto& p : ps) {
        if (p.mount.empty() || (p.type != Place::Type::internal && p.type != Place::Type::usb)) continue;
        std::vector<fs::Entry> es;
        if (!fs::list(fs::host(images::games_root(p.mount == "/user" ? std::string("/data") : p.mount)), es)) continue;
        for (const auto& x : es)
            if (!x.dir && x.name.size() > 4 && strcasecmp(x.name.c_str() + x.name.size() - 4, ".pkg") == 0 && x.name.find(tid) != std::string::npos) return true;
    }
    return false;
}

// Comment ce jeu se désinstalle ici : par qui (ShadowMountPlus ou la console) et ce qui peut être supprimé avec lui
// (son image, son dossier ou son .pkg ; rien pour un jeu installé par la console). Pour le menu « Désinstaller… ».
Json Engine::uninstall_info(const std::string& tid) {
    Json out = Json::object();
    out.set("title_id", tid);
    std::vector<std::string> sources = images::manual_sources(tid);
    for (const auto& s : images::smp_game_sources(tid))
        if (std::find(sources.begin(), sources.end(), s) == sources.end()) sources.push_back(s);
    {
        MuGuard l(mu_, __FILE__, __LINE__);
        for (const auto& it : items_)
            if (it.title_id == tid && (it.kind == Kind::game_ps5 || it.kind == Kind::game_ps4 || it.kind == Kind::app))  // les applis aussi
                for (const auto& c : it.components)
                    if (c.part == Part::game || c.part == Part::app)  // le contenu du jeu, ou celui de l'appli
                        for (const auto& s : c.sources)
                            if (std::find(sources.begin(), sources.end(), s.source) == sources.end() && s.source.rfind("/user/", 0) != 0) sources.push_back(s.source);
    }
    const bool kraken = kraken_owns(tid);
    std::string kind, path;
    if (kraken) {
        kind = "pkg";
        const Json kt = kraken_titles();
        path = kt[tid]["pkg"].as_string();
    } else if (!sources.empty()) {
        path = sources.front();
        kind = fs::is_dir(fs::host(path)) ? "folder" : "image";
    }
    out.set("by", kraken || sources.empty() ? "console" : "smp");
    out.set("kind", kind);  // "pkg", "image", "folder" ou "" (rien à supprimer : jeu installé par la console)
    out.set("path", path);
    return out;
}

bool Engine::uninstall_game(const Json& body, std::string& error) {
    const std::string tid = body["title_id"].as_string();
    const bool delete_source = body["delete_source"].as_bool();
    if (body["confirm"].as_string() != "DESINSTALLER") { error = "confirmation manquante"; return false; }
    if (tid.size() != 9 || (tid.rfind("PPSA", 0) != 0 && tid.rfind("CUSA", 0) != 0)) { error = "numéro de jeu invalide"; return false; }
    if (pbc::is_ours(tid)) { error = tid == kBackupCenterTid ? "Backup Center ne se désinstalle pas lui-même" : "PS5 Center ne se désinstalle pas d'ici"; return false; }
    if (images::running_title() == tid) { error = "le jeu est ouvert : fermez-le d'abord"; return false; }
    // Ce qu'on sait du jeu ici : son contenu (image ou dossier) et ses sauvegardes sur la console.
    Item game, saves_item;
    bool has_game = false, has_saves = false;
    {
        MuGuard l(mu_, __FILE__, __LINE__);
        for (const auto& it : items_) {
            if (it.title_id != tid || (it.kind != Kind::game_ps5 && it.kind != Kind::game_ps4)) continue;
            for (const auto& c : it.components) {
                if (c.part == Part::game && !c.sources.empty() && !has_game) { game = it; has_game = true; }
                if (c.part == Part::save && !c.sources.empty() && !has_saves) { saves_item = it; has_saves = true; }
            }
        }
    }
    std::vector<std::string> sources = images::manual_sources(tid);
    const std::vector<std::string> listed = sources;  // à remettre dans la liste si la suite échoue
    for (const auto& s : images::smp_game_sources(tid))
        if (std::find(sources.begin(), sources.end(), s) == sources.end()) sources.push_back(s);
    if (has_game)
        for (const auto& c : game.components)
            if (c.part == Part::game)
                for (const auto& s : c.sources)
                    if (std::find(sources.begin(), sources.end(), s.source) == sources.end()) sources.push_back(s.source);
    if (!has_game && sources.empty() && !fs::is_dir(fs::host("/user/app/" + tid)) && scan::installed_pkg(tid).empty()) { error = "jeu introuvable sur cette PS5"; return false; }  // stockage étendu aussi
    {
        std::lock_guard<std::mutex> l(uninstall_mu_);
        if (uninstall_running_) { error = "une désinstallation est déjà en cours"; return false; }
        uninstall_running_ = true;
        uninstall_status_ = Json::object();
        uninstall_status_.set("state", "running");
        uninstall_status_.set("title_id", tid);
        uninstall_status_.set("title", has_game ? game.title : (has_saves ? saves_item.title : tid));
        uninstall_status_.set("step", "start");
        uninstall_status_.set("delete_source", delete_source);
        uninstall_status_.set("started", now_unix());
    }
    log("uninstall: %s demandé (supprimer la source : %d, %d source(s))", tid.c_str(), delete_source ? 1 : 0, static_cast<int>(sources.size()));
    std::thread([this, tid, delete_source, sources, listed, has_saves, saves_item] {
        auto set = [this](const char* k, const Json& v) { std::lock_guard<std::mutex> l(uninstall_mu_); uninstall_status_.set(k, v); };
        auto finish = [this, tid](const std::string& err) {
            std::lock_guard<std::mutex> l(uninstall_mu_);
            uninstall_status_.set("state", err.empty() ? "done" : "failed");
            if (!err.empty()) uninstall_status_.set("error", err);
            uninstall_status_.set("finished", now_unix());
            uninstall_running_ = false;
            log("uninstall: %s %s %s", tid.c_str(), err.empty() ? "terminé" : "échec", err.c_str());
        };
        // 1. Sauvegardes du jeu d'abord (sauvegarde normale, restaurable) : la désinstallation peut les effacer.
        if (has_saves) {
            set("step", "backup_saves");
            std::string task, err;
            if (!backup_item(saves_item, {Part::save}, "", task, err)) { finish("sauvegarde des parties impossible : " + err + " — rien n'a été désinstallé"); return; }
            set("backup_task", task);
            for (int i = 0;; ++i) {
                std::this_thread::sleep_for(std::chrono::seconds(2));
                tasks::Task t;
                if (!queue_->get(task, t)) { finish("sauvegarde des parties introuvable — rien n'a été désinstallé"); return; }
                if (t.state == tasks::State::done) break;
                if (t.state == tasks::State::failed || t.state == tasks::State::cancelled || i > 900) {
                    finish("sauvegarde des parties pas terminée (" + (t.error.empty() ? std::string("interrompue") : t.error) + ") — rien n'a été désinstallé");
                    return;
                }
            }
        }
        if (images::running_title() == tid) { finish("le jeu a été ouvert entre-temps — rien n'a été désinstallé"); return; }
        // 2. Retiré de la liste de ShadowMountPlus : sinon son prochain scan le réinstalle.
        set("step", "unlist");
        // En cas d'échec plus loin, la liste est remise comme avant (le jeu reste inscrit, rien n'est perdu).
        auto relist = [&listed] { for (const auto& s : listed) images::smp_manual_add(s); };
        for (const auto& s : images::manual_sources(tid)) {
            std::string err;
            if (!images::smp_manual_remove(s, err)) { relist(); finish(err); return; }
        }
        // 3. Désinstallation par ShadowMountPlus (le système l'accepte, puis retire le jeu en arrière-plan).
        set("step", "uninstall");
        const Json kt = kraken_titles();
        const bool kraken = kraken_owns(tid);
        // Un jeu de ShadowMountPlus : par lui ; un .pkg de Kraken, ou un jeu installé par la console (ShadowMountPlus ne
        // les connaît pas) : par la console elle-même.
        const bool by_console = kraken || std::none_of(sources.begin(), sources.end(), [](const std::string& s) { return s.rfind("/user/", 0) != 0 && s.rfind("/system", 0) != 0; });
        if (fs::is_dir(fs::host("/user/app/" + tid))) {
            std::string err;
            if (by_console ? !pkginst::uninstall(tid, err) : !images::smp_uninstall(tid, err)) { relist(); finish(err + " — le jeu reste installé"); return; }
            for (int i = 0; i < 60 && fs::is_dir(fs::host("/user/app/" + tid)); ++i) std::this_thread::sleep_for(std::chrono::seconds(2));
            if (fs::is_dir(fs::host("/user/app/" + tid))) set("note", "désinstallation acceptée, encore en cours côté système");
        }
        std::vector<std::string> all_sources = sources;
        if (kraken) {  // retiré de la liste de Kraken (plus surveillé au lancement) ; son .pkg compte parmi les sources
            Json en = kt[tid];
            en.set("state", "removed");
            kraken_note(tid, en);
            if (!en["pkg"].as_string().empty()) all_sources.push_back(en["pkg"].as_string());
            // Son .pkg dans le dossier de jeux d'un disque, même s'il manque à la liste (<TID>.pkg, ou <…>-<TID>_00-….pkg).
            std::vector<Place> ps;
            { MuGuard l(mu_, __FILE__, __LINE__); ps = places_; }
            for (const auto& p : ps) {
                if (p.mount.empty() || (p.type != Place::Type::internal && p.type != Place::Type::usb)) continue;
                const std::string root = images::games_root(p.mount == "/user" ? std::string("/data") : p.mount);
                std::vector<fs::Entry> es;
                if (!fs::list(fs::host(root), es)) continue;
                for (const auto& x : es)
                    if (!x.dir && x.name.size() > 4 && strcasecmp(x.name.c_str() + x.name.size() - 4, ".pkg") == 0 && x.name.find(tid) != std::string::npos) {
                        const std::string full = fs::join(root, x.name);
                        if (std::find(all_sources.begin(), all_sources.end(), full) == all_sources.end()) all_sources.push_back(full);
                    }
            }
        }
        // 4. Image ou dossier du jeu : seulement si demandé, et seulement ce qui porte le numéro du jeu.
        if (delete_source) {
            set("step", "delete_source");
            Json removed = Json::array();
            for (const auto& s : all_sources) {
                const std::string base(fs::basename(s));
                const bool our_pkg = kraken && base.size() > 4 && strcasecmp(base.c_str() + base.size() - 4, ".pkg") == 0 && base.find(tid) != std::string::npos;
                if ((base.compare(0, 9, tid) != 0 && !our_pkg) || s.rfind("/user/", 0) == 0 || s.rfind("/system", 0) == 0 || s.find("/../") != std::string::npos) continue;
                if (images::mounted(s, images::kind_of(s), tid)) continue;  // encore monté : on n'y touche pas
                const bool ok = fs::is_dir(fs::host(s)) ? fs::remove_tree(fs::host(s)) : ::unlink(fs::host(s).c_str()) == 0;
                ::unlink(fs::host(s + ".vhash").c_str());
                if (ok) removed.push(s);
            }
            set("removed", removed);
        }
        request_scan();
        finish("");
    }).detach();
    return true;
}

// 2/12 : Fiche de console › Stockage et dossiers › « Copier ce dossier vers… » : un dossier de cette PS5 vers une clé (un autre
// disque d'ici) ou un NAS, dans « Copies PS5 Center » là-bas. Essai « foldercopy », coupé par défaut. Copie seulement : jamais
// de suppression ni de déplacement (move toujours faux), jamais tout un disque, jamais depuis une autre PS5.
std::string Engine::storage_copy(const Json& b, std::string& error) {
    if (!center_feature("foldercopy")) { error = "copier un dossier est coupé (Dépannage)"; return ""; }
    const std::string place = b["place"].as_string(), dst = b["dst_place"].as_string();
    std::string path = b["path"].as_string();
    while (path.size() > 1 && path.back() == '/') path.pop_back();
    Json src_p, dst_p;
    const Json places = files_places();
    for (const auto& p : places.items()) {
        if (p["id"].as_string() == place) src_p = p;
        if (p["id"].as_string() == dst) dst_p = p;
    }
    if (!src_p.is_object() || src_p["kind"].as_string() != "here") { error = "un dossier de cette PS5 seulement"; return ""; }
    if (!dst_p.is_object() || dst == place || (dst_p["kind"].as_string() != "here" && dst_p["kind"].as_string() != "nas")) { error = "choisissez une clé ou un NAS"; return ""; }
    std::string root = src_p["root"].as_string();
    while (root.size() > 1 && root.back() == '/') root.pop_back();
    if (path.empty() || path == "/" || path == root || path.find('/') == std::string::npos) { error = "choisissez un dossier, pas tout le disque"; return ""; }
    const std::string dir = path.substr(0, path.rfind('/')).empty() ? std::string("/") : path.substr(0, path.rfind('/')), name = path.substr(path.rfind('/') + 1);
    std::string base = dst_p["root"].as_string();
    while (base.size() > 1 && base.back() == '/') base.pop_back();
    Json c = Json::object(), names = Json::array();
    names.push(name);
    c.set("src_place", place); c.set("src_dir", dir); c.set("dst_place", dst); c.set("dst_dir", (base == "/" ? std::string() : base) + "/Copies PS5 Center");
    c.set("names", names); c.set("move", false);  // copie seulement
    const std::string t = files_copy(c, error);
    if (!t.empty()) log("stockage : copie du dossier %s vers %s (tâche %s)", path.c_str(), dst.c_str(), t.c_str());
    return t;
}

std::string Engine::files_copy(const Json& b, std::string& error, bool connect) {
    const std::string sp = b["src_place"].as_string(), dp = b["dst_place"].as_string();
    const std::string sd = b["src_dir"].as_string(), dd = b["dst_dir"].as_string();
    auto here = [](const std::string& p) { return p.rfind("peerfiles:", 0) != 0 && p.rfind("remote:", 0) != 0; };
    if (!clean_abs(sd) || !clean_abs(dd) || (here(sp) && forbidden_local(sd)) || (here(dp) && forbidden_local(dd))) { error = "chemin invalide"; return ""; }
    if (!b["names"].is_array() || b["names"].items().empty()) { error = "rien de choisi"; return ""; }
    for (const auto& n : b["names"].items()) if (!files::safe_name(n.as_string())) { error = "nom invalide"; return ""; }
    if (read_only_place(dp)) { error = "partage en lecture seule : choisissez une autre destination"; return ""; }
    if (b["move"].as_bool() && read_only_place(sp)) { error = "partage en lecture seule : copier plutôt que déplacer"; return ""; }
    if (sp == dp) {  // pas de copie d'un dossier dans lui-même
        for (const auto& n : b["names"].items()) {
            const std::string src = fs::join(sd, n.as_string());
            if (dd == src || dd.rfind(src + "/", 0) == 0) { error = "la destination est dans un dossier copié"; return ""; }
        }
    }
    std::string e1, e2;
    if (connect && !open_files_place(sp, e1)) { error = msgf("départ injoignable : %s", e1); return ""; }
    if (connect && !open_files_place(dp, e2)) { error = msgf("destination injoignable : %s", msg_text(e2)); return ""; }
    Json r = Json::object();
    for (const char* k : {"src_place", "src_dir", "dst_place", "dst_dir"}) r.set(k, b[k]);
    r.set("names", b["names"]);
    r.set("move", b["move"].as_bool());
    if (!b["as"].as_string().empty()) {  // un seul élément, renommé à l'arrivée
        if (b["names"].items().size() != 1 || !files::safe_name(b["as"].as_string())) { error = "nom invalide"; return ""; }
        r.set("as", b["as"]);
    }
    // Un téléchargement (menu Téléchargements) : depuis un lien reçu, ou depuis une PS5 à distance (jointe par Internet).
    bool from_wan = false;
    if (sp.rfind("peerfiles:", 0) == 0 && link_) {
        const std::string inst = sp.substr(10, sp.find(':', 10) - 10);
        from_wan = link_->via_wan(inst);
    }
    if (read_only_place(sp) || from_wan) r.set("origin", "download");
    const std::size_t n = b["names"].items().size();
    const std::string title = n == 1 ? (b["as"].as_string().empty() ? b["names"].items()[0].as_string() : b["as"].as_string()) : std::to_string(n) + " éléments";
    return queue_->add_files(r, title);
}

// « Installer automatiquement » : une mise à jour trouvée est installée, puis le moteur est relancé quand aucune tâche
// ne tourne (ses tâches reprendraient, mais on évite de couper une copie). Appelé toutes les 30 s, hors partie.
void Engine::auto_install_step() {
    {   // Lot 77 : PS5 Center installé ici, mis à jour seul aussi ; jamais pendant une partie (vérifié par l'appelant) ni
        // pendant une copie ou un envoi. Seulement ses fichiers : le moteur qui tourne n'est pas touché.
        const Json c = center_updater_->status();
        bool sending = false;
        const Json sends = link_sends();  // gardé le temps de la boucle (pas un temporaire)
        for (const auto& [id, s] : sends.members()) if (s["state"].as_string() == "running") sending = true;
        if (!center_updater_->installed_version().empty() && c["state"].as_string() == "available" && !center_updater_->skipped(c["available"].as_string())
            && !queue_->has_work() && !sending) {
            std::string err;
            const bool ok = center_updater_->install(err);
            log("update auto-install center version=%s ok=%d %s", c["available"].as_string().c_str(), ok ? 1 : 0, err.c_str());
        }
    }
    const Json u = updater_->status();
    const std::string st = u["state"].as_string();
    if (st == "available" && !updater_->skipped(u["available"].as_string())) {  // jamais la version quittée par « Revenir »
        std::string err;
        const bool ok = updater_->install(err);
        log("update auto-install version=%s ok=%d %s", u["available"].as_string().c_str(), ok ? 1 : 0, err.c_str());
        return;
    }
    static std::string restarted_for;  // une seule tentative de relance par version installée
    const std::string inst = u["installed"].as_string();
    if (!u["engine_restart_needed"].as_bool() || inst.empty() || inst == restarted_for || st == "downloading" || st == "installing") return;
    if (queue_->has_work()) return;
    const Json sends = link_sends();  // lot 77 : gardé le temps de la boucle (un temporaire était lu après sa fin)
    for (const auto& [id, s] : sends.members()) if (s["state"].as_string() == "running") return;
    restarted_for = inst;
    std::string err;
    const bool ok = updater_->restart_engine(err);
    log("update auto-restart installed=%s ok=%d %s", inst.c_str(), ok ? 1 : 0, err.c_str());
}

void Engine::save_items() {
    Json j = Json::object();
    Json a = Json::array();
    {
        MuGuard l(mu_, __FILE__, __LINE__);
        for (const auto& it : items_) a.push(it.to_json());
        j.set("scanned_at", scanned_at_);
    }
    j.set("items", a);
    fs::write_atomic(fs::host(fs::join(dir_, "items.json")), j.dump() + "\n");
}

void Engine::load_items() {
    std::string text;
    Json j;
    if (!fs::read(fs::host(fs::join(dir_, "items.json")), text, 64u << 20) || !Json::parse(text, j)) return;
    MuGuard l(mu_, __FILE__, __LINE__);
    items_.clear();
    for (const auto& ij : j["items"].items()) { Item it; if (Item::from_json(ij, it)) items_.push_back(std::move(it)); }
    scanned_at_ = j["scanned_at"].as_int();
}

std::int64_t Engine::now_unix_engine() { return now_unix(); }

namespace {
std::mutex g_tv_mu;
std::string g_tv_version;
std::int64_t g_tv_seen = 0;
}
std::vector<std::pair<std::int64_t, std::string>> g_local_reqs;
std::mutex g_upd_mu;
std::map<std::string, std::int64_t> g_upd_tokens;   // jeton → expiration
Json g_upd_status = Json::object();
std::atomic<bool> g_upd_running{false};

bool Engine::update_token_ok(const std::string& token) {
    std::lock_guard<std::mutex> l(g_upd_mu);
    const auto it = g_upd_tokens.find(token);
    return it != g_upd_tokens.end() && it->second > now_unix();
}

Json Engine::update_peer_status() { std::lock_guard<std::mutex> l(g_upd_mu); return g_upd_status; }

bool Engine::update_from(const std::string& source, std::string& error) {
    if (!updater_->check_from(source, error)) return false;
    std::thread([this] {  // dès que c'est trouvé : installer (mêmes vérifications qu'une mise à jour normale)
        for (int i = 0; i < 120; ++i) {
            std::this_thread::sleep_for(std::chrono::seconds(1));
            const std::string st = updater_->status()["state"].as_string();
            if (st == "available") { std::string e2; updater_->install(e2); return; }
            if (st == "error" || st == "up_to_date" || st == "installed") return;
        }
    }).detach();
    return true;
}

// Automatisations. last_result est un code que les applis traduisent : « ok », « ok:<détail> », « remise:jeu|copie|autre »
// (réessayée dans 30 min), « pas_faite:jeu|copie|autre » (3 remises : abandonnée pour cette fois), « prevenu » (redémarrage
// dans 5 min), « annulee », « erreur:<message> ».
void Engine::maintenance_step(const plans::Plan& p, std::int64_t now) {
    const std::string run = images::running_title_soon();
    std::string tid, ttl;
    const char* busy = (!run.empty() && !pbc::is_ours(run)) ? "jeu" : queue_->running(tid, ttl) ? "copie" : maint_busy_until_ > now ? "autre" : nullptr;
    if (busy) {
        if (p.tries >= 3) { plans_->mark_run(p.id, now, std::string("pas_faite:") + busy, utc_offset()); log("maintenance %s (%s) : pas faite, %s", p.id.c_str(), p.action.c_str(), busy); }
        else plans_->progress(p.id, p.tries + 1, p.stage, now + 1800, std::string("remise:") + busy);
        ++revision_;
        return;
    }
    std::string err, result = "ok";
    if (p.action == "reboot") {
        if (p.stage == 0) {  // prévenir d'abord ; le contrôle est refait dans 5 min, juste avant d'agir
            notify::send(ui_text("Redémarrage automatique dans 5 min"), ui_text("Pour l'annuler : PS5 Center, cette PS5, Automatisations."));
            plans_->progress(p.id, p.tries, 1, now + 300, "prevenu");
            ++revision_;
            return;
        }
        plans_->mark_run(p.id, now, "ok", utc_offset());
        ++revision_;
        log("maintenance %s : redémarrage", p.id.c_str());
        if (!power("reboot", false, err)) { plans_->mark_run(p.id, now, "erreur:" + err, utc_offset()); }
        return;
    }
    if (p.action == "update_self") {  // nos applis installées ici, depuis leur source
        int started = 0;
        const Json suite = apps_suite();
        for (const char* t : {kBackupCenterTid, kPs5CenterTid}) {
            if (!suite[t]["installed"].as_bool()) continue;
            std::string e2;
            if (apps_install(t, "", e2)) ++started; else if (err.empty()) err = e2;
        }
        maint_busy_until_ = now + 1800;
        result = started ? "ok:" + std::to_string(started) : (err.empty() ? std::string("ok:0") : "erreur:" + err);
    } else if (p.action == "update_peers") {  // une PS5 jumelée en retard à la fois (la suivante la nuit d'après)
        std::string target;
        if (link_) {
            const std::string mine = updater_->installed_version();
            const Json peers = link_->peers();
            for (const auto& x : peers.items()) {
                if (!x["paired"].as_bool() || !x["online"].as_bool()) continue;
                const std::string theirs = x["installed"].as_string().empty() ? x["version"].as_string() : x["installed"].as_string();
                if (!theirs.empty() && !mine.empty() && compare_versions(theirs, mine) < 0) { target = x["instance"].as_string(); break; }
            }
        }
        if (target.empty()) result = "ok:0";
        else if (update_peer(target, err)) { maint_busy_until_ = now + 1800; result = "ok:1"; }
        else result = "erreur:" + err;
    }
    plans_->mark_run(p.id, now, result, utc_offset());
    ++revision_;
    log("maintenance %s (%s) : %s", p.id.c_str(), p.action.c_str(), result.c_str());
}

bool Engine::cancel_tonight(const std::string& id, std::string& error) {
    plans::Plan p;
    if (!plans_->get(id, p) || p.kind != "maintenance") { error = "automatisation inconnue"; return false; }
    plans_->mark_run(id, now_unix(), "annulee", utc_offset());
    ++revision_;
    return true;
}

Json Engine::center_update_brief() {
    const Json st = center_updater_->status();
    Json o = Json::object();
    o.set("state", st["state"]);
    o.set("available", st["available"]);
    return o;
}

Json Engine::apps_suite() {
    Json out = Json::object();
    for (Updater* u : {updater_.get(), center_updater_.get()}) {
        const bool bc = u == updater_.get();
        const std::string dir = bc ? fs::join(std::string(fs::dirname(app_dir_)), kBackupCenterTid) : fs::join(std::string(fs::dirname(app_dir_)), kPs5CenterTid);
        std::string text;
        Json v, a = Json::object();
        const bool have = fs::read(fs::host(fs::join(dir, "version.json")), text, 65536) && Json::parse(text, v);
        a.set("installed", have);
        a.set("version", have ? v["version"].as_string() : std::string());
        a.set("engine", have ? (v["engine"].as_string().empty() && bc ? v["version"].as_string() : v["engine"].as_string()) : std::string());
        const Json st = u->status();
        Json up = Json::object();
        up.set("state", st["state"]);
        up.set("message", st["message"]);
        up.set("available", st["available"]);
        up.set("bytes_done", st["bytes_done"]);    // l'avancement (tuile de l'appli sœur, 29/11)
        up.set("bytes_total", st["bytes_total"]);
        {   // 0.6.18 (PS5-01 restée en 0.6.13) : l'installation ratée en fond, dite au lieu d'un silence
            std::lock_guard<std::mutex> l(apps_err_mu_);
            const auto it = apps_err_.find(bc ? kBackupCenterTid : kPs5CenterTid);
            if (it != apps_err_.end() && !it->second.empty()) up.set("install_error", it->second);
        }
        a.set("update", up);
        out.set(bc ? kBackupCenterTid : kPs5CenterTid, a);
    }
    return out;
}

bool Engine::apps_install(const std::string& tid, const std::string& instance, std::string& error) {
    if (!pbc::is_ours(tid)) { error = "appli inconnue"; return false; }
    if (!instance.empty()) {  // sur une PS5 jumelée : elle l'installe depuis sa propre source
        if (!link_) { error = "liaison indisponible"; return false; }
        Json b = Json::object(), out;
        b.set("tid", tid);
        return link_->call(instance, "POST", "/api/v2/apps/install", b, out, error, 20);
    }
    const std::string run = images::running_title_soon();
    if (!run.empty() && !pbc::is_ours(run) && !app_titles().count(run)) { error = "une partie est en cours : fermez le jeu d'abord"; return false; }
    {   // 0.6.18 (essai PS5-01 : trois demandes restées sans effet derrière PS5 Browser) : une autre appli au premier plan
        // empêche l'installation : on le dit tout de suite, au lieu de répondre comme si tout allait bien.
        int app = -1;
        std::string front;
        if (images::foreground_app(app, front) && !front.empty() && !pbc::is_ours(front)) { error = "une autre appli est ouverte : fermez-la, puis relancez l'installation"; return false; }
    }
    { std::lock_guard<std::mutex> l(apps_err_mu_); apps_err_.erase(tid); }
    Updater& u = tid == kBackupCenterTid ? *updater_ : *center_updater_;
    const bool was_installed = !u.installed_version().empty();
    if (!u.check(error)) return false;
    const std::string dir = fs::join(std::string(fs::dirname(app_dir_)), tid);
    std::thread([this, &u, tid, dir, was_installed] {  // recherche, puis installation vérifiée, puis inscription si nouvelle
        for (int i = 0; i < 180; ++i) {
            std::this_thread::sleep_for(std::chrono::seconds(1));
            const std::string st = u.status()["state"].as_string();
            if (st == "available") {
                std::string e2;
                if (!u.install(e2)) {
                    log("apps install %s: %s", tid.c_str(), e2.c_str());
                    std::lock_guard<std::mutex> l(apps_err_mu_);
                    apps_err_[tid] = e2.empty() ? std::string("installation impossible") : e2;  // 0.6.18 : dite dans /apps/suite
                    return;
                }
                continue;
            }
            if (st == "error") { std::lock_guard<std::mutex> l(apps_err_mu_); apps_err_[tid] = u.status()["message"].as_string().empty() ? std::string("installation impossible") : u.status()["message"].as_string(); return; }
            if (st == "installed") {
                if (!was_installed) {
                    std::string e3;
                    if (images::register_folder(tid, dir, e3)) log("apps install %s: inscrite", tid.c_str());
                    else log("apps install %s: inscription impossible : %s", tid.c_str(), e3.c_str());
                }
                return;
            }
            if (st == "error" || st == "up_to_date") return;
        }
    }).detach();
    return true;
}

bool Engine::update_peer(const std::string& instance, std::string& error) {
    if (!link_) { error = "liaison indisponible"; return false; }
    std::string host, name;
    {
        const Json peers = link_->peers();
        for (const auto& p : peers.items()) if (p["instance"].as_string() == instance && p["paired"].as_bool()) { host = p["host"].as_string(); name = p["name"].as_string(); }
    }
    if (host.empty()) { error = "PS5 inconnue ou pas jumelée"; return false; }
    // Notre adresse vue de l'autre PS5 : l'interface réseau qui mène à elle.
    std::string me;
    {
        const int sfd = ::socket(AF_INET, SOCK_DGRAM, 0);
        sockaddr_in a{};
        a.sin_family = AF_INET; a.sin_port = htons(9);
        if (sfd >= 0 && ::inet_pton(AF_INET, host.c_str(), &a.sin_addr) == 1 && ::connect(sfd, reinterpret_cast<sockaddr*>(&a), sizeof a) == 0) {
            sockaddr_in l{}; socklen_t ll = sizeof l;
            char buf[INET_ADDRSTRLEN] = {0};
            if (::getsockname(sfd, reinterpret_cast<sockaddr*>(&l), &ll) == 0 && ::inet_ntop(AF_INET, &l.sin_addr, buf, sizeof buf)) me = buf;
        }
        if (sfd >= 0) ::close(sfd);
    }
    if (me.empty() && !link_->via_wan(instance)) { error = "adresse de cette PS5 introuvable"; return false; }
    if (g_upd_running.exchange(true)) { error = "une mise à jour d'une autre PS5 est déjà en cours"; return false; }
    const std::string token = random_id(16);
    { std::lock_guard<std::mutex> l(g_upd_mu); g_upd_tokens[token] = now_unix() + 7200; }
    const std::string want = updater_->installed_version();
    const std::string source = (link_->via_wan(instance) ? "http://wan-" + link_id_ : "http://" + me + ":" + std::to_string(http_port_)) + "/api/v2/update/self/" + token + "/manifest.json";
    auto set = [](const std::string& st, const std::string& msg) { std::lock_guard<std::mutex> l(g_upd_mu); g_upd_status.set("state", st); g_upd_status.set("message", msg); };
    {
        std::lock_guard<std::mutex> l(g_upd_mu);
        g_upd_status = Json::object();
        g_upd_status.set("peer", instance); g_upd_status.set("name", name); g_upd_status.set("version", want);
        g_upd_status.set("state", "starting"); g_upd_status.set("started", now_unix());
    }
    std::thread([this, instance, source, want, token, set] {
        Json o, st;
        std::string err;
        bool ok = link_->call(instance, "POST", "/api/v2/update/from", [&] { Json b = Json::object(); b.set("source", source); { std::lock_guard<std::mutex> cl(console_name_mu_); b.set("from", console_name_.empty() ? std::string("PS5") : console_name_); } return b; }(), o, err, 30);
        std::string restore_source;  // version plus ancienne (sans « from ») : son réglage de source, remis à la fin
        bool legacy = false;
        if (!ok && err.find("action inconnue") != std::string::npos) {
            // Version d'avant 2.88 : elle sait se mettre à jour depuis la source réglée dans ses paramètres. On règle
            // notre adresse le temps de la mise à jour, puis on remet SON réglage (même vide).
            Json cur, r1, r2, r3;
            std::string e1;
            ok = link_->call(instance, "GET", "/api/v2/settings", Json(), cur, e1, 15);
            restore_source = cur["update_source"].as_string();
            Json b = Json::object(); b.set("update_source", source);
            ok = ok && link_->call(instance, "POST", "/api/v2/settings", b, r1, e1, 15);
            ok = ok && link_->call(instance, "POST", "/api/v2/update/check", Json::object(), r2, e1, 15);
            for (int i = 0; ok && i < 60; ++i) {  // recherche, puis installation
                std::this_thread::sleep_for(std::chrono::seconds(2));
                Json st0; std::string e2;
                if (!link_->call(instance, "GET", "/api/v2/update", Json(), st0, e2, 10)) continue;
                if (st0["state"].as_string() == "available") { ok = link_->call(instance, "POST", "/api/v2/update/install", Json::object(), r3, e1, 15); break; }
                if (st0["state"].as_string() == "error") { ok = false; e1 = st0["message"].as_string(); break; }
                if (st0["state"].as_string() == "up_to_date") break;
            }
            legacy = true;
            err = e1;
        }
        if (!ok) set("failed", "l'autre PS5 refuse : " + err);
        // Attente de l'installation là-bas (téléchargement + vérification + remplacement), 20 min au plus.
        std::string last;
        for (int i = 0; ok && i < 600; ++i) {
            std::this_thread::sleep_for(std::chrono::seconds(2));
            if (!link_->call(instance, "GET", "/api/v2/update", Json(), st, err, 10)) continue;
            const std::string s = st["state"].as_string();
            if (st["installed"].as_string() == want) break;
            if (s == "error") { ok = false; set("failed", st["message"].as_string()); break; }
            if (s != last) { last = s; set(s == "downloading" ? "downloading" : s == "installing" ? "installing" : "checking", st["message"].as_string()); }
            if (s == "up_to_date") break;
        }
        if (ok && st["installed"].as_string() != want && st["running"].as_string() != want) { ok = false; set("failed", "installation non confirmée là-bas"); }
        if (legacy) {  // son réglage de source, tel qu'il était
            Json b = Json::object(), r4; std::string e4;
            b.set("update_source", restore_source);
            link_->call(instance, "POST", "/api/v2/settings", b, r4, e4, 15);
        }
        if (ok) {  // relance du moteur là-bas, par SA voie normale ; refus = on s'arrête et on le dit
            set("restarting", "");
            Json r2;
            std::string e2;
            const bool asked = link_->call(instance, "POST", "/api/v2/update/restart-engine", Json::object(), r2, e2, 15);
            // Refus clair (chargeur injoignable, moteur introuvable…) : on s'arrête et on le dit. Connexion coupée : normal
            // pendant une relance, on attend la nouvelle version.
            const bool cut = e2.find("connexion") != std::string::npos || e2.find("délai") != std::string::npos || e2.find("réponse") == 0 || e2.empty();
            if (!asked && !cut) {
                set("installed_not_restarted", want + " installée ; relance refusée là-bas (" + e2 + ") : active au prochain démarrage de cette console");
            } else {
                bool up = false;
                for (int i = 0; i < 45 && !up; ++i) {
                    std::this_thread::sleep_for(std::chrono::seconds(2));
                    Json s3; std::string e3;
                    if (link_->call(instance, "GET", "/api/v2/update", Json(), s3, e3, 5) && s3["running"].as_string() == want) up = true;
                }
                set(up ? "done" : "installed_not_restarted", up ? want + " en marche" : want + " installée ; le moteur ne répond pas encore avec cette version");
            }
        }
        { std::lock_guard<std::mutex> l(g_upd_mu); g_upd_tokens.erase(token); g_upd_status.set("finished", now_unix()); }
        g_upd_running = false;
        log("update peer %s : %s", instance.c_str(), update_peer_status()["state"].as_string().c_str());
    }).detach();
    return true;
}
void Engine::note_local_request(const std::string& what) {
    std::lock_guard<std::mutex> l(g_tv_mu);
    g_local_reqs.push_back({now_unix(), what});
    if (g_local_reqs.size() > 80) g_local_reqs.erase(g_local_reqs.begin());
}
void Engine::note_tv_app(const std::string& version) {
    std::lock_guard<std::mutex> l(g_tv_mu);
    g_tv_version = version; g_tv_seen = now_unix();
}

Json Engine::status() const {
    // Jamais bloqué : si le verrou principal ne se libère pas en 1 s, on répond quand même (occupé, et à quoi).
    // 1 s et pas 2 : l'appli télé abandonne au bout de 1,5 s et se croyait alors sans moteur.
    std::unique_lock<std::mutex> l(mu_, std::try_to_lock);
    // Essai toutes les 5 ms (et pas 100) : pendant une préparation de synchro, le verrou est pris et rendu des milliers de
    // fois de suite ; en ne regardant que toutes les 100 ms, on tombait toujours dessus (« occupé » sans vraie attente).
    for (int i = 0; i < 200 && !l.owns_lock(); ++i) { ::usleep(5 * 1000); l.try_lock(); }
    if (!l.owns_lock()) {
        Json b = Json::object();
        b.set("engine", "PS5 Backup Center");
        b.set("version", engine_version);
        b.set("link_id", link_id_);
        b.set("busy", true);
        b.set("started_at", started_at_);           // l'appli voit quand même un nouveau moteur (fenêtre « rouvrir »)
        b.set("full_at", full_last_at_copy_.load());          // la carte « Sauvegarde complète ancienne » ne disparaît pas quand le moteur est occupé
        b.set("update", updater_->status());        // et l'état des mises à jour (verrou à part)
        b.set("busy_in", std::string(g_engine_op.load()));
        b.set("busy_for", now_unix() - g_engine_op_since.load());
        b.set("slow_locks", slow_locks_json());
        return b;
    }
    Json j = Json::object();
    j.set("engine", "PS5 Backup Center");
    j.set("version", engine_version);
    j.set("started_at", started_at_);
    // Fiche d'identité : pour savoir quel moteur répond, et s'il est en train de s'arrêter.
    j.set("pid", static_cast<std::int64_t>(::getpid()));
    j.set("ppid", static_cast<std::int64_t>(::getppid()));
    j.set("instance", instance_);
    j.set("link_id", link_id_);  // identifiant stable (liaison entre consoles)
    j.set("firmware", firmware());  // système de la console (format conseillé pour un jeu reçu)
    j.set("rules_refused", static_cast<std::int64_t>(ev_refused_.load()));  // PS5 Center › « À faire »
    j.set("full_at", full_last_at_copy_.load());  // dernière sauvegarde complète (copie atomique, sans verrou) : « À faire » si elle est ancienne
    j.set("role", stopping_since_.load() ? "stopping" : "active");
    j.set("slow_locks", slow_locks_json());
    j.set("files_stage", files::stage_json());
    if (stopping_since_.load()) j.set("stopping_since", stopping_since_.load());
    if (std::string tid, ttl; queue_->running(tid, ttl)) {
        Json a = Json::object();
        a.set("id", tid);
        a.set("title", ttl);
        j.set("active_task", a);
    }
    j.set("base_revision", base_revision());
    j.set("revision", revision());
    j.set("items", static_cast<std::uint64_t>(items_.size()));
    j.set("scanning", scanning_);
    j.set("scanned_at", scanned_at_);
    Json s = Json::object();
    s.set("dirs", static_cast<std::uint64_t>(last_scan_.dirs));
    s.set("reused", static_cast<std::uint64_t>(last_scan_.reused));
    s.set("ms", last_scan_.ms);
    j.set("last_scan", s);
    j.set("update", updater_->status());
    j.set("memory", memory::stats());  // mémoire du moteur (console) : allouée / active / réservée
    {   // l'appli télé qui nous parle : sa version et quand elle a parlé pour la dernière fois
        std::lock_guard<std::mutex> tl(g_tv_mu);
        Json tv = Json::object();
        tv.set("version", g_tv_version); tv.set("seen", g_tv_seen);
        Json rq = Json::array();
        for (const auto& [at, w] : g_local_reqs) { Json x = Json::object(); x.set("at", at); x.set("what", w); rq.push(x); }
        tv.set("recent", rq);
        j.set("tv_app", tv);
    }
    return j;
}

Json Engine::emulators_json() const { std::lock_guard<std::mutex> l(catalog_mu_); return catalog_.to_json(); }

bool Engine::set_emulator_settings(const std::string& id, const Json& settings) {
    {
        std::lock_guard<std::mutex> l(catalog_mu_);
        if (!catalog_.set_manual(id, settings, fs::host(fs::join(dir_, "emulator-settings.json")))) return false;
    }
    request_scan();  // les dossiers changent : on relit la collection
    ++revision_;
    return true;
}

// Dossiers et fichiers d'un appareil réseau (Switch, NAS…), pour l'explorateur de Destinations.
// Parcourir un appareil AVANT de l'enregistrer : on se connecte avec les réglages saisis (mot de passe
// compris ; pour un appareil déjà enregistré, celui gardé sur la console s'il n'est pas redonné), pour
// choisir le dossier sans le taper. Rien n'est gardé.
Json Engine::browse_config(const Json& body, std::string& error) {
    store::FtpConfig cfg = store::FtpConfig::from_json(body);
    if (body["type"].as_string() == "s3" && cfg.service != "other" && cfg.service != "r2") cfg.host = store::s3_endpoint(cfg);
    if (body["type"].as_string() == "mega") cfg.host = "mega";  // e-mail et mot de passe saisis : pas d'adresse
    if (body["type"].as_string() == "gdrive" || body["type"].as_string() == "onedrive" || body["type"].as_string() == "dropbox") {
        store::Remote linked;
        linked.type = body["type"].as_string();
        if (!body["link"].as_string().empty() && !take_link(body, linked, error)) return Json();
        cfg.password = linked.ftp.password;
        cfg.host = linked.type;
    }
    if (cfg.host.empty()) { error = "adresse manquante"; return Json(); }
    const std::string id = body["id"].as_string();
    store::Remote known;
    if (cfg.password.empty() && !id.empty() && remotes_->find(id, known)) cfg.password = known.ftp.password;
    const std::string btype = body["type"].as_string();
    if ((btype == "webdav" || btype == "sftp") && cfg.pin.empty() && !id.empty() && remotes_->find(id, known)) cfg.pin = known.ftp.pin;
    if (btype == "webdav" && cfg.pin.empty() && !store::webdav_trust(cfg, error)) return Json();
    if (btype == "sftp" && cfg.pin.empty() && !store::sftp_trust(cfg, error)) return Json();  // parcourir avant d'enregistrer
    auto st = store::connect(body["type"].as_string(), cfg, error);
    if (!st) return Json();
    if (body["mkdir"].as_bool(false)) {  // « Nouveau dossier… » de l'explorateur, avant ou après l'enregistrement
        if (!mkdir_in(*st, body["path"].as_string(), error)) return Json();
        Json o = Json::object(); o.set("path", body["path"].as_string());
        return o;
    }
    return list_store(*st, body["path"].as_string(), error);
}

// Créer un dossier sur un appareil réseau (NAS, Switch, nuage) depuis l'explorateur : nom simple, dans un dossier existant.
bool Engine::mkdir_in(store::Store& st, const std::string& path, std::string& error) {
    const std::string p = path;
    const auto sl = p.rfind('/');
    const std::string name = sl == std::string::npos ? p : p.substr(sl + 1);
    if (p.empty() || p[0] != '/' || name.empty() || name == "." || name == ".." || name.find_first_of("\\:*?\"<>|") != std::string::npos) {
        error = "nom de dossier invalide";
        return false;
    }
    if (!st.mkdirs(p)) { error = msgf("dossier impossible à créer : %s", p); return false; }
    return true;
}

Json Engine::mkdir_remote(const std::string& id, const std::string& path, std::string& error) {
    auto st = remotes_->open(id, error);
    if (!st) return Json();
    if (!mkdir_in(*st, path, error)) return Json();
    Json o = Json::object(); o.set("path", path);
    return o;
}

// Tester des réglages pas encore enregistrés : connexion, puis écriture d'un témoin dans le dossier choisi
// (lecture seule du dossier JKSV pour une Switch). Rien n'est gardé.
// Lien de partage collé : ce qu'il contient, avant de l'ajouter (rien n'est gardé).
Json Engine::probe_share(const Json& body, std::string& error) {
    Json out;
    if (!store::share_probe(body["url"].as_string(), out, error)) return Json();
    out.set("link", "");  // le lien et sa clé restent côté console
    return out;
}

bool Engine::test_config(const Json& body, std::string& error) {
    store::Remote r;
    r.type = body["type"].as_string().empty() ? "ftp" : body["type"].as_string();
    r.ftp = store::FtpConfig::from_json(body);
    const std::string id = body["id"].as_string();
    store::Remote known;
    if (!body["link"].as_string().empty() && !take_link(body, r, error)) return false;
    if (r.ftp.password.empty() && !id.empty() && remotes_->find(id, known)) r.ftp.password = known.ftp.password;
    if (r.type == "webdav" && !store::webdav_trust(r.ftp, error)) return false;  // certificat maison du NAS accepté pour ce test
    if (r.type == "sftp" && !store::sftp_trust(r.ftp, error)) return false;
    if (r.type == "ftp" && !store::ftp_trust(r.ftp, error)) return false;
    return store::Remotes::test(r, error);
}

Json Engine::browse_remote(const std::string& id, const std::string& path, std::string& error) {
    auto st = remotes_->open(id, error);
    if (!st) return Json();
    return list_store(*st, path, error);
}

Json Engine::list_store(store::Store& st0, const std::string& path, std::string& error) {
    store::Store* st = &st0;
    std::string p = path.empty() ? "/" : path;
    if (p != "/" && p.back() == '/') p.pop_back();
    std::vector<fs::Entry> entries;
    if (!st->list(p, entries)) { const std::string why = st->list_error(); error = why.empty() ? msgf("dossier illisible : %s", p) : why; return Json(); }
    std::sort(entries.begin(), entries.end(), [](const fs::Entry& a, const fs::Entry& b) { return a.dir != b.dir ? a.dir : a.name < b.name; });
    Json out = Json::object(), list = Json::array();
    out.set("path", p);
    for (const auto& e : entries) {
        if (e.name.empty() || e.name[0] == '.') continue;
        Json j = Json::object();
        j.set("name", e.name);
        j.set("dir", e.dir);
        j.set("size", e.size);
        list.push(j);
        if (list.size() >= 500) break;
    }
    out.set("entries", list);
    return out;
}

// Dossiers et fichiers d'un dossier de la console (explorateur de l'app, pour choisir un dossier).
Json Engine::browse(const std::string& path, std::string& error) const {
    std::string p = path.empty() ? "/" : path;
    if (p != "/" && p.back() == '/') p.pop_back();
    Json out = Json::object(), list = Json::array();
    out.set("path", p);
    if (p == "/") {  // racines utiles : disques USB, données des applications
        for (const char* r : {"/mnt", "/data", "/user"}) { Json e = Json::object(); e.set("name", std::string(r).substr(1)); e.set("dir", true); list.push(e); }
        out.set("entries", list);
        return out;
    }
    std::vector<fs::Entry> entries;
    if (!fs::list(fs::host(p), entries)) { error = msgf("dossier illisible : %s", p); return Json(); }
    std::sort(entries.begin(), entries.end(), [](const fs::Entry& a, const fs::Entry& b) { return a.dir != b.dir ? a.dir : a.name < b.name; });
    for (const auto& e : entries) {
        if (e.name.empty() || e.name[0] == '.') continue;
        Json j = Json::object();
        j.set("name", e.name);
        j.set("dir", e.dir);
        j.set("size", e.size);
        list.push(j);
        if (list.size() >= 500) break;
    }
    out.set("entries", list);
    return out;
}

Json Engine::places_json() {
    if (!remotes_->purge_expired().empty()) ++revision_;  // partages arrivés à échéance : retirés tout seuls
    std::vector<std::string> probes;
    Json a = Json::array();
    {
    MuGuard l(mu_, __FILE__, __LINE__);
    for (const auto& p : places_) {
        Json j = Json::object();
        j.set("id", p.id);
        j.set("type", p.type == Place::Type::usb ? "usb" : "internal");
        j.set("mount", p.mount);
        j.set("label", p.label);
        j.set("free", p.free);
        j.set("total", p.total);
        j.set("marked", p.id.rfind("mount:", 0) != 0);
        a.push(j);
    }
    for (const auto& r : remotes_->list()) {
        Json j = Json::object();
        j.set("id", r.id);
        j.set("type", r.type == "smb" || r.type == "webdav" || r.type == "sftp" || r.type == "nfs" || r.type == "s3" || r.type == "gdrive" || r.type == "onedrive" || r.type == "dropbox" || r.type == "mega" || r.type == "share" ? std::string("ftp") : r.type);  // NAS FTP, SMB, WebDAV ou stockage S3 : même rôle partout (sauvegardes, synchro, transferts)
        j.set("protocol", r.type);
        j.set("use", r.use.empty() ? std::string("both") : r.use);  // Sauvegardes et Synchro, ou l'un des deux
        j.set("same_as", remotes_->same_as(r.id, "sync"));  // Synchro : même dossier du même NAS qu'un autre appareil, vide sinon
        j.set("same_backups_as", remotes_->same_as(r.id, "backups"));  // Sauvegardes : même dossier (ex. le NAS en FTP et en WebDAV)
        if (const auto ids = remotes_->same_folder_ids(r.id); ids.size() > 1) {
            j.set("accesses", static_cast<std::int64_t>(ids.size()));  // 3.2.65 : « un NAS, trois accès »
            // 3.2.66 : le premier accès à ce dossier, quel que soit l'usage (same_backups_as reste vide pour un accès
            // « Synchro seulement » : il ne compte pas dans les sauvegardes).
            if (ids.front() != r.id) j.set("same_folder_as", ids.front());
        }
        probes.push_back(r.id);  // 3.2.66 : son repère, lu une fois (après le verrou du moteur)
        j.set("service", r.type == "share" ? r.ftp.host : r.ftp.service);  // S3 : « b2 », « aws »… ; partage : « mega » (logo du service)
        if (r.read_only()) j.set("readonly", true);  // lien de partage reçu : on y lit, on n'y écrit pas
        if (r.type == "share") j.set("expires", r.ftp.expires);
        j.set("mount", r.address());
        j.set("label", r.name);
        j.set("free", static_cast<std::uint64_t>(0));
        j.set("total", static_cast<std::uint64_t>(0));
        j.set("marked", true);
        j.set("remote", true);
        a.push(j);
    }
    for (const auto& j : peer_places_.items()) a.push(j);  // disques des PS5 jumelées
    }
    for (const auto& id : probes) folder_probe_once(id);  // hors du verrou du moteur
    return a;
}

// Où est un jeu ou une appli (lot 81, Bibliothèque) : « internal », « usb », « ext » (stockage étendu USB, /mnt/ext0) ou
// « m2 » (/mnt/ext1), d'après le chemin de son contenu (partie « app » d'abord) ; vide si on ne le sait pas.
static std::string item_storage(const Item& it) {
    std::vector<std::string> paths;
    for (int pass = 0; pass < 2; ++pass)
        for (const auto& c : it.components) {
            if ((pass == 0) != (c.part == Part::app)) continue;
            for (const char* k : {"pkg", "image", "registration"}) if (c.meta[k].is_string()) paths.push_back(c.meta[k].as_string());
            for (const auto& s : c.sources) paths.push_back(s.source);
        }
    for (const auto& p : paths) {
        if (p.empty()) continue;
        if (p.rfind("/mnt/ext1/", 0) == 0) return "m2";
        if (p.rfind("/mnt/ext0/", 0) == 0) return "ext";
        if (p.rfind("/mnt/usb", 0) == 0) return "usb";
        if (p[0] == '/') return "internal";
    }
    return {};
}

Json Engine::items_json(const std::string& kind, const std::string& place) const {
    // Copie sous le verrou (rapide), fiches construites ensuite sans bloquer le moteur. Avant : 564 ms sous le verrou
    // principal à chaque liste (appli télé, autre PS5), et /status attendait.
    std::vector<Item> items;
    std::vector<bool> ignored;
    {
        MuGuard l(mu_, __FILE__, __LINE__);
        for (const auto& it : items_) {
            if (!kind.empty() && kind != to_string(it.kind)) continue;
            if (!place.empty() && place != it.place_id) continue;
            items.push_back(it);
            ignored.push_back(settings_.is_ignored(it.title_id) || settings_.is_ignored(it.key));
        }
    }
    Json a = Json::array();
    for (std::size_t i = 0; i < items.size(); ++i) {
        const Item& it = items[i];
        Json j = it.to_json();
        if (ignored[i]) j.set("ignored", true);  // la télé et le web le montrent à part
        j.set("location", item_location(it));  // Parcourir (télé et web) : les listes de fichiers ne partent pas
        j.set("storage", item_storage(it));
        // Sans nom lisible (fiche du jeu illisible : « CUSA08344 » montré pour Detroit sur une PS5, 27/11) : le nom de la table
        // livrée avec l'appli (titles), seulement pour l'affichage.
        if ((it.title.empty() || it.title == it.title_id) && !it.title_id.empty()) { const std::string n = titles::name(it.title_id); if (!n.empty()) j.set("title", n); }
        // Le client n'a pas besoin des listes de fichiers : seulement composants, libellés et tailles.
        Json comps = Json::array();
        for (const auto& c : j["components"].items()) {
            Json cj = Json::object();
            cj.set("part", c["part"]);
            cj.set("label", c["label"]);
            cj.set("bytes", c["bytes"]);
            if (c["meta"].is_object()) cj.set("meta", c["meta"]);
            comps.push(cj);
        }
        j.set("components", comps);
        j.set("has_cover", !it.cover.empty());
        a.push(j);
    }
    return a;
}

bool Engine::find_item(const std::string& key, Item& out) const {
    MuGuard l(mu_, __FILE__, __LINE__);
    for (const auto& it : items_) if (it.key == key) { out = it; return true; }
    // « tid:ps4:CUSA… » / « tid:ps5:PPSA… » : la vue Parties et l'Accueil désignent ainsi un jeu qui n'a que ses sauvegardes sur
    // la console (jeu sur disque, désinstallé), pour sa jaquette ; « Sauvegarder » repart avec cette clé (bug vu le 19/11 :
    // Detroit, « élément introuvable »). On retrouve l'élément par son numéro et sa plateforme.
    if (key.rfind("tid:ps4:", 0) == 0 || key.rfind("tid:ps5:", 0) == 0) {
        const std::string tid = key.substr(8), plat = key.compare(4, 3, "ps4") == 0 ? "PS4" : "PS5";
        const Item* best = nullptr;
        for (const auto& it : items_) {
            if (it.title_id != tid || (!it.platform.empty() && it.platform != plat)) continue;
            if (!best || (best->key.rfind("save:", 0) == 0 && it.key.rfind("save:", 0) != 0)) best = &it;  // le jeu lui-même d'abord
        }
        if (best) { out = *best; return true; }
    }
    return false;
}

// Icône d'un jeu Switch par son numéro (title ID), pour les jeux absents de la bibliothèque
// (sauvegarde sans ROM sur cette PS5). Téléchargée une fois depuis tinfoil.media, gardée en cache ;
// un jeu inconnu n'est pas redemandé avant une semaine.
static std::string switch_title_cover(const std::string& dir, std::string tid) {
    if (tid.size() != 16) return {};
    for (auto& c : tid) {
        if (!std::isxdigit(static_cast<unsigned char>(c))) return {};
        c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    }
    const std::string folder = fs::host(fs::join(dir, "jaquettes-switch"));
    const std::string jpg = folder + "/" + tid + ".jpg", none = folder + "/" + tid + ".absent";
    fs::Entry e;
    if (fs::stat(jpg, e) && e.size > 0) return jpg;
    if (fs::stat(none, e) && std::time(nullptr) - static_cast<std::time_t>(e.mtime) < 7 * 86400) return {};
    fs::mkdirs(folder);
    std::string body;
    // 6 s au plus : tinfoil ne sert vite que les jeux qu'il a déjà en cache.
    const auto r = http::get("http://tinfoil.media/ti/" + tid + "/256/256", [&](const char* d, std::size_t n) { body.append(d, n); return body.size() < (2u << 20); }, 6);
    const bool image = body.size() > 3 && static_cast<unsigned char>(body[0]) == 0xFF && static_cast<unsigned char>(body[1]) == 0xD8;
    if (r.status == 200 && image) { fs::write_atomic(jpg, body); return jpg; }
    if (r.status == 404 || (r.status == 200 && !image)) fs::write_atomic(none, "");
    return {};
}

// Jeu dont il ne reste que la sauvegarde : l'icône officielle du jeu remplace la petite image de la
// sauvegarde dès qu'elle est téléchargée (en arrière-plan).
void Engine::official_cover(Item& it) {
    if (it.key.rfind("save:", 0) != 0 || it.title_id.empty() || (it.kind != Kind::game_ps5 && it.kind != Kind::game_ps4)) return;
    const std::string official = fetcher_->lookup("pspatches:" + it.title_id, "pspatches", it.title_id);
    if (!official.empty()) it.cover = official;
}

std::string Engine::local_cover_key(const std::string& key) const {
    std::string tid;
    if (key.rfind("tid:switch:", 0) == 0) tid = key.substr(11);
    else if (key.rfind("tid:ps5:", 0) == 0 || key.rfind("tid:ps4:", 0) == 0) tid = key.substr(8);
    else return {};
    MuGuard l(mu_, __FILE__, __LINE__);
    for (const auto& it : items_) if (it.title_id == tid && !it.cover.empty()) return it.key;
    return {};
}

std::string Engine::cover_path(const std::string& key) const {
    if (key.rfind("tid:ps5:", 0) == 0 || key.rfind("tid:ps4:", 0) == 0) {  // jeu PS absent de la console : icône officielle
        const std::string tid = key.substr(8);
        // Si le jeu est quelque part dans la bibliothèque, sa jaquette ; sinon prosperopatches / orbispatches.
        {
            MuGuard l(mu_, __FILE__, __LINE__);
            for (const auto& it : items_) if (it.title_id == tid && !it.cover.empty()) return fs::host(it.cover);
        }
        const std::string official = fetcher_->lookup("pspatches:" + tid, "pspatches", tid);
        if (!official.empty()) return fs::host(official);
        // Pas d'icône officielle ici (console hors ligne…) : la jaquette d'une PS5 jumelée qui a ce jeu, gardée en cache.
        const std::string cached = fs::host(fs::join(fs::join(dir_, "peer-covers"), key.substr(4, 3) + "-" + tid + ".png"));
        if (fs::exists(cached)) return cached;
        static std::mutex miss_mu;
        static std::map<std::string, std::int64_t> miss;  // demandé récemment sans succès : pas de nouvel appel avant 10 min
        { std::lock_guard<std::mutex> g(miss_mu); auto m = miss.find(key); if (m != miss.end() && now_unix() - m->second < 600) return {}; }
        if (link_) {
            const Json peers = link_->peers();
            for (const auto& p : peers.items()) {
                if (!p["paired"].as_bool() || !p["online"].as_bool()) continue;
                std::string png;
                if (link_->get_raw(p["instance"].as_string(), "/api/v2/cover?key=" + key + "&size=512&local=1", png, 5) && png.size() > 8) {
                    fs::mkdirs(fs::host(fs::join(dir_, "peer-covers")));
                    if (fs::write_atomic(cached, png)) return cached;
                }
            }
        }
        { std::lock_guard<std::mutex> g(miss_mu); miss[key] = now_unix(); }
        return {};
    }
    if (key.rfind("tid:switch:", 0) == 0) {
        const std::string tid = key.substr(11);
        {   // le jeu est ici (jaquette d'Eden) : elle d'abord
            MuGuard l(mu_, __FILE__, __LINE__);
            for (const auto& it : items_) if (it.title_id == tid && !it.cover.empty()) return fs::host(it.cover);
        }
        // Icône officielle (CDN Nintendo, en arrière-plan) ; sinon tinfoil.
        const std::string official = fetcher_->lookup("eshop:" + tid, "eshop", tid);
        if (!official.empty()) return fs::host(official);
        const std::string tin = switch_title_cover(dir_, tid);
        if (!tin.empty()) return tin;
        // Hors ligne : la jaquette d'une PS5 jumelée qui a ce jeu (Eden), gardée en cache — comme pour les jeux PS.
        const std::string cached = fs::host(fs::join(fs::join(dir_, "peer-covers"), "sw-" + tid + ".png"));
        if (fs::exists(cached)) return cached;
        static std::mutex miss_mu;
        static std::map<std::string, std::int64_t> miss;
        { std::lock_guard<std::mutex> g(miss_mu); auto m = miss.find(key); if (m != miss.end() && now_unix() - m->second < 600) return {}; }
        if (link_) {
            const Json peers = link_->peers();
            for (const auto& p : peers.items()) {
                if (!p["paired"].as_bool() || !p["online"].as_bool()) continue;
                std::string img;
                if (link_->get_raw(p["instance"].as_string(), "/api/v2/cover?key=" + key + "&size=512&local=1", img, 5) && img.size() > 8) {
                    fs::mkdirs(fs::host(fs::join(dir_, "peer-covers")));
                    if (fs::write_atomic(cached, img)) return cached;
                }
            }
        }
        { std::lock_guard<std::mutex> g(miss_mu); miss[key] = now_unix(); }
        return {};
    }
    if (key.rfind("peer:", 0) == 0) {  // « peer:<instance>:<clé chez elle> » (vue « autre console »)
        const auto c = key.find(':', 5);
        if (c == std::string::npos || !link_) return {};
        const std::string inst = key.substr(5, c - 5), remote_key = key.substr(c + 1);
        const std::string cached = fs::host(fs::join(fs::join(dir_, "peer-covers"), "k-" + sha256_hex(key).substr(0, 24) + ".png"));
        if (fs::exists(cached)) return cached;
        static std::mutex miss_mu;
        static std::map<std::string, std::int64_t> miss;
        { std::lock_guard<std::mutex> g(miss_mu); auto m = miss.find(key); if (m != miss.end() && now_unix() - m->second < 600) return {}; }
        bool online = false;
        { const Json ps = link_->peers(); for (const auto& p : ps.items()) if (p["instance"].as_string() == inst) online = p["paired"].as_bool() && p["online"].as_bool(); }
        std::string enc;
        for (char ch : remote_key) {
            const auto u = static_cast<unsigned char>(ch);
            if (std::isalnum(u) || ch == '-' || ch == '_' || ch == '.') enc += ch;
            else { char b[4]; std::snprintf(b, sizeof b, "%%%02X", u); enc += b; }
        }
        std::string img;
        if (online && link_->get_raw(inst, "/api/v2/cover?key=" + enc + "&size=512", img, 5) && img.size() > 8) {
            fs::mkdirs(fs::host(fs::join(dir_, "peer-covers")));
            if (fs::write_atomic(cached, img)) return cached;
        }
        { std::lock_guard<std::mutex> g(miss_mu); miss[key] = now_unix(); }
        return {};
    }
    Item it;
    if (!find_item(key, it) || it.cover.empty()) return {};
    return fs::host(it.cover);
}

bool Engine::cover_thumbnail(const std::string& key, int max, std::string& png) {
    const std::string src = cover_path(key);
    fs::Entry e;
    if (src.empty() || !fs::stat(src, e)) return false;
    // Clé du cache : fichier source, sa date, sa taille et la taille demandée — une jaquette modifiée est refaite.
    const std::string id = sha256_hex(src + "|" + std::to_string(e.mtime) + "|" + std::to_string(e.size) + "|" + std::to_string(max)).substr(0, 32);
    const std::string cached = fs::host(fs::join(fs::join(dir_, "vignettes"), id + ".png"));
    if (fs::read(cached, png, 4u << 20)) return true;
    static std::mutex decode_mu;  // une seule image décodée à la fois : sinon des dizaines d'images en grand en mémoire
    std::lock_guard<std::mutex> dl(decode_mu);
    if (fs::read(cached, png, 4u << 20)) return true;  // faite pendant l'attente
    std::string data;
    std::vector<std::uint32_t> rgba, small;
    int w = 0, h = 0, sw = 0, sh = 0;
    if (!fs::read(src, data, 16u << 20) || !image::decode(data, rgba, w, h)) return false;
    image::fit(rgba, w, h, max, small, sw, sh);
    image::encode_png(small.data(), static_cast<unsigned>(sw), static_cast<unsigned>(sh), png);
    fs::write_atomic(cached, png);
    return true;
}

bool Engine::resolve_place(const std::string& place_id, Place& out, std::string& error) {
    MuGuard l(mu_, __FILE__, __LINE__);
    std::string want = place_id.empty() ? settings_.default_place : place_id;
    const Place* p = nullptr;
    if (want == "auto") {
        for (const auto& x : places_) if (x.type == Place::Type::usb) { p = &x; break; }
        if (!p && !places_.empty()) p = &places_[0];
    } else {
        p = places::find(places_, want);
    }
    if (!p) { error = "destination introuvable (disque débranché ?)"; return false; }
    out = *p;
    return true;
}

// Qui lance la sauvegarde en cours (plan programmé, synchro) : noté dans la tâche, montré dans la liste.
namespace { thread_local std::string tl_origin; }
std::string Engine::task_origin() { return tl_origin; }
std::string Engine::dest_key(const std::string& place_id) {
    if (place_id.rfind("remote:", 0) != 0) return {};  // disque de cette console, autre PS5 : rien de partagé
    store::Remote r;
    if (!remotes_->find(place_id, r) || r.read_only()) return {};
    auto low = [](std::string v) { for (auto& c : v) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c))); return v; };
    // Le même NAS ou le même compte de nuage, quel que soit son identifiant sur chaque console.
    return r.type + "|" + low(r.ftp.host) + ":" + std::to_string(r.ftp.port) + "|" + low(r.ftp.bucket) + "|" + r.folder();
}

void Engine::plan_note_peers(const std::string& event, const std::string& key, const std::string& plan) {
    if (!link_ || key.empty()) return;
    Json b = Json::object();
    b.set("event", event);
    b.set("key", key);
    b.set("plan", plan);
    b.set("instance", instance_);
    { std::lock_guard<std::mutex> l(console_name_mu_); b.set("console", console_name_.empty() ? std::string("PS5") : console_name_); }
    b.set("until", now_unix() + 3 * 3600);
    std::thread([this, b] {  // jamais dans la boucle : une PS5 lente ou éteinte ne retarde rien
        const Json peers = link_->peers();
        for (const auto& p : peers.items()) {
            if (!p["paired"].as_bool() || !p["online"].as_bool()) continue;
            Json out;
            std::string err;
            if (!link_->call(p["instance"].as_string(), "POST", "/api/v2/link/plan-note", b, out, err, 8))
                log("plan-note %s → %s : %s", b["event"].as_string().c_str(), p["instance"].as_string().c_str(), err.c_str());
        }
    }).detach();
}

Json Engine::plan_note(const Json& b) {
    const std::string event = b["event"].as_string(), key = b["key"].as_string(), who = b["instance"].as_string();
    Json out = Json::object();
    if (key.empty() || who.empty() || who == instance_) return out;
    {
        std::lock_guard<std::mutex> l(dest_busy_mu_);
        if (event == "start") dest_busy_[key][who] = {std::min<std::int64_t>(b["until"].as_int(), now_unix() + 3 * 3600), b["console"].as_string()};
        else if (event == "done") { auto it = dest_busy_.find(key); if (it != dest_busy_.end()) it->second.erase(who); }
    }
    if (event == "done") {  // ses copies viennent d'arriver : notre liste de cette destination est relue avant le prochain plan
        for (const auto& r : remotes_->list())
            if (dest_key(r.id) == key) { std::lock_guard<std::mutex> l(remote_index_mu_); remote_index_.erase(r.id); }
        plans_invalidate();
        ++revision_;
    }
    log("plan-note %s de %s (%s)", event.c_str(), b["console"].as_string().c_str(), b["plan"].as_string().c_str());
    out.set("ok", true);
    return out;
}

bool Engine::dest_busy(const std::string& key, std::string& who) {
    if (key.empty()) return false;
    std::lock_guard<std::mutex> l(dest_busy_mu_);
    const auto it = dest_busy_.find(key);
    if (it == dest_busy_.end()) return false;
    const std::int64_t now = now_unix();
    for (auto c = it->second.begin(); c != it->second.end();) {
        if (c->second.first <= now) { c = it->second.erase(c); continue; }  // annonce périmée (console coupée) : oubliée
        who = c->second.second;
        return true;
    }
    return false;
}

// L'archive a-t-elle été faite par cette PS5 ? Par son identifiant stable (gardé sur disque) ; les archives d'avant
// 3.2.12 n'ont que l'identifiant de séance (changé à chaque démarrage) : à défaut, le même nom système, s'il est propre.
bool Engine::from_here(const Json& m) const {
    const Json& c = m["console"];
    if (!c["link_id"].as_string().empty()) return c["link_id"].as_string() == link_id_;
    if (c["instance"].as_string() == instance_) return true;
    std::lock_guard<std::mutex> l(console_name_mu_);
    const std::string n = c["name"].as_string();
    return console_name_system_ && !n.empty() && n == console_name_ && n != "PS5" && n.rfind("PS5 · ", 0) != 0;
}

void Engine::stamp_console(backup::Request& req) {
    req.console_id = instance_;
    req.console_firmware = firmware();
    req.console_link = link_id_;
    std::lock_guard<std::mutex> l(console_name_mu_);
    req.console_name = console_name_.empty() ? std::string("PS5") : console_name_;
}
Engine::OriginScope::OriginScope(std::string o) : prev(tl_origin) { tl_origin = std::move(o); }
Engine::OriginScope::~OriginScope() { tl_origin = prev; }

bool Engine::backup(const std::string& key, const std::vector<Part>& parts, const std::string& place_id,
                    std::string& task_id, std::string& error, const std::string& account, int keep) {
    Item item;
    if (!find_item(key, item)) { error = "élément introuvable"; return false; }
    return backup_item(std::move(item), parts, place_id, task_id, error, account, keep);
}

// Sauvegarde complète de la console : un élément « Cette PS5 » dont chaque catégorie cochée est
// un composant, sauvegardé comme les autres (vers un disque ou le NAS).
bool Engine::full_backup(const std::vector<std::string>& cats, const std::string& place_id, std::string& task_id, std::string& error,
                         const std::vector<std::string>& exclude, bool with_vault, const std::string& plan_id, int keep) {
    std::vector<Item> items;
    { MuGuard l(mu_, __FILE__, __LINE__); items = items_; }
    Item item;
    if (place_id.empty() || place_id == "internal") { error = "choisissez un disque USB ou le NAS : une sauvegarde complète ne reste pas sur la console"; return false; }
    const bool with_settings = std::find(cats.begin(), cats.end(), "settings") != cats.end();
    std::string vault_copy;
    const bool attach = with_vault && vault_exists();
    if (attach && !full_attach_vault(vault_copy)) { error = "le coffre n'a pas pu être joint : refaites-le (Paramètres › Coffre), ou sauvegardez sans lui"; return false; }
    std::string make_err;
    std::vector<std::string> excl;  // seulement des dossiers de /data ou de /user/download (B18), jamais au-dessus
    for (const auto& x : exclude) {
        if (x.find("..") != std::string::npos) continue;
        if (x.rfind("/data/", 0) == 0 && x.find('/', 6) == std::string::npos) excl.push_back(x);
        else if (x.rfind("/user/download/", 0) == 0 && x.size() > 15 && x.find('/', 15) == std::string::npos) excl.push_back(x);
        else if ((x.rfind("images:/", 0) == 0 || x.rfind("saves:", 0) == 0 || x.rfind("captures:", 0) == 0 || x.rfind("accounts:", 0) == 0) && x.size() < 400) excl.push_back(x);  // B21 : mode sélection
    }
    if (!full::make_item(cats, items, item, make_err, excl) && !with_settings) { error = make_err; return false; }
    auto settings_component = [&item] {
        for (auto& c : item.components) if (c.meta["category"].as_string() == "settings") return &c;
        if (item.key.empty()) {  // rien d'autre à copier : l'élément est fait ici
            item.key = "system:full-backup"; item.kind = Kind::app; item.title = "Cette PS5 — sauvegarde complète";
            item.platform = "PS5"; item.place_id = "internal"; item.image_type = "sauvegarde complète";
        }
        Component c;
        c.part = Part::config;
        c.label = "Démarrage et réglages";
        c.meta = Json::object();
        c.meta.set("category", "settings");
        item.components.push_back(std::move(c));
        return &item.components.back();
    };
    if (with_settings) {  // réglages de Backup Center (plans, appareils sans leurs mots de passe, émulateurs…)
        const std::string file = fs::join(dir_, "full-reglages.json");
        if (fs::write_atomic(fs::host(file), full_pbc_export().dump(true) + "\n")) settings_component()->sources.push_back({file, full::pbc_settings_rel, false});
    }
    if (attach) settings_component()->sources.push_back({vault_copy, full::pbc_vault_rel, false});  // connexions et réglages, chiffrés
    if (item.components.empty()) { error = make_err.empty() ? "rien à sauvegarder dans les catégories choisies" : make_err; return false; }
    // B19 (29/11) : le nom de la console dans celui de l'archive (deux PS5 sur le même NAS) ; un plan se marque dans le
    // numéro de l'élément (« plan:<id> ») : sa rétention ne compte que ses propres archives, jamais une faite à la main.
    item.title = console_name() + " — sauvegarde complète";
    if (!plan_id.empty()) item.title_id = "plan:" + plan_id;
    return backup_item(std::move(item), {}, place_id, task_id, error, "", plan_id.empty() ? 0 : keep);
}

Json Engine::full_plan() {
    std::lock_guard<std::mutex> l(full_mu_);
    const std::int64_t now = now_unix();
    if (!full_busy_ && (full_at_ == 0 || now - full_at_ > 120)) {
        full_busy_ = true;
        std::vector<Item> items;
        { MuGuard m(mu_, __FILE__, __LINE__); items = items_; }
        std::thread([this, items = std::move(items)] {
            Json j = full::plan(items);
            std::lock_guard<std::mutex> g(full_mu_);
            full_cache_ = std::move(j);
            full_at_ = now_unix();
            full_busy_ = false;
        }).detach();
    }
    Json out = full_cache_.is_object() ? full_cache_ : Json::object();
    out.set("computing", full_busy_);
    out.set("vault", vault_exists());  // sans coffre, les connexions ne seront pas gardées : dit avant de lancer
    Json sp = Json::object();  // octets/s mesurés (ou par défaut) vers chaque destination possible
    std::vector<std::string> ids;
    { MuGuard m(mu_, __FILE__, __LINE__); for (const auto& p : places_) ids.push_back(p.id); }
    for (const auto& r : remotes_->list()) ids.push_back(r.id);
    for (const auto& id : ids) sp.set(id, install_speed("copy", id));
    out.set("speeds", std::move(sp));
    return out;
}

static std::string pbc_dir(std::string root);

// Manifeste d'une archive, sur un disque de la console ou un NAS (à la racine du .pbck, ou dans « _pbc/ »).
bool Engine::full_manifest(const std::string& place_id, const std::string& bundle, Json& m, std::string& error) {
    if (bundle.empty() || bundle.find("..") != std::string::npos) { error = "sauvegarde invalide"; return false; }
    std::unique_ptr<store::Store> st;
    std::string path, inst, pl;
    if (store::parse_peer_id(place_id, inst, pl)) {  // archive sur un disque de la PS5 qui demande la restauration
        if (!link_) { error = "liaison indisponible"; return false; }
        path = fs::join("/", bundle);
        st = store::peer(*link_, inst, pl, "PS5");
    } else if (place_id.rfind("remote:", 0) == 0) {
        store::Remote r;
        if (!remotes_->find(place_id, r)) { error = "appareil inconnu"; return false; }
        std::string root = r.ftp.root.empty() ? "/" : r.ftp.root;
        if (root.size() > 1 && root.back() == '/') root.pop_back();
        path = bundle.find('/') == std::string::npos ? fs::join(pbc_dir(root), bundle) : fs::join(root, bundle);
        st = remotes_->open(place_id, error);
        if (!st) return false;
    } else {
        Place place;
        std::string folder;
        if (!resolve_place(place_id, place, error)) return false;
        if (!places::backup_folder(place, settings().custom_folder, folder)) { error = "dossier introuvable"; return false; }
        path = fs::join(folder, bundle);
        st = store::local();
    }
    std::string text;
    if (!(st->read_small(fs::join(path, "manifest.json"), text) || st->read_small(fs::join(path, "_pbc/manifest.json"), text)) || !Json::parse(text, m)) {
        error = "manifeste illisible";
        return false;
    }
    if (m["item"]["key"].as_string() != "system:full-backup") { error = "ce n'est pas une sauvegarde complète de la PS5"; return false; }
    return true;
}

// Le bilan dans l'archive : bilan.json (le même que l'écran) et BILAN.txt, lisible sans la console (sur le NAS, un PC).
// Hors du manifeste : rien ne change pour la vérification ni la restauration.
void Engine::full_write_report(const std::string& place_id, const std::string& bundle, const Json& rep) {
    std::string path, err;
    auto st = version_store(place_id, bundle, path, err);
    if (!st) { log("full bilan: %s", err.c_str()); return; }
    std::string t = ui_text("Bilan de la sauvegarde complète") + " · " + rep["console"]["name"].as_string() + " · " + rep["created"].as_string() + "\n";
    t += std::string(rep["verified"].as_bool() ? ui_text("Vérifiée : chaque fichier a été relu.") : ui_text("Incomplète : des fichiers n'ont pas été vérifiés.")) + "\n\n";
    std::string skipped;  // une archive partielle ne promet jamais « Tout revient »
    for (const auto& x : rep["skipped"].items()) skipped += (skipped.empty() ? "" : ", ") + ui_text(rep["categories"][x.as_string()]["label"].as_string());
    const std::string part = skipped.empty() ? std::string() : ui_text("Seulement ce qui a été choisi. Pas dans cette archive : %s.", skipped);
    t += ui_text("Si votre SSD est intact") + "\n  " + (part.empty() ? ui_text("Tout revient. Les jeux sont déjà sur leurs disques : il suffit de les réinscrire.") : part) + "\n\n";
    t += ui_text("Si votre SSD est perdu") + "\n  ";
    std::string games, manual;
    for (const auto& g : rep["lost_games"].items()) games += (games.empty() ? "" : ", ") + g["title"].as_string();
    if (!part.empty()) t += part + (games.empty() ? "" : "\n  " + ui_text("Jeux restés seulement sur l'interne : %s", games));
    else t += games.empty() ? ui_text("Tout revient.") : ui_text("Tout revient sauf ces jeux restés seulement sur l'interne : %s", games);
    for (const auto& m : rep["manual"].items()) {
        const std::string id = m.as_string();
        manual += (manual.empty() ? "" : ", ") + (id == "boot" ? ui_text("la chaîne de démarrage") : id == "accounts" ? ui_text("les comptes") : ui_text("les réglages de démarrage"));
    }
    if (!manual.empty()) t += "\n  " + ui_text("À refaire à la main : %s.", manual);
    std::string left;
    for (const auto& p : rep["left_out"].items()) left += (left.empty() ? "" : ", ") + p.as_string();
    if (!left.empty()) t += "\n  " + ui_text("Identifiants jamais copiés (à ressaisir) : %s", left);
    std::string chk, excl;
    for (const auto& x : rep["saves_to_check"].items()) chk += (chk.empty() ? "" : ", ") + x["uid"].as_string() + "/" + x["title_id"].as_string();
    if (!chk.empty()) t += "\n  " + ui_text("Parties à voir (image absente, vide ou non vérifiée) : %s", chk);
    for (const auto& x : rep["excluded"].items()) excl += (excl.empty() ? "" : ", ") + x.as_string();
    if (!excl.empty()) t += "\n  " + ui_text("Écartés à votre demande : %s", excl);
    std::string moved;
    for (const auto& x : rep["changed"].items()) moved += (moved.empty() ? "" : ", ") + x.as_string();
    if (!moved.empty()) t += "\n  " + ui_text("Changés pendant la copie, pas dans l'archive : %s", moved);
    std::string unread;
    for (const auto& x : rep["unreadable"].items()) unread += (unread.empty() ? "" : ", ") + x.as_string();
    if (!unread.empty()) t += "\n  " + ui_text("Illisibles sur la console (droits), pas dans l'archive : %s", unread);
    t += "\n\n";
    for (const auto& id : full::categories()) {
        const Json& c = rep["categories"][id];
        const std::string s = c["state"].as_string();
        t += "- " + ui_text(c["label"].as_string()) + " : " +
             (s == "verified" ? ui_text("vérifiée") : s == "incomplete" ? ui_text("incomplète") : ui_text("non choisie"));
        if (s != "skipped") t += " · " + std::to_string(c["files"].as_int()) + " · " + std::to_string(c["bytes"].as_int() / 1048576) + " Mo";
        t += "\n";
    }
    const bool a = st->write_small(fs::join(path, "bilan.json"), rep.dump(true) + "\n");
    const bool b = st->write_small(fs::join(path, "BILAN.txt"), t);
    log("full bilan écrit %s json=%d txt=%d", path.c_str(), a ? 1 : 0, b ? 1 : 0);
}

bool Engine::full_verify(const std::string& place_id, const std::string& bundle, bool cancel, std::string& error) {
    if (cancel) { fv_stop_ = true; return true; }
    Json m;
    if (!full_manifest(place_id, bundle, m, error)) return false;
    {
        std::lock_guard<std::mutex> g(fv_mu_);
        if (fv_busy_) { error = "une vérification est déjà en cours"; return false; }
        fv_busy_ = true;
        fv_stop_ = false;
    }
    std::thread([this, place_id, bundle, m] {
        const std::string key = place_id + "|" + bundle;
        auto put = [&](const Json& j) { std::lock_guard<std::mutex> g(fv_mu_); fv_.set(key, j); };
        Json st = Json::object();
        st.set("state", "running");
        std::int64_t total = 0, total_bytes = 0, done = 0, done_bytes = 0, missing = 0, bad = 0;
        for (const auto& f : m["files"].items()) { ++total; total_bytes += f["size"].as_int(); }
        st.set("total", total);
        st.set("bytes_total", total_bytes);
        put(st);
        std::string path, err;
        auto store = version_store(place_id, bundle, path, err);
        Json bad_list = Json::array();
        std::vector<char> buf(1u << 20);
        std::int64_t last = 0;
        for (const auto& f : m["files"].items()) {
            if (!store || fv_stop_.load()) break;
            const std::string stored = f["stored"].as_string().empty() ? fs::join("data", f["path"].as_string()) : f["stored"].as_string();
            const std::int64_t size = f["size"].as_int();
            fs::Entry e;
            bool ok = store->stat(fs::join(path, stored), e) && static_cast<std::int64_t>(e.size) == size;
            if (!ok) ++missing;
            else {
                std::string rerr;
                auto r = store->open(fs::join(path, stored), rerr);
                Sha256 h;
                ok = static_cast<bool>(r);
                while (ok) {
                    if (fv_stop_.load()) { ok = false; break; }
                    const long n = r->read(buf.data(), buf.size());
                    if (n < 0) { ok = false; break; }
                    if (n == 0) break;
                    h.add(buf.data(), static_cast<std::size_t>(n));
                    done_bytes += n;
                }
                if (fv_stop_.load()) break;
                if (!ok || h.hex() != f["sha256"].as_string()) { ok = false; ++bad; }
            }
            if (!ok && bad_list.size() < 50) bad_list.push(f["source"]);
            ++done;
            if (now_unix() != last) {  // une mise à jour par seconde au plus
                last = now_unix();
                st.set("done", done); st.set("bytes_done", done_bytes); st.set("missing", missing); st.set("bad", bad);
                put(st);
            }
        }
        st.set("state", !store ? "failed" : fv_stop_.load() ? "stopped" : "done");
        if (!store) st.set("error", err);
        st.set("done", done); st.set("bytes_done", done_bytes); st.set("missing", missing); st.set("bad", bad);
        st.set("files", std::move(bad_list));
        st.set("at", now_unix());
        put(st);
        log("full verify %s : %lld/%lld, %lld manquant(s), %lld abîmé(s)", key.c_str(), static_cast<long long>(done), static_cast<long long>(total),
            static_cast<long long>(missing), static_cast<long long>(bad));
        if (st["state"].as_string() == "done")
            notify::send(ui_text("Archive vérifiée"), missing || bad ? ui_text("%s fichier(s) manquant(s) ou abîmé(s) : ils ne pourront pas être remis", std::to_string(missing + bad))
                                                                      : ui_text("Chaque fichier relu : tout est intact"));
        std::lock_guard<std::mutex> g(fv_mu_);
        fv_busy_ = false;
        ++revision_;
    }).detach();
    return true;
}

Json Engine::full_archives() {
    std::vector<std::string> place_ids;
    { MuGuard l(mu_, __FILE__, __LINE__); for (const auto& pl : places_) if (pl.type == Place::Type::usb || pl.type == Place::Type::internal) place_ids.push_back(pl.id); }
    for (const auto& r : remotes_->list()) if (r.type != "switch" && r.for_backups() && remotes_->same_as(r.id, "backups").empty()) place_ids.push_back(r.id);
    Json list = Json::array();
    for (const auto& pid : place_ids) {
        const Json idx = backups_json(pid);
        for (const auto& b : idx["backups"].items()) {
            if (b["key"].as_string() != "system:full-backup") continue;
            Json x = b;
            x.set("place", pid);
            // Vérifiée à la fin de la sauvegarde (marque « complete » posée après relecture) ; sinon partielle ; ancien format : lue en partie.
            x.set("state", b["legacy"].as_bool() ? "legacy" : b["complete"].as_bool(true) ? "complete" : "partial");
            {   // B22 : faite par CETTE PS5 (son identifiant de liaison ; sans lui, une archive d'un disque d'ici)
                const std::string who = b["console"]["link_id"].as_string();
                x.set("mine", who.empty() ? pid.rfind("remote:", 0) != 0 : who == link_id_);
            }
            {
                std::lock_guard<std::mutex> g(fv_mu_);
                const std::string k = pid + "|" + b["bundle"].as_string();
                if (fv_.has(k)) x.set("check", fv_[k]);
            }
            list.push(std::move(x));
        }
    }
    std::vector<Json> v(list.items().begin(), list.items().end());
    std::stable_sort(v.begin(), v.end(), [](const Json& a, const Json& b) { return a["created_unix"].as_int() > b["created_unix"].as_int(); });
    list = Json::array();
    // « Sauvegarde complète » juste (PS5 Center, À faire) : la plus récente archive complète faite par CETTE PS5 (son
    // identifiant de liaison ; sans lui, une archive d'un disque de cette PS5), si elle est plus récente que celle notée
    // (full-last.json absent, tâches vidées, archive d'une version d'avant).
    for (const auto& x : v) {
        if (x["state"].as_string() != "complete") continue;
        const std::string who = x["console"]["link_id"].as_string(), pid = x["place"].as_string();
        const bool local = pid.rfind("remote:", 0) != 0;
        if (who.empty() ? !local : who != link_id_) continue;
        const std::int64_t at = x["created_unix"].as_int();
        if (at <= full_last_at_copy_.load()) break;
        std::string where = pid;  // le nom de l'endroit, comme à la fin d'une sauvegarde
        if (store::Remote r; remotes_->find(pid, r)) where = r.tagged();
        else { MuGuard m(mu_, __FILE__, __LINE__); for (const auto& p : places_) if (p.id == pid) where = p.label; }
        std::lock_guard<std::mutex> l(full_last_mu_);
        if (at > full_last_at_) {
            full_last_at_ = at;
            full_last_at_copy_.store(at);
            full_last_where_ = where;
            full_last_verified_ = false;
            full_last_save();
            log("sauvegarde complète : date reprise de l'archive la plus récente (%s)", pid.c_str());
        }
        break;
    }
    for (auto& x : v) list.push(std::move(x));
    Json out = Json::object();
    out.set("archives", std::move(list));
    out.set("instance", instance_);
    return out;
}

Json Engine::full_details(const std::string& cat) {
    if (std::find(full::categories().begin(), full::categories().end(), cat) == full::categories().end()) {
        Json e = Json::object();
        e.set("error", "catégorie inconnue");
        return e;
    }
    std::lock_guard<std::mutex> l(full_mu_);
    const std::int64_t now = now_unix();
    auto it = full_details_.find(cat);
    const bool fresh = it != full_details_.end() && now - it->second.first <= 120;
    if (!fresh && !full_details_busy_.count(cat)) {
        full_details_busy_.insert(cat);
        std::vector<Item> items;
        { MuGuard m(mu_, __FILE__, __LINE__); items = items_; }
        std::thread([this, cat, items = std::move(items)] {
            Json j = full::details(cat, items);
            std::lock_guard<std::mutex> g(full_mu_);
            full_details_[cat] = {now_unix(), std::move(j)};
            full_details_busy_.erase(cat);
        }).detach();
    }
    Json out = it != full_details_.end() ? it->second.second : Json::object();
    out.set("computing", full_details_busy_.count(cat) > 0);
    return out;
}

Json Engine::full_restore_details(const std::string& place_id, const std::string& bundle, const std::string& cat, std::string& error) {
    Json m;
    if (!full_manifest(place_id, bundle, m, error)) return Json::object();
    std::vector<Item> items;
    { MuGuard l(mu_, __FILE__, __LINE__); items = items_; }
    return full::restore_details(m, cat, from_here(m), items);
}

Json Engine::full_report(const std::string& place_id, const std::string& bundle, std::string& error) {
    // 3.2.63 (mémoire, PS5-02 : « Voir le bilan » 100 s et des centaines de Mo) : le bilan écrit dans l'archive à la fin de
    // la sauvegarde (bilan.json, le même calcul, fiches comprises) est relu tel quel ; le manifeste (chaque fichier de la
    // console) n'est plus chargé que pour une archive sans bilan (ancienne, ou pendant l'écriture du bilan).
    if (!bundle.empty() && bundle.find("..") == std::string::npos) {
        std::string path, err, text;
        if (auto st = version_store(place_id, bundle, path, err)) {
            Json b;
            if (st->read_small(fs::join(path, "bilan.json"), text) && Json::parse(text, b) && b.is_object() && b.has("categories") && b.has("cards")) {
                b.set("from_bilan", true);
                return b;
            }
        }
    }
    Json m;
    if (!full_manifest(place_id, bundle, m, error)) return Json::object();
    std::vector<Item> items;
    { MuGuard l(mu_, __FILE__, __LINE__); items = items_; }
    Json rep = full::report(m, items);
    rep.set("cards", recovery_cards_in(m, items));  // B6 : fiches de récupération, fichier par fichier, dans cette archive
    return rep;
}

// Jeux d'une sauvegarde complète (leurs inscriptions : /user/appmeta/<n°>, /user/app/<n°>) face à cette console :
// « here » déjà inscrit, « found » son image, son dossier ou son .pkg est dans le dossier de jeux d'un disque (interne,
// USB : on cherche par le numéro du jeu, pas par le numéro du port USB), « missing » nulle part. Une liste de dossiers
// par disque : rien de lourd.
Json Engine::full_games(const Json& m) {
    auto is_tid = [](const std::string& t) {
        return t.size() == 9 && (t.rfind("PPSA", 0) == 0 || t.rfind("CUSA", 0) == 0) && t.find_first_not_of("0123456789", 4) == std::string::npos;
    };
    std::set<std::string> tids, homebrew;
    for (const auto& f : m["files"].items()) {
        const std::string src = f["source"].as_string(), cat = full::category_of(f["path"].as_string());
        for (const char* pre : {"/user/appmeta/", "/user/app/", "/data/homebrew/"}) {
            if (src.rfind(pre, 0) != 0) continue;
            const std::string rest = src.substr(std::strlen(pre)), t = rest.substr(0, rest.find('/'));
            if (!is_tid(t)) continue;
            if (std::string(pre) == "/data/homebrew/") homebrew.insert(t);  // une appli homebrew : remise avec les homebrews
            else if (cat == "games") tids.insert(t);
        }
    }
    struct Hit { std::string path, place, label, kind; };
    std::map<std::string, Hit> hits;
    std::vector<Place> ps;
    { MuGuard l(mu_, __FILE__, __LINE__); ps = places_; }
    auto ends = [](const std::string& n, const char* x) { const std::size_t k = std::strlen(x); return n.size() > k && strcasecmp(n.c_str() + n.size() - k, x) == 0; };
    for (const auto& p : ps) {
        if (p.mount.empty() || (p.type != Place::Type::internal && p.type != Place::Type::usb)) continue;
        const std::string root = images::games_root(p.mount == "/user" ? std::string("/data") : p.mount);
        std::vector<fs::Entry> es;
        if (!fs::list(fs::host(root), es)) continue;
        for (const auto& x : es) {
            const std::string kind = x.dir ? "folder" : ends(x.name, ".pkg") ? "pkg"
                                   : ends(x.name, ".exfat") || ends(x.name, ".ffpfsc") || ends(x.name, ".ffpkg") || ends(x.name, ".ffpfs") ? "image" : "";
            if (kind.empty()) continue;
            for (const auto& t : tids) {
                if (x.name.find(t) == std::string::npos) continue;
                auto h = hits.find(t);
                if (h != hits.end() && (h->second.kind != "pkg" || kind == "pkg")) continue;  // une image ou un dossier d'abord
                hits[t] = Hit{fs::join(root, x.name), p.id, p.label, kind};
            }
        }
    }
    Json out = Json::array();
    for (const auto& t : tids) {
        if (homebrew.count(t)) continue;
        Json g = Json::object();
        g.set("title_id", t);
        std::string title = t;
        {
            MuGuard l(mu_, __FILE__, __LINE__);
            for (const auto& it : items_) if (it.title_id == t) { title = it.title; break; }
        }
        const Json* known = nullptr;  // titre et installation native notés dans l'archive (3.2.9 et après)
        for (const auto& c : m["components"].items()) if (c["meta"]["titles"].has(t)) known = &c["meta"]["titles"][t];
        if (title == t && known && !(*known)["title"].as_string().empty()) title = (*known)["title"].as_string();
        g.set("title", title);
        const auto h = hits.find(t);
        const bool here = fs::is_dir(fs::host("/user/app/" + t + "/sce_sys"));
        g.set("state", here ? "here" : h != hits.end() ? "found" : known && (*known)["native"].as_bool() ? "reinstall" : "missing");
        if (h != hits.end()) { g.set("path", h->second.path); g.set("place", h->second.place); g.set("place_label", h->second.label); g.set("kind", h->second.kind); }
        out.push(std::move(g));
    }
    return out;
}

// Réinscrire les jeux retrouvés : un .pkg par Kraken (le nôtre, ou celui installé qui le prend tout seul), une image ou
// un dossier par ShadowMount (le nôtre : parcours tout de suite ; celui installé : à la fermeture de l'appli).
void Engine::full_reregister(const Json& games) {
    int ok = 0, n = 0;
    bool scan = false;
    for (const auto& g : games.items()) {
        if (g["state"].as_string() != "found") continue;
        ++n;
        std::string err;
        if (g["kind"].as_string() == "pkg") {
            if (pkg_uses() == "theirs") { ++ok; continue; }
            if (!kraken_mount(g["path"].as_string(), g["title_id"].as_string(), err).is_null()) ++ok;
            else log("full games: %s — %s", g["title_id"].as_string().c_str(), err.c_str());
        } else { scan = true; ++ok; }
    }
    if (scan && images_uses() == "ours") smp_scan_now();
    log("full games: %d/%d réinscrit(s)", ok, n);
    if (n) notify::send(ui_text("Jeux réinscrits depuis leurs disques"), ui_text("%s jeu(x) : ils réapparaissent sur l'écran d'accueil", std::to_string(ok)));
    ++revision_;
}

Json Engine::full_pbc_export() {
    Json j = Json::object();
    j.set("version", 1);
    j.set("settings", settings().to_json());
    Json pl = Json::array();
    for (const auto& p : plans_->list()) pl.push(p.to_json());
    j.set("plans", std::move(pl));
    Json rem = Json::array();  // les appareils : nom et adresse seulement, jamais mot de passe ni jeton (à reconnecter)
    for (const auto& r : remotes_->list()) {
        Json x = Json::object();
        x.set("id", r.id);
        x.set("name", r.name);
        x.set("type", r.type);
        x.set("address", r.address());
        rem.push(std::move(x));
    }
    j.set("remotes", std::move(rem));
    for (const char* f : {"emulator-settings.json", "sync-prefs.json"}) {
        std::string text;
        Json v;
        if (fs::read(fs::host(fs::join(dir_, f)), text) && Json::parse(text, v)) j.set(f, v);
    }
    return j;
}

bool Engine::full_pbc_read(const std::string& place_id, const std::string& bundle, const Json& m, Json& out) {
    for (const auto& f : m["files"].items()) {
        if (!full::is_pbc_settings(f["path"].as_string())) continue;
        std::string path, err, text;
        auto st = version_store(place_id, bundle, path, err);
        if (!st) return false;
        const std::string stored = f["stored"].as_string().empty() ? fs::join("data", f["path"].as_string()) : f["stored"].as_string();
        return st->read_small(fs::join(path, stored), text) && Json::parse(text, out) && out.is_object();
    }
    return false;
}

// Ce que les réglages de l'archive apporteraient ici : plans absents, appareils à reconnecter.
Json Engine::full_pbc_preview(const Json& x, bool same) {
    (void)same;
    int plans_new = 0;
    for (const auto& pj : x["plans"].items()) {
        plans::Plan cur;
        if (!pj["id"].as_string().empty() && !plans_->get(pj["id"].as_string(), cur)) ++plans_new;
    }
    Json reconnect = Json::array();
    const auto here = remotes_->list();
    for (const auto& r : x["remotes"].items()) {
        bool found = false;
        for (const auto& h : here) if (h.name == r["name"].as_string()) found = true;
        if (!found) reconnect.push(r["name"]);
    }
    Json out = Json::object();
    out.set("plans", plans_new);
    out.set("reconnect", std::move(reconnect));
    return out;
}

// Remis sans rien écraser de plus récent : plans absents ajoutés (destination suivie par le nom de l'appareil),
// réglages seulement s'ils n'ont pas changé ici depuis l'archive (ou « Remplacer quand même »), émulateurs et
// préférences de synchro seulement s'ils manquent. Les appareils ne reviennent jamais seuls : à reconnecter.
Json Engine::full_pbc_apply(const Json& x, bool same, bool force, std::int64_t created, const std::string& safety_dir) {
    const auto here = remotes_->list();
    std::map<std::string, std::string> old_names;  // appareil dans l'archive → son nom
    for (const auto& r : x["remotes"].items()) old_names[r["id"].as_string()] = r["name"].as_string();
    int plans_added = 0;
    for (const auto& pj : x["plans"].items()) {
        plans::Plan p = plans::Plan::from_json(pj);
        plans::Plan cur;
        if (p.id.empty() || plans_->get(p.id, cur)) continue;
        store::Remote tmp;
        if (p.place.rfind("remote:", 0) == 0 && !remotes_->find(p.place, tmp)) {
            const auto it = old_names.find(p.place);
            if (it != old_names.end()) for (const auto& h : here) if (h.name == it->second) p.place = h.id;
        }
        p.next_run = plans::next_run(p, now_unix(), utc_offset());
        plans_->put(p);
        ++plans_added;
    }
    bool settings_done = false;
    if (x["settings"].is_object()) {
        struct ::stat st {};
        const std::string file = fs::host(fs::join(dir_, "settings.json"));
        const bool newer_here = ::stat(file.c_str(), &st) == 0 && static_cast<std::int64_t>(st.st_mtime) > created;
        if (!newer_here || force) {
            const Json cur = settings().to_json();
            if (!safety_dir.empty()) {  // l'état remplacé, gardé sur la console comme le reste
                fs::mkdirs(fs::host(fs::join(safety_dir, "backup-center")));
                fs::write_atomic(fs::host(fs::join(safety_dir, "backup-center/settings.json")), cur.dump(true) + "\n");
            }
            Json sj = x["settings"];
            for (const char* k : {"tv_seen_version", "center_seen_version", "update_source", "update_channel"}) sj.set(k, cur[k]);
            if (!same) for (const char* k : {"my_accounts", "account_names"}) sj.set(k, cur[k]);  // profils propres à cette PS5
            settings_done = set_settings(Settings::from_json(sj));
        }
    }
    {   // réglages d'émulateurs : seulement s'il n'y en a aucun ici
        const std::string f = fs::host(fs::join(dir_, "emulator-settings.json"));
        if (x["emulator-settings.json"].is_object() && !fs::exists(f) && fs::write_atomic(f, x["emulator-settings.json"].dump(true) + "\n")) catalog_.load_manual(f);
    }
    {   // préférences de synchro : les clés absentes ici
        const std::string f = fs::host(fs::join(dir_, "sync-prefs.json"));
        std::string text;
        Json all;
        if (!fs::read(f, text) || !Json::parse(text, all) || !all.is_object()) all = Json::object();
        bool changed = false;
        for (const auto& [k, v] : x["sync-prefs.json"].members()) if (!all.has(k)) { all.set(k, v); changed = true; }
        if (changed) fs::write_atomic(f, all.dump(true));
    }
    const Json pre = full_pbc_preview(x, same);
    Json out = Json::object();
    out.set("plans", plans_added);
    out.set("settings", settings_done);
    out.set("reconnect", pre["reconnect"]);
    ++revision_;
    return out;
}

Json Engine::full_restore_plan(const std::string& place_id, const std::string& bundle, std::string& error) {
    Json m;
    if (!full_manifest(place_id, bundle, m, error)) return Json::object();
    Json plan = full::restore_plan(m, from_here(m));
    Json here = Json::array();  // profils de cette console (cible de l'association)
    for (const auto& a : accounts::list()) {
        Json j = Json::object();
        j.set("uid", a.user_id);
        j.set("name", a.name.empty() ? a.user_id : a.name);
        here.push(std::move(j));
    }
    {   // suggestion d'association : même numéro sur la même PS5, sinon un seul profil du même nom ici ; plusieurs : à choisir
        Json profs = Json::array();
        for (auto p : plan["profiles"].items()) {
            std::string sug;
            int same_name = 0;
            for (const auto& l : here.items()) {
                if (plan["same_console"].as_bool() && l["uid"].as_string() == p["uid"].as_string()) sug = l["uid"].as_string();
                if (l["name"].as_string() == p["name"].as_string()) ++same_name;
            }
            if (sug.empty() && same_name == 1)
                for (const auto& l : here.items()) if (l["name"].as_string() == p["name"].as_string()) sug = l["uid"].as_string();
            p.set("suggest", sug);
            if (sug.empty() && same_name > 1) p.set("ambiguous", true);
            profs.push(std::move(p));
        }
        plan.set("profiles", std::move(profs));
    }
    plan.set("local_profiles", std::move(here));
    const Json now = accounts::registry_slots();
    Json acts = Json::array();
    for (const auto& c : m["components"].items())
        for (const auto& s : c["meta"]["registry"].items()) {
            if (s["account_id"].as_string().empty()) continue;
            Json j = Json::object();
            j.set("name", s["name"]);
            j.set("archive_id", s["account_id"]);
            int n_here = 0, n_arc = 0;
            for (const auto& c2 : m["components"].items())
                for (const auto& s2 : c2["meta"]["registry"].items()) if (s2["name"].as_string() == s["name"].as_string() && !s2["account_id"].as_string().empty()) ++n_arc;
            for (const auto& h : now.items())
                if (h["name"].as_string() == s["name"].as_string()) { ++n_here; j.set("user_id", h["user_id"]); j.set("here_id", h["account_id"]); }
            if (n_here > 1 || n_arc > 1) { j.set("ambiguous", true); j.set("user_id", ""); }  // plusieurs profils de ce nom : rien d'automatique
            j.set("same", j["here_id"].as_string() == s["account_id"].as_string());
            acts.push(std::move(j));
        }
    plan.set("activations", std::move(acts));
    const Json games = full_games(m);
    int g_here = 0, found = 0, missing = 0, reinstall = 0;
    for (const auto& g : games.items()) { const std::string s = g["state"].as_string(); (s == "here" ? g_here : s == "found" ? found : s == "reinstall" ? reinstall : missing)++; }
    Json steps = Json::array();
    Json pbc;
    const bool has_pbc = full_pbc_read(place_id, bundle, m, pbc);
    for (auto st : plan["steps"].items()) {
        if (st["id"].as_string() == "system") {  // bases des applis, registre : même PS5 et même système seulement
            st.set("firmware_here", firmware());
            st.set("firmware_archive", m["console"]["firmware"]);
        }
        if (st["id"].as_string() == "settings" && has_pbc) st.set("backup_center", full_pbc_preview(pbc, from_here(m)));
        if (st["id"].as_string() == "games") {
            st.set("games_here", g_here); st.set("games_found", found); st.set("games_missing", missing); st.set("games_reinstall", reinstall);
            if (st["state"].as_string() == "manual" && found) {  // autre PS5 : pas de fichiers d'inscription, mais la réinscription
                st.set("state", "restore"); st.set("same", g_here); st.set("restore", found); st.set("bytes", 0);
            } else if (st["state"].as_string() != "manual") st.set("restore", st["restore"].as_int() + found);
        }
        steps.push(std::move(st));
    }
    plan.set("steps", std::move(steps));
    plan.set("games", games);
    return plan;
}

// « Réactiver l'identifiant » : l'identifiant que ce profil avait dans la sauvegarde complète (jamais un identifiant
// tapé à la main), sur le profil d'ici du même nom (accounts/activation.hpp : copie d'avant, relecture, retour arrière).
Json Engine::full_activate(const std::string& place_id, const std::string& bundle, const std::string& name, std::string& error) {
    if (game_running_.load()) { error = "un jeu est lancé : fermez-le d'abord"; return Json::object(); }
    Json m;
    if (!full_manifest(place_id, bundle, m, error)) return Json::object();
    std::string id;
    int n_arc = 0, n_here = 0;
    for (const auto& c : m["components"].items())
        for (const auto& s : c["meta"]["registry"].items())
            if (s["name"].as_string() == name && !s["account_id"].as_string().empty()) { id = s["account_id"].as_string(); ++n_arc; }
    if (id.empty()) { error = "pas d'identifiant pour ce profil dans la sauvegarde"; return Json::object(); }
    std::string user_id;
    for (const auto& a : accounts::list()) if (a.name == name) { user_id = a.user_id; ++n_here; }
    if (user_id.empty()) { error = "aucun profil de ce nom sur cette PS5 : créez-le d'abord"; return Json::object(); }
    if (n_here > 1 || n_arc > 1) { error = "plusieurs profils portent ce nom : renommez-en un d'abord, rien n'a été écrit"; return Json::object(); }
    Json report;
    if (!activation::apply(user_id, activation::parse_id(id), fs::join(dir_, "comptes-avant"), report, error)) return report;
    log("full activate name=%s user=%s", name.c_str(), user_id.c_str());
    return report;
}

bool Engine::full_restore(const std::string& place_id, const std::string& bundle, const std::vector<std::string>& cats,
                          std::string& task_id, std::string& error, const Json& profiles, const Json& force_newer, bool local_reviewed) {
    const bool restores_saves = std::find(cats.begin(), cats.end(), "saves") != cats.end();
    std::unique_lock<std::recursive_mutex> legacy;
    if (restores_saves && !local_reviewed) {
        legacy = std::unique_lock<std::recursive_mutex>(legacy_sync_mu_);
        if (!legacy_save_sync_allowed()) { error = "native save sync owns save transfers; use Sync before playing"; return false; }
    }
    if (game_running_.load()) { error = "un jeu est lancé : fermez-le d'abord (jamais de restauration pendant une partie)"; return false; }
    Json m;
    if (!full_manifest(place_id, bundle, m, error)) return false;
    const bool same = from_here(m);
    std::vector<std::string> keep;
    for (const auto& c : cats) if (full::restorable(c, same)) keep.push_back(c);
    Json regames = Json::array();
    if (std::find(cats.begin(), cats.end(), "games") != cats.end()) {
        const Json all_games = full_games(m);
        for (const auto& g : all_games.items()) if (g["state"].as_string() == "found") regames.push(g);
    }
    Json pbc;
    const bool with_pbc = std::find(keep.begin(), keep.end(), "settings") != keep.end() && full_pbc_read(place_id, bundle, m, pbc);
    if (keep.empty() && regames.size() == 0) { error = "aucune catégorie choisie ne se remet encore par l'assistant"; return false; }
    if (regames.size()) std::thread([this, regames] { full_reregister(regames); }).detach();
    if (keep.empty()) { log("full restore place=%s bundle=%s : %zu jeu(x) à réinscrire", place_id.c_str(), bundle.c_str(), regames.size()); return true; }
    char stamp[32];
    const std::time_t t = static_cast<std::time_t>(now_unix());
    std::tm tmv{};
    ::localtime_r(&t, &tmv);
    std::strftime(stamp, sizeof stamp, "%Y-%m-%d-%H%M%S", &tmv);
    backup::RestoreRequest req;
    req.categories = keep;
    req.same_console = same;
    req.safety_dir = fs::join(dir_, std::string("avant-restauration/") + stamp);  // l'état remplacé, gardé sur la console
    for (const auto& c : force_newer.items()) req.force_newer.push_back(c.as_string());
    req.overwrite = true;
    req.legacy_manual_reviewed = local_reviewed;
    if (with_pbc) {
        const bool force = std::find(req.force_newer.begin(), req.force_newer.end(), "settings") != req.force_newer.end();
        const Json r = full_pbc_apply(pbc, same, force, m["created_unix"].as_int(), req.safety_dir);
        std::string names;
        for (const auto& n : r["reconnect"].items()) names += (names.empty() ? "" : ", ") + n.as_string();
        std::string body = ui_text("%s plan(s) ajouté(s)", std::to_string(r["plans"].as_int()));
        if (r["settings"].as_bool()) body += " · " + ui_text("réglages remis");
        if (!names.empty()) body += " · " + ui_text("à reconnecter : %s", names);
        notify::send(ui_text("Réglages de Backup Center remis"), body);
        log("full restore backup-center plans=%d settings=%d reconnect=%zu", static_cast<int>(r["plans"].as_int()), r["settings"].as_bool() ? 1 : 0, r["reconnect"].size());
        bool others = false;  // les réglages seuls : rien à copier
        for (const auto& f : m["files"].items())
            if (full::category_of(f["path"].as_string()) == "settings" && full::restore_rule(f) == 0) others = true;
        if (!others) keep.erase(std::remove(keep.begin(), keep.end(), "settings"), keep.end());
        if (keep.empty()) return true;
        req.categories = keep;
    }
    if (place_id.rfind("peer:", 0) == 0) {  // l'archive est chez la PS5 qui a demandé : lue à travers la liaison
        req.bundle = fs::join("/", bundle);
        req.remote_id = place_id;
    } else if (place_id.rfind("remote:", 0) == 0) {
        store::Remote r;
        remotes_->find(place_id, r);
        std::string root = r.ftp.root.empty() ? "/" : r.ftp.root;
        if (root.size() > 1 && root.back() == '/') root.pop_back();
        req.bundle = bundle.find('/') == std::string::npos ? fs::join(pbc_dir(root), bundle) : fs::join(root, bundle);
        req.remote_id = r.id;
    } else {
        Place place;
        std::string folder;
        if (!resolve_place(place_id, place, error)) return false;
        if (!places::backup_folder(place, settings().custom_folder, folder)) { error = "dossier introuvable"; return false; }
        req.bundle = fs::join(folder, bundle);
    }
    req.item_key = "system:full-backup";
    const bool with_saves = std::find(keep.begin(), keep.end(), "saves") != keep.end();
    const bool with_files = std::any_of(keep.begin(), keep.end(), [](const std::string& c) { return c != "saves"; });
    if (with_files) task_id = queue_->add_restore(req, ui_text("Restauration de la sauvegarde complète"));
    int imports = 0;
    if (with_saves) {
        // Chaque partie (profil, jeu) par l'import vérifié : jeu fermé, copie de sécurité, re-signature pour un autre
        // profil ou une autre PS5, contrôle final. Profil de l'archive → profil d'ici : `profiles`, sinon le même
        // numéro sur la même console ; « » = ne pas remettre ses parties.
        std::map<std::string, std::string> dirs;  // (profil|jeu) → dossier de ses images dans l'archive
        for (const auto& f : m["files"].items()) {
            if (full::category_of(f["path"].as_string()) != "saves") continue;
            const std::string src = f["source"].as_string();
            if (src.rfind("/user/home/", 0) != 0) continue;
            const std::string uid = src.substr(11, src.find('/', 11) - 11);
            std::size_t p = src.find("/savedata_prospero/"), n = 19;  // PS5
            if (p == std::string::npos) { p = src.find("/savedata/"); n = 10; }  // PS4 (image + clé .bin)
            if (p == std::string::npos || p != 11 + uid.size()) continue;
            const auto e = src.find('/', p + n);
            if (e == std::string::npos) continue;
            const std::string tid = src.substr(p + n, e - p - n);
            if (!full::looks_title_id(tid)) continue;  // sce_backup2… : dossiers de la console, pas des jeux
            const std::string stored = f["stored"].as_string().empty() ? fs::join("data", f["path"].as_string()) : f["stored"].as_string();
            dirs[uid + "|" + tid + (n == 10 ? "|ps4" : "|ps5")] = std::string(fs::dirname(fs::join(req.bundle, stored)));  // LAPY… : PS4 et PS5
        }
        // Seulement les parties qui manquent ou diffèrent ici : une partie identique n'est pas réimportée.
        const auto dst_of = [&](const std::string& uid) {
            std::string d = profiles.is_object() && profiles.has(uid) ? profiles[uid].as_string() : (same ? uid : std::string());
            return d.size() == 8 && d.find_first_not_of("0123456789abcdefABCDEF") == std::string::npos ? d : std::string();
        };
        const bool force = std::find(req.force_newer.begin(), req.force_newer.end(), "saves") != req.force_newer.end();
        std::set<std::string> need;
        for (const auto& [u, t] : full::saves_to_import(m, dst_of, force)) need.insert(u + "|" + t);
        for (const auto& [k, dir] : dirs) {
            const std::string uid = k.substr(0, k.find('|')), tid = k.substr(k.find('|') + 1, 9);
            if (!need.count(uid + "|" + tid)) continue;
            const std::string dst = dst_of(uid);
            if (dst.empty()) continue;
            Json r = Json::object();
            if (!req.remote_id.empty()) { r.set("remote", req.remote_id); r.set("bundle", dir); }
            else r.set("images_dir", dir);
            r.set("place", place_id);
            r.set("user_id", dst);
            r.set("title_id", tid);
            r.set("allow_resign", !same || dst != uid);
            r.set("state_dir", dir_);
            if (local_reviewed) r.set("legacy_manual_reviewed", true);
            std::string title = tid, item_key = "title:" + tid;
            {
                MuGuard l(mu_, __FILE__, __LINE__);
                for (const auto& it : items_) if (it.title_id == tid) { title = it.title; item_key = it.key; break; }
            }
            r.set("item_key", item_key);
            const std::string id = queue_->add_restore_save(r, "Restaurer · " + title);
            if (task_id.empty()) task_id = id;
            ++imports;
        }
        const bool mapped = std::any_of(dirs.begin(), dirs.end(), [&](const auto& d) { return !dst_of(d.first.substr(0, d.first.find('|'))).empty(); });
        if (!with_files && !imports && mapped && need.empty()) { log("full restore place=%s bundle=%s : parties déjà là", place_id.c_str(), bundle.c_str()); return true; }
        if (!with_files && !imports) { error = "aucune partie à remettre : associez au moins un profil"; return false; }
    }
    log("full restore place=%s bundle=%s same=%d cats=%zu imports=%d", place_id.c_str(), bundle.c_str(), same ? 1 : 0, keep.size(), imports);
    return true;
}

namespace {
// Une vraie résolution par le DNS de cette console (NanoDNS écoute sur 127.0.0.1:53) : vrai si au moins une adresse.
bool dns_resolves(const char* host, int timeout_ms) {
    std::string q;
    q += std::string("\x12\x34\x01\x00\x00\x01\x00\x00\x00\x00\x00\x00", 12);
    for (const char* p = host; *p;) {
        const char* dot = std::strchr(p, '.');
        const std::size_t n = dot ? static_cast<std::size_t>(dot - p) : std::strlen(p);
        q += static_cast<char>(n);
        q.append(p, n);
        p += n + (dot ? 1 : 0);
    }
    q += std::string("\x00\x00\x01\x00\x01", 5);  // type A, classe IN
    const int fd = ::socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) return false;
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(53);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    bool ok = false;
    if (::sendto(fd, q.data(), q.size(), 0, reinterpret_cast<sockaddr*>(&a), sizeof a) == static_cast<ssize_t>(q.size())) {
        pollfd p{fd, POLLIN, 0};
        unsigned char buf[512];
        if (::poll(&p, 1, timeout_ms) > 0) {
            const ssize_t n = ::recv(fd, buf, sizeof buf, 0);
            ok = n >= 12 && buf[0] == 0x12 && buf[1] == 0x34 && (buf[3] & 0x0f) == 0 && ((buf[6] << 8) | buf[7]) > 0;  // pas d'erreur, ≥ 1 réponse
        }
    }
    ::close(fd);
    return ok;
}
// Un service qui écoute sur ce port de cette console (Lecture à distance : 9295).
bool port_listening(int port, int timeout_ms) {
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return false;
    ::fcntl(fd, F_SETFL, ::fcntl(fd, F_GETFL, 0) | O_NONBLOCK);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(static_cast<std::uint16_t>(port));
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    bool ok = ::connect(fd, reinterpret_cast<sockaddr*>(&a), sizeof a) == 0;
    if (!ok && errno == EINPROGRESS) {
        pollfd p{fd, POLLOUT, 0};
        int err = 0;
        socklen_t len = sizeof err;
        ok = ::poll(&p, 1, timeout_ms) > 0 && ::getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &len) == 0 && err == 0;
    }
    ::close(fd);
    return ok;
}
// « /mnt/usb1/ps5_autoloader/x » → « ps5_autoloader/x » (chemin sur la clé) ; vide si ce n'est pas une clé.
std::string usb_rest(const std::string& src) {
    if (src.rfind("/mnt/usb", 0) != 0) return {};
    const auto a = src.find('/', 5);
    return a == std::string::npos ? std::string() : src.substr(a + 1);
}
// Un fichier de l'archive → dst, par dst.part relu au SHA-256 du manifeste, puis renommé. Jamais par-dessus si !replace.
bool copy_verified(store::Store& st, const std::string& path, const Json& f, const std::string& dst, std::vector<char>& buf, bool replace) {
    const std::string stored = f["stored"].as_string().empty() ? fs::join("data", f["path"].as_string()) : f["stored"].as_string();
    fs::mkdirs(std::string(fs::dirname(fs::host(dst))));
    std::string rerr;
    auto r = st.open(fs::join(path, stored), rerr);
    FILE* o = r ? std::fopen(fs::host(dst + ".part").c_str(), "wb") : nullptr;
    bool ok = o != nullptr;
    Sha256 h;
    while (ok) {
        const long n = r->read(buf.data(), buf.size());
        if (n < 0) { ok = false; break; }
        if (n == 0) break;
        h.add(buf.data(), static_cast<std::size_t>(n));
        ok = std::fwrite(buf.data(), 1, static_cast<std::size_t>(n), o) == static_cast<std::size_t>(n);
    }
    if (o) ok = std::fclose(o) == 0 && ok;
    ok = ok && (f["sha256"].as_string().empty() || h.hex() == f["sha256"].as_string()) && (replace || !fs::exists(fs::host(dst))) &&
         ::rename(fs::host(dst + ".part").c_str(), fs::host(dst).c_str()) == 0;
    if (!ok) ::unlink(fs::host(dst + ".part").c_str());
    return ok;
}
}  // namespace

Json Engine::full_todo(const std::string& place_id, const std::string& bundle, std::string& error) {
    Json m;
    if (!full_manifest(place_id, bundle, m, error)) return Json::object();
    std::set<std::string> usb_names, data_names;
    int usb_files = 0;
    bool nanodns = false;
    for (const auto& f : m["files"].items()) {
        const std::string src = f["source"].as_string();
        if (full::restore_rule(f) == 2) {
            const std::string rest = usb_rest(src);
            if (!rest.empty()) { usb_names.insert(rest.substr(0, rest.find('/'))); ++usb_files; }
            continue;
        }
        if (src.rfind("/data/", 0) == 0 && full::category_of(f["path"].as_string()) == "settings" && !full::is_pbc_settings(f["path"].as_string())) {
            const std::string n = src.substr(6, src.find('/', 6) == std::string::npos ? std::string::npos : src.find('/', 6) - 6);
            data_names.insert(n);
            if (n == "nanodns") nanodns = true;
        }
    }
    std::vector<Place> places;
    { MuGuard l(mu_, __FILE__, __LINE__); places = places_; }
    Json steps = Json::array();
    {   // B5 : 0. nom de la console, celui de l'archive (réglé dans Paramètres de la PS5, jamais réécrit par nous)
        Json s = Json::object();
        s.set("id", "name");
        const std::string want = m["console"]["name"].as_string(), here = console_name();
        s.set("expected", want);
        s.set("here", here);
        s.set("state", want.empty() ? "info" : want == here ? "done" : "todo");
        steps.push(std::move(s));
    }
    {   // 1. chaîne de démarrage : dans /data (remise avec « Réglages et démarrage »), et sur une clé USB (à la main)
        Json s = Json::object();
        s.set("id", "boot");
        Json un = Json::array(), dn = Json::array(), usbs = Json::array();
        bool usb_here = usb_names.empty(), data_here = true;
        for (const auto& n : usb_names) un.push(n);
        for (const auto& n : data_names) { dn.push(n); if (!fs::exists(fs::host(fs::join("/data", n)))) data_here = false; }
        for (const auto& p : places) {
            if (p.type != Place::Type::usb) continue;
            Json u = Json::object();
            u.set("id", p.id);
            u.set("label", p.label);
            bool has = !usb_names.empty();
            for (const auto& n : usb_names) if (!fs::exists(fs::host(fs::join(p.mount, n)))) has = false;
            u.set("has_chain", has);
            if (has) usb_here = true;
            usbs.push(std::move(u));
        }
        s.set("usb_names", std::move(un));
        s.set("usb_files", usb_files);
        s.set("data_names", std::move(dn));
        s.set("data_here", data_here);
        s.set("usb_here", usb_here);
        s.set("usbs", std::move(usbs));
        s.set("state", usb_here && data_here ? "done" : "todo");
        steps.push(std::move(s));
    }
    std::string e2;
    const Json plan = full_restore_plan(place_id, bundle, e2);
    {   // 2. identifiants de compte (activation hors ligne) : ceux de l'archive, sur les profils du même nom
        int todo = 0, total = 0;
        for (const auto& a : plan["activations"].items()) { ++total; if (!a["same"].as_bool()) ++todo; }
        Json s = Json::object();
        s.set("id", "activation");
        s.set("total", total);
        s.set("todo", todo);
        s.set("state", todo ? "todo" : "done");
        steps.push(std::move(s));
    }
    {   // B5 : applis et leurs données, d'après leurs fiches de récupération lues sur cette console (rien d'écrit)
        const Json rc = recovery_cards();
        Json s = Json::object(), miss = Json::array();
        s.set("id", "apps");
        for (const auto& c : rc["cards"].items())
            if (c["installed"].as_bool() && c["missing"].as_int() > 0) miss.push(c["name"]);
        s.set("missing", miss);
        s.set("state", rc.has("error") ? "info" : miss.size() ? "todo" : "done");
        steps.push(std::move(s));
    }
    {   // B5 : parties : l'étape « Sauvegardes de jeux » du plan dit si elles sont déjà là
        Json s = Json::object();
        s.set("id", "saves");
        std::string st = "info";
        for (const auto& x : plan["steps"].items())
            if (x["id"].as_string() == "saves") st = x["state"].as_string() == "same" ? "done" : x["state"].as_string() == "restore" ? "todo" : "info";
        s.set("state", st);
        steps.push(std::move(s));
    }
    {   // B7 (29/11) : captures et vidéos ; une galerie vide après une remise en service se remet seule, depuis cette archive
        Json s = Json::object();
        s.set("id", "captures");
        std::string st = "info";
        for (const auto& x : plan["steps"].items())
            if (x["id"].as_string() == "captures") {
                st = x["state"].as_string() == "same" ? "done" : x["state"].as_string() == "restore" ? "todo" : "info";
                s.set("restore", x["restore"].as_int());
                s.set("bytes", x["bytes"]);
            }
        s.set("state", st);
        steps.push(std::move(s));
    }
    {   // B5 : connexions (NAS, Switch, nuages) : elles reviennent avec le coffre
        Json s = Json::object();
        s.set("id", "connections");
        const bool v = vault_exists();
        const std::size_t n = remotes_->list().size();
        s.set("vault", v);
        s.set("count", static_cast<std::int64_t>(n));
        s.set("state", v && n ? "done" : "todo");
        steps.push(std::move(s));
    }
    {   // 3. sortie vidéo, HDR, mode repos : pas dans la sauvegarde (réglages système) → consignes
        Json s = Json::object();
        s.set("id", "video");
        s.set("state", "info");
        steps.push(std::move(s));
    }
    {   // 4. NanoDNS : une vraie résolution par le DNS de la console (une écoute seule ne prouve rien)
        Json s = Json::object();
        s.set("id", "nanodns");
        s.set("in_archive", nanodns);
        const bool ok = dns_resolves("example.com", 1500);
        s.set("resolves", ok);
        s.set("state", ok ? "done" : nanodns ? "todo" : "info");
        steps.push(std::move(s));
    }
    {   // 5. Lecture à distance : son service écoute-t-il ? L'association des appareils se refait depuis eux.
        Json s = Json::object();
        s.set("id", "remoteplay");
        const bool on = port_listening(9295, 500);
        s.set("listening", on);
        s.set("state", on ? "done" : "todo");
        steps.push(std::move(s));
    }
    {   // B5 : appareils de jeu à distance (Switch, Mac) : leur association se refait depuis PS5 Center, jamais d'ici
        Json s = Json::object();
        s.set("id", "devices");
        s.set("same_console", plan["same_console"].as_bool());
        s.set("state", "info");
        steps.push(std::move(s));
    }
    {   // B5 : sauvegarde Sony récente (étape « sony » de Commencer) : un conseil, jamais une alerte
        std::int64_t sony_at = 0;
        {
            std::lock_guard<std::mutex> l(sony_mu_);
            sony_state_load_locked();
            for (const auto& c : sony_state_["confirmed"].items()) sony_at = std::max(sony_at, c["at"].as_int());
        }
        Json s = Json::object();
        s.set("id", "sony");
        s.set("at", sony_at);
        s.set("state", sony_at && now_unix() - sony_at < 90 * 86400 ? "done" : "info");
        steps.push(std::move(s));
    }
    Json out = Json::object();
    out.set("steps", std::move(steps));
    out.set("console", m["console"]);
    return out;
}

Json Engine::full_todo_usb(const std::string& place_id, const std::string& bundle, const std::string& usb_place, std::string& error) {
    Json m;
    if (!full_manifest(place_id, bundle, m, error)) return Json::object();
    Place usb;
    if (!resolve_place(usb_place, usb, error)) return Json::object();
    if (usb.type != Place::Type::usb) { error = "choisissez une clé USB"; return Json::object(); }
    std::string path;
    auto st = version_store(place_id, bundle, path, error);
    if (!st) return Json::object();
    char stamp[32];
    const std::time_t t = static_cast<std::time_t>(now_unix());
    std::tm tmv{};
    ::localtime_r(&t, &tmv);
    std::strftime(stamp, sizeof stamp, "%Y%m%d-%H%M%S", &tmv);
    int copied = 0, failed = 0;
    Json aside = Json::array();
    std::set<std::string> moved;  // dossiers de tête déjà mis de côté (une seule fois)
    std::vector<char> buf(1u << 20);
    for (const auto& f : m["files"].items()) {
        if (full::restore_rule(f) != 2) continue;
        const std::string rest = usb_rest(f["source"].as_string());
        if (rest.empty() || rest.find("..") != std::string::npos) continue;
        const std::string top = rest.substr(0, rest.find('/'));
        const std::string top_path = fs::join(usb.mount, top);
        if (!moved.count(top)) {  // ce qui est déjà sur la clé : renommé, jamais effacé
            moved.insert(top);
            if (fs::exists(fs::host(top_path))) {
                const std::string to = top_path + ".avant-" + stamp;
                if (::rename(fs::host(top_path).c_str(), fs::host(to).c_str()) != 0) { error = msgf("impossible de mettre de côté %s", top_path); return Json::object(); }
                aside.push(to);
            }
        }
        if (copy_verified(*st, path, f, fs::join(usb.mount, rest), buf, true)) ++copied;
        else ++failed;
    }
    log("full todo usb %s copied=%d failed=%d aside=%zu", usb.mount.c_str(), copied, failed, aside.size());
    Json out = Json::object();
    out.set("copied", copied);
    out.set("failed", failed);
    out.set("set_aside", std::move(aside));
    out.set("usb", usb.label);
    return out;
}

// ---- B8 : trophées (docs/ETUDE-B8-trophees-29-11.md) ----------------------------------------------------------------
// Définitions : /user/trophy2/nobackup/conf/<NPWR…>/TROPHY.UCP (ajout seulement) ; progression d'un profil :
// /user/home/<uid>/trophy2/nobackup/data/<NPWR…>/TRPTITLE.DAT. Profil d'origine (dans l'archive) et profil cible (ici)
// choisis ; jamais d'une PS5 vers l'autre ; jamais par-dessus une progression plus avancée ; copie d'avant pour revenir.
int trophies_earned_count(const std::string& d);
namespace {
constexpr const char* kTrophyConf = "/user/trophy2/nobackup/conf/";
bool trophy_set_name(const std::string& n) {
    return n.size() == 12 && n.rfind("NPWR", 0) == 0 && n[9] == '_' && n.find_first_not_of("0123456789", 4) == 9;
}
std::string trophy_dat(const std::string& uid, const std::string& set) { return "/user/home/" + uid + "/trophy2/nobackup/data/" + set + "/TRPTITLE.DAT"; }
bool read_stored(store::Store& st, const std::string& path, const Json& f, std::string& out) {
    const std::string stored = f["stored"].as_string().empty() ? fs::join("data", f["path"].as_string()) : f["stored"].as_string();
    std::string err;
    auto r = st.open(fs::join(path, stored), err);
    if (!r) return false;
    std::vector<char> buf(1u << 16);
    while (true) {
        const long n = r->read(buf.data(), buf.size());
        if (n < 0) return false;
        if (n == 0) break;
        out.append(buf.data(), static_cast<std::size_t>(n));
        if (out.size() > (8u << 20)) return false;
    }
    return f["sha256"].as_string().empty() || sha256_hex(out) == f["sha256"].as_string();
}
}  // namespace

Json Engine::full_trophies(const std::string& place_id, const std::string& bundle, const std::string& from_uid, const std::string& to_uid, std::string& error) {
    Json m;
    if (!full_manifest(place_id, bundle, m, error)) return Json::object();
    std::string e2;
    const Json plan = full_restore_plan(place_id, bundle, e2);
    // Ce que l'archive a : par profil, ses listes ; les définitions communes.
    std::map<std::string, std::map<std::string, Json>> dats;  // uid → liste → fichier du manifeste
    std::map<std::string, Json> confs;
    for (const auto& f : m["files"].items()) {
        const std::string src = f["source"].as_string();
        if (src.rfind(kTrophyConf, 0) == 0) {
            const std::string rest = src.substr(std::strlen(kTrophyConf)), set = rest.substr(0, rest.find('/'));
            if (trophy_set_name(set) && rest == set + "/TROPHY.UCP") confs[set] = f;
            continue;
        }
        if (src.rfind("/user/home/", 0) != 0) continue;
        const std::string rest = src.substr(11), uid = rest.substr(0, rest.find('/'));
        const std::string pre = uid + "/trophy2/nobackup/data/";
        if (rest.rfind(pre, 0) != 0) continue;
        const std::string set = rest.substr(pre.size(), rest.find('/', pre.size()) == std::string::npos ? std::string::npos : rest.find('/', pre.size()) - pre.size());
        if (trophy_set_name(set) && rest == pre + set + "/TRPTITLE.DAT") dats[uid][set] = f;
    }
    Json out = Json::object();
    out.set("same_console", from_here(m));
    out.set("created", m["created"]);
    out.set("has_conf", !confs.empty());
    const bool ready = fs::exists(fs::host(kTrophyConf));
    out.set("console_ready", ready);  // la console a-t-elle déjà créé ses dossiers de trophées ?
    Json from_list = Json::array(), to_list = Json::array();
    std::string from = from_uid, to = to_uid;
    for (const auto& p : plan["profiles"].items()) {
        Json j = Json::object();
        j.set("uid", p["uid"]); j.set("name", p["name"]);
        j.set("sets", static_cast<std::int64_t>(dats[p["uid"].as_string()].size()));
        if (from.empty() && !dats[p["uid"].as_string()].empty()) from = p["uid"].as_string();
        from_list.push(std::move(j));
    }
    for (const auto& l : plan["local_profiles"].items()) to_list.push(l);
    if (to.empty())
        for (const auto& p : plan["profiles"].items()) if (p["uid"].as_string() == from) to = p["suggest"].as_string();
    bool to_ok = false;
    for (const auto& l : plan["local_profiles"].items()) to_ok = to_ok || l["uid"].as_string() == to;
    if (!to_ok) to.clear();
    {   // trophées d'une autre PS5 (29/11, demandé) : seulement vers un profil qui a le MÊME identifiant de compte
        std::string fname, arc_id, here_id;
        for (const auto& p : plan["profiles"].items()) if (p["uid"].as_string() == from) fname = p["name"].as_string();
        for (const auto& a : plan["activations"].items()) if (a["name"].as_string() == fname && !a["ambiguous"].as_bool()) arc_id = a["archive_id"].as_string();
        const Json slots = accounts::registry_slots();
        for (const auto& h : slots.items()) if (h["user_id"].as_string() == to) here_id = h["account_id"].as_string();
        out.set("same_account", !arc_id.empty() && arc_id == here_id);
    }
    out.set("from_profiles", std::move(from_list));
    out.set("to_profiles", std::move(to_list));
    out.set("from", from);
    out.set("to", to);
    Json sets = Json::array();
    std::string path, serr;
    auto st = dats.count(from) ? version_store(place_id, bundle, path, serr) : nullptr;
    for (const auto& [set, f] : dats[from]) {
        Json j = Json::object();
        j.set("id", set);
        j.set("conf_archive", confs.count(set) > 0);
        j.set("conf_here", fs::exists(fs::host(std::string(kTrophyConf) + set + "/TROPHY.UCP")));
        std::string a;
        const int ea = st && read_stored(*st, path, f, a) ? trophies_earned_count(a) : -1;
        j.set("earned_archive", ea);
        std::string h;
        const bool here = !to.empty() && fs::read(fs::host(trophy_dat(to, set)), h, 8u << 20);
        const int eh = here ? trophies_earned_count(h) : -1;
        j.set("present_here", here);
        j.set("earned_here", eh);
        std::string state;
        if (ea < 0) state = "bad";                                  // abîmé ou illisible dans l'archive : écarté
        else if (here && sha256_hex(h) == f["sha256"].as_string()) state = "same";
        else if (!here) state = "missing";                          // à remettre
        else if (eh >= 0 && ea > eh) state = "ahead";               // l'archive est plus avancée : à proposer
        else state = "keep";                                         // la console est au moins aussi avancée : jamais touché
        j.set("state", state);
        sets.push(std::move(j));
    }
    out.set("sets", std::move(sets));
    return out;
}

Json Engine::full_trophies_restore(const std::string& place_id, const std::string& bundle, const std::string& from_uid, const std::string& to_uid, const Json& want, std::string& error) {
    std::string e2;
    const Json p = full_trophies(place_id, bundle, from_uid, to_uid, error);
    if (!error.empty()) return Json::object();
    if (!p["same_console"].as_bool() && !p["same_account"].as_bool()) { error = "autre PS5 et autre compte : ces trophées ne vont pas sur ce profil"; return Json::object(); }
    if (!p["console_ready"].as_bool()) { error = "la console n'a pas encore créé ses dossiers de trophées : lancez d'abord un jeu une fois"; return Json::object(); }
    if (p["to"].as_string().empty() || p["to"].as_string() != to_uid || p["from"].as_string() != from_uid) { error = "profil inconnu"; return Json::object(); }
    if (foreground_app()["game"].as_bool()) { error = "fermez le jeu d'abord"; return Json::object(); }
    std::set<std::string> chosen;
    for (const auto& w : want.items()) chosen.insert(w.as_string());
    Json m;
    if (!full_manifest(place_id, bundle, m, error)) return Json::object();
    std::string path;
    auto st = version_store(place_id, bundle, path, error);
    if (!st) return Json::object();
    std::map<std::string, Json> files;
    for (const auto& f : m["files"].items()) files[f["source"].as_string()] = f;
    char stamp[32];
    const std::time_t t = static_cast<std::time_t>(now_unix());
    std::tm tmv{};
    ::localtime_r(&t, &tmv);
    std::strftime(stamp, sizeof stamp, "%Y%m%d-%H%M%S", &tmv);
    const std::string jdir = fs::join(fs::join(dir_, "trophees-avant"), stamp);
    if (!fs::mkdirs(fs::host(jdir))) { error = "copie d'avant impossible"; return Json::object(); }
    Json journal = Json::object(), added = Json::array(), saved = Json::array(), report = Json::array();
    std::vector<char> buf(1u << 20);
    auto save_journal = [&] {
        journal.set("added", added); journal.set("saved", saved); journal.set("to", to_uid); journal.set("at", now_unix());
        fs::write_atomic(fs::host(fs::join(jdir, "journal.json")), journal.dump());
    };
    for (const auto& s : p["sets"].items()) {
        const std::string set = s["id"].as_string(), state = s["state"].as_string();
        if (!chosen.count(set)) continue;
        Json r = Json::object();
        r.set("id", set);
        if (state != "missing" && state != "ahead") { r.set("result", state == "same" ? "same" : "skipped"); report.push(std::move(r)); continue; }
        const std::string dst = trophy_dat(to_uid, set), src = trophy_dat(from_uid, set);
        if (!files.count(src)) { r.set("result", "skipped"); report.push(std::move(r)); continue; }
        bool ok = true;
        const std::string conf_dst = std::string(kTrophyConf) + set + "/TROPHY.UCP";
        const bool conf_add = !fs::exists(fs::host(conf_dst)) && files.count(conf_dst);
        if (conf_add) {  // définitions : ajout seulement
            ok = copy_verified(*st, path, files[conf_dst], conf_dst, buf, false);
            if (ok) { added.push(conf_dst); save_journal(); }
        }
        if (ok && fs::exists(fs::host(dst))) {  // la progression d'ici est copiée avant d'être remplacée
            const std::string keep = fs::join(jdir, set + ".TRPTITLE.DAT");
            std::string d;
            ok = fs::read(fs::host(dst), d, 8u << 20) && fs::write_atomic(fs::host(keep), d);
            if (ok) { Json x = Json::object(); x.set("path", dst); x.set("copy", keep); x.set("sha256", sha256_hex(d)); saved.push(std::move(x)); save_journal(); }
        }
        const bool was_here = fs::exists(fs::host(dst));
        if (ok) ok = copy_verified(*st, path, files[src], dst, buf, true);
        if (ok && !was_here) { added.push(dst); save_journal(); }
        std::string back;
        const int n = ok && fs::read(fs::host(dst), back, 8u << 20) ? trophies_earned_count(back) : -1;
        ok = ok && n == s["earned_archive"].as_int();  // relu par notre lecteur : le même nombre que dans l'archive
        r.set("result", ok ? "restored" : "failed");
        r.set("earned", n);
        report.push(std::move(r));
        if (!ok) break;  // on s'arrête là : retour arrière proposé (ou fait plus bas)
    }
    save_journal();
    bool failed = false;
    for (const auto& r : report.items()) failed = failed || r["result"].as_string() == "failed";
    Json out = Json::object();
    out.set("sets", std::move(report));
    out.set("journal", std::string(stamp));
    if (failed) {  // automatique : une relecture fausse remet tout comme avant
        std::string ue;
        full_trophies_undo(stamp, ue);
        out.set("undone", ue.empty());
    }
    log("trophées : remise %s → %s, journal %s%s", from_uid.c_str(), to_uid.c_str(), stamp, failed ? " (échec, retour arrière)" : "");
    return out;
}

Json Engine::full_trophies_undo(const std::string& stamp, std::string& error) {
    if (stamp.empty() || stamp.find_first_not_of("0123456789-") != std::string::npos) { error = "journal inconnu"; return Json::object(); }
    const std::string jdir = fs::join(fs::join(dir_, "trophees-avant"), stamp);
    std::string raw;
    Json j;
    if (!fs::read(fs::host(fs::join(jdir, "journal.json")), raw, 1u << 20) || !Json::parse(raw, j)) { error = "journal inconnu"; return Json::object(); }
    int removed = 0, put_back = 0, bad = 0;
    for (const auto& a : j["added"].items()) {  // seulement nos fichiers, sous les dossiers de trophées
        const std::string ap = a.as_string();
        if (ap.find("/trophy2/nobackup/") == std::string::npos || ap.find("..") != std::string::npos) continue;
        if (::unlink(fs::host(ap).c_str()) == 0) ++removed;
    }
    for (const auto& x : j["saved"].items()) {
        std::string d;
        const std::string dst = x["path"].as_string();
        if (dst.find("/trophy2/nobackup/data/") == std::string::npos || dst.find("..") != std::string::npos) continue;
        if (fs::read(fs::host(x["copy"].as_string()), d, 8u << 20) && sha256_hex(d) == x["sha256"].as_string() && fs::write_atomic(fs::host(dst), d)) ++put_back;
        else ++bad;
    }
    log("trophées : retour arrière %s (%d retirés, %d remis, %d en échec)", stamp.c_str(), removed, put_back, bad);
    Json out = Json::object();
    out.set("removed", removed);
    out.set("put_back", put_back);
    out.set("failed", bad);
    return out;
}

// Système (expert) › Licences des jeux : celles qui manquent ici (full::license_rule), copiées et relues ; jamais une
// licence déjà là, jamais une licence PSN d'une autre PS5.
Json Engine::full_licenses(const std::string& place_id, const std::string& bundle, std::string& error) {
    Json m;
    if (!full_manifest(place_id, bundle, m, error)) return Json::object();
    const bool same = from_here(m);
    std::string path;
    auto st = version_store(place_id, bundle, path, error);
    if (!st) return Json::object();
    int added = 0, failed = 0, here = 0, skipped = 0;
    Json names = Json::array();
    std::vector<char> buf(64u << 10);
    for (const auto& f : m["files"].items()) {
        const int rule = full::license_rule(f, same);
        if (rule == 1) ++here;
        if (rule == 3) ++skipped;
        if (rule != 2) continue;
        if (copy_verified(*st, path, f, f["source"].as_string(), buf, false)) { ++added; names.push(std::string(fs::basename(f["source"].as_string()))); }
        else ++failed;
    }
    log("full licenses added=%d failed=%d here=%d skipped=%d", added, failed, here, skipped);
    Json out = Json::object();
    out.set("added", added);
    out.set("failed", failed);
    out.set("here", here);
    out.set("skipped", skipped);
    out.set("files", std::move(names));
    return out;
}

bool Engine::full_peer_place(const std::string& on, const std::string& place_id, std::string& out, std::string& error) {
    if (!link_) { error = "liaison indisponible"; return false; }
    if (place_id.rfind("peer:", 0) == 0) { error = "cette archive est sur une autre PS5 : restaurez depuis elle"; return false; }
    if (place_id.rfind("remote:", 0) == 0) {
        store::Remote r;
        if (!remotes_->find(place_id, r)) { error = "appareil inconnu"; return false; }
        Json want = Json::object();
        want.set("type", r.type);
        want.set("host", r.ftp.host);
        want.set("bucket", r.ftp.bucket);
        want.set("root", r.ftp.root);
        Json o;
        if (!link_->call(on, "POST", "/api/v2/fullbackup/match-remote", want, o, error)) return false;
        out = o["place"].as_string();
        if (out.empty()) { error = msgf("« %s » n'est pas enregistré sur l'autre PS5 : ajoutez-le sur elle, ou copiez l'archive sur un disque de cette PS5", r.name); return false; }
        return true;
    }
    Place place;
    if (!resolve_place(place_id, place, error)) return false;
    out = "peer:" + link_id_ + ":" + place.id;
    return true;
}

std::string Engine::full_match_remote(const Json& want) {
    return remotes_->find_folder(want["type"].as_string(), want["host"].as_string(), want["bucket"].as_string(), want["root"].as_string());
}

bool Engine::full_on_peer(const std::string& on, const std::string& method, const std::string& path, Json body, Json& out, std::string& error) {
    std::string place;
    if (!full_peer_place(on, body["place"].as_string(), place, error)) return false;
    body.set("place", place);
    auto qenc = [](const std::string& v) {
        std::string o;
        for (unsigned char ch : v) {
            if (std::isalnum(ch) || ch == '-' || ch == '_' || ch == '.' || ch == '~') o += static_cast<char>(ch);
            else { char h[4]; std::snprintf(h, sizeof h, "%%%02X", ch); o += h; }
        }
        return o;
    };
    std::string p = path;
    if (method == "GET") {
        p += "?place=" + qenc(place) + "&bundle=" + qenc(body["bundle"].as_string());
        if (!body["cat"].as_string().empty()) p += "&cat=" + qenc(body["cat"].as_string());
    }
    if (!link_->call(on, method, p, body, out, error, 120)) {
        if (error.find("404") != std::string::npos || error == "introuvable") error = "l'autre PS5 doit d'abord être mise à jour";
        return false;
    }
    if (method == "POST" && path == "/api/v2/tasks") {  // suivi depuis ici : ses tâches de cette archive
        std::string name = on;
        const Json peers = link_->peers();
        for (const auto& x : peers.items()) if (x["instance"].as_string() == on && !x["name"].as_string().empty()) name = x["name"].as_string();
        Json f = Json::object();
        f.set("on", on);
        f.set("name", name);
        f.set("place", place);
        f.set("first", out["id"]);
        std::lock_guard<std::mutex> l(fpr_mu_);
        fpr_ = std::move(f);
    }
    log("full on-peer %s %s %s", on.c_str(), method.c_str(), path.c_str());
    return true;
}

Json Engine::full_peer_restore(bool cancel) {
    Json f;
    { std::lock_guard<std::mutex> l(fpr_mu_); f = fpr_; }
    Json out = Json::object();
    if (f["on"].as_string().empty() || !link_) return out;
    out.set("on", f["on"]);
    out.set("name", f["name"]);
    Json tl;
    std::string err;
    if (!link_->call(f["on"].as_string(), "GET", "/api/v2/tasks", Json(), tl, err, 10)) { out.set("error", err); return out; }
    std::int64_t since = -1;
    for (const auto& t : tl["tasks"].items()) if (t["id"].as_string() == f["first"].as_string()) since = t["created"].as_int();
    Json list = Json::array();
    int active = 0;
    for (const auto& t : tl["tasks"].items()) {
        const std::string ty = t["type"].as_string(), st = t["state"].as_string();
        if ((ty != "restore" && ty != "restore_save") || t["from_place"].as_string() != f["place"].as_string() || since < 0 || t["created"].as_int() < since) continue;
        const bool live = st == "queued" || st == "running" || st == "paused";
        if (live) ++active;
        if (cancel && live) { Json o; std::string e2; link_->call(f["on"].as_string(), "POST", "/api/v2/tasks/" + t["id"].as_string() + "/cancel", Json::object(), o, e2, 10); }
        Json j = Json::object();
        for (const char* k : {"id", "type", "title", "state", "error", "progress"}) j.set(k, t[k]);
        list.push(std::move(j));
    }
    out.set("tasks", std::move(list));
    out.set("active", active);
    return out;
}

bool Engine::backup_item(Item item, const std::vector<Part>& parts, const std::string& place_id,
                         std::string& task_id, std::string& error, const std::string& account, int keep) {
    if (!account.empty()) {
        std::vector<Component> kept;
        for (auto& c : item.components)
            if (c.part != Part::save || !c.meta.is_object() || c.meta["user_id"].as_string().empty() || c.meta["user_id"].as_string() == account) kept.push_back(std::move(c));
        item.components = std::move(kept);
    }
    {   // une autre PS5 jumelée : « peer:<instance>:<disque chez elle> »
        std::string inst, pl;
        if (store::parse_peer_id(place_id, inst, pl)) {
            if (!link_) { error = "liaison indisponible"; return false; }
            auto st = store::peer(*link_, inst, pl, "PS5");
            if (!st->mkdirs("/")) { error = "l'autre PS5 ne répond pas ou refuse ce disque"; return false; }
            backup::Request req;
            req.item = item;
            req.parts = parts;
            req.folder = "/";
            req.disk_id = place_id;
            req.remote_id = place_id;
            req.keep = keep;
            req.origin = task_origin(); stamp_console(req); task_id = queue_->add_backup(req);
            return true;
        }
    }
    if (place_id.rfind("remote:", 0) == 0) {  // appareil réseau : connexion vérifiée tout de suite
        store::Remote r;
        if (!remotes_->find(place_id, r)) { error = "appareil inconnu"; return false; }
        if (r.read_only()) { error = msgf("« %s » est un partage en lecture seule", r.name); return false; }
        auto st = remotes_->open(place_id, error);
        if (!st) return false;
        if (!st->mkdirs(r.folder())) { error = msgf("dossier impossible à créer sur %s", r.name); return false; }
        backup::Request req;
        req.item = item;
        req.parts = parts;
        req.folder = r.folder();
        req.disk_id = r.id;
        req.remote_id = r.id;
        req.keep = keep;
        // Rangement par plateforme : seulement pour une sauvegarde (save) d'un jeu PS5 / PS4.
        const bool saves_only = !parts.empty() && std::all_of(parts.begin(), parts.end(), [](Part p) { return p == Part::save; });
        if (r.ftp.layout == "platform" && saves_only && (item.kind == Kind::game_ps5 || item.kind == Kind::game_ps4) && !item.title_id.empty()) {
            req.flat = true;
            const std::string date = iso_time(now_unix()).substr(0, 10);
            std::string name = backup::platform_bundle(item, date);
            fs::Entry e;
            for (int n = 2; st->stat(fs::join(fs::join(req.folder, name), "_pbc/complete"), e) || st->stat(fs::join(req.folder, name), e); ++n)
                name = backup::platform_bundle(item, date + " (" + std::to_string(n) + ")");  // déjà une sauvegarde ce jour-là
            req.bundle_name = name;
        }
        req.origin = task_origin(); stamp_console(req); task_id = queue_->add_backup(req);
        return true;
    }
    Place place;
    if (!resolve_place(place_id, place, error)) return false;
    if (!places::ensure_marker(place)) { error = "disque en lecture seule ?"; return false; }
    // Place disponible : on refuse d'emblée une sauvegarde qui ne tiendrait pas (marge de 1 %).
    std::uint64_t need = 0;
    for (const auto& c : item.components)
        if (parts.empty() || std::find(parts.begin(), parts.end(), c.part) != parts.end()) need += c.bytes;
    fs::Space space;
    if (fs::space(fs::host(place.mount), space) && need + need / 100 > space.free) {
        error = msgf("place insuffisante sur %s : il faut %d Mo, %d Mo libres", place.label, static_cast<long long>(need / 1000000),
                     static_cast<long long>(space.free / 1000000));
        return false;
    }
    std::string folder;
    if (!places::backup_folder(place, settings().custom_folder, folder)) { error = "dossier de sauvegarde impossible à créer"; return false; }
    {
        MuGuard l(mu_, __FILE__, __LINE__);  // le témoin a pu changer l'identifiant du disque
        for (auto& p : places_) if (p.mount == place.mount) p.id = place.id;
    }
    backup::Request req;
    req.item = item;
    req.parts = parts;
    req.folder = folder;
    req.disk_id = place.id;
    req.keep = keep;
    req.origin = task_origin(); stamp_console(req); task_id = queue_->add_backup(req);
    return true;
}
// Dossier « PBC Backup » d'un appareil réseau : sa racine, ou la racine elle-même si on a choisi « PBC Backup »
// (cas de Google Drive, réglé directement sur « /PBC Backup ») — jamais « PBC Backup/PBC Backup ».
static std::string pbc_dir(std::string root) {
    if (root.size() > 1 && root.back() == '/') root.pop_back();
    return fs::basename(root) == "PBC Backup" ? root : fs::join(root, "PBC Backup");
}


bool Engine::restore(const std::string& place_id, const std::string& bundle_name, const std::vector<Part>& parts,
                     const std::string& target, std::string& task_id, std::string& error, bool overwrite, bool local_reviewed) {
    const bool restores_saves = parts.empty() || std::find(parts.begin(), parts.end(), Part::save) != parts.end();
    std::unique_lock<std::recursive_mutex> legacy;
    if (restores_saves && !local_reviewed) {
        legacy = std::unique_lock<std::recursive_mutex>(legacy_sync_mu_);
        if (!legacy_save_sync_allowed()) { error = "native save sync owns save transfers; use Sync before playing"; return false; }
    }
    if (place_id.rfind("remote:", 0) == 0) {
        store::Remote r;
        if (!remotes_->find(place_id, r)) { error = "appareil inconnu"; return false; }
        // Le nom est un chemin relatif à la racine de l'appareil (« PS5 backup/[PS5] …/saves/<date> » ou
        // « PBC Backup/<nom>.pbck »). Ancien format (nom seul) : dans le dossier « PBC Backup ».
        if (bundle_name.empty() || bundle_name.find("..") != std::string::npos) { error = "sauvegarde invalide"; return false; }
        std::string root = r.ftp.root.empty() ? "/" : r.ftp.root;
        if (root.size() > 1 && root.back() == '/') root.pop_back();
        backup::RestoreRequest req;
        req.bundle = bundle_name.find('/') == std::string::npos ? fs::join(pbc_dir(root), bundle_name) : fs::join(root, bundle_name);
        req.parts = parts;
        req.target = target;
        req.overwrite = overwrite;
        req.legacy_manual_reviewed = local_reviewed;
        req.remote_id = r.id;
        task_id = queue_->add_restore(req, bundle_name);
        return true;
    }
    Place place;
    if (!resolve_place(place_id, place, error)) return false;
    if (bundle_name.empty() || bundle_name.find("..") != std::string::npos) { error = "sauvegarde invalide"; return false; }
    std::string folder;
    if (!places::backup_folder(place, settings().custom_folder, folder)) { error = "dossier introuvable"; return false; }
    backup::RestoreRequest req;
    req.bundle = fs::join(folder, bundle_name);
    req.parts = parts;
    req.target = target;
    req.overwrite = overwrite;  // remise à l'emplacement d'origine : écrase seulement sur demande explicite
    req.legacy_manual_reviewed = local_reviewed;
    std::string text;
    Json m;
    std::string title = bundle_name;
    if (fs::read(fs::host(fs::join(req.bundle, "manifest.json")), text) && Json::parse(text, m)) { title = m["item"]["title"].as_string(); req.item_key = m["item"]["key"].as_string(); }
    task_id = queue_->add_restore(req, title);
    return true;
}

bool Engine::restore_save(const std::string& place_id, const std::string& bundle_name, const std::string& user_id, const std::string& title_id,
                          bool allow_resign, std::string& task_id, std::string& error, bool check_only, const std::string& source_user_id, bool local_reviewed) {
    std::unique_lock<std::recursive_mutex> legacy;
    if (!check_only && !local_reviewed) {
        legacy = std::unique_lock<std::recursive_mutex>(legacy_sync_mu_);
        if (!legacy_save_sync_allowed()) { error = "native save sync owns save transfers; use Sync before playing"; return false; }
    }
    if (user_id.size() != 8 || user_id.find_first_not_of("0123456789abcdefABCDEF") != std::string::npos) { error = "compte invalide"; return false; }
    if (place_id.rfind("remote:", 0) == 0) {  // directement depuis le NAS : les images sont téléchargées par la tâche
        store::Remote rm;
        if (!remotes_->find(place_id, rm)) { error = "appareil inconnu"; return false; }
        if (bundle_name.empty() || bundle_name.find("..") != std::string::npos) { error = "sauvegarde invalide"; return false; }
        if (title_id.empty()) { error = "jeu inconnu pour cette sauvegarde"; return false; }
        std::string root = rm.ftp.root.empty() ? "/" : rm.ftp.root;
        if (root.size() > 1 && root.back() == '/') root.pop_back();
        Json r = Json::object();
        r.set("remote", place_id);
        r.set("bundle", bundle_name.find('/') == std::string::npos ? fs::join(pbc_dir(root), bundle_name) : fs::join(root, bundle_name));
        r.set("user_id", user_id);
        r.set("source_user_id", source_user_id);
        r.set("title_id", title_id);
        r.set("allow_resign", allow_resign);
        r.set("state_dir", dir_);
        r.set("check_only", check_only);
        if (local_reviewed) r.set("legacy_manual_reviewed", true);
        std::string title = title_id, item_key = "title:" + title_id;
        {
            MuGuard l(mu_, __FILE__, __LINE__);
            for (const auto& it : items_) if (it.title_id == title_id) { title = it.title; item_key = it.key; break; }
        }
        r.set("item_key", item_key);
        task_id = queue_->add_restore_save(r, std::string(check_only ? "Vérifier · " : "Restaurer · ") + title + " (" + rm.name + ")");
        return true;
    }
    Place place;
    if (!resolve_place(place_id, place, error)) return false;
    if (bundle_name.empty() || bundle_name.find("..") != std::string::npos) { error = "sauvegarde invalide"; return false; }
    std::string folder;
    if (!places::backup_folder(place, settings().custom_folder, folder)) { error = "dossier introuvable"; return false; }
    const std::string bundle = fs::join(folder, bundle_name);
    std::string text;
    Json m;
    Json r = Json::object();
    if (!fs::read(fs::host(fs::join(bundle, "manifest.json")), text) || !Json::parse(text, m)) {
        // Dossier daté par plateforme (ancienne sauvegarde, images seules) : restauration image par image.
        if (title_id.empty()) { error = "sauvegarde illisible"; return false; }
        r.set("images_dir", bundle);
        m = Json::object();
        Json item = Json::object();
        const std::string n = titles::name(title_id);
        item.set("title", n.empty() ? title_id : n);
        item.set("key", std::string(title_id.rfind("CUSA", 0) == 0 ? "tid:ps4:" : "tid:ps5:") + title_id);
        m.set("item", item);
    }
    r.set("bundle", bundle);
    r.set("place", place_id);
    r.set("user_id", user_id);
    r.set("source_user_id", source_user_id);
    r.set("title_id", title_id);
    r.set("allow_resign", allow_resign);
    r.set("state_dir", dir_);
    r.set("check_only", check_only);
    if (local_reviewed) r.set("legacy_manual_reviewed", true);
    r.set("item_key", m["item"]["key"].as_string());
    task_id = queue_->add_restore_save(r, std::string(check_only ? "Vérifier · " : "Restaurer · ") + m["item"]["title"].as_string());
    return true;
}

bool Engine::inspect_save(const Json& body, std::string& task_id, std::string& error) {
    const std::string title_id = body["title_id"].as_string(), user_id = body["user_id"].as_string();
    if (title_id.empty() || title_id.find_first_of("/.") != std::string::npos) { error = "jeu inconnu"; return false; }
    if (!user_id.empty() && (user_id.size() != 8 || user_id.find_first_not_of("0123456789abcdefABCDEF") != std::string::npos)) { error = "compte invalide"; return false; }
    if (!body["sources"].is_array() || !body["sources"].size()) { error = "aucune version à comparer"; return false; }
    Json sources = Json::array();
    for (const auto& s : body["sources"].items()) {
        Json o = Json::object();
        if (!s["source_user_id"].as_string().empty()) {
            if (!sync_profiles::valid_user(s["source_user_id"].as_string())) { error = "invalid source profile"; return false; }
            o.set("source_user_id", s["source_user_id"]);
        }
        const std::string place_id = s["place"].as_string(), bundle = s["bundle"].as_string();
        if (s["kind"].as_string() == "console") {
            if (user_id.empty()) { error = "compte manquant pour la sauvegarde de la console"; return false; }
            o.set("kind", "console");
        } else if (bundle.empty() || bundle.find("..") != std::string::npos) { error = "sauvegarde invalide"; return false; }
        else if (place_id.rfind("remote:", 0) == 0) {  // NAS : chemin relatif à la racine (ancien format : nom seul dans « PBC Backup »)
            store::Remote rm;
            if (!remotes_->find(place_id, rm)) { error = "appareil inconnu"; return false; }
            std::string root = rm.ftp.root.empty() ? "/" : rm.ftp.root;
            if (root.size() > 1 && root.back() == '/') root.pop_back();
            o.set("kind", "remote");
            o.set("remote", place_id);
            o.set("path", bundle.find('/') == std::string::npos ? fs::join(pbc_dir(root), bundle) : fs::join(root, bundle));
            o.set("label", rm.name + " · " + bundle);
        } else {
            Place place;
            if (!resolve_place(place_id, place, error)) return false;
            std::string folder;
            if (!places::backup_folder(place, settings().custom_folder, folder)) { error = "dossier introuvable"; return false; }
            o.set("kind", "local");
            o.set("path", fs::join(folder, bundle));
            o.set("label", bundle);
        }
        if (!place_id.empty()) o.set("place", place_id);
        if (!bundle.empty()) o.set("bundle", bundle);
        sources.push(o);
    }
    Json r = Json::object();
    r.set("title_id", title_id);
    r.set("user_id", user_id);
    r.set("sources", sources);
    r.set("force", body["force"].as_bool());
    r.set("state_dir", dir_);
    // Diagnostic : noms de fichiers intérieurs à copier dans <état>/diag/<jeu>/ (jamais pour la sauvegarde de la console).
    if (body["extract"].is_array()) {
        for (const auto& sname : body["sources"].items()) if (sname["kind"].as_string() == "console") { error = "extraction : copies de backups seulement"; return false; }
        r.set("extract", body["extract"]);
    }
    std::string title = title_id, item_key = "title:" + title_id;
    {
        MuGuard l(mu_, __FILE__, __LINE__);
        for (const auto& it : items_) if (it.title_id == title_id) { title = it.title; item_key = it.key; break; }
    }
    r.set("item_key", item_key);
    task_id = queue_->add_inspect_save(r, "Comparer · " + title);
    return true;
}

Json Engine::save_inspections(const std::string& title_id, const std::string& user_id) { return saves::cached_inspections(dir_, title_id, user_id); }

// Vue d'ensemble (Partout, Accueil) : jamais d'attente réseau. La dernière liste connue tout de suite ; sans liste ou
// trop vieille (2 min), une relecture part en arrière-plan et l'écran suivant l'aura.
Json Engine::remote_index_cached(const std::string& id) {
    bool refresh = false;
    Json cached;
    bool have = false;
    {
        std::lock_guard<std::mutex> l(remote_index_mu_);
        const auto it = remote_index_.find(id);
        // Appareil injoignable depuis 3 lectures de suite (éteint, pare-feu) : une nouvelle tentative toutes les 30 min
        // seulement, au lieu de toutes les 2 min (le journal et le pare-feu se remplissaient de refus pour rien).
        const auto f = remote_fail_.find(id);
        const std::int64_t every = f != remote_fail_.end() && f->second >= 3 ? 1800 : 120;
        if (it != remote_index_.end()) { cached = it->second.second; have = true; refresh = now_unix() - it->second.first >= every; }
        else refresh = true;
        if (remote_fetching_.count(id)) refresh = false;
    }
    if (refresh) std::thread([this, id] { (void)remote_index(id, true); ++revision_; }).detach();
    return have ? cached : Json::object();
}

Json Engine::remote_index(const std::string& id, bool fresh) {
    // Une seule lecture d'un même appareil à la fois : pendant qu'elle tourne, les autres demandes reçoivent
    // la dernière liste connue (ou attendent la première), au lieu d'ouvrir chacune leur connexion FTP.
    {
        std::unique_lock<std::mutex> l(remote_index_mu_);
        auto it = remote_index_.find(id);
        if (!fresh && it != remote_index_.end() && now_unix() - it->second.first < 120) return it->second.second;
        if (remote_fetching_.count(id)) {
            if (it != remote_index_.end()) return it->second.second;
            remote_index_cv_.wait_for(l, std::chrono::seconds(90), [&] { return !remote_fetching_.count(id); });
            auto again = remote_index_.find(id);
            return again != remote_index_.end() ? again->second.second : Json::object();
        }
        remote_fetching_.insert(id);
    }
    struct Done {  // fin de lecture signalée quoi qu'il arrive
        Engine* e; std::string id;
        ~Done() { { std::lock_guard<std::mutex> l(e->remote_index_mu_); e->remote_fetching_.erase(id); } e->remote_index_cv_.notify_all(); }
    } done{this, id};
    store::Remote r;
    std::string err;
    Json idx = Json::object();
    if (remotes_->find(id, r)) {
        auto st = remotes_->open(id, err);
        // On lit TOUT ce qui est sous le dossier de l'appareil, quel que soit le rangement choisi (qui ne
        // décide que de l'endroit où vont les nouvelles sauvegardes) : dossiers par plateforme
        // (« PS5 backup/… », y compris ceux faits hors de l'app) et dossier « PBC Backup ».
        // Les noms sont relatifs à la racine de l'appareil.
        if (st) {
            std::string root = r.ftp.root.empty() ? "/" : r.ftp.root;
            if (root.size() > 1 && root.back() == '/') root.pop_back();
            // Par plateforme hors de « PBC Backup » (anciennes, pas encore rangées) et dedans.
            idx = backup::scan_platform(*st, root);
            Json all = idx["backups"].is_array() ? idx["backups"] : Json::array();
            std::set<std::string> seen;
            for (const auto& b : all.items()) seen.insert(b["bundle"].as_string());
            const std::string pbc = fs::join(root, "PBC Backup");
            fs::Entry pe;
            if (fs::basename(root) == "PBC Backup" || r.type == "share") {  // dossier de l'appareil = « PBC Backup » lui-même (ou un partage reçu de ce dossier) : son index est là
                const Json own = backup::read_index(*st, root);
                log("remote_index %s: %s → %d sauvegarde(s) dans l'index", id.c_str(), root.c_str(), static_cast<int>(own["backups"].size()));
                for (const auto& b : own["backups"].items())
                    if (seen.insert(b["bundle"].as_string()).second) all.push(b);
            }
            if (st->stat(pbc, pe) && pe.dir) {
                auto add = [&](const Json& list) {
                    for (const auto& b : list.items()) {
                        const std::string name = "PBC Backup/" + b["bundle"].as_string();
                        if (!seen.insert(name).second) continue;
                        Json c = b;
                        c.set("bundle", name);
                        all.push(c);
                    }
                };
                add(backup::scan_platform(*st, pbc)["backups"]);
                add(backup::read_index(*st, pbc)["backups"]);
            }
            idx.set("backups", all);
            idx.set("layout", r.ftp.layout);
            if (r.type != "share" && r.type != "switch") folder_marker(id, *st, root);  // 3.2.65 : le repère du dossier (un NAS par plusieurs accès)
        }
        else idx.set("error", "appareil injoignable : " + err);
    }
    std::lock_guard<std::mutex> l(remote_index_mu_);
    remote_index_[id] = {now_unix(), idx};
    if (idx.has("error")) ++remote_fail_[id]; else remote_fail_.erase(id);
    return idx;
}

// Ranger sous « PBC Backup » les dossiers par plateforme qui sont à la racine de l'appareil
// (« PS5 backup », « Switch backup »…). Renommage sur place (sans copie, réversible) ; si la cible
// existe déjà, on fusionne jeu par jeu puis date par date, sans jamais rien écraser.
Json Engine::adopt_backups(const std::string& id, std::string& error) {
    store::Remote r;
    if (!remotes_->find(id, r)) { error = "appareil inconnu"; return Json(); }
    auto st = remotes_->open(id, error);
    if (!st) return Json();
    std::string root = r.ftp.root.empty() ? "/" : r.ftp.root;
    if (root.size() > 1 && root.back() == '/') root.pop_back();
    std::string pbc = fs::join(root, "PBC Backup");
    if (fs::basename(root) == "PBC Backup") {  // le dossier de l'appareil est déjà « PBC Backup » : on range depuis son parent
        pbc = root;
        root = std::string(fs::dirname(root));
        if (root.empty()) root = "/";
    }
    if (!st->mkdirs(pbc)) { error = msgf("impossible de créer « %s »", pbc); return Json(); }
    unsigned moved = 0, merged = 0, skipped = 0;
    Json log = Json::array();
    auto exists = [&](const std::string& p) { fs::Entry e; return st->stat(p, e); };
    std::function<void(const std::string&, const std::string&, int)> move = [&](const std::string& from, const std::string& to, int depth) {
        if (!exists(to)) {
            if (st->rename(from, to)) { ++moved; log.push(from + " → " + to); }
            else { ++skipped; log.push("refusé : " + from); }
            return;
        }
        if (depth >= 3) { ++skipped; log.push("déjà présent, laissé en place : " + from); return; }  // même date des deux côtés
        std::vector<fs::Entry> kids;
        if (!st->list(from, kids)) { ++skipped; return; }
        for (const auto& k : kids) if (k.dir) move(fs::join(from, k.name), fs::join(to, k.name), depth + 1);
        std::vector<fs::Entry> left;
        if (st->list(from, left) && left.empty()) { st->remove(from); ++merged; }  // dossier vide après fusion
    };
    std::vector<fs::Entry> top;
    if (!st->list(root, top)) { error = msgf("dossier illisible : %s", root); return Json(); }
    for (const auto& d : top) {
        if (!d.dir || d.name == "PBC Backup" || d.name.size() < 8 || d.name.compare(d.name.size() - 7, 7, " backup") != 0) continue;
        move(fs::join(root, d.name), fs::join(pbc, d.name), 0);
    }
    { std::lock_guard<std::mutex> l(remote_index_mu_); remote_index_.erase(id); }
    Json out = Json::object();
    out.set("moved", static_cast<std::uint64_t>(moved));
    out.set("merged", static_cast<std::uint64_t>(merged));
    out.set("skipped", static_cast<std::uint64_t>(skipped));
    out.set("log", log);
    return out;
}

Json Engine::remotes_json() const {
    Json a = Json::array();
    for (const auto& r : remotes_->list()) a.push(r.to_json(false));
    return a;
}

bool Engine::add_remote(const Json& body, std::string& id, std::string& error) {
    store::Remote r;
    r.type = body["type"].as_string().empty() ? "ftp" : body["type"].as_string();
    r.name = body["name"].as_string();
    r.ftp = store::FtpConfig::from_json(body);
    const std::string use = body["use"].as_string();  // « both » (défaut), « backups » ou « sync »
    if (use == "backups" || use == "sync") r.use = use;
    if (r.type == "share") {  // lien de partage collé : {url, name?, days} (0 jour : gardé jusqu'à ce qu'on l'enlève)
        r.ftp = store::FtpConfig();
        r.ftp.password = body["url"].as_string();
        const std::int64_t days = body["days"].as_int(7);
        r.ftp.expires = days > 0 ? now_unix() + std::min<std::int64_t>(days, 365) * 86400 : 0;
    }
    else if (!body["link"].as_string().empty() && !take_link(body, r, error)) return false;  // Google Drive, OneDrive
    if (!remotes_->add(r, id, error)) return false;
    ++revision_;
    return true;
}

bool Engine::update_remote(const std::string& id, const Json& body, std::string& error) {
    if (body["reconnect"].as_bool()) {  // {reconnect, link} : même appareil, même nom, même dossier ; un nouveau jeton seulement
        store::Remote r;
        if (!remotes_->find(id, r)) { error = "appareil inconnu"; return false; }
        const std::string name = r.name;
        if (!take_link(body, r, error)) return false;
        r.name = name;
        if (!remotes_->update(id, r, error)) return false;
        { std::lock_guard<std::mutex> l(remote_index_mu_); remote_index_.erase(id); remote_fail_.erase(id); }
        ++revision_;
        return true;
    }
    store::Remote r;
    r.type = body["type"].as_string();
    r.name = body["name"].as_string();
    r.ftp = store::FtpConfig::from_json(body);
    const std::string use = body["use"].as_string();  // « both » (défaut), « backups » ou « sync »
    if (use == "backups" || use == "sync") r.use = use;
    if (r.type == "share") {  // garder plus longtemps (ou moins) : {days} compté à partir de maintenant
        const std::int64_t days = body["days"].as_int(7);
        r.ftp.expires = days > 0 ? now_unix() + std::min<std::int64_t>(days, 365) * 86400 : 0;
    }
    else if (!body["link"].as_string().empty() && !take_link(body, r, error)) return false;  // compte reconnecté
    if (!remotes_->update(id, r, error)) return false;
    ++revision_;
    return true;
}

bool Engine::test_remote(const std::string& id, std::string& error) {
    store::Remote r;
    if (!remotes_->find(id, r)) { error = "appareil inconnu"; return false; }
    return store::Remotes::test(r, error);
}

Json Engine::switch_saves(const std::string& id, std::string& error) {
    store::Remote r;
    if (!remotes_->find(id, r) || r.type != "switch") { error = "Switch inconnue"; return Json(); }
    auto st = remotes_->open(id, error);
    if (!st) return Json();
    // Jeux Switch connus (ROM d'Eden) : nom simplifié → identifiant.
    std::map<std::string, std::pair<std::string, std::string>> known;
    {
        MuGuard l(mu_, __FILE__, __LINE__);
        for (const auto& it : items_) if (it.platform == "Switch" && !it.title_id.empty()) known[covers::normalize(it.title)] = {it.title_id, it.title};
    }
    std::vector<fs::Entry> games;
    if (!st->list("/JKSV", games)) { error = "dossier /JKSV illisible"; return Json(); }
    Json out = Json::array();
    for (const auto& g : games) {
        if (!g.dir || g.name == "_TRASH_") continue;
        std::vector<fs::Entry> saves;
        if (!st->list("/JKSV/" + g.name, saves)) continue;
        // Dossier nommé par l'identifiant du jeu (JKSV quand il ne connaît pas le nom) : on le prend tel quel.
        const bool by_id = g.name.size() == 16 && g.name.find_first_not_of("0123456789abcdefABCDEF") == std::string::npos;
        auto k = known.find(covers::normalize(g.name));
        std::string tid = by_id ? g.name : k == known.end() ? "" : k->second.first, eden_title = k == known.end() ? "" : k->second.second;
        if (by_id) for (auto& c : tid) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        if (by_id) for (const auto& [n, v] : known) if (v.first == tid) eden_title = v.second;
        Json game = Json::object();
        game.set("game", g.name);
        game.set("title_id", tid);
        game.set("eden_title", eden_title);
        Json list = Json::array();
        for (const auto& s : saves) {
            // « <profil> - AAAA-MM-JJ_HH-MM-SS[.zip] »
            std::string name = s.name;
            const bool zip = name.size() > 4 && name.compare(name.size() - 4, 4, ".zip") == 0;
            if (zip) name.resize(name.size() - 4);
            const auto dash = name.rfind(" - ");
            Json e = Json::object();
            e.set("file", s.name);
            e.set("profile", dash == std::string::npos ? name : name.substr(0, dash));
            e.set("date", dash == std::string::npos ? "" : name.substr(dash + 3));
            e.set("zip", zip);
            e.set("bytes", s.size);
            e.set("device", dash != std::string::npos && name.substr(0, dash) == "Device");
            list.push(e);
        }
        game.set("saves", list);
        out.push(game);
    }
    return out;
}

namespace {
const std::vector<std::string> eden_roots = {"/data/prosperoeden", "/data/eden"};
}

Json Engine::eden_profiles_json() const {
    Json a = Json::array();
    for (const auto& p : saves::eden_profiles(eden_roots)) {
        Json j = Json::object();
        j.set("eden", p.root == "/data/prosperoeden" ? "ProsperoEden" : "ProsperoEden (/data/eden)");
        j.set("root", p.root);
        j.set("profile", p.folder);
        j.set("name", p.name);
        a.push(j);
    }
    return a;
}

bool Engine::import_switch(const Json& body, std::string& task_id, std::string& error) {
    store::Remote r;
    if (!remotes_->find(body["remote"].as_string(), r) || r.type != "switch") { error = "Switch inconnue"; return false; }
    const std::string root = body["eden_root"].as_string();
    bool known = false;
    for (const auto& p : saves::eden_profiles(eden_roots)) if (p.root == root && p.folder == body["profile"].as_string()) known = true;
    if (!known) { error = "profil Eden inconnu"; return false; }
    Json req = Json::object();
    for (const char* k : {"remote", "game", "file", "title_id", "eden_root", "profile"}) req.set(k, body[k]);
    req.set("check_only", body["check_only"].as_bool());
    req.set("force_older", body["force_older"].as_bool());
    req.set("state_dir", dir_);
    Json apps = Json::array();
    for (const char* a : {"PPSA99008", "PPSA99186"}) apps.push(a);  // ProsperoEden et son interface Switch
    {
        MuGuard l(mu_, __FILE__, __LINE__);
        for (const auto& it : items_) if (it.kind == Kind::app && it.title.find("Eden") != std::string::npos) apps.push(it.title_id);
    }
    req.set("eden_apps", apps);
    task_id = queue_->add_import_switch(req, std::string(body["check_only"].as_bool() ? "Vérifier · " : "Importer · ") + body["game"].as_string());
    return true;
}

bool Engine::export_switch(const Json& body, std::string& task_id, std::string& error) {
    store::Remote r;
    if (!remotes_->find(body["remote"].as_string(), r) || r.type != "switch") { error = "Switch inconnue"; return false; }
    bool known = false;
    for (const auto& p : saves::eden_profiles(eden_roots)) if (p.root == body["eden_root"].as_string() && p.folder == body["profile"].as_string()) known = true;
    if (!known) { error = "profil Eden inconnu"; return false; }
    Json req = Json::object();
    for (const char* k : {"remote", "eden_root", "profile", "title_id", "game_folder", "profile_name"}) req.set(k, body[k]);
    req.set("check_only", body["check_only"].as_bool());
    task_id = queue_->add_export_switch(req, std::string(body["check_only"].as_bool() ? "Vérifier · " : "Envoyer vers la Switch · ") + body["game_folder"].as_string());
    return true;
}

namespace {
std::string lower(std::string s) { for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c))); return s; }
std::string upper(std::string s) { for (auto& c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c))); return s; }
}

Json Engine::sync_compare(const std::string& a, const std::string& b, std::string& error) {
    struct Ref { std::string title_id, title, profile_key, profile_name; std::int64_t time = 0; std::uint64_t bytes = 0; Json where; };
    std::map<std::string, std::string> names;  // identifiant Switch → titre (jeux connus d'Eden)
    {
        MuGuard l(mu_, __FILE__, __LINE__);
        for (const auto& it : items_) if (it.platform == "Switch" && !it.title_id.empty()) names[upper(it.title_id)] = it.title;
    }
    // Un « côté » : liste de sauvegardes (jeu, profil, date). D'autres formats viendront s'ajouter ici.
    auto collect = [&](const std::string& spec, std::vector<Ref>& out, Json& info) -> bool {
        const auto colon = spec.find(':');
        const std::string kind = spec.substr(0, colon), arg = colon == std::string::npos ? "" : spec.substr(colon + 1);
        info = Json::object();
        info.set("spec", spec);
        info.set("kind", kind);
        if (kind == "switch") {
            store::Remote r;
            if (!remotes_->find(arg, r)) { error = "Switch inconnue"; return false; }
            info.set("name", r.name);
            const Json games = switch_saves(arg, error);
            if (!error.empty()) return false;
            for (const auto& g : games.items()) {
                const std::string tid = upper(g["title_id"].as_string());
                if (tid.empty()) continue;
                std::map<std::string, Ref> newest;
                for (const auto& s : g["saves"].items()) {
                    const std::string prof = s["device"].as_bool() ? "device" : lower(s["profile"].as_string());
                    const std::int64_t t = saves::jksv_time(s["file"].as_string());
                    Ref& ref = newest[prof];
                    if (!ref.title_id.empty() && ref.time >= t) continue;
                    ref.title_id = tid;
                    ref.title = g["eden_title"].as_string().empty() ? g["game"].as_string() : g["eden_title"].as_string();
                    ref.profile_key = prof;
                    ref.profile_name = s["profile"].as_string();
                    ref.time = t;
                    ref.bytes = static_cast<std::uint64_t>(s["bytes"].as_int());
                    Json w = Json::object();
                    w.set("game", g["game"]);
                    w.set("file", s["file"]);
                    ref.where = w;
                }
                for (auto& [k, ref] : newest) out.push_back(std::move(ref));
            }
            return true;
        }
        if (kind == "eden") {
            bool any = false;
            for (const auto& p : saves::eden_profiles(eden_roots)) {
                if (p.root != arg) continue;
                any = true;
                const std::string dir = fs::join(p.root, "user/nand/user/save/0000000000000000/" + p.folder);
                std::vector<fs::Entry> games;
                if (!fs::list(fs::host(dir), games)) continue;
                for (const auto& g : games) {
                    if (!g.dir || g.name.size() != 16) continue;
                    Ref ref;
                    ref.title_id = upper(g.name);
                    auto n = names.find(ref.title_id);
                    if (n != names.end()) ref.title = n->second;
                    else { ref.title = titles::name(ref.title_id); if (ref.title.empty()) ref.title = ref.title_id; }
                    ref.profile_key = p.folder == "00000000000000000000000000000000" ? "device" : lower(p.name);
                    ref.profile_name = p.name;
                    std::vector<fs::Entry> files;
                    if (fs::list(fs::host(fs::join(dir, g.name)), files))
                        for (const auto& f : files) { ref.time = std::max(ref.time, f.mtime); ref.bytes += f.size; }
                    Json w = Json::object();
                    w.set("eden_root", p.root);
                    w.set("profile", p.folder);
                    ref.where = w;
                    out.push_back(std::move(ref));
                }
            }
            info.set("name", arg == "/data/prosperoeden" ? "ProsperoEden" : "ProsperoEden (/data/eden)");
            if (!any) { error = msgf("Eden introuvable : %s", arg); return false; }
            return true;
        }
        error = msgf("côté inconnu : %s (bientôt : PS5, PS4, cartes mémoire PS1/PS2…)", kind);
        return false;
    };
    std::vector<Ref> ra, rb;
    Json ia, ib;
    if (!collect(a, ra, ia) || !collect(b, rb, ib)) return Json();
    struct Pair { const Ref* a = nullptr; const Ref* b = nullptr; };
    std::map<std::string, Pair> pairs;
    for (const auto& r : ra) pairs[r.title_id + "|" + r.profile_key].a = &r;
    for (const auto& r : rb) pairs[r.title_id + "|" + r.profile_key].b = &r;
    // Contenu identique ? Pour une sauvegarde JKSV, la fin du zip donne nom, taille et CRC de chaque
    // fichier : comparés aux fichiers d'Eden, sans télécharger la sauvegarde.
    std::unique_ptr<store::Store> sw;
    std::string sw_err;
    const bool a_switch = a.rfind("switch:", 0) == 0, b_switch = b.rfind("switch:", 0) == 0;
    if (a_switch != b_switch) sw = remotes_->open((a_switch ? a : b).substr(7), sw_err);
    auto identical = [&](const Ref& s, const Ref& e) -> int {  // 1 identique, 0 différent, -1 inconnu
        if (!sw) return -1;
        const std::string path = "/JKSV/" + s.where["game"].as_string() + "/" + s.where["file"].as_string();
        if (s.bytes < 22) return -1;
        const std::uint64_t want = std::min<std::uint64_t>(s.bytes, 65557);
        std::string err, tail;
        auto r = sw->open_at(path, s.bytes - want, err);
        if (!r) return -1;
        char buf[16384];
        for (long n; tail.size() < want && (n = r->read(buf, sizeof buf)) > 0;) tail.append(buf, static_cast<std::size_t>(n));
        r.reset();
        std::vector<zip::Entry> es;
        if (!zip::list_tail(tail, s.bytes, es)) return -1;
        const std::string dir = fs::join(e.where["eden_root"].as_string(), "user/nand/user/save/0000000000000000/" + e.where["profile"].as_string() + "/" + e.title_id);
        std::vector<fs::Entry> files;
        if (!fs::list(fs::host(dir), files)) return -1;
        unsigned count = 0;
        for (const auto& z : es) {
            if (z.dir() || z.name == ".nx_save_meta.bin") continue;
            ++count;
            std::string data;
            if (!fs::read(fs::host(fs::join(dir, z.name)), data, 256u << 20) || data.size() != z.size || zip::crc32(data) != z.crc) return 0;
        }
        unsigned local = 0;
        for (const auto& f : files) if (!f.dir) ++local;
        return local == count ? 1 : 0;
    };
    Json entries = Json::array();
    for (const auto& [key, p] : pairs) {
        const Ref& any = p.a ? *p.a : *p.b;
        Json e = Json::object();
        e.set("title_id", any.title_id);
        e.set("title", p.a && !p.a->title.empty() && p.a->title != p.a->title_id ? p.a->title : any.title);
        e.set("profile", any.profile_key);
        auto side = [](const Ref* r) {
            if (!r) return Json();
            Json j = Json::object();
            j.set("profile_name", r->profile_name);
            j.set("time", r->time);
            j.set("bytes", r->bytes);
            j.set("where", r->where);
            return j;
        };
        e.set("a", side(p.a));
        e.set("b", side(p.b));
        std::string st;
        if (!p.b) st = "only_a";
        else if (!p.a) st = "only_b";
        else {
            const int same = sw ? identical(a_switch ? *p.a : *p.b, a_switch ? *p.b : *p.a) : -1;
            if (same == 1) st = "identical";
            else if (std::llabs(p.a->time - p.b->time) < 86400) st = "same_day";
            else st = p.a->time > p.b->time ? "a_newer" : "b_newer";
        }
        e.set("status", st);
        entries.push(e);
    }
    Json out = Json::object();
    out.set("a", ia);
    out.set("b", ib);
    out.set("entries", entries);
    return out;
}

std::int64_t Engine::utc_offset() const {
    const std::time_t now = std::time(nullptr);
    std::tm local{}, utc{};
    localtime_r(&now, &local);
    gmtime_r(&now, &utc);
    return static_cast<std::int64_t>(timegm(&local) - timegm(&utc));
}

std::vector<std::string> Engine::plan_items(const plans::Plan& p) {
    std::vector<std::string> keys = p.items;
    MuGuard l(mu_, __FILE__, __LINE__);
    for (const auto& it : items_) {
        bool take = false;
        if (p.rule == "all_games") take = it.kind == Kind::game_ps5 || it.kind == Kind::game_ps4;
        else if (p.rule == "apps") take = it.kind == Kind::app;
        else if (p.rule == "roms") take = it.kind == Kind::rom && (p.rule_arg.empty() || it.platform == p.rule_arg);
        else if (p.rule == "ps5_saves")
            for (const auto& c : it.components)
                if (c.part == Part::save && c.meta.is_object() && (p.rule_arg.empty() || c.meta["user_id"].as_string() == p.rule_arg)) take = true;
        if (take && (settings_.is_ignored(it.title_id) || settings_.is_ignored(it.key))) take = false;  // ignoré : jamais sauvegardé par une règle
        if (take && std::find(keys.begin(), keys.end(), it.key) == keys.end()) keys.push_back(it.key);
    }
    return keys;
}

Json Engine::plans_json() {
    plans_->refresh_next(now_unix(), utc_offset());
    Json a = Json::array();
    for (const auto& p : plans_->list()) {
        Json j = p.to_json();
        j.set("item_count", static_cast<std::uint64_t>(plan_items(p).size()));
        a.push(j);
    }
    return a;
}

std::string Engine::save_plan(const Json& body, std::string& error) {
    plans::Plan p = plans::Plan::from_json(body);
    if (native_archive_configured(p.place)) p.keep = 0;
    if (p.name.empty()) { error = "donnez un nom au plan"; return ""; }
    if (body["kind"].as_string() == "maintenance" && p.kind.empty()) { error = "automatisation inconnue (reboot, update_self, update_peers)"; return ""; }
    p.tries = p.stage = 0;
    p.retry_at = 0;
    if (!p.kind.empty() && p.id.empty()) {  // une seule automatisation par action : une 2e création renvoie la première
        for (const auto& x : plans_->list()) if (x.kind == p.kind && x.action == p.action) return x.id;
    }
    if (p.kind.empty() && p.items.empty() && p.rule.empty()) { error = "choisissez quoi sauvegarder"; return ""; }
    if (p.timing == plans::Timing::weekly && !p.weekdays) { error = "choisissez au moins un jour"; return ""; }
    p.next_run = plans::next_run(p, now_unix(), utc_offset());
    const std::string id = plans_->put(p);
    ++revision_;
    return id;
}

// B25 (1/12, propriétaire : « après qu'on ferme un jeu, que ça se backup ») : comme la synchro automatique, un jeu fermé
// (ou remplacé par un autre) est noté ; 1 min après, sans partie en cours, chaque plan actif « aussi après chaque partie »
// sauvegarde la partie de ce jeu vers sa destination (« déjà à jour » : rien de recopié). Rien d'autre dans la boucle.
void Engine::plans_after_game_tick(const std::string& run, std::int64_t now) {
    const bool game = !run.empty() && run != "?" && !pbc::is_ours(run);
    if (!plan_game_last_.empty() && plan_game_last_ != run) plan_closed_[plan_game_last_] = now;
    plan_game_last_ = game ? run : std::string();
    if (game || plan_game_busy_.load() || plan_closed_.empty()) return;
    for (auto it = plan_closed_.begin(); it != plan_closed_.end(); ++it) {
        if (now - it->second < 60) continue;  // le jeu finit d'écrire sa partie
        const std::string tid = it->first;
        plan_closed_.erase(it);
        std::vector<std::string> ids;
        for (const auto& p : plans_->list()) if (p.enabled && p.after_game && p.kind.empty() && p.rule != "full") ids.push_back(p.id);
        if (ids.empty()) return;
        plan_game_busy_ = true;
        std::thread([this, tid, ids] {
            for (const auto& id : ids) {
                if (quit_) break;
                std::string err;
                const int n = run_plan(id, err, tid);
                if (n || !err.empty()) log("plan %s après la partie de %s : %d sauvegarde(s)%s%s", id.c_str(), tid.c_str(), n, err.empty() ? "" : ", ", err.c_str());
            }
            plan_game_busy_ = false;
        }).detach();
        return;
    }
}

bool Engine::delete_plan(const std::string& id) {
    if (!plans_->remove(id)) return false;
    ++revision_;
    return true;
}

bool Engine::plan_lock(const plans::Plan& p, bool take, std::string& holder) {
    // Où : le dossier de sauvegarde de la destination (disque de la console ou appareil réseau). Autre PS5, « auto » :
    // pas de verrou (chaque console écrit chez elle).
    std::unique_ptr<store::Store> st;
    std::string path, local;
    if (p.place.rfind("remote:", 0) == 0) {
        store::Remote r;
        std::string err;
        if (!remotes_->find(p.place, r) || r.read_only()) return true;
        st = remotes_->open(p.place, err);
        if (!st) return true;  // appareil injoignable : la sauvegarde dira pourquoi ; le verrou ne bloque rien
        path = fs::join(r.folder(), ".pbc-en-cours.json");
    } else if (!p.place.empty() && p.place != "auto" && p.place.rfind("peer:", 0) != 0) {
        Place pl;
        std::string err, folder;
        if (!resolve_place(p.place, pl, err) || !places::backup_folder(pl, settings().custom_folder, folder)) return true;
        local = fs::host(fs::join(folder, ".pbc-en-cours.json"));
    } else return true;
    auto read = [&](Json& j) {
        std::string text;
        const bool ok = st ? st->read_small(path, text, 4096) : fs::read(local, text);
        return ok && Json::parse(text, j) && j.is_object();
    };
    const std::int64_t now = now_unix();
    Json cur;
    const bool have = read(cur);
    const bool mine = have && cur["instance"].as_string() == instance_;
    if (!take) {
        if (mine) { if (st) st->remove(path); else ::unlink(local.c_str()); }
        return true;
    }
    if (have && !mine && cur["expires"].as_int() > now) { holder = cur["console"].as_string(); return false; }
    Json j = Json::object();
    j.set("instance", instance_);
    { std::lock_guard<std::mutex> l(console_name_mu_); j.set("console", console_name_.empty() ? std::string("PS5") : console_name_); }
    j.set("plan", p.name);
    j.set("started", now);
    j.set("expires", now + 3 * 3600);  // une console coupée en pleine tâche ne bloque pas l'autre plus de 3 h
    const std::string text = j.dump(true);
    if (st) st->write_small(path, text); else fs::write_atomic(local, text);
    return true;
}

int Engine::run_plan(const std::string& id, std::string& error, const std::string& only_tid) {
    plans::Plan p;
    if (!plans_->get(id, p)) { error = "plan inconnu"; return 0; }
    std::vector<Part> parts;
    for (const auto& s : p.parts) { Part x; if (parse_part(s, x)) parts.push_back(x); }
    if (!only_tid.empty()) {  // B25 : après une partie, seulement la partie (jamais le jeu entier ni une sauvegarde complète)
        if (p.rule == "full" || !p.kind.empty()) return 0;
        if (!parts.empty() && std::find(parts.begin(), parts.end(), Part::save) == parts.end()) return 0;
        parts = {Part::save};
    }
    int queued = 0, same = 0;
    std::string last_err;
    // « Déjà à jour » (docs/PLAN-taches-automatiques.md, règle 2) : une partie dont le contenu est déjà à la destination
    // — copie faite par n'importe quelle PS5 — n'est pas recopiée. Aucun calcul : l'empreinte de la partie de la console
    // vient de sa lecture gardée (valable tant que ses images n'ont pas bougé) ; celle des copies, de leur manifeste.
    // Partie modifiée depuis (ou jamais lue) : on copie, comme avant.
    const bool saves_only = !parts.empty() && std::all_of(parts.begin(), parts.end(), [](Part x) { return x == Part::save; });
    std::map<std::string, std::set<std::string>> at_dest;  // compte|jeu → empreintes des copies complètes à la destination
    std::string dest = p.place;
    if (dest.empty() || dest == "auto" || dest == "internal") dest.clear();  // destination choisie au moment : pas de contrôle
    else if (dest.rfind("remote:", 0) != 0 && dest.rfind("peer:", 0) != 0) { Place pl; std::string e2; if (resolve_place(dest, pl, e2)) dest = pl.id; }
    if (!dest.empty()) {
        const Json ov = saves_overview(true);
        for (const auto& e : ov["entries"].items())
            for (const auto& b : e["backups"].items()) {
                const std::string bp = b["place"].as_string();
                if (!b["complete"].as_bool(true) || b["raw"].as_string().empty()) continue;
                if (bp != dest && bp != "remote:" + dest && "remote:" + bp != dest) continue;
                at_dest[e["account"].as_string() + "|" + e["title_id"].as_string()].insert(b["raw"].as_string());
            }
    }
    // Les jeux entiers : la signature bon marché (fichiers et tailles) comparée à celle des copies de la destination
    // (index v5, lu une fois par plan ; rien n'est relu sur la console ni téléchargé).
    std::set<std::string> games_at_dest;  // jeu|signature
    if (!dest.empty() && !saves_only) {
        Json idx;
        if (dest.rfind("remote:", 0) == 0) idx = remote_index_cached(dest);
        else if (dest.rfind("peer:", 0) != 0) {
            Place pl; std::string e2, folder;
            if (resolve_place(dest, pl, e2) && places::backup_folder(pl, settings().custom_folder, folder)) idx = backup::read_index(folder);
        }
        for (const auto& b : idx["backups"].items())
            if (b["complete"].as_bool() && !b["game_sig"].as_string().empty()) games_at_dest.insert(b["title_id"].as_string() + "|" + b["game_sig"].as_string());
    }
    auto already_there = [&](const std::string& key, const std::string& account) {
        if (dest.empty()) return false;
        Item it;
        if (!find_item(key, it) || it.title_id.empty()) return false;
        bool any = false;
        const bool has_game = std::any_of(it.components.begin(), it.components.end(), [&](const Component& c) {
            return c.part != Part::save && (parts.empty() || std::find(parts.begin(), parts.end(), c.part) != parts.end()); });
        if (has_game) {
            const std::string sig = backup::item_signature(it, parts);
            log("plan %s : jeu %s signature %s, %zu jeu(x) signé(s) à la destination", p.id.c_str(), it.title_id.c_str(), sig.substr(0, 12).c_str(), games_at_dest.size());
            if (sig.empty() || !games_at_dest.count(it.title_id + "|" + sig)) return false;  // jeu absent ou différent : copié
            any = true;
        }
        for (const auto& c : it.components) {
            if (c.part != Part::save) continue;
            if (!parts.empty() && std::find(parts.begin(), parts.end(), Part::save) == parts.end()) continue;
            const std::string uid = c.meta["user_id"].as_string();
            if (uid.empty() || (!account.empty() && uid != account)) continue;
            const std::string fmt = c.meta["format"].as_string();
            const std::string raw = saves::console_cached(dir_, it.title_id, uid)["raw_signature"].as_string();
            if (raw.empty()) return false;  // partie modifiée depuis la dernière lecture, ou jamais lue : on copie
            const auto hit = at_dest.find(std::string(fmt == "ps4-savedata" ? "ps4:" : "ps5:") + uid + "|" + it.title_id);
            if (hit == at_dest.end() || !hit->second.count(raw)) return false;
            any = true;
        }
        return any;
    };
    if (p.rule == "full") {  // B19 (29/11) : une sauvegarde complète par le plan (catégories dans rule_arg, séparées par des virgules)
        std::vector<std::string> cats;
        std::string cur;
        for (char ch : p.rule_arg + ",") { if (ch == ',') { if (!cur.empty()) cats.push_back(cur); cur.clear(); } else cur += ch; }
        if (cats.empty()) cats = {"settings", "accounts", "saves", "games", "homebrew", "captures"};  // tout sauf « Système (expert) » et les jeux
        std::string task, err;
        OriginScope by("plan:" + p.name);
        const bool ok = full_backup(cats, p.place, task, err, {}, true, p.id, p.keep);
        plans_->mark_run(id, now_unix(), ok ? std::string("1 sauvegarde complète lancée") : err, utc_offset());
        if (!ok) error = err;
        ++revision_;
        return ok ? 1 : 0;
    }
    for (const auto& key : plan_items(p)) {
        std::string task, err;
        if (!only_tid.empty()) { Item it; if (!find_item(key, it) || it.title_id != only_tid) continue; }  // B25 : ce jeu seulement
        const std::string account = p.rule == "ps5_saves" ? p.rule_arg : "";
        if (already_there(key, account)) { ++same; log("plan %s : %s déjà à jour à la destination", p.id.c_str(), key.c_str()); continue; }
        OriginScope by("plan:" + p.name);
        if (backup(key, parts, p.place, task, err, account, p.keep)) ++queued;
        else last_err = err;
    }
    if (!only_tid.empty() && !queued && !same && last_err.empty()) return 0;  // B25 : ce jeu n'est pas dans le plan : rien noté
    std::string result = std::to_string(queued) + " sauvegarde(s) lancée(s)";
    if (!only_tid.empty()) result = "après une partie (" + only_tid + ") : " + result;
    if (same) result += " · " + std::to_string(same) + " déjà à jour";
    if (!last_err.empty()) result += " · " + last_err;
    plans_->mark_run(id, now_unix(), result, utc_offset());
    if (!queued && !last_err.empty()) error = last_err;
    // La rétention s'applique à la fin de chaque sauvegarde (voir on_finished).
    ++revision_;
    return queued;
}

namespace {
// Quelle PS5 a fait une copie, d'un démarrage à l'autre (règle « dernière copie de chaque console ») : son nom système
// s'il est propre (aussi noté par les copies d'avant 3.2.13), sinon son identifiant stable, sinon l'identifiant de séance
// (copies anciennes : changeait à chaque démarrage, ce qui gardait une copie de trop par démarrage, jamais une de moins).
std::string console_key(const Json& c) {
    const std::string n = c["name"].as_string();
    if (!n.empty() && n != "PS5" && n.rfind("PS5 · ", 0) != 0) return "name:" + n;
    if (!c["link_id"].as_string().empty()) return "id:" + c["link_id"].as_string();
    return c["instance"].as_string().empty() ? std::string() : "inst:" + c["instance"].as_string();
}
}  // namespace

void Engine::apply_retention_at(const std::string& place_id, const std::string& item_key, int keep, const Json& parts, const std::string& marker) {
    if (keep <= 0 || item_key.empty() || native_archive_protected(place_id)) return;
    // B19 : une sauvegarde complète ne se retire que par son plan (marque « plan:<id> »), jamais une faite à la main.
    const bool full = item_key == "system:full-backup";
    if (full && marker.rfind("plan:", 0) != 0) return;
    // Seulement les copies du même genre que celle qui vient d'être faite (mêmes parties : « parties seulement » ou jeu
    // entier) : une sauvegarde des parties ne fait jamais partir la copie du jeu, ni l'inverse.
    auto parts_key = [](const Json& ps) { std::set<std::string> v; for (const auto& x : ps.items()) v.insert(x.as_string()); std::string k; for (const auto& x : v) k += x + ","; return k; };
    const std::string want = parts_key(parts);
    std::string path, err;
    auto st = version_store(place_id, "x", path, err);  // le dossier des copies de cet endroit
    if (!st) { log("retention place=%s : %s", place_id.c_str(), err.c_str()); return; }
    const std::string folder = path.substr(0, path.rfind('/'));
    const Json idx = backup::read_index(*st, folder);
    struct V { std::string bundle, content; std::int64_t t; std::string console; };
    std::vector<V> versions;
    for (const auto& b : idx["backups"].items()) {
        if (b["key"].as_string() != item_key || !b["complete"].as_bool()) continue;  // en cours (ici ou sur l'autre PS5) : jamais
        if (full && b["title_id"].as_string() != marker) continue;  // B19 : seulement les archives de ce plan
        if (parts_key(b["parts"]) != want) continue;  // autre genre de copie : jamais compté ici
        fs::Entry pe;
        if (st->stat(fs::join(fs::join(folder, b["bundle"].as_string()), "protected"), pe)) continue;  // protégée : jamais
        // Contenu : signature du jeu + empreintes des parties ; inconnu → la copie compte comme un contenu à part.
        std::vector<std::string> raws;
        for (const auto& a : b["accounts"].items()) raws.push_back(a["user_id"].as_string() + "=" + a["raw"].as_string());
        std::sort(raws.begin(), raws.end());
        std::string content = b["game_sig"].as_string();
        for (const auto& r : raws) content += "|" + r;
        if (b["game_sig"].as_string().empty() && std::all_of(raws.begin(), raws.end(), [](const std::string& r) { return r.back() == '='; }))
            content = "bundle:" + b["bundle"].as_string();
        versions.push_back({b["bundle"].as_string(), content, b["created_unix"].as_int(), console_key(b["console"])});
    }
    std::sort(versions.begin(), versions.end(), [](const V& a, const V& b) { return a.t > b.t; });
    std::set<std::string> kept, consoles;
    for (const auto& v : versions) {
        // La copie la plus récente de chaque PS5 reste toujours (règle 3) : une console ne fait jamais partir la dernière
        // copie de l'autre. Les copies d'avant (sans console notée) comptent seulement par contenu.
        if (!v.console.empty() && consoles.insert(v.console).second) { kept.insert(v.content); continue; }
        if (!kept.count(v.content) && static_cast<int>(kept.size()) < keep) { kept.insert(v.content); continue; }
        // Au-delà des N contenus les plus récents, ou une seconde copie d'un même contenu : à la corbeille (30 jours).
        Json body = Json::object();
        body.set("place", place_id);
        body.set("bundle", v.bundle);
        body.set("confirm", true);
        body.set("last_copy_ok", true);  // 3.2.63 : la rotation garde toujours la plus récente de chaque console (réglage « versions gardées »)
        std::string e2;
        const Json r = version_action("delete", body, e2);
        log("retention place=%s item=%s bundle=%s → %s", place_id.c_str(), item_key.c_str(), v.bundle.c_str(), e2.empty() ? "corbeille" : e2.c_str());
    }
}

void Engine::apply_retention(const std::string& folder, const std::string& item_key, int keep) {
    if (keep <= 0 || native_archive_protected("")) return;
    const Json idx = backup::read_index(folder);
    struct V { std::string bundle; std::int64_t t; bool protect; };
    std::vector<V> versions;
    for (const auto& b : idx["backups"].items())
        if (b["key"].as_string() == item_key && b["complete"].as_bool())
            versions.push_back({b["bundle"].as_string(), b["created_unix"].as_int(), fs::exists(fs::host(fs::join(fs::join(folder, b["bundle"].as_string()), "protected")))});
    std::sort(versions.begin(), versions.end(), [](const V& a, const V& b) { return a.t > b.t; });
    int kept = 0;
    bool removed = false;
    for (const auto& v : versions) {
        if (v.protect || kept < keep) { if (!v.protect) ++kept; continue; }
        log("retention remove item=%s bundle=%s", item_key.c_str(), v.bundle.c_str());
        fs::remove_tree(fs::host(fs::join(folder, v.bundle)));
        removed = true;
    }
    if (removed) backup::rebuild_index(folder);
}

// ---- Gestion des backups : résumé par jeu (copies partout, contenus, proposition de nettoyage) ----------------
// Proposition : garder une copie par contenu différent (la plus récente) et la plus
// récente de chaque disque ; le reste des copies au contenu identique est proposé à la corbeille. Jamais
// proposées : les copies protégées (inconnues ici, refusées au moment de supprimer), incomplètes, d'un autre
// compte PSN, ou pas encore comparées (on ne devine pas).
static std::int64_t mono_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

static std::string restored_path(const std::string& dir) { return fs::host(fs::join(dir, "restored.json")); }

void Engine::restored_load() {
    std::string text;
    Json j;
    if (!fs::read(restored_path(dir_), text) || !Json::parse(text, j) || !j.is_object()) return;
    std::lock_guard<std::mutex> l(restored_mu_);
    for (const auto& [k, v] : j.members()) {
        auto& list = restored_[k];
        if (v.is_number()) { Restored r; r.at = v.as_int(); list.push_back(r); continue; }  // ancien format : l'heure seule
        for (const auto& x : v.items()) { Restored r; r.at = x["at"].as_int(); r.place = x["place"].as_string(); r.bundle = x["bundle"].as_string(); if (r.at) list.push_back(r); }
    }
}

void Engine::restored_note(const std::string& key, const Restored& r) {
    Json j = Json::object();
    {
        std::lock_guard<std::mutex> l(restored_mu_);
        auto& list = restored_[key];
        list.push_back(r);
        std::sort(list.begin(), list.end(), [](const Restored& a, const Restored& b) { return a.at < b.at; });
        if (list.size() > 20) list.erase(list.begin(), list.end() - 20);  // les 20 dernières suffisent
        for (const auto& [k, v] : restored_) {
            Json a = Json::array();
            for (const auto& x : v) { Json o = Json::object(); o.set("at", x.at); o.set("place", x.place); o.set("bundle", x.bundle); a.push(o); }
            j.set(k, a);
        }
    }
    fs::write_atomic(restored_path(dir_), j.dump(false) + "\n");
}

Json Engine::restores_json() {
    std::map<std::string, std::string> aid;  // « ps5:<utilisateur> » → identifiant PSN
    for (const auto& a : accounts::list()) { aid["ps5:" + a.user_id] = a.account_id; aid["ps4:" + a.user_id] = a.account_id; }
    Json out = Json::array();
    std::lock_guard<std::mutex> l(restored_mu_);
    for (const auto& [k, v] : restored_) {
        const auto bar = k.find('|');
        if (bar == std::string::npos) continue;
        const auto a = aid.find(k.substr(0, bar));
        if (a == aid.end() || a->second.empty()) continue;
        for (const auto& r : v) {
            Json o = Json::object();
            o.set("platform", k.substr(0, 3));
            o.set("account_id", a->second);
            o.set("title_id", k.substr(bar + 1));
            o.set("at", r.at);
            out.push(o);
        }
    }
    return out;
}

static std::string summary_memo_path(const std::string& dir) { return fs::host(fs::join(dir, "summary-cache.json")); }

void Engine::summary_memo_load() {
    std::string text;
    Json j;
    if (!fs::read(summary_memo_path(dir_), text) || !Json::parse(text, j) || !j.is_object()) return;
    std::lock_guard<std::mutex> l(summary_mu_);
    for (const auto& [key, v] : j.members()) if (v.is_object()) summary_memo_[key].value = v;  // rev 0 : à recalculer, mais montrable
}

void Engine::summary_memo_save() {
    Json j = Json::object();
    {
        std::lock_guard<std::mutex> l(summary_mu_);
        for (const auto& [key, m] : summary_memo_) if (m.value.is_object()) j.set(key, m.value);
    }
    fs::write_atomic(summary_memo_path(dir_), j.dump(false) + "\n");
}

Json Engine::backups_summary(const std::string& account, bool with_peers, bool exact) {
    const std::string key = account + (with_peers ? "|p" : "|l");
    std::unique_lock<std::mutex> l(summary_mu_);
    {
        SummaryMemo& m = summary_memo_[key];
        if (m.value.is_object() && m.rev && m.rev == revision_.load()) return m.value;  // rien n'a changé : réponse immédiate
        if (!m.busy) {
            m.busy = true;
            std::thread([this, account, with_peers, key] {
                const std::uint64_t rev = revision_.load();
                const std::int64_t t0 = mono_ms();
                Json v;
                v = backups_summary_compute(account, with_peers);
                const std::int64_t ms = mono_ms() - t0;
                if (ms > 1500) log("backups_summary %s : %lld ms", key.c_str(), static_cast<long long>(ms));
                {
                    std::lock_guard<std::mutex> g(summary_mu_);
                    SummaryMemo& mm = summary_memo_[key];
                    mm.busy = false;
                    if (v.is_object()) { mm.value = v; mm.rev = rev; }
                }
                summary_cv_.notify_all();
                if (v.is_object()) summary_memo_save();
            }).detach();
        }
    }
    // Nouveau calcul en cours : on l'attend un peu (3 s ; 25 s s'il n'y a encore rien à montrer).
    const bool have = summary_memo_[key].value.is_object();
    // exact (plan de synchro, nettoyage, reprise) : on attend le calcul partagé, sans en lancer un de plus.
    summary_cv_.wait_for(l, std::chrono::seconds(exact ? 120 : have ? 3 : 25), [&] { return !summary_memo_[key].busy; });
    const SummaryMemo& m = summary_memo_[key];
    if (!m.busy && m.value.is_object()) return m.value;
    Json out = m.value.is_object() ? m.value : Json::object();
    if (!out["games"].is_array()) out.set("games", Json::array());
    out.set("updating", true);  // dernier résultat connu ; le nouveau arrive : redemander dans quelques secondes
    return out;
}

Json Engine::backups_summary_compute(const std::string& account, bool with_peers) {
    std::int64_t tp = mono_ms();
    auto lap = [&](const char* what) {  // étapes lentes notées dans le journal (diagnostic « délai dépassé »)
        const std::int64_t n = mono_ms();
        if (n - tp > 700) log("backups_summary étape %s : %lld ms", what, static_cast<long long>(n - tp));
        tp = n;
    };
    const Json ov = saves_overview();
    lap("vue d'ensemble");
    auto norm = [](std::string id) {  // « 0x14B0846B… » / « 14b0846b… » → « 14b0846b… »
        if (id.rfind("0x", 0) == 0 || id.rfind("0X", 0) == 0) id = id.substr(2);
        for (auto& c : id) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        const auto nz = id.find_first_not_of('0');
        return nz == std::string::npos ? std::string() : id.substr(nz);
    };
    const std::vector<std::string> cfg_accounts = settings().my_accounts;
    const std::map<std::string, std::string> cfg_names = settings().account_names;  // copie : les réglages lus ne vivent pas au-delà de l'expression
    std::map<std::string, std::string> acc_ids;
    std::set<std::string> local_keys;  // comptes présents sur CETTE console (détectés, jamais écrits en dur)
    for (const auto& a : ov["accounts"].items()) {
        acc_ids[a["key"].as_string()] = norm(a["account_id"].as_string());
        if (a["on_console"].as_bool()) local_keys.insert(a["key"].as_string());
    }
    Json games = Json::array();
    std::int64_t total_copies = 0, total_remove = 0, total_freed = 0, to_compare = 0;
    const auto peer_all = peer_copies();  // 3.2.64 : une seule copie du résumé de l'autre PS5 pour tous les jeux
    for (const auto& e : ov["entries"].items()) {
        // Filtre par compte : on cache seulement les copies d'un AUTRE utilisateur de cette console (il a sa propre vue).
        // Une copie venue d'ailleurs (autre console, numéro d'utilisateur inconnu ici) reste toujours visible : même
        // personne PSN → elle est à moi ; sinon elle est montrée comme « autre compte ». Rien ne disparaît jamais.
        bool foreign = false;
        if (!account.empty() && e["account"].as_string() != account) {
            const auto ra = acc_ids.find(account);
            const auto ea = acc_ids.find(e["account"].as_string());
            const bool same_person = ra != acc_ids.end() && ea != acc_ids.end() && !ra->second.empty() && ra->second == ea->second;
            if (!same_person) {
                if (local_keys.count(e["account"].as_string())) continue;
                foreign = true;
            }
        }
        if (e["backups"].size() == 0) continue;
        const std::string uid = e["account"].as_string().substr(e["account"].as_string().find(':') + 1);
        const Json ins = saves::cached_inspections(dir_, e["title_id"].as_string(), uid);
        std::map<std::string, const Json*> by_src;
        const Json* console_v = nullptr;
        for (const auto& v : ins["versions"].items()) {
            if (v["source"]["kind"].as_string() == "console") { if (!v["stale"].as_bool()) console_v = &v; }
            else by_src[v["source"]["place"].as_string() + "|" + v["source"]["bundle"].as_string()] = &v;
        }
        // « À moi » = le compte demandé (celui de la console), sinon celui de l'entrée.
        const std::string mine = !account.empty() && acc_ids.count(account) ? acc_ids[account] : acc_ids[e["account"].as_string()];
        std::map<std::string, char> letters;
        auto letter = [&](const std::string& fp) -> std::string {
            if (fp.empty()) return "";
            auto it = letters.find(fp);
            if (it == letters.end()) it = letters.emplace(fp, static_cast<char>('A' + letters.size() % 26)).first;
            return std::string(1, it->second);
        };
        if (console_v) letter((*console_v)["fingerprint"].as_string());  // la console a toujours la lettre A
        Json copies = Json::array();
        struct C { std::size_t i; std::string place, fp; std::int64_t at, bytes; bool usable; };
        std::vector<C> cs;
        bool all_compared = true, any_outdated = false;
        std::map<std::string, int> raw_seen;  // empreinte brute → nombre de copies de ce jeu qui l'ont
        for (const auto& b : e["backups"].items()) if (b["raw"].is_string()) ++raw_seen[b["raw"].as_string()];
        for (const auto& b : e["backups"].items()) {
            Json c = b;
            const auto it = by_src.find(b["place"].as_string() + "|" + b["bundle"].as_string());
            const Json* v = it == by_src.end() ? nullptr : it->second;
            // Jamais lue, mais identique octet pour octet (même empreinte au manifeste) à un contenu déjà lu :
            // son analyse est reprise telle quelle, sans rien télécharger.
            Json known;
            const std::string raw = b["raw"].as_string();
            if (!v && !raw.empty() && console_v && (*console_v)["raw_signature"].as_string() == raw) v = console_v;  // la partie de la console, octet pour octet
            if (!v && !raw.empty()) { known = saves::known_by_raw(dir_, raw, e["title_id"].as_string()); if (known.is_object()) v = &known; }
            // 3.2.63 (PS5-02 : « 27 jeux à comparer » à chaque relance) : la copie de la nuit d'une partie que la console a
            // déjà lue, inchangée depuis (même heure de partie, lecture de la console toujours à jour), reprend cette
            // lecture telle quelle — rien n'est rouvert. Seul ce qui n'a vraiment jamais été lu reste « à comparer ».
            if (!v && console_v && e["console"].is_object() && e["console"]["mtime"].as_int() > 0 && b["save_mtime"].as_int() == e["console"]["mtime"].as_int()) v = console_v;
            std::string fp, owner;
            if (v) {
                fp = (*v)["fingerprint"].as_string();
                for (const auto& im : (*v)["images"].items()) if (owner.empty()) owner = norm(im["account_id"].as_string());
                c.set("group", letter(fp));
                if (!fp.empty()) c.set("content_fp", fp);  // l'autre PS5 s'en sert pour ranger nos copies avec les siennes
                c.set("progress_text", (*v)["progress_text"]);
                c.set("play_time_seconds", (*v)["play_time_seconds"]);
                c.set("percent", (*v)["percent"]);
                c.set("level", (*v)["level"]);
                c.set("content_bytes", (*v)["bytes"]);
                c.set("game_saved_at", (*v)["newest_inner_mtime"]);
                if ((*v)["settings_only"].as_bool()) c.set("settings_only", true);
                for (const auto& im : (*v)["images"].items()) if (im["catalog"]["source"].as_string() == "generic") c.set("progress_auto", true);
            } else if (!raw.empty() && raw_seen[raw] > 1) {
                // Pas encore lue, mais identique octet pour octet à une autre copie de ce jeu. Pas de lettre de
                // contenu pour autant : une même partie peut s'écrire avec des octets différents (seule la lecture
                // dit « même contenu »).
                c.set("same_bytes", true);
            }
            if (!v && b["progress"].is_object()) {  // pas encore comparée : avancée notée au moment de la copie
                c.set("progress_text", b["progress"]["text"]);
                c.set("play_time_seconds", b["progress"]["play_time_seconds"]);
                c.set("percent", b["progress"]["percent"]);
                c.set("level", b["progress"]["level"]);
            }
            // Protégée ? (témoin « protected » ; vérifié sur les disques de la console, pas sur le NAS : trop lent)
            bool prot = false;
            if (b["place"].as_string().rfind("remote:", 0) != 0) {
                Place place;
                std::string err, folder;
                if (resolve_place(b["place"].as_string(), place, err) && places::backup_folder(place, settings().custom_folder, folder))
                    prot = fs::exists(fs::host(fs::join(fs::join(folder, b["bundle"].as_string()), "protected")));
            }
            if (prot) c.set("protected", true);
            bool other = !owner.empty() && !mine.empty() && owner != mine;
            if (other) for (const auto& alias : cfg_accounts) if (norm(alias) == owner) other = false;  // ancien identifiant à moi
            if (foreign) other = true;  // copie d'un autre compte : montrée, jamais proposée au nettoyage
            if (other) c.set("other_account", owner);
            // À qui est cette copie : l'identifiant inscrit dans la sauvegarde, son nom s'il est connu (registre), et s'il
            // faut la re-signer pour la reprendre sur le compte de la console (ancien identifiant, autre console…).
            if (!owner.empty()) {
                c.set("owner", owner);
                std::string up = owner;
                for (auto& ch : up) ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
                while (up.size() < 16) up = "0" + up;
                const auto given = cfg_names.find(up);
                const std::string nm = given != cfg_names.end() ? given->second : identities_ ? identities_->name(owner) : std::string();
                if (!nm.empty()) c.set("owner_name", nm);
                if (!mine.empty() && owner != mine) c.set("needs_resign", true);
            }
            const bool complete = b["complete"].as_bool();
            if (complete && !other && fp.empty()) all_compared = false;
            if (complete && !other && v && saves::reader_outdated(*v)) any_outdated = true;  // avancée à relire (les doublons restent sûrs)
            cs.push_back({copies.size(), b["place"].as_string(), fp, b["created_unix"].as_int(), v ? (*v)["bytes"].as_int() : 0, complete && !other && !fp.empty() && !prot});
            copies.push(c);
        }
        // Proposition : la plus récente de chaque contenu et de chaque disque est gardée.
        std::set<std::size_t> keep;
        std::map<std::string, std::size_t> newest_fp, newest_place;
        for (const auto& c : cs) {
            if (!c.usable) continue;
            auto upd = [&](std::map<std::string, std::size_t>& m, const std::string& k) { auto it = m.find(k); if (it == m.end() || cs[it->second].at < c.at) m[k] = c.i; };
            upd(newest_fp, c.fp);
            upd(newest_place, c.place);
        }
        for (const auto& [k, i] : newest_fp) keep.insert(i);
        for (const auto& [k, i] : newest_place) keep.insert(i);
        Json remove = Json::array(), kept = Json::array(), remove_keys = Json::array(), keep_keys = Json::array();
        std::int64_t freed = 0;
        for (const auto& c : cs) {
            if (!c.usable) continue;
            const std::string ck = copies[c.i]["place"].as_string() + "|" + copies[c.i]["bundle"].as_string();  // 3.2.63 : endroit|copie
            if (keep.count(c.i)) { kept.push(static_cast<std::int64_t>(c.i)); keep_keys.push(ck); }
            else if (all_compared) { remove.push(static_cast<std::int64_t>(c.i)); remove_keys.push(ck); freed += c.bytes; }
        }
        Json g = Json::object();
        for (const char* k : {"account", "title_id", "title", "item", "status", "play_time_tracked"}) g.set(k, e[k]);
        Json con = e["console"];
        if (con.is_object() && console_v) {
            con.set("group", letter((*console_v)["fingerprint"].as_string()));
            if (!(*console_v)["fingerprint"].as_string().empty()) con.set("content_fp", (*console_v)["fingerprint"]);
        }
        g.set("console", con);
        if (foreign) g.set("other_account", true);
        g.set("copies", copies);
        g.set("contents", static_cast<std::int64_t>(letters.size()));
        g.set("compared", all_compared && !any_outdated);
        if (any_outdated) g.set("reread", true);
        g.set("keep", kept);
        g.set("remove", remove);
        g.set("keep_keys", keep_keys);
        g.set("remove_keys", remove_keys);
        g.set("freed_bytes", freed);
        {   // 3.2.64 : copies que l'autre PS5 a rangées ailleurs (son NAS, ses nuages) : elles comptent pour « il en reste une »
            std::set<std::string> names;
            for (const auto& c : copies.items()) names.insert(std::string(fs::basename(c["bundle"].as_string())));
            std::int64_t n = 0;
            if (const auto pc = peer_all.find(e["title_id"].as_string()); pc != peer_all.end())
                for (const auto& x : pc->second) if (!names.count(x.first)) ++n;
            if (n) g.set("peer_copies", n);
        }
        g.set("most_advanced", ins["most_advanced"]);
        games.push(g);
        total_copies += static_cast<std::int64_t>(copies.size());
        total_remove += static_cast<std::int64_t>(remove.size());
        total_freed += freed;
        if (!all_compared || any_outdated) ++to_compare;
    }
    lap("parties et comparaisons");
    // Backups complets (jeu, appli, homebrew, ROM — pas seulement la partie) de chaque disque et NAS : listés eux aussi,
    // pour pouvoir les supprimer (corbeille) même sans comparaison. Regroupés par élément.
    {
        std::vector<std::pair<std::string, std::string>> plist;  // id, nom affiché
        { MuGuard l(mu_, __FILE__, __LINE__); for (const auto& pl : places_) plist.push_back({pl.id, pl.label}); }
        for (const auto& r : remotes_->list()) if (r.type != "switch" && r.for_backups() && remotes_->same_as(r.id, "backups").empty()) plist.push_back({r.id, r.tagged()});  // un même NAS compté une fois
        std::map<std::string, Json> full;  // clé de l'élément → entrée
        std::map<std::string, std::string> labels;
        for (const auto& [pid, plabel] : plist) {
            // NAS : liste gardée en cache (relue au plus toutes les 2 min), pour que le résumé reste rapide.
            const Json idx = pid.rfind("remote:", 0) == 0 ? remote_index_cached(pid) : backups_json(pid);  // jamais d'attente réseau
            lap(pid.c_str());
            for (const auto& b : idx["backups"].items()) {
                bool only_save = b["parts"].size() > 0;
                for (const auto& part : b["parts"].items()) if (part.as_string() != "save") only_save = false;
                if (only_save || b["legacy"].as_bool()) continue;  // les parties sont déjà dans la liste ci-dessus
                const std::string key = !b["key"].as_string().empty() ? b["key"].as_string() : b["title"].as_string();
                Json& g = full[key];
                if (!g.is_object()) {
                    g = Json::object();
                    g.set("account", "");
                    g.set("title_id", b["title_id"]);
                    g.set("title", b["title"]);
                    g.set("item", key);
                    g.set("kind", b["kind"]);
                    g.set("full", true);
                    g.set("status", "full");
                    g.set("console", Json());
                    g.set("copies", Json::array());
                    g.set("contents", static_cast<std::int64_t>(0));
                    g.set("compared", false);
                    g.set("keep", Json::array());
                    g.set("remove", Json::array());
                    g.set("freed_bytes", static_cast<std::int64_t>(0));
                }
                Json c = Json::object();
                c.set("place", pid);
                c.set("place_label", plabel);
                c.set("bundle", b["bundle"]);
                c.set("created", b["created"]);
                c.set("created_unix", b["created_unix"]);
                c.set("complete", b["complete"]);
                c.set("bytes", b["bytes"]);
                c.set("parts", b["parts"]);
                Json cs = g["copies"];
                cs.push(c);
                g.set("copies", cs);
            }
        }
        for (auto& [k, g] : full) {
            if (settings().is_ignored(g["title_id"].as_string()) || settings().is_ignored(k)) continue;
            total_copies += static_cast<std::int64_t>(g["copies"].size());
            games.push(g);
        }
    }
    // Copies rangées sur les PS5 jumelées (leurs disques, leur NAS) : listées ici aussi, « peu importe où elles sont
    // rangées ». Lues en arrière-plan (refresh_peer_backups) ; marquées « on_peer » : jamais nettoyées d'ici.
    if (with_peers) {
        Json pb;
        { MuGuard l(mu_, __FILE__, __LINE__); pb = peer_backups_; }
        std::map<std::string, std::string> aid_local;  // « ps5|<id PSN> » → compte de cette console
        for (const auto& la : accounts::list()) {
            const std::string aid = norm(la.account_id);
            if (!aid.empty()) for (const char* pf : {"ps5", "ps4"}) aid_local.emplace(std::string(pf) + "|" + aid, std::string(pf) + ":" + la.user_id);
        }
        std::set<std::string> my_nas;
        for (const auto& r : remotes_->list()) { my_nas.insert(r.name); my_nas.insert(r.tagged()); }  // elle les nomme « NAS (FTP) »
        std::vector<Json> gv(games.items().begin(), games.items().end());
        for (const auto& [inst, x] : pb.members()) {
            const std::string pname = x["name"].as_string();
            std::map<std::string, std::string> peer_aid;  // utilisateur de l'autre PS5 → id PSN
            for (const auto& a : x["accounts"].items()) peer_aid[a["user_id"].as_string()] = norm(a["account_id"].as_string());
            for (const auto& pg : x["summary"]["games"].items()) {
                const std::string acc = pg["account"].as_string();
                std::string mapped = acc;
                bool foreign = false;
                if (!acc.empty() && acc.size() > 4) {
                    const auto pa = peer_aid.find(acc.substr(4));
                    const auto m = aid_local.find(acc.substr(0, 3) + "|" + (pa == peer_aid.end() ? std::string() : pa->second));
                    if (m != aid_local.end()) mapped = m->second; else foreign = true;
                    if (!account.empty() && mapped != account && local_keys.count(mapped)) continue;  // un autre utilisateur d'ici
                }
                if (settings().is_ignored(pg["title_id"].as_string()) || settings().is_ignored(pg["item"].as_string())) continue;
                Json ncs = Json::array();
                for (const auto& c : pg["copies"].items()) {
                    const std::string pl = c["place"].as_string();
                    if (pl.rfind("peer:", 0) == 0) continue;                                            // vu par elle chez une autre
                    if (pl.rfind("remote:", 0) == 0 && my_nas.count(c["place_label"].as_string())) continue;  // même NAS, déjà listé ici
                    Json nc = c;
                    nc.set("group", Json());  // sa lettre ne veut rien dire ici : refaite plus bas avec l'empreinte du contenu
                    nc.set("place", "peer:" + inst + ":" + pl);
                    nc.set("place_label", pname + " · " + c["place_label"].as_string());
                    nc.set("peer", inst);
                    nc.set("peer_name", pname);
                    nc.set("on_peer", true);
                    if (foreign && !nc["other_account"].is_string()) nc.set("other_account", nc["owner"].as_string());
                    ncs.push(nc);
                }
                if (ncs.size() == 0) continue;
                total_copies += static_cast<std::int64_t>(ncs.size());
                const bool full = pg["full"].as_bool();
                Json* into = nullptr;
                for (auto& g : gv)
                    if (g["full"].as_bool() == full && (full ? g["item"].as_string() == pg["item"].as_string()
                                                            : g["title_id"].as_string() == pg["title_id"].as_string() && g["account"].as_string() == mapped)) { into = &g; break; }
                // L'autre PS5 a déjà lu ses copies : son empreinte du contenu les range avec les nôtres (même lettre =
                // même contenu). Sans empreinte (version d'avant, ou pas encore lue là-bas) : pas de lettre.
                auto reletter = [](const Json& g0, Json& list) {
                    std::map<std::string, std::string> by_fp;
                    std::set<std::string> used;
                    if (g0["console"]["content_fp"].is_string()) by_fp[g0["console"]["content_fp"].as_string()] = g0["console"]["group"].as_string();
                    if (g0["console"]["group"].is_string()) used.insert(g0["console"]["group"].as_string());
                    for (const auto& c : g0["copies"].items()) {
                        if (c["group"].is_string()) used.insert(c["group"].as_string());
                        if (c["content_fp"].is_string() && c["group"].is_string()) by_fp.emplace(c["content_fp"].as_string(), c["group"].as_string());
                    }
                    Json out = Json::array();
                    for (const auto& c0 : list.items()) {
                        Json c = c0;
                        const std::string fp = c["content_fp"].as_string();
                        if (!fp.empty()) {
                            auto it = by_fp.find(fp);
                            if (it == by_fp.end()) {
                                char L = 'A';
                                while (used.count(std::string(1, L)) && L < 'Z') ++L;
                                used.insert(std::string(1, L));
                                it = by_fp.emplace(fp, std::string(1, L)).first;
                            }
                            c.set("group", it->second);
                        }
                        out.push(c);
                    }
                    list = out;
                };
                if (into) {
                    reletter(*into, ncs);
                    Json cs = (*into)["copies"];
                    for (const auto& c : ncs.items()) cs.push(c);
                    into->set("copies", cs);
                } else {
                    Json g = pg;
                    g.set("account", mapped);
                    g.set("console", Json());
                    g.set("copies", Json::array());
                    reletter(g, ncs);
                    g.set("copies", ncs);
                    g.set("keep", Json::array());
                    g.set("remove", Json::array());
                    g.set("freed_bytes", static_cast<std::int64_t>(0));
                    g.set("on_peer_only", true);
                    if (foreign) g.set("other_account", true);
                    gv.push_back(g);
                }
            }
        }
        games = Json::array();
        for (auto& g : gv) games.push(g);
    }
    lap("autres PS5");
    Json out = Json::object();
    out.set("restores", restores_json());  // l'autre PS5 reconnaît ainsi les copies de parties restaurées ici
    out.set("games", games);
    out.set("copies", total_copies);
    out.set("to_remove", total_remove);
    out.set("freed_bytes", total_freed);
    out.set("to_compare", to_compare);
    return out;
}

// Ignorer un jeu : il n'est plus listé ni sauvegardé par une règle ; « trash » met toutes ses copies (tous comptes,
// tous disques et NAS) à la corbeille, d'où elles peuvent être remises pendant 30 jours. on=false le réintègre.
// Supprimer la sauvegarde d'un jeu sur la console (comme Réglages › Données sauvegardées), avec deux garde-fous :
// une copie à jour (ou plus récente) doit exister dans Backups — on peut toujours la restaurer —, et une copie de
// sécurité brute (images + lignes de la base) est faite juste avant. Jamais pendant que le jeu tourne.
Json Engine::delete_console_save(const Json& body, std::string& error) {
    const std::string tid = body["title_id"].as_string(), uid = body["user_id"].as_string();
    const Json ov = saves_overview(true);
    const Json* entry = nullptr;
    for (const auto& e : ov["entries"].items())
        if (e["title_id"].as_string() == tid && (e["account"].as_string() == "ps5:" + uid || e["account"].as_string() == "ps4:" + uid) && e["console"].is_object()) { entry = &e; break; }
    if (!entry) { error = "aucune sauvegarde de ce jeu sur ce compte"; return Json(); }
    const std::string st = (*entry)["status"].as_string();
    // Sans copie à jour : refusé, sauf « force » (l'utilisateur a confirmé plusieurs fois, ex. jeu incompatible
    // dont il ne veut plus rien). La copie de sécurité brute est faite dans tous les cas.
    if (st != "up_to_date" && st != "backup_newer" && !body["force"].as_bool()) {
        error = st == "console_newer" ? "la sauvegarde de la console est plus récente que vos copies : sauvegardez-la d'abord"
                                       : "aucune copie dans Backups : sauvegardez-la d'abord";
        return Json();
    }
    {   // copies de sécurité des suppressions : gardées 30 jours, comme la corbeille (nom : <date ISO>-<jeu>-<compte>)
        const std::string safety = fs::host(fs::join(dir_, "delete-safety"));
        const std::string limit = iso_time(now_unix() - 30 * 86400).substr(0, 10);
        std::vector<fs::Entry> es;
        if (fs::list(safety, es))
            for (const auto& e : es)
                if (e.dir && e.name.size() > 10 && e.name.substr(0, 10) < limit) { log("delete-safety purge %s", e.name.c_str()); fs::remove_tree(fs::join(safety, e.name)); }
    }
    const auto r = saves::delete_console_save(dir_, uid, tid);
    if (!r.ok) { error = r.error; return Json(); }
    request_scan();
    Json out = r.report;
    out.set("ok", true);
    return out;
}

Json Engine::ignore_title(const Json& body, std::string& error) {
    // Un jeu par son numéro (title_id), ou n'importe quel élément par sa clé (« key » : appli, homebrew, ROM).
    const std::string tid = body["title_id"].as_string().empty() ? body["key"].as_string() : body["title_id"].as_string();
    if (tid.empty() || tid.size() > 512 || (body["key"].as_string().empty() && (tid.size() > 16 || tid.find_first_of("/.") != std::string::npos))) { error = "élément inconnu"; return Json(); }
    const bool on = body["on"].as_bool(true);
    Settings s = settings();
    s.ignored.erase(std::remove(s.ignored.begin(), s.ignored.end(), tid), s.ignored.end());
    if (on) s.ignored.push_back(tid);
    set_settings(s);
    Json out = Json::object();
    out.set("ignored", on);
    std::int64_t trashed = 0, refused = 0;
    if (on && body["trash"].as_bool()) {
        std::set<std::string> done;  // « place|bundle » déjà traités (une sauvegarde peut apparaître deux fois)
        auto trash = [&](const std::string& place, const std::string& bundle) {
            if (!done.insert(place + "|" + bundle).second) return;
            Json req = Json::object();
            req.set("place", place);
            req.set("bundle", bundle);
            req.set("confirm", true);
            req.set("last_copy_ok", true);  // 3.2.63 : « Ignorer ce jeu » et ses copies, demandé explicitement
            std::string err;
            version_action("delete", req, err);
            if (err.empty()) ++trashed; else { ++refused; log("ignore %s: %s %s", tid.c_str(), bundle.c_str(), err.c_str()); }
        };
        // Sauvegardes de parties (tous comptes) …
        const Json ov = saves_overview(true);
        for (const auto& e : ov["entries"].items())
            if (e["title_id"].as_string() == tid || e["item"].as_string() == tid)
                for (const auto& b : e["backups"].items()) trash(b["place"].as_string(), b["bundle"].as_string());
        // … et backups complets (jeu, appli, homebrew, ROM) de chaque disque et NAS.
        std::vector<std::string> place_ids;
        { MuGuard l(mu_, __FILE__, __LINE__); for (const auto& pl : places_) if (pl.type == Place::Type::usb) place_ids.push_back(pl.id); }
        for (const auto& r : remotes_->list()) if (r.type != "switch" && r.for_backups() && remotes_->same_as(r.id, "backups").empty()) place_ids.push_back(r.id);  // NAS / FTP de backups (un même NAS une fois)
        for (const auto& pid : place_ids) {
            const Json idx = backups_json(pid);
            for (const auto& b : idx["backups"].items())
                if ((!b["title_id"].as_string().empty() && b["title_id"].as_string() == tid) || b["key"].as_string() == tid) trash(pid, b["bundle"].as_string());
        }
    }
    out.set("trashed", trashed);
    out.set("refused", refused);
    log("ignore title=%s on=%d trashed=%lld refused=%lld", tid.c_str(), on ? 1 : 0, static_cast<long long>(trashed), static_cast<long long>(refused));
    return out;
}

// ---- Joueurs : un joueur = un ou plusieurs identifiants de compte (formatage, autre console) --------------------
// Le joueur de la console = ses comptes + les identifiants déclarés « à moi » (my_accounts). Les autres identifiants
// vus dans les sauvegardes lues sont listés avec ce qu'on sait d'eux et une suggestion quand des indices montrent que
// c'est la même personne (même contenu de partie sous les deux identifiants = sauvegarde restaurée).
static std::string up_id(std::string id) {
    if (id.rfind("0x", 0) == 0 || id.rfind("0X", 0) == 0) id = id.substr(2);
    for (auto& c : id) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    while (id.size() < 16 && !id.empty()) id = "0" + id;
    return id;
}

Json Engine::players(bool quick) {
    const Settings cfg = settings();
    const Json stats = quick ? Json::object() : saves::account_stats(dir_);
    std::map<std::string, std::string> titles_name;
    { MuGuard l(mu_, __FILE__, __LINE__); for (const auto& it : items_) if (!it.title_id.empty()) titles_name.emplace(it.title_id, it.title); }
    auto describe = [&](const std::string& id, const std::string& name, bool current) {
        Json a = Json::object();
        const Json& st = stats[id];
        a.set("account_id", id);
        const auto n = cfg.account_names.find(id);
        const std::string known = identities_->name(id);  // nom noté par l'app (console, backups, registres des disques)
        a.set("name", n != cfg.account_names.end() ? n->second : !name.empty() ? name : known);
        a.set("known_name", known);
        a.set("current", current);
        a.set("images", st["images"].as_int());
        a.set("first", st["first"].as_int());
        a.set("last", st["last"].as_int());
        a.set("games", static_cast<std::int64_t>(st["titles"].size()));
        return a;
    };
    std::set<std::string> mine;
    Json players = Json::array();
    for (const auto& acc : accounts::list()) {
        const std::string main = up_id(acc.account_id);
        if (main.empty()) continue;
        Json p = Json::object();
        p.set("name", acc.name.empty() ? acc.user_id : acc.name);
        p.set("user_id", acc.user_id);
        p.set("console", true);
        Json accs = Json::array();
        accs.push(describe(main, acc.name, true));
        mine.insert(main);
        for (const auto& alias : cfg.my_accounts) {
            const std::string id = up_id(alias);
            if (mine.insert(id).second) accs.push(describe(id, "", false));
        }
        p.set("accounts", accs);
        players.push(p);
    }
    // Autres identifiants : ce qu'on en sait, et les jeux en commun avec le joueur de la console.
    Json others = Json::array();
    for (const auto& [id, st] : stats.members()) {
        if (mine.count(id)) continue;
        Json o = describe(id, "", false);
        std::int64_t shared = 0, identical = 0;
        Json same = Json::array();
        for (const auto& [tid, fps] : st["titles"].members()) {
            bool common = false, equal = false;
            for (const auto& m : mine) {
                const Json& theirs = stats[m]["titles"][tid];
                if (!theirs.is_array()) continue;
                common = true;
                for (const auto& f : fps.items()) for (const auto& g : theirs.items()) if (f.as_string() == g.as_string()) equal = true;
            }
            if (common) ++shared;
            if (equal) { ++identical; if (same.size() < 8) { const auto tn = titles_name.find(tid); same.push(tn != titles_name.end() ? tn->second : tid); } }
        }
        o.set("shared_games", shared);
        o.set("identical_games", identical);
        o.set("identical_titles", same);
        // Suggestion : au moins un jeu au contenu identique sous les deux identifiants (restauration d'une sauvegarde).
        if (identical > 0 && players.size() > 0) {
            o.set("suggest_player", players[0]["name"]);
            o.set("reason", "identical_content");
        }
        others.push(o);
    }
    Json out = Json::object();
    out.set("players", players);
    out.set("others", others);
    if (quick) out.set("pending", true);  // les copies et les autres identifiants arrivent à la lecture suivante
    return out;
}

// link {account_id, on} : déclarer (ou retirer) un identifiant comme étant le joueur de la console ;
// name {account_id, name} : donner un nom lisible à un identifiant.
Json Engine::player_action(const std::string& action, const Json& body, std::string& error) {
    const std::string id = up_id(body["account_id"].as_string());
    if (id.size() != 16 || id.find_first_not_of("0123456789ABCDEF") != std::string::npos) { error = "identifiant invalide"; return Json(); }
    Settings s = settings();
    if (action == "link") {
        auto same = [&](const std::string& x) { return up_id(x) == id; };
        s.my_accounts.erase(std::remove_if(s.my_accounts.begin(), s.my_accounts.end(), same), s.my_accounts.end());
        if (body["on"].as_bool(true)) s.my_accounts.push_back(id);
    } else if (action == "name") {
        const std::string n = body["name"].as_string();
        if (n.empty()) s.account_names.erase(id);
        else if (n.size() <= 64) s.account_names[id] = n;
        else { error = "nom trop long"; return Json(); }
    } else { error = "action inconnue"; return Json(); }
    set_settings(s);
    return players();
}

bool Engine::send_save(const std::string& instance, const std::string& place_id, const std::string& bundle_name, const std::string& title_id,
                       const std::string& target_user, std::string& send_id, std::string& error) {
    std::lock_guard<std::recursive_mutex> legacy(legacy_sync_mu_);
    if (!legacy_save_sync_allowed()) { error = "native save sync owns save transfers; use Sync before playing"; return false; }
    if (!link_) { error = "liaison indisponible"; return false; }
    if (bundle_name.empty() || bundle_name.find("..") != std::string::npos || title_id.empty()) { error = "sauvegarde invalide"; return false; }
    // Où sont les images : un disque de la console, ou le NAS.
    std::string remote_id, bundle_path;
    if (place_id.rfind("remote:", 0) == 0) {
        store::Remote rm;
        if (!remotes_->find(place_id, rm)) { error = "appareil inconnu"; return false; }
        std::string root = rm.ftp.root.empty() ? "/" : rm.ftp.root;
        if (root.size() > 1 && root.back() == '/') root.pop_back();
        remote_id = place_id;
        bundle_path = bundle_name.find('/') == std::string::npos ? fs::join(pbc_dir(root), bundle_name) : fs::join(root, bundle_name);
    } else {
        Place place;
        if (!resolve_place(place_id, place, error)) return false;
        std::string folder;
        if (!places::backup_folder(place, settings().custom_folder, folder)) { error = "dossier introuvable"; return false; }
        bundle_path = fs::join(folder, bundle_name);
    }
    send_id = random_id(6);
    {
        Json s = Json::object();
        std::string game = title_id, item_key;
        {
            MuGuard l(mu_, __FILE__, __LINE__);
            for (const auto& it : items_) if (it.title_id == title_id) { game = it.title; item_key = it.key; break; }
        }
        std::string peer = instance;
        const Json peers = link_->peers();  // copie gardée en vie pendant la boucle
        for (const auto& p : peers.items()) if (p["instance"].as_string() == instance && !p["name"].as_string().empty()) peer = p["name"].as_string();
        s.set("game", game); s.set("item", item_key); s.set("peer", peer);
        s.set("bytes_done", static_cast<std::int64_t>(0)); s.set("bytes_total", static_cast<std::int64_t>(0));
        s.set("instance", instance); s.set("title_id", title_id); s.set("state", "running"); s.set("step", "preparing");
        s.set("files_done", static_cast<std::int64_t>(0)); s.set("files_total", static_cast<std::int64_t>(0)); s.set("started", now_unix());
        std::lock_guard<std::mutex> l(sends_mu_);
        sends_.set(send_id, s);
    }
    auto set = [this, send_id](const char* k, const Json& v) { std::lock_guard<std::mutex> l(sends_mu_); Json s = sends_[send_id]; s.set(k, v); sends_.set(send_id, s); };
    const auto reservation = legacy_transfer_reservation_locked();
    std::thread([this, instance, remote_id, bundle_path, title_id, target_user, send_id, set, reservation] {
        (void)reservation;  // Retain the handoff reservation through the remote restore request.
        const std::string staging = fs::join(fs::join(dir_, "link-send"), send_id);
        fs::remove_tree(fs::host(staging));
        fs::mkdirs(fs::host(staging));
        auto fail = [&](const std::string& e) { set("state", "failed"); set("error", e); fs::remove_tree(fs::host(staging)); log("link send %s failed: %s", send_id.c_str(), e.c_str()); };
        std::string err;
        std::unique_ptr<store::Store> st;
        if (!remote_id.empty()) st = remotes_->open(remote_id, err);
        else st = store::local();
        if (!st) { fail((err.empty() ? std::string("appareil injoignable") : msgf("appareil injoignable : %s", msg_text(err)))); return; }
        std::atomic<bool> stop{false};
        const auto files = saves::fetch_images(*st, bundle_path, staging, title_id, "", [](const backup::Progress&) {}, stop, err, true);  // PS4 aussi (image + clé .bin)
        if (files.empty()) { fail(err.empty() ? std::string("aucune image dans cette copie") : err); return; }
        set("files_total", static_cast<std::int64_t>(files.size()));
        std::int64_t total = 0, sent = 0;
        for (const auto& path : files) { struct ::stat sb{}; if (::stat(fs::host(path).c_str(), &sb) == 0) total += sb.st_size; }
        set("bytes_total", total);
        set("step", "sending");
        int done = 0;
        for (const auto& path : files) {
            const std::string name(fs::basename(path));
            if (!link_->upload(instance, send_id, name, fs::host(path), err)) { fail(name + " : " + err); return; }
            struct ::stat sb{};
            if (::stat(fs::host(path).c_str(), &sb) == 0) sent += sb.st_size;
            set("files_done", static_cast<std::int64_t>(++done));
            set("bytes_done", sent);
        }
        set("step", "restoring");
        Json b = Json::object(), out;
        b.set("transfer", send_id); b.set("title_id", title_id); b.set("user_id", target_user);
        if (!link_->call(instance, "POST", "/api/v2/link/inbox/restore", b, out, err)) { fail(err); return; }
        set("remote_task", out["task"]);
        set("state", "done");
        fs::remove_tree(fs::host(staging));
        log("link send %s done files=%d", send_id.c_str(), done);
    }).detach();
    return true;
}

Json Engine::link_sends() const { std::lock_guard<std::mutex> l(sends_mu_); return sends_; }

bool Engine::peer_fs_path(const std::string& place_id, const std::string& rel, std::string& path, std::string& error) {
    if (rel.size() > 1024 || rel.find('\0') != std::string::npos || (!rel.empty() && rel[0] == '/')) { error = "chemin invalide"; return false; }
    for (std::size_t s = 0; s <= rel.size();) {  // aucun segment « .. » ni « . »
        const auto e = rel.find('/', s);
        const std::string seg = rel.substr(s, e == std::string::npos ? std::string::npos : e - s);
        if (seg == ".." || seg == ".") { error = "chemin invalide"; return false; }
        if (e == std::string::npos) break;
        s = e + 1;
    }
    Place place;
    // « files:<disque> » : « Fichiers » depuis l'autre PS5 — tout le disque, sauf le dossier d'état du moteur.
    if (place_id.rfind("files:", 0) == 0) {
        if (!resolve_place(place_id.substr(6), place, error)) return false;
        path = rel.empty() ? place.mount : fs::join(place.mount, rel);
        if (forbidden_local(path)) { error = "dossier réservé au moteur"; return false; }
        return true;
    }
    if (!resolve_place(place_id, place, error)) return false;
    std::string folder;
    if (!places::backup_folder(place, settings().custom_folder, folder)) { error = "dossier PBC Backup impossible à créer"; return false; }
    path = rel.empty() ? folder : fs::join(folder, rel);
    return true;
}

bool Engine::peer_fs_op(const Json& b, Json& out, std::string& error) {
    std::string path;
    if (!peer_fs_path(b["place"].as_string(), b["rel"].as_string(), path, error)) return false;
    const std::string op = b["op"].as_string();
    out = Json::object();
    if (op == "mkdirs") { if (!fs::mkdirs(fs::host(path))) { error = "dossier impossible"; return false; } return true; }
    if (op == "commit") {  // <rel>.part → <rel>
        if (std::rename(fs::host(path + ".part").c_str(), fs::host(path).c_str()) != 0) { error = "validation impossible"; return false; }
        return true;
    }
    if (op == "abort") { fs::remove_tree(fs::host(path + ".part")); return true; }
    if (op == "stat") {
        fs::Entry e;
        out.set("exists", fs::stat(fs::host(path), e));
        out.set("name", e.name); out.set("dir", e.dir); out.set("size", static_cast<std::int64_t>(e.size)); out.set("mtime", e.mtime);
        return true;
    }
    if (op == "list") {
        std::vector<fs::Entry> es;
        if (!fs::list(fs::host(path), es)) { error = "dossier illisible"; return false; }
        Json a = Json::array();
        for (const auto& e : es) { if (forbidden_local(fs::join(path, e.name))) continue; Json x = Json::object(); x.set("name", e.name); x.set("dir", e.dir); x.set("size", static_cast<std::int64_t>(e.size)); x.set("mtime", e.mtime); a.push(x); }
        out.set("entries", a);
        return true;
    }
    if (op == "space") {
        fs::Space sp;
        if (!fs::space(fs::host(path), sp)) { error = "place inconnue"; return false; }
        out.set("free", static_cast<std::int64_t>(sp.free)); out.set("total", static_cast<std::int64_t>(sp.total));
        return true;
    }
    if (op == "remove") { if (!fs::remove_tree(fs::host(path))) { error = "suppression impossible"; return false; } return true; }
    if (op == "rename") {
        std::string to;
        if (!peer_fs_path(b["place"].as_string(), b["to"].as_string(), to, error)) return false;
        if (std::rename(fs::host(path).c_str(), fs::host(to).c_str()) != 0) { error = "renommage impossible"; return false; }
        return true;
    }
    error = "opération inconnue";
    return false;
}

// Format d'installation d'une image. En automatique : selon les montages OBSERVÉS sur cette console
// (journal ShadowMountPlus) — si ce format a échoué ici sans jamais réussir, image non compressée ;
// sinon le jeu reste tel quel. Aucune règle par firmware : un seul constat ne fait pas une règle.
static std::string install_format(const std::string& asked, const std::string& image) {
    if (asked == "ffpfsc" || asked == "exfat" || asked == "keep") return asked;
    const auto dot = image.rfind('.');
    const std::string ext = dot == std::string::npos ? std::string() : image.substr(dot + 1);
    const Json seen = images::observed_mounts();
    if (ext == "ffpfsc" && seen[ext]["failed"].as_int() > 0 && seen[ext]["ok"].as_int() == 0) return "exfat";
    return "keep";
}

bool Engine::install_backup(const std::string& place_id, const std::string& bundle_name, const std::string& target, const std::string& format, const std::string& user_id, Json& tasks, std::string& error, bool drop_copy, bool replace, bool allow_save_restore, bool local_reviewed) {
    if (bundle_name.empty() || bundle_name.find("..") != std::string::npos || bundle_name.find('/') != std::string::npos) { error = "copie invalide"; return false; }
    Place place;
    if (!resolve_place(place_id, place, error)) return false;
    std::string folder;
    if (!places::backup_folder(place, settings().custom_folder, folder)) { error = "dossier introuvable"; return false; }
    const std::string bundle = fs::join(folder, bundle_name);
    std::string text;
    Json m;
    if (!fs::read(fs::host(fs::join(bundle, "manifest.json")), text) || !Json::parse(text, m)) { error = "copie illisible (manifeste)"; return false; }
    if (!fs::exists(fs::host(fs::join(bundle, "complete"))) && !fs::exists(fs::host(fs::join(bundle, "_pbc/complete")))) { error = "copie incomplète"; return false; }
    const bool has_save = native_sync::archive_has_save_component(m);
    // A paired legacy sender must not turn a game install into an unchecked
    // live-save restore after the native workflow has taken ownership.
    if (has_save && !allow_save_restore) { error = "native save sync owns incoming saves; use Sync before playing"; return false; }
    tasks = Json::array();
    std::string tid = m["item"]["title_id"].as_string();
    bool app = false;
    for (const auto& c : m["components"].items()) {
        if (c["part"].as_string() != "app") continue;
        const std::string image = c["meta"]["image"].as_string();
        if (image.empty()) {
            // Jeu en dossier (data/app/<ID>/) : tel quel → dossier recopié dans le dossier de jeux (le plus compatible,
            // ShadowMountPlus lit les dossiers) ; .exfat → image créée depuis le dossier ; .ffpfsc → dossier compressé.
            std::string dir;
            {
                std::vector<fs::Entry> es;
                fs::list(fs::host(fs::join(bundle, "data/app")), es);
                for (const auto& e : es) if (e.dir && e.name != "image" && e.name != "registration") { dir = fs::join(fs::join(bundle, "data/app"), e.name); break; }
            }
            if (dir.empty() || !fs::exists(fs::host(fs::join(dir, "sce_sys/param.json")))) { error = "dossier du jeu absent de la copie"; return false; }
            const std::string id = tid.empty() ? std::string(fs::basename(dir)) : tid;
            const std::string fmt = format == "exfat" || format == "ffpfsc" ? format : "keep";
            const std::string to = target.empty() ? std::string("internal") : target;
            Place tp;
            std::string e2;
            if (!resolve_place(to, tp, e2)) { error = e2; return false; }
            const std::string root = images::games_root(tp.mount);
            const std::string dst = fs::join(root, fmt == "exfat" ? id + ".exfat" : fmt == "ffpfsc" ? id + ".ffpfsc" : id);
            // Droits d'origine notés dans le manifeste (chemin relatif au dossier du jeu) : un transport les perd.
            std::map<std::string, unsigned> modes;
            {
                const std::string pre = "app/" + std::string(fs::basename(dir)) + "/";
                for (const auto& f : m["files"].items())
                    if (f.has("mode") && f["path"].as_string().rfind(pre, 0) == 0) modes[f["path"].as_string().substr(pre.size())] = static_cast<unsigned>(f["mode"].as_int());
            }
            auto fix_perms = [&](const std::string& where) {
                const perms::Report pr = perms::apply_app(fs::host(where), modes);
                log("install_backup: droits %s exécutables=%d corrigés=%d %s", where.c_str(), pr.exec_files, pr.fixed, pr.ok() ? "ok" : pr.summary().c_str());
                if (!pr.ok()) error = msgf("copie vérifiée, mais droits d'exécution impossibles à appliquer : %s — l'appli ne pourrait pas démarrer", pr.summary());
                return pr.ok();
            };
            std::string previous;
            if (replace && fmt == "keep" && fs::exists(fs::host(dst))) {
                // Mise à jour d'une appli (synchro des applis) : l'ancienne version est mise de côté, à côté ; elle part
                // une fois la nouvelle installée et vérifiée, ou reprend sa place si quelque chose échoue.
                previous = fs::join(std::string(fs::dirname(dst)), ".pbc-previous-" + id);
                fs::remove_tree(fs::host(previous));
                if (::rename(fs::host(dst).c_str(), fs::host(previous).c_str()) != 0) { error = "ancienne version impossible à mettre de côté"; return false; }
                log("install_backup: ancienne version de %s mise de côté (%s)", id.c_str(), previous.c_str());
            }
            if (fs::exists(fs::host(dst))) {  // déjà là (installation reprise) : droits relus, puis l'inscription
                if (fmt == "keep" && !fix_perms(dst)) return false;
                if (fmt == "keep") { if (!images::register_folder(id, dst, error)) return false; }
                else if (!images::register_image(id, dst, error)) return false;
                app = true;
                continue;
            }
            if (drop_copy && fmt == "keep" && ::rename(fs::host(dir).c_str(), fs::host(dst).c_str()) == 0) {  // même disque : renommage
                log("install_backup: dossier déplacé (renommage) %s -> %s", dir.c_str(), dst.c_str());
                if (!fix_perms(dst)) {  // le renommage garde les droits du transport (souvent 0666)
                    if (!previous.empty()) { ::rename(fs::host(dst).c_str(), fs::host(dir).c_str()); ::rename(fs::host(previous).c_str(), fs::host(dst).c_str()); }
                    return false;
                }
                if (!previous.empty()) fs::remove_tree(fs::host(previous));  // nouvelle version en place : l'ancienne part
                if (!images::register_folder(id, dst, error)) return false;
                app = true;
                continue;
            }
            Json b = Json::object();
            b.set("source", dir);
            b.set("mount", true);
            b.set("target", to);
            if (fmt == "exfat") b.set("type", "make_image");
            else if (fmt == "ffpfsc") b.set("type", "compress");
            else { b.set("type", "transfer"); b.set("to", to); b.set("mode", "copy"); b.set("verify", true); b.set("output", dst); if (!previous.empty()) b.set("previous", previous); }
            std::string tidk;
            if (!image_task(b, tidk, error)) return false;
            tasks.push(tidk);
            app = true;
            continue;
        }
        const std::string src = fs::join(fs::join(bundle, "data/app/image"), std::string(fs::basename(image)));
        if (!fs::exists(fs::host(src))) { error = "image du jeu absente de la copie"; return false; }
        const std::string fmt = install_format(format, image);
        const bool src_ffpfsc = std::string(fs::basename(image)).find(".ffpfsc") != std::string::npos;
        // Nom de l'image installée selon le format choisi.
        std::string out_name(fs::basename(image));
        if (fmt == "exfat" && src_ffpfsc) out_name = (tid.empty() ? out_name.substr(0, out_name.size() - 7) : tid) + ".exfat";
        if (fmt == "ffpfsc" && !src_ffpfsc) { const auto d = out_name.rfind('.'); out_name = (d == std::string::npos ? out_name : out_name.substr(0, d)) + ".ffpfsc"; }
        // Même image déjà sur le disque visé (installation reprise) : pas de nouvelle copie, juste l'inscription.
        {
            Place tp;
            std::string e2;
            if (resolve_place(target.empty() ? std::string("internal") : target, tp, e2)) {
                const std::string dst = fs::join(images::games_root(tp.mount), out_name);
                struct ::stat a {}, b2 {};
                if (::stat(fs::host(dst).c_str(), &a) == 0 && ::stat(fs::host(src).c_str(), &b2) == 0 && (a.st_size == b2.st_size || out_name != std::string(fs::basename(image)))) {
                    if (!images::register_image(tid, dst, error)) return false;
                    app = true;
                    continue;
                }
            }
        }
        const std::string to = target.empty() ? std::string("internal") : target;
        // Tel quel, copie de transit sur le même disque : un simple renommage (instantané, rien n'est recopié) — le jeu
        // a déjà été vérifié à son arrivée. Autre disque (ou copie à garder) : copie vérifiée comme avant.
        if (drop_copy && !(fmt == "exfat" && src_ffpfsc) && !(fmt == "ffpfsc" && !src_ffpfsc)) {
            Place tp;
            std::string e3;
            if (resolve_place(to, tp, e3)) {
                const std::string root = images::games_root(tp.mount), dst = fs::join(root, out_name);
                fs::mkdirs(fs::host(root));
                if (::rename(fs::host(src).c_str(), fs::host(dst).c_str()) == 0) {
                    ::rename((fs::host(src) + ".vhash").c_str(), (fs::host(dst) + ".vhash").c_str());
                    log("install_backup: image déplacée (renommage) %s -> %s", src.c_str(), dst.c_str());
                    if (!images::register_image(tid, dst, error)) return false;
                    app = true;
                    continue;
                }
            }
        }
        Json b = Json::object();
        b.set("source", src);
        b.set("mount", true);  // ShadowMountPlus monte l'image et inscrit le jeu
        if (fmt == "exfat" && src_ffpfsc) {         // décompression vers une image non compressée
            b.set("type", "uncompress");
            b.set("to", "exfat");
            b.set("target", to);
        } else if (fmt == "ffpfsc" && !src_ffpfsc) {  // compression vers .ffpfsc
            b.set("type", "compress");
            b.set("target", to);
        } else {                                     // tel quel : copie vérifiée
            b.set("type", "transfer");
            b.set("to", to);
            b.set("mode", "copy");
            b.set("verify", true);
        }
        std::string id;
        if (!image_task(b, id, error)) return false;
        tasks.push(id);
        app = true;
    }
    // Backport du jeu : remis à sa place d'origine (backports/<ID>) s'il n'y en a pas déjà un — jamais écrasé.
    for (const auto& c : m["components"].items()) {
        if (c["part"].as_string() != "backport") continue;
        const std::string to = c["restore_to"].as_string();
        std::string from;
        {
            std::vector<fs::Entry> es;
            fs::list(fs::host(fs::join(bundle, "data/backport")), es);
            for (const auto& e : es) if (e.dir) { from = fs::join(fs::join(bundle, "data/backport"), e.name); break; }
        }
        if (to.empty() || from.empty() || to.find("/backports/") == std::string::npos) continue;
        if (fs::exists(fs::host(to))) { log("install_backup: backport déjà présent, gardé tel quel : %s", to.c_str()); continue; }
        fs::mkdirs(fs::host(std::string(fs::dirname(to))));
        if (::rename(fs::host(from).c_str(), fs::host(to).c_str()) != 0) {  // autre disque : copie
            std::function<bool(const std::string&, const std::string&)> cp = [&](const std::string& a, const std::string& b) -> bool {
                fs::mkdirs(fs::host(b));
                std::vector<fs::Entry> es;
                if (!fs::list(fs::host(a), es)) return false;
                for (const auto& e : es) {
                    const std::string sa = fs::join(a, e.name), sb = fs::join(b, e.name);
                    if (e.dir) { if (!cp(sa, sb)) return false; continue; }
                    // Par morceaux (avant : le fichier entier en mémoire, jusqu'à 1 Go) ; nom temporaire puis renommage.
                    const std::string tmp = fs::host(sb) + ".pbc-tmp";
                    FILE* in = std::fopen(fs::host(sa).c_str(), "rb");
                    FILE* out = in ? std::fopen(tmp.c_str(), "wb") : nullptr;
                    bool ok = in && out;
                    char buf[65536];
                    for (std::size_t n; ok && (n = std::fread(buf, 1, sizeof buf, in)) > 0;) ok = std::fwrite(buf, 1, n, out) == n;
                    if (in) { ok = ok && !std::ferror(in); std::fclose(in); }
                    if (out) { ok = std::fflush(out) == 0 && ok; std::fclose(out); }
                    if (!ok || ::rename(tmp.c_str(), fs::host(sb).c_str()) != 0) { ::unlink(tmp.c_str()); return false; }
                }
                return true;
            };
            if (!cp(from, to)) { log("install_backup: backport non copié : %s", to.c_str()); continue; }
        }
        log("install_backup: backport installé : %s", to.c_str());
        app = true;
    }
    // Sauvegarde : restaurée re-signée pour le compte de cette console (premier compte si non précisé).
    if (has_save && !tid.empty()) {
        std::unique_lock<std::recursive_mutex> legacy;
        if (!local_reviewed) {
            legacy = std::unique_lock<std::recursive_mutex>(legacy_sync_mu_);
            if (!legacy_save_sync_allowed()) { error = "native save sync owns incoming saves; use Sync before playing"; return false; }
        }
        std::string uid = user_id;
        if (uid.empty()) for (const auto& a : accounts::list()) { uid = a.user_id; break; }
        std::string id, e2;
        if (uid.size() == 8 && restore_save(place_id, bundle_name, uid, tid, true, id, e2, false, "", local_reviewed)) tasks.push(id);
        else log("install_backup: save not restored: %s", e2.c_str());
    }
    if (!app && !has_save) { error = "rien à installer dans cette copie"; return false; }
    // Copie de transit (jeu reçu d'une autre PS5) : une fois le jeu installé et sa sauvegarde restaurée, elle est retirée
    // de « PBC Backup » — le jeu n'existe qu'une fois, dans le dossier de jeux. Gardée si une étape échoue.
    if (drop_copy) {
        std::vector<std::string> ids;
        for (const auto& t : tasks.items()) ids.push_back(t.as_string());
        std::thread([this, ids, bundle] {
            for (;;) {
                std::this_thread::sleep_for(std::chrono::seconds(3));
                bool pending = false, failed = false;
                for (const auto& id : ids) {
                    bool found = false;
                    if (tasks::Task x; queue_->get(id, x)) {
                        found = true;
                        if (x.state == tasks::State::failed || x.state == tasks::State::cancelled) failed = true;
                        else if (x.state != tasks::State::done) pending = true;
                    }
                    if (!found) failed = true;
                }
                if (failed) { log("install_backup: étape en échec, copie de transit gardée : %s", bundle.c_str()); return; }
                if (pending) continue;
                log("install_backup: installé, copie de transit retirée : %s", bundle.c_str());
                fs::remove_tree(fs::host(bundle));
                return;
            }
        }).detach();
    }
    return true;
}

bool Engine::send_game(const std::string& peer_place, const std::string& item_key, const std::string& format, const std::string& remote_user, std::string& send_id, std::string& error, bool keep_copy, bool replace) {
    return send_item(peer_place, item_key, false, format, "", remote_user, send_id, error, keep_copy, replace);
}

// Envoyer à une PS5 jumelée : le jeu (copie puis installation là-bas) ou seulement sa sauvegarde actuelle
// (copie de la sauvegarde puis restauration là-bas sur le compte choisi, re-signée si l'identifiant diffère).
bool Engine::send_item(const std::string& peer_place, const std::string& item_key, bool save_only, const std::string& format,
                       const std::string& account, const std::string& remote_user, std::string& send_id, std::string& error, bool keep_copy, bool replace) {
    std::lock_guard<std::recursive_mutex> legacy(legacy_sync_mu_);
    const bool legacy_allowed = legacy_save_sync_allowed();
    if (save_only && !legacy_allowed) { error = "native save sync owns save transfers; use Sync before playing"; return false; }
    std::string inst, remote_place;
    if (!store::parse_peer_id(peer_place, inst, remote_place)) { error = "destination invalide"; return false; }
    if (!link_) { error = "liaison indisponible"; return false; }
    Item item;
    if (!find_item(item_key, item)) { error = "élément introuvable"; return false; }
    std::string backup_id, title_id = item.title_id;
    if (save_only && title_id.empty()) { error = "jeu inconnu"; return false; }
    std::vector<Part> parts;
    if (save_only) parts.push_back(Part::save);
    else if (!legacy_allowed) {
        for (const auto& component : item.components)
            if (component.part != Part::save && std::find(parts.begin(), parts.end(), component.part) == parts.end()) parts.push_back(component.part);
        if (parts.empty()) { error = "native save sync owns this save-only transfer; use Sync before playing"; return false; }
    }
    const std::string item_title = item.title;
    bool legacy_archive_has_save = save_only;
    for (const auto& component : item.components) legacy_archive_has_save = legacy_archive_has_save || component.part == Part::save;
    legacy_archive_has_save = legacy_archive_has_save && legacy_allowed;
    const auto reservation = legacy_archive_has_save ? legacy_transfer_reservation_locked() : std::shared_ptr<void>();
    if (!backup_item(std::move(item), parts, peer_place, backup_id, error, account)) return false;  // copie vérifiée vers le disque de l'autre
    send_id = random_id(6);
    {
        Json s = Json::object();
        std::string game = item_title.empty() ? item_key : item_title;
        std::string peer = inst;
        const Json peers = link_->peers();
        for (const auto& p : peers.items()) if (p["instance"].as_string() == inst && !p["name"].as_string().empty()) peer = p["name"].as_string();
        s.set("game", game); s.set("item", item_key); s.set("peer", peer); s.set("instance", inst);
        s.set("state", "running"); s.set("step", "sending"); s.set("started", now_unix()); s.set("backup_task", backup_id);
        s.set("bytes_done", static_cast<std::int64_t>(0)); s.set("bytes_total", static_cast<std::int64_t>(0));
        s.set("files_done", static_cast<std::int64_t>(0)); s.set("files_total", static_cast<std::int64_t>(0));
        std::lock_guard<std::mutex> l(sends_mu_);
        sends_.set(send_id, s);
    }
    auto set = [this, send_id](const char* k, const Json& v) { std::lock_guard<std::mutex> l(sends_mu_); Json s = sends_[send_id]; s.set(k, v); sends_.set(send_id, s); };
    if (save_only) set("kind", "save");
    std::thread([this, inst, remote_place, backup_id, format, save_only, title_id, remote_user, keep_copy, replace, reservation, set] {
        (void)reservation;  // Keep native takeover from committing during this legacy transfer.
        // 1. La copie : on suit la tâche de backup (son avancement devient celui de l'envoi).
        std::string bundle;
        for (;;) {
            std::this_thread::sleep_for(std::chrono::seconds(2));
            tasks::Task t;
            bool found = false;
            found = queue_->get(backup_id, t);
            if (!found) { set("state", "failed"); set("error", "copie introuvable"); return; }
            const Json tj = t.to_json();
            set("bytes_done", tj["progress"]["bytes_done"]); set("bytes_total", tj["progress"]["bytes_total"]);
            set("files_done", tj["progress"]["files_done"]); set("files_total", tj["progress"]["files_total"]);
            if (t.state == tasks::State::done) { bundle = t.bundle; break; }
            if (t.state == tasks::State::failed || t.state == tasks::State::cancelled) { set("state", "failed"); set("error", t.error.empty() ? std::string("copie interrompue") : t.error); return; }
        }
        // 2a. Sauvegarde seule : restauration demandée à l'autre console, sur le compte choisi (re-signée si besoin).
        if (save_only) {
            set("step", "restoring");
            Json b = Json::object(), out;
            b.set("type", "restore_save"); b.set("place", remote_place); b.set("bundle", std::string(fs::basename(bundle)));
            b.set("title_id", title_id); b.set("user_id", remote_user); b.set("allow_resign", true);
            std::string err;
            if (!link_->call(inst, "POST", "/api/v2/tasks", b, out, err)) { set("state", "failed"); set("error", "restauration : " + err); return; }
            set("remote_task", out["id"]);
            { Json fg; std::string e5; if (link_->call(inst, "GET", "/api/v2/app/foreground", Json::object(), fg, e5) && fg["open"].as_bool()) set("foreground", fg); }
            set("state", "done");
            return;
        }
        // 2. L'installation, demandée à l'autre console (même disque que la copie).
        set("step", "installing");
        Json b = Json::object(), out;
        b.set("place", remote_place); b.set("bundle", std::string(fs::basename(bundle))); b.set("target", remote_place);
        b.set("format", format.empty() ? std::string("auto") : format);  // l'autre PS5 convertit selon son système
        if (!remote_user.empty()) b.set("user_id", remote_user);           // compte choisi pour la sauvegarde du jeu
        b.set("drop_copy", !keep_copy);  // pas de doublon : la copie de transit part une fois le jeu installé
        if (replace) b.set("replace", true);  // mise à jour : remplace la version installée là-bas (jamais en double)
        std::string err;
        if (!link_->call(inst, "POST", "/api/v2/backups/install", b, out, err)) { set("state", "failed"); set("error", "installation : " + err); return; }
        set("remote_tasks", out["tasks"]);
        // Application ouverte là-bas (souvent Backup Center) : l'interface proposera de la fermer pour que le jeu apparaisse.
        { Json fg; std::string e5; if (link_->call(inst, "GET", "/api/v2/app/foreground", Json::object(), fg, e5) && fg["open"].as_bool()) set("foreground", fg); }
        set("state", "done");
    }).detach();
    return true;
}

bool Engine::restore_inbox(const std::string& transfer, const std::string& title_id, const std::string& user_id, std::string& task_id, std::string& error) {
    std::lock_guard<std::recursive_mutex> legacy(legacy_sync_mu_);
    if (!legacy_save_sync_allowed()) { error = "native save sync owns save transfers; use Sync before playing"; return false; }
    if (transfer.empty() || transfer.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-") != std::string::npos || title_id.empty()) { error = "envoi inconnu"; return false; }
    const std::string dir = fs::join(fs::join(dir_, "inbox"), transfer);
    if (!fs::exists(fs::host(dir))) { error = "envoi inconnu"; return false; }
    // Compte qui reçoit : celui demandé, sinon le premier compte PS5 de cette console.
    std::string uid = user_id;
    if (uid.empty()) for (const auto& a : accounts::list()) { uid = a.user_id; break; }
    if (uid.size() != 8) { error = "aucun compte sur cette console"; return false; }
    Json r = Json::object();
    r.set("images_dir", dir);
    r.set("user_id", uid);
    r.set("title_id", title_id);
    r.set("allow_resign", true);  // la copie vient d'une autre console : re-signée pour ce compte (copie de sécurité avant)
    r.set("state_dir", dir_);
    r.set("check_only", false);
    std::string title = title_id, item_key = "title:" + title_id;
    {
        MuGuard l(mu_, __FILE__, __LINE__);
        for (const auto& it : items_) if (it.title_id == title_id) { title = it.title; item_key = it.key; break; }
    }
    r.set("item_key", item_key);
    task_id = queue_->add_restore_save(r, "Reçu d'une autre PS5 · " + title);
    return true;
}

Json Engine::takeover(const std::string& from, const std::string& user_id, const Json& titles, std::string& error, bool local_reviewed) {
    std::string id = from;
    if (id.rfind("0x", 0) == 0 || id.rfind("0X", 0) == 0) id = id.substr(2);
    for (auto& c : id) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (const auto nz = id.find_first_not_of('0'); nz != std::string::npos) id = id.substr(nz);
    if (id.empty() || id.size() > 16 || id.find_first_not_of("0123456789abcdef") != std::string::npos) { error = "identifiant invalide"; return Json(); }
    if (user_id.size() != 8 || user_id.find_first_not_of("0123456789abcdefABCDEF") != std::string::npos) { error = "compte invalide"; return Json(); }
    const Json sum = backups_summary("ps5:" + user_id, false, true);  // réponse exacte, calcul partagé
    const std::string running = images::running_title();
    std::set<std::string> wanted;
    for (const auto& t : titles.items()) wanted.insert(t.as_string());
    Json games = Json::array(), tasks = Json::array();
    for (const auto& g : sum["games"].items()) {
        if (g["full"].as_bool()) continue;
        const Json* best = nullptr;
        for (const auto& c : g["copies"].items()) {
            if (c["owner"].as_string() != id || !c["complete"].as_bool(true) || c["settings_only"].as_bool()) continue;
            const auto play = [](const Json& x) { return x["play_time_seconds"].as_int(-1); };
            if (!best || play(c) > play(*best) || (play(c) == play(*best) && c["created_unix"].as_int() > (*best)["created_unix"].as_int())) best = &c;
        }
        if (!best) continue;
        const Json& con = g["console"];
        const std::int64_t cp = con["progress"]["play_time_seconds"].as_int(-1), bp = (*best)["play_time_seconds"].as_int(-1);
        // Proposée : pas de partie sur la console, ou la copie est plus avancée (temps de jeu), ou plus récente à défaut.
        std::string reason;
        if (!con.is_object()) reason = "no_console_save";
        else if (cp >= 0 && bp > cp) reason = "more_play_time";
        else if (cp < 0 && bp < 0 && (*best)["game_saved_at"].as_int() > con["mtime"].as_int()) reason = "newer";
        Json o = Json::object();
        for (const char* k : {"title_id", "title", "item"}) o.set(k, g[k]);
        Json c2 = Json::object();
        for (const char* k : {"place", "place_label", "bundle", "progress_text", "play_time_seconds", "created_unix", "game_saved_at"}) c2.set(k, (*best)[k]);
        o.set("copy", c2);
        Json cs = Json::object();
        if (con.is_object()) { cs.set("progress_text", con["progress"]["text"]); cs.set("play_time_seconds", con["progress"]["play_time_seconds"]); cs.set("mtime", con["mtime"]); }
        o.set("console", con.is_object() ? cs : Json());
        o.set("suggest", !reason.empty());
        if (!reason.empty()) o.set("reason", reason);
        if (running == g["title_id"].as_string()) o.set("running", true);
        if (wanted.count(g["title_id"].as_string())) {
            if (running == g["title_id"].as_string()) o.set("skipped", "game_running");  // jamais pendant que le jeu tourne
            else {
                std::string tid, err;
                std::unique_lock<std::recursive_mutex> legacy;
                if (!local_reviewed) {
                    legacy = std::unique_lock<std::recursive_mutex>(legacy_sync_mu_);
                    if (!legacy_save_sync_allowed()) err = "native save sync owns save transfers; use Sync before playing";
                }
                if (err.empty() && restore_save((*best)["place"].as_string(), (*best)["bundle"].as_string(), user_id, g["title_id"].as_string(), true, tid, err, false, "", local_reviewed)) { o.set("task", tid); tasks.push(tid); }
                else o.set("error", err);
            }
        }
        games.push(o);
    }
    Json out = Json::object();
    out.set("from", id);
    out.set("user_id", user_id);
    out.set("games", games);
    out.set("tasks", tasks);
    return out;
}

// « Tout comparer » : une tâche de comparaison par jeu dont des copies n'ont pas encore été lues (le cache évite de
// relire les autres). La sauvegarde de la console du jeu en cours n'est jamais ouverte.
Json Engine::compare_all(const std::string& account, std::string& error) {
    const Json sum = backups_summary(account, false, true);  // réponse exacte, calcul partagé
    const std::string running = images::running_title();
    int queued = 0, skipped_running = 0;
    for (const auto& g : sum["games"].items()) {
        if (g["full"].as_bool()) continue;  // backup complet (jeu, appli, ROM) : rien à comparer ici
        if (g["compared"].as_bool() && (!g["console"].is_object() || g["console"]["group"].is_string())) continue;  // déjà tout lu
        const std::string acc = g["account"].as_string();
        Json body = Json::object();
        body.set("title_id", g["title_id"]);
        body.set("user_id", acc.substr(acc.find(':') + 1));
        Json sources = Json::array();
        if (g["console"].is_object()) {
            if (running == g["title_id"].as_string()) ++skipped_running;
            else { Json c = Json::object(); c.set("kind", "console"); sources.push(c); }
        }
        for (const auto& c : g["copies"].items()) {
            if (!c["complete"].as_bool()) continue;
            Json s = Json::object();
            s.set("place", c["place"]);
            s.set("bundle", c["bundle"]);
            sources.push(s);
        }
        if (sources.size() == 0) continue;
        body.set("sources", sources);
        std::string id, err;
        if (inspect_save(body, id, err)) ++queued;
        else log("compare-all %s: %s", g["title_id"].as_string().c_str(), err.c_str());
    }
    Json out = Json::object();
    out.set("queued", queued);
    out.set("skipped_running", skipped_running);
    if (!queued && !skipped_running) error.clear();
    return out;
}

// ---- Gestion des backups : protéger, mesurer, supprimer une version (disque de la console ou NAS) ----
// Une version est désignée par (emplacement, nom relatif). Protégée = fichier témoin « protected » dans son
// dossier (respecté par la rotation et par la suppression). Supprimer exige une confirmation explicite.
std::unique_ptr<store::Store> Engine::version_store(const std::string& place_id, const std::string& bundle, std::string& path, std::string& error) {
    if (bundle.empty() || bundle.find("..") != std::string::npos || bundle[0] == '/') { error = "sauvegarde invalide"; return nullptr; }
    {   // sur un disque d'une PS5 jumelée (restauration demandée depuis elle) : lue à travers la liaison
        std::string inst, pl;
        if (store::parse_peer_id(place_id, inst, pl)) {
            if (!link_) { error = "liaison indisponible"; return nullptr; }
            path = fs::join("/", bundle);
            return store::peer(*link_, inst, pl, "PS5");
        }
    }
    if (place_id.rfind("remote:", 0) == 0) {
        store::Remote r;
        if (!remotes_->find(place_id, r)) { error = "appareil inconnu"; return nullptr; }
        std::string root = r.ftp.root.empty() ? "/" : r.ftp.root;
        if (root.size() > 1 && root.back() == '/') root.pop_back();
        path = bundle.find('/') == std::string::npos ? fs::join(r.folder(), bundle) : fs::join(root, bundle);
        return remotes_->open(place_id, error);
    }
    Place place;
    if (!resolve_place(place_id, place, error)) return nullptr;
    std::string folder;
    if (!places::backup_folder(place, settings().custom_folder, folder)) { error = "dossier introuvable"; return nullptr; }
    path = fs::join(folder, bundle);
    return store::local();
}

// Dossier « PBC Backup » d'un appareil (racine de la corbeille) et chemin d'une version relatif à lui.
void Engine::pbc_root(const std::string& place_id, const std::string& path, std::string& root, std::string& rel) {
    if (place_id.rfind("remote:", 0) == 0) {
        store::Remote r;
        if (remotes_->find(place_id, r)) root = r.folder();  // « <dossier>/PBC Backup », ou le dossier lui-même s'il s'appelle ainsi
        else root = "/PBC Backup";
    } else {
        Place place;
        std::string err;
        if (!resolve_place(place_id, place, err) || !places::backup_folder(place, settings().custom_folder, root)) root = path.substr(0, path.rfind('/'));
    }
    rel = path.rfind(root + "/", 0) == 0 ? path.substr(root.size() + 1) : path.substr(path.rfind('/') + 1);
}

// Corbeille : « <date>/… » plus vieux que 30 jours → supprimés pour de bon.
void Engine::purge_trash(store::Store& st, const std::string& trash, std::int64_t now) {
    std::vector<fs::Entry> days;
    if (!st.list(trash, days)) return;
    const std::string limit = iso_time(now - 30 * 86400).substr(0, 10);
    for (const auto& d : days)
        if (d.dir && d.name.size() == 10 && d.name < limit) { log("trash purge %s/%s", trash.c_str(), d.name.c_str()); st.remove(fs::join(trash, d.name)); }
}

// Contenu de la corbeille d'un appareil : chaque version mise de côté (jour, chemin, nom d'origine).
Json Engine::trash_list(const std::string& place_id, std::string& error) {
    std::string path;
    auto st = version_store(place_id, "x", path, error);
    if (!st) return Json();
    std::string root, rel;
    pbc_root(place_id, path, root, rel);
    const std::string trash = fs::join(root, trash_dir);
    purge_trash(*st, trash, now_unix());
    Json out = Json::array();
    std::vector<fs::Entry> days;
    if (!st->list(trash, days)) return out;
    for (const auto& d : days) {
        if (!d.dir) continue;
        // Une version = un .pbck, ou un dossier daté « …/saves/<date> » (3 niveaux au plus sous le jour).
        std::function<void(const std::string&, const std::string&, int)> walk = [&](const std::string& dir, const std::string& relp, int depth) {
            std::vector<fs::Entry> es;
            if (depth > 5 || !st->list(dir, es)) return;
            for (const auto& x : es) {
                const std::string r = relp.empty() ? x.name : relp + "/" + x.name;
                const bool version = (x.name.size() > 5 && x.name.compare(x.name.size() - 5, 5, ".pbck") == 0) || (relp.size() >= 6 && relp.compare(relp.size() - 6, 6, "/saves") == 0);
                if (version) {
                    Json j = Json::object();
                    j.set("day", d.name);
                    j.set("path", fs::join(fs::join(trash, d.name), r));
                    j.set("bundle", r);
                    out.push(j);
                } else if (x.dir) walk(fs::join(dir, x.name), r, depth + 1);
            }
        };
        walk(fs::join(trash, d.name), "", 0);
    }
    return out;
}

// 3.2.63 (après le défaut grave du nettoyage) : remettre en une fois tout ce qui est parti à la corbeille un même jour, sur
// cet endroit ; une copie déjà revenue (même nom à sa place) est comptée à part, rien n'est écrasé.
// 3.2.65 (PS5-02 : un NAS déclaré en FTP, WebDAV et NFS, lu et compté trois fois) : un repère dans « PBC Backup ». Absent :
// on l'écrit (un petit fichier), puis on le relit (deux accès qui l'écrivent en même temps : le dernier gagne, les deux lisent
// le même). Les accès qui lisent le même repère sont le même dossier (Remotes::same_as). 3.2.66 : noté au journal.
void Engine::folder_marker(const std::string& id, store::Store& st, const std::string& root) {
    const std::string dir = fs::basename(root) == "PBC Backup" ? root : fs::join(root, "PBC Backup");
    fs::Entry de;
    if (!st.stat(dir, de) || !de.dir) {  // noté une fois par démarrage
        bool first = false;
        { std::lock_guard<std::mutex> l(probed_mu_); first = probed_.insert("nodir:" + id).second; }
        if (first) log("folder marker %s : pas de dossier « PBC Backup » sous %s", id.c_str(), root.c_str());
        return;
    }
    const std::string marker = fs::join(dir, ".pbc-folder-id");
    std::string fid;
    bool wrote = false;
    if (!st.read_small(marker, fid, 256) || fid.size() < 8) {
        fid.clear();
        if (st.write_small(marker, random_id(12))) { wrote = true; st.read_small(marker, fid, 256); }
    }
    while (!fid.empty() && (fid.back() == '\n' || fid.back() == ' ')) fid.pop_back();
    if (fid.size() < 8 || fid.size() > 64) { log("folder marker %s : illisible ou impossible à écrire dans %s", id.c_str(), dir.c_str()); return; }
    if (remotes_->folder_id(id) == fid) return;  // déjà connu : rien de neuf au journal (relu toutes les 2 min)
    const auto same = remotes_->set_folder_id(id, fid);
    log("folder marker %s : %s %s…", id.c_str(), wrote ? "écrit" : "lu", fid.substr(0, 6).c_str());
    auto use_of = [this](const std::string& rid) { store::Remote x; return remotes_->find(rid, x) ? (x.use.empty() ? std::string("sauvegardes et synchro") : x.use == "sync" ? std::string("synchro seulement") : std::string("sauvegardes seulement")) : std::string("?"); };
    for (const auto& o : same)
        log("folder marker : %s (%s) et %s (%s) mènent au même dossier (%s…) : comptés une fois", o.c_str(), use_of(o).c_str(), id.c_str(), use_of(id).c_str(), fid.substr(0, 6).c_str());
}

void Engine::folder_probe_once(const std::string& id) {
    if (now_unix() - started_at_ < 60) return;
    { std::lock_guard<std::mutex> l(probed_mu_); if (!probed_.insert(id).second) return; }
    if (fs::exists(fs::host(fs::join(dir_, "no-folder-probe")))) { log("folder marker %s : vérification coupée (no-folder-probe)", id.c_str()); return; }
    store::Remote r;
    if (!remotes_->find(id, r) || r.type == "share" || r.type == "switch" || !remotes_->folder_id(id).empty()) return;
    std::thread([this, id, r] {
        std::string err;
        auto st = remotes_->open(id, err);  // délais de connexion de l'appareil (bornés)
        if (!st) { log("folder marker %s : appareil injoignable (%s)", id.c_str(), err.c_str()); return; }
        std::string root = r.ftp.root.empty() ? "/" : r.ftp.root;
        if (root.size() > 1 && root.back() == '/') root.pop_back();
        folder_marker(id, *st, root);
        ++revision_;
    }).detach();
}

std::recursive_timed_mutex& Engine::folder_write_mu(const std::string& place_id) {
    std::string key = place_id;
    if (place_id.rfind("remote:", 0) == 0) { const auto ids = remotes_->same_folder_ids(place_id); if (!ids.empty()) key = ids.front(); }  // le premier accès enregistré
    std::lock_guard<std::mutex> l(folder_mu_map_);
    auto& m = folder_mu_[key];
    if (!m) m = std::make_unique<std::recursive_timed_mutex>();
    return *m;
}

bool Engine::folder_write_lock(std::unique_lock<std::recursive_timed_mutex>& l, const std::string& place_id, std::string& error) {
    l = std::unique_lock<std::recursive_timed_mutex>(folder_write_mu(place_id), std::defer_lock);
    if (l.try_lock_for(std::chrono::seconds(3))) return true;
    error = "une autre écriture est en cours dans ce dossier (peut-être par un autre accès au même NAS) : réessayez quand elle sera finie";
    return false;
}

Json Engine::trash_restore_day(const std::string& place_id, const std::string& day, std::string& error) {
    if (day.size() != 10 || day[4] != '-' || day[7] != '-') { error = "jour invalide"; return Json(); }
    std::unique_lock<std::recursive_timed_mutex> wl;
    if (!folder_write_lock(wl, place_id, error)) return Json();
    const Json list = trash_list(place_id, error);
    if (!error.empty()) return Json();
    std::int64_t restored = 0, refused = 0;
    std::string last;
    for (const auto& t : list.items()) {
        if (t["day"].as_string() != day) continue;
        Json b = Json::object();
        b.set("place", place_id);
        b.set("path", t["path"]);
        std::string e;
        trash_restore(b, e, false);
        if (e.empty()) ++restored; else { ++refused; last = e; }
    }
    // 3.2.64 (NAS de la PS5-02 : 37 copies, 15 à 60 s chacune, ~20 min) : toutes les remises d'abord, puis l'index relu
    // une seule fois.
    if (restored) {
        std::string path, e2;
        if (auto st = version_store(place_id, "x", path, e2)) {
            std::string root, rel;
            pbc_root(place_id, path, root, rel);
            if (place_id.rfind("remote:", 0) == 0) { backup::rebuild_index(*st, root); std::lock_guard<std::mutex> l(remote_index_mu_); remote_index_.erase(place_id); }
            else backup::rebuild_index(root);
        }
        ++revision_;
    }
    log("trash restore day place=%s day=%s restored=%lld refused=%lld", place_id.c_str(), day.c_str(), static_cast<long long>(restored), static_cast<long long>(refused));
    Json out = Json::object();
    out.set("restored", restored);
    out.set("refused", refused);
    if (!last.empty()) out.set("last_error", last);
    return out;
}

// Remettre une version de la corbeille à sa place d'origine.
Json Engine::trash_restore(const Json& body, std::string& error, bool reindex) {
    const std::string place_id = body["place"].as_string(), from = body["path"].as_string();
    std::unique_lock<std::recursive_timed_mutex> wl;
    if (!folder_write_lock(wl, place_id, error)) return Json();
    std::string path;
    auto st = version_store(place_id, "x", path, error);
    if (!st) return Json();
    std::string root, rel;
    pbc_root(place_id, path, root, rel);
    const std::string trash = fs::join(root, trash_dir) + "/";
    if (from.rfind(trash, 0) != 0 || from.find("..") != std::string::npos || from.size() < trash.size() + 12) { error = "élément de corbeille invalide"; return Json(); }
    const std::string back = fs::join(root, from.substr(trash.size() + 11));  // après « <date>/ »
    fs::Entry x;
    if (st->stat(back, x)) { error = "une version porte déjà ce nom à cet endroit"; return Json(); }
    st->mkdirs(back.substr(0, back.rfind('/')));
    if (!st->rename(from, back)) { error = "remise en place impossible"; return Json(); }
    log("trash restore place=%s to=%s", place_id.c_str(), back.c_str());
    { std::lock_guard<std::mutex> l(trashed_mu_); trashed_recent_.erase(place_id + "|" + from.substr(trash.size() + 11)); }  // 3.2.63 : de nouveau là
    if (!reindex) { Json out = Json::object(); out.set("restored", back); return out; }  // un jour entier : l'index une fois à la fin
    if (place_id.rfind("remote:", 0) == 0) { backup::rebuild_index(*st, root); std::lock_guard<std::mutex> l(remote_index_mu_); remote_index_.erase(place_id); }
    else backup::rebuild_index(root);
    ++revision_;
    Json out = Json::object();
    out.set("restored", back);
    return out;
}

// Supprimer pour de bon depuis la corbeille : une version ({place, path}) ou toute la corbeille d'un endroit
// ({place, all: true}). Toujours avec « confirm » ; seulement sous « …/Corbeille/ » de cet endroit.
Json Engine::trash_delete(const Json& body, std::string& error) {
    if (!body["confirm"].as_bool()) { error = "confirmation manquante"; return Json(); }
    const std::string place_id = body["place"].as_string(), what = body["path"].as_string();
    std::unique_lock<std::recursive_timed_mutex> wl;
    if (!folder_write_lock(wl, place_id, error)) return Json();
    std::string path;
    auto st = version_store(place_id, "x", path, error);
    if (!st) return Json();
    std::string root, rel;
    pbc_root(place_id, path, root, rel);
    const std::string trash = fs::join(root, trash_dir);
    Json out = Json::object();
    if (body["all"].as_bool()) {
        std::vector<fs::Entry> days;
        int n = 0;
        if (st->list(trash, days))
            for (const auto& d : days) if (d.dir && d.name.size() == 10 && st->remove(fs::join(trash, d.name))) ++n;
        log("trash empty place=%s days=%d", place_id.c_str(), n);
        out.set("emptied", n);
        return out;
    }
    if (what.rfind(trash + "/", 0) != 0 || what.find("..") != std::string::npos || what.size() < trash.size() + 12) { error = "élément de corbeille invalide"; return Json(); }
    if (!st->remove(what)) { error = "suppression impossible"; return Json(); }
    log("trash delete place=%s path=%s", place_id.c_str(), what.c_str());
    out.set("deleted", what);
    return out;
}

Json Engine::task_backup(const std::string& task_id, std::string& error) {
    tasks::Task t;
    if (!queue_->get(task_id, t) || t.type != tasks::Type::backup) { error = "tâche inconnue"; return Json(); }
    if (t.state != tasks::State::done || t.bundle.empty()) { error = "cette tâche n'a pas fini sa sauvegarde"; return Json(); }
    const std::string remote = t.request["remote"].as_string(), folder = t.request["folder"].as_string();
    std::string rel;
    if (!remote.empty()) {  // relatif à la racine de l'appareil (version_store)
        store::Remote r;
        if (!remotes_->find(remote, r)) { error = "appareil inconnu (oublié ?)"; return Json(); }
        std::string root = r.ftp.root.empty() ? "/" : r.ftp.root;
        if (root.size() > 1 && root.back() == '/') root.pop_back();
        const std::string pre = root == "/" ? "/" : root + "/";
        if (t.bundle.rfind(pre, 0) != 0) { error = "sauvegarde hors du dossier de l'appareil"; return Json(); }
        rel = t.bundle.substr(pre.size());
    } else {  // disque de la console : relatif à son dossier de sauvegardes
        if (folder.empty() || t.bundle.rfind(folder + "/", 0) != 0) { error = "emplacement de la sauvegarde inconnu"; return Json(); }
        rel = t.bundle.substr(folder.size() + 1);
    }
    std::string path;
    auto st = version_store(remote.empty() ? t.request["disk_id"].as_string() : remote, rel, path, error);
    if (!st) return Json();
    fs::Entry e;
    if (!st->stat(path, e) || !e.dir) { error = "cette sauvegarde n'est plus là (supprimée ou déplacée)"; return Json(); }
    Json out = Json::object();
    out.set("place", remote.empty() ? t.request["disk_id"].as_string() : remote);
    out.set("bundle", rel);
    out.set("title_id", t.request["item"]["title_id"]);
    out.set("item", t.request["item"]["key"]);
    out.set("title", t.title);
    return out;
}

Json Engine::version_action(const std::string& action, const Json& body, std::string& error) {
    const std::string place_id = body["place"].as_string(), bundle = body["bundle"].as_string();
    if (action != "measure" && read_only_place(place_id)) { error = "partage en lecture seule : gardez-en d'abord une copie chez vous"; return Json(); }
    std::string path;
    auto st = version_store(place_id, bundle, path, error);
    if (!st) return Json();
    fs::Entry e;
    if (!st->stat(path, e) || !e.dir) { error = "version introuvable"; return Json(); }
    const std::string marker = fs::join(path, "protected");
    fs::Entry m;
    const bool is_protected = st->stat(marker, m);
    Json out = Json::object();
    if (action == "protect") {
        const bool on = body["on"].as_bool(true);
        if (on && !is_protected && !st->write_small(marker, "protégée par l'utilisateur\n")) { error = "écriture impossible"; return Json(); }
        if (!on && is_protected && !st->remove(marker)) { error = "suppression du témoin impossible"; return Json(); }
        out.set("protected", on);
    } else if (action == "measure") {
        std::uint64_t bytes = 0, files = 0;
        std::function<void(const std::string&, int)> walk = [&](const std::string& d, int depth) {
            std::vector<fs::Entry> es;
            if (depth > 8 || !st->list(d, es)) return;
            for (const auto& x : es) { if (x.dir) walk(fs::join(d, x.name), depth + 1); else { bytes += x.size; ++files; } }
        };
        walk(path, 0);
        out.set("bytes", bytes);
        out.set("files", files);
        out.set("protected", is_protected);
    } else if (action == "delete") {
        if (!body["confirm"].as_bool()) { error = "confirmation requise"; return Json(); }
        std::unique_lock<std::recursive_timed_mutex> wl;
        if (!folder_write_lock(wl, place_id, error)) return Json();
        if (is_protected) { error = "version protégée : retirez d'abord la protection"; return Json(); }
        // last_copy_ok : une demande explicite (essais du moteur) ; aucun écran ne l'envoie, le nettoyage jamais.
        if (!body["last_copy_ok"].as_bool() && !delete_keeps_copies(place_id, bundle, error)) { log("backup keep place=%s bundle=%s : %s", place_id.c_str(), bundle.c_str(), error.c_str()); return Json(); }
        // Par défaut, la version part dans la corbeille du même disque (« PBC Backup/Corbeille/<date>/… »,
        // simple renommage) ; elle peut y être remise pendant 30 jours. « permanent » supprime vraiment.
        if (!body["permanent"].as_bool()) {
            std::string root, rel;
            pbc_root(place_id, path, root, rel);
            const std::string day = iso_time(now_unix()).substr(0, 10);
            const std::string dest = fs::join(fs::join(fs::join(root, trash_dir), day), rel);
            st->mkdirs(dest.substr(0, dest.rfind('/')));
            fs::Entry x;
            if (st->stat(dest, x)) { error = "déjà dans la corbeille du jour"; return Json(); }
            log("backup trash place=%s bundle=%s to=%s", place_id.c_str(), bundle.c_str(), dest.c_str());
            if (!st->rename(path, dest)) { error = msgf("mise à la corbeille impossible (%s)", path); return Json(); }
            { std::lock_guard<std::mutex> l(trashed_mu_); trashed_recent_.insert(place_id + "|" + bundle); }
            purge_trash(*st, fs::join(root, trash_dir), now_unix());
            out.set("trashed", dest);
        } else {
            log("backup delete place=%s bundle=%s", place_id.c_str(), bundle.c_str());
            if (!st->remove(path)) { error = msgf("suppression impossible (%s)", path); return Json(); }
            { std::lock_guard<std::mutex> l(trashed_mu_); trashed_recent_.insert(place_id + "|" + bundle); }
            out.set("deleted", true);
        }
    } else { error = "action inconnue"; return Json(); }
    // Les listes changent : index local refait, cache du NAS oublié.
    if (action != "measure") {
        if (place_id.rfind("remote:", 0) == 0) {
            // Le NAS garde aussi son index.json : refait tout de suite, sinon la version mise à la corbeille réapparaît.
            std::string root, rel;
            pbc_root(place_id, path, root, rel);
            backup::rebuild_index(*st, root);
            std::lock_guard<std::mutex> l(remote_index_mu_);
            remote_index_.erase(place_id);
        }
        else {
            Place place;
            std::string err, folder;
            if (resolve_place(place_id, place, err) && places::backup_folder(place, settings().custom_folder, folder)) backup::rebuild_index(folder);
        }
        ++revision_;
    }
    return out;
}

// 3.2.63 (défaut grave vu sur la PS5-02 : le nettoyage des doublons a mis à la Corbeille toutes les copies de 10 jeux,
// clé USB, NAS et nuages) : le moteur refuse ce qui laisserait un jeu sans copie, ou une partie sans copie de son contenu,
// quel que soit l'écran qui le demande. Les jeux et leurs copies viennent du résumé gardé (celui que les écrans montrent) ;
// les copies déjà mises à la Corbeille depuis le démarrage n'y comptent plus, même si le résumé n'est pas encore refait.
// Un contenu : son empreinte lue, sinon son empreinte brute (octet pour octet) ; une copie jamais lue n'est le doublon de
// rien. La console n'est pas une copie : elle ne compte jamais comme ce qui reste.
std::map<std::string, std::vector<std::pair<std::string, std::string>>> Engine::peer_copies() {
    std::map<std::string, std::vector<std::pair<std::string, std::string>>> out;
    Json pb;
    { MuGuard l(mu_, __FILE__, __LINE__); pb = peer_backups_; }
    for (const auto& [inst, x] : pb.members())
        for (const auto& g : x["summary"]["games"].items()) {
            if (g["title_id"].as_string().empty() || g["full"].as_bool()) continue;
            auto& v = out[g["title_id"].as_string()];
            for (const auto& c : g["copies"].items()) {
                if (!c["complete"].as_bool(true) || c["place"].as_string().rfind("peer:", 0) == 0) continue;  // rangée chez nous : déjà comptée
                const std::string fp = c["content_fp"].as_string(), raw = c["raw"].as_string();
                v.push_back({std::string(fs::basename(c["bundle"].as_string())), !fp.empty() ? "fp:" + fp : !raw.empty() ? "raw:" + raw : "self:" + inst + "|" + c["bundle"].as_string()});
            }
        }
    return out;
}

bool Engine::delete_keeps_copies(const std::string& place_id, const std::string& bundle, std::string& error) {
    const std::string target = place_id + "|" + bundle;
    std::set<std::string> gone;
    { std::lock_guard<std::mutex> l(trashed_mu_); gone = trashed_recent_; }
    auto key_of = [](const Json& c) { return c["place"].as_string() + "|" + c["bundle"].as_string(); };
    auto content = [&](const Json& c) {
        if (!c["content_fp"].as_string().empty()) return "fp:" + c["content_fp"].as_string();
        if (!c["raw"].as_string().empty()) return "raw:" + c["raw"].as_string();
        return "self:" + key_of(c);
    };
    std::vector<Json> games;
    {
        std::lock_guard<std::mutex> l(summary_mu_);
        std::set<std::string> seen;
        for (const auto& [k, m] : summary_memo_)
            for (const auto& g : m.value["games"].items())
                for (const auto& c : g["copies"].items())
                    if (key_of(c) == target) {
                        const std::string gk = g["account"].as_string() + "|" + g["title_id"].as_string() + "|" + g["item"].as_string() + "|" + g["title"].as_string();
                        if (seen.insert(gk).second) games.push_back(g);
                        break;
                    }
    }
    if (games.empty()) { log("backup keep : %s absente du résumé gardé, sans vérification", target.c_str()); return true; }
    for (const auto& g : games) {
        const Json* me = nullptr;
        for (const auto& c : g["copies"].items()) if (key_of(c) == target) me = &c;
        if (!me) continue;
        int others = 0;
        bool same = false;
        std::set<std::string> names{std::string(fs::basename(bundle))};  // un NAS commun aux deux PS5 : la même copie vue deux fois
        for (const auto& k : gone) names.insert(std::string(fs::basename(k.substr(k.find('|') + 1))));
        // 3.2.64 : une copie d'un autre compte (même jeu) compte comme une copie, comme celles rangées sur l'autre PS5.
        for (const auto& c : g["copies"].items()) {
            const std::string k = key_of(c);
            names.insert(std::string(fs::basename(c["bundle"].as_string())));
            if (k == target || gone.count(k) || !c["complete"].as_bool(true)) continue;
            ++others;
            if (content(c) == content(*me)) same = true;
        }
        // Et celles que l'autre PS5 a rangées ailleurs (son NAS, ses nuages), d'après son résumé gardé.
        const auto pc = peer_copies();
        const auto pcs = pc.find(g["title_id"].as_string());
        if (pcs != pc.end()) for (const auto& [name, ct] : pcs->second) {
            if (names.count(name)) continue;
            ++others;
            if (ct == content(*me)) same = true;
        }
        if (!others) { error = "dernière copie de ce jeu : elle reste"; return false; }
        if (!g["full"].as_bool() && me->operator[]("complete").as_bool(true) && !same) { error = "seule copie de cette partie : elle reste (une copie au moins par partie)"; return false; }
    }
    return true;
}

bool Engine::forget_remote(const std::string& id) {
    store::Remote r;
    if (remotes_->find(id, r) && r.type == "share") store::share_forget(r.ftp.password);
    if (!remotes_->remove(id)) return false;
    { std::lock_guard<std::mutex> l(remote_index_mu_); remote_index_.erase(id); remote_fail_.erase(id); }
    ++revision_;
    return true;
}

// Sauvegardes d'un dossier « PBC Backup » de la console (disque USB, interne) : nos .pbck (index) et les
// dossiers par plateforme (« PS5 backup/[PS5] Nom (ID)/saves/<date> », y compris importés d'un ancien script).
static Json local_index(const std::string& folder) {
    Json idx = backup::read_index(folder);
    auto st = store::local();
    Json all = idx["backups"].is_array() ? idx["backups"] : Json::array();
    std::set<std::string> seen;
    for (const auto& b : all.items()) seen.insert(b["bundle"].as_string());
    const Json plat = backup::scan_platform(*st, folder);  // gardé en vie pendant la boucle
    for (const auto& b : plat["backups"].items())
        if (seen.insert(b["bundle"].as_string()).second) all.push(b);
    if (!idx.is_object()) idx = Json::object();
    idx.set("backups", all);
    return idx;
}

Json Engine::backups_json(const std::string& place_id) {
    if (place_id.rfind("remote:", 0) == 0) return remote_index(place_id);  // liste gardée 2 min : pas une lecture réseau à chaque écran
    Place place;
    std::string error, folder;
    if (!resolve_place(place_id, place, error)) { Json j = Json::object(); j.set("error", error); return j; }
    folder = settings().custom_folder.empty() ? fs::join(place.mount, places::default_folder) : settings().custom_folder;
    if (!fs::is_dir(fs::host(folder))) { Json j = Json::object(); j.set("backups", Json::array()); return j; }
    return local_index(folder);
}

Json Engine::playtime() { std::lock_guard<std::mutex> l(playtime_mu_); return playtime_->all(); }

Json Engine::playtime_sessions(const std::string& title, std::size_t limit) {
    Json list;
    std::int64_t since = 0;
    {
        std::lock_guard<std::mutex> l(playtime_mu_);
        list = playtime_->sessions(title, std::clamp<std::size_t>(limit, 1, 1000));
        since = playtime_->sessions_since();
    }
    std::map<std::string, std::string> names;  // utilisateur local → nom du compte
    const auto accs = accounts::list();
    for (const auto& a : accs) names[a.user_id] = a.name;
    std::map<std::string, std::string> games;  // jeu → nom (notre bibliothèque)
    {
        MuGuard l(mu_, __FILE__, __LINE__);
        for (const auto& it : items_) if (!it.title_id.empty() && !it.title.empty()) games.emplace(it.title_id, it.title);
    }
    const std::set<std::string> apps = app_titles();
    Json out_list = Json::array();
    for (const auto& s : list.items()) {
        Json y = s;
        const auto g = games.find(s["title"].as_string());
        y.set("name", g != games.end() ? g->second : std::string());
        if (apps.count(s["title"].as_string())) y.set("app", true);  // 1/12 (C17) : pas un jeu (« Joué cette semaine » l'écarte)
        const auto n = names.find(s["user"].as_string());
        y.set("account", n != names.end() ? n->second : std::string());
        out_list.push(std::move(y));
    }
    Json out = Json::object();
    out.set("sessions", std::move(out_list));
    out.set("since", since);
    return out;
}

Json Engine::saves_overview_view() {
    Json ov = saves_overview();
    Json entries = Json::array();
    for (auto e : ov["entries"].items()) {
        const Json& con = e["console"];
        if (con.is_object() && !con["progress"]["text"].as_string().empty()) { entries.push(e); continue; }
        const std::string acc = e["account"].as_string();
        const std::string uid = acc.substr(acc.find(':') + 1);
        const Json ins = saves::cached_inspections(dir_, e["title_id"].as_string(), uid);
        const Json* pick = nullptr;
        std::string from;
        for (const auto& v : ins["versions"].items()) {
            if (v["progress_text"].as_string().empty()) continue;
            const bool on_console = v["source"]["kind"].as_string() == "console";
            if (con.is_object()) {  // la partie est ici : seulement sa propre lecture, à jour (jamais celle d'une copie)
                if (on_console && !v["stale"].as_bool()) { pick = &v; from = "console"; }
                continue;
            }
            if (on_console) continue;
            // Pas de partie ici : la copie la plus avancée (temps de jeu), sinon la plus récente.
            const auto key = [](const Json& x) { return std::make_pair(x["play_time_seconds"].as_int(-1), x["newest_inner_mtime"].as_int()); };
            if (!pick || key(v) > key(*pick)) { pick = &v; from = "copy"; }
        }
        if (!pick && !con.is_object()) {  // jamais lue : l'avancée notée au moment de la copie
            for (const auto& b : e["backups"].items())
                if (!b["progress"]["text"].as_string().empty() && (!pick || b["created_unix"].as_int() > (*pick)["created_unix"].as_int())) { pick = &b; from = "copy_noted"; }
        }
        if (pick) {
            Json h = Json::object();
            const bool noted = from == "copy_noted";
            h.set("text", noted ? (*pick)["progress"]["text"] : (*pick)["progress_text"]);
            h.set("play_time_seconds", noted ? (*pick)["progress"]["play_time_seconds"] : (*pick)["play_time_seconds"]);
            h.set("from", noted ? std::string("copy") : from);
            e.set("progress_hint", h);
        }
        entries.push(e);
    }
    ov.set("entries", entries);
    return ov;
}

Json Engine::saves_overview(bool include_ignored) {
    struct Acc { std::string key, name, user_id, account_id, platform; bool on_console = false; unsigned titles = 0; };
    std::map<std::string, Acc> accs;          // clé : plateforme:utilisateur
    struct Seen { std::int64_t saved = 0, created = 0; std::string text; std::int64_t play = -1; std::string fp; };  // fp : empreinte du contenu lu
    struct Entry { std::string account, title_id, title, item_key; Json console; Json backups = Json::array(); std::int64_t newest = 0, newest_save = 0;
                   std::vector<Seen> seen; };  // heure de partie + avancée de chaque copie (ici, NAS, nuage, autre PS5)
    std::map<std::string, Entry> entries;     // clé : compte|jeu
    auto acc_key = [](const std::string& format, const std::string& uid) { return std::string(format == "ps4-savedata" ? "ps4:" : "ps5:") + uid; };
    std::vector<Place> places;
    std::map<std::string, std::string> tid_by_name;  // nom en minuscules → numéro (anciennes sauvegardes sans numéro)
    auto low = [](std::string v) { for (auto& c : v) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c))); return v; };
    {
        MuGuard l(mu_, __FILE__, __LINE__);
        places = places_;
        for (const auto& it : items_) if (!it.title_id.empty() && !it.title.empty()) tid_by_name.emplace(low(it.title), it.title_id);
        for (const auto& it : items_)
            for (const auto& c : it.components) {
                if (c.part != Part::save || !c.meta.is_object() || c.meta["user_id"].as_string().empty()) continue;
                const std::string k = acc_key(c.meta["format"].as_string(), c.meta["user_id"].as_string());
                Acc& a = accs[k];
                a.key = k; a.name = c.meta["account_name"].as_string(); a.user_id = c.meta["user_id"].as_string();
                a.account_id = c.meta["account_id"].as_string(); a.platform = k.substr(0, 3) == "ps4" ? "PS4" : "PS5"; a.on_console = true;
                Entry& e = entries[k + "|" + it.title_id];
                e.account = k; e.title_id = it.title_id; e.title = it.title; e.item_key = it.key;
                Json con = Json::object();
                con.set("bytes", c.bytes);
                con.set("mtime", c.meta["mtime"].as_int());
                e.console = con;
            }
    }
    const Settings cfg = settings();
    const std::string custom = cfg.custom_folder;
    const auto local_accounts = accounts::list();
    // Même personne PSN, autre numéro d'utilisateur (copie faite sur une autre console) : rattachée au compte de CETTE
    // console qui a le même identifiant PSN — ses copies sont les siennes (Backups, état des parties, restauration).
    auto norm_aid = [](std::string id) {
        if (id.rfind("0x", 0) == 0 || id.rfind("0X", 0) == 0) id = id.substr(2);
        for (auto& c : id) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        const auto nz = id.find_first_not_of('0');
        return nz == std::string::npos ? std::string() : id.substr(nz);
    };
    std::map<std::string, std::string> same_person;  // « ps5|<id PSN> » → clé locale
    for (const auto& la : local_accounts) {
        const std::string aid = norm_aid(la.account_id);
        if (aid.empty()) continue;
        for (const char* pf : {"ps5", "ps4"}) same_person.emplace(std::string(pf) + "|" + aid, std::string(pf) + ":" + la.user_id);
    }
    // 3.2.64 : un identifiant rattaché dans Utilisateurs (« C'est moi ») est le joueur de la console : ses copies sont les
    // siennes (comme Utilisateurs, le premier compte de la console).
    if (!local_accounts.empty())
        for (const auto& alias : cfg.my_accounts) {
            const std::string aid = norm_aid(alias);
            if (aid.empty()) continue;
            for (const char* pf : {"ps5", "ps4"}) same_person.emplace(std::string(pf) + "|" + aid, std::string(pf) + ":" + local_accounts.front().user_id);
        }
    // 3.2.64 : toutes les copies complètes de chaque jeu, tous comptes et toutes PS5 jumelées : une copie du même contenu
    // faite sous un autre compte ou depuis l'autre PS5 protège aussi la partie de la console (« plateforme|jeu »).
    std::map<std::string, std::vector<Seen>> cross;
    for (const auto& r : remotes_->list()) folder_probe_once(r.id);  // 3.2.66 : le repère de chaque accès, dès la première vue (une fois, à part)
    for (const auto& r : remotes_->list()) {  // appareils réseau : index gardé en cache
        if (!r.for_backups() || !remotes_->same_as(r.id, "backups").empty()) continue;  // synchro seulement, ou le même NAS par un autre protocole : comptés une fois
        Place p;
        p.id = r.id;
        p.label = r.tagged();  // « NAS (FTP) » : qui est quoi, partout où la copie apparaît
        p.mount = "remote";
        places.push_back(p);
    }
    for (const auto& p : places) {
        Json idx;
        if (p.mount == "remote") idx = remote_index_cached(p.id);  // le nuage ou un NAS lent ne bloque jamais l'écran
        else {
            const std::string folder = custom.empty() ? fs::join(p.mount, places::default_folder) : custom;
            if (!fs::is_dir(fs::host(folder))) continue;
            idx = local_index(folder);
        }
        for (const auto& b0 : idx["backups"].items()) {
            // Dossier sans numéro (« Split Fiction » au lieu de « [PS5] Split Fiction (PPSA08560) ») : rattaché au
            // jeu du même nom, pour ne pas faire une deuxième entrée sans icône.
            Json b = b0;
            if (b["title_id"].as_string().empty() && !b["title"].as_string().empty()) {
                const auto f = tid_by_name.find(low(b["title"].as_string()));
                if (f != tid_by_name.end()) b.set("title_id", f->second);
                else {  // jeu pas installé ici : la liste des jeux livrée avec l'app (sinon pas d'icône)
                    const std::string t = titles::ps_by_name(b["title"].as_string(), b["kind"].as_string() == "game_ps4" ? "CUSA" : "PPSA");
                    if (!t.empty()) { b.set("title_id", t); tid_by_name.emplace(low(b["title"].as_string()), t); }
                }
            }
            // Backup fait hors de l'app (dossier daté du NAS, sans manifeste) : pas de compte noté. On le
            // rattache au compte de cette console qui a la sauvegarde de ce jeu, sinon au premier compte PS5.
            Json legacy_accounts = Json::array();
            const Json* list = &b["accounts"];
            if (b["accounts"].size() == 0 && b["legacy"].as_bool()) {
                const bool ps4 = b["kind"].as_string() == "game_ps4";
                const std::string fmt = ps4 ? "ps4-savedata" : "ps5-savedata";
                for (const auto& la : local_accounts)
                    if (entries.count(acc_key(fmt, la.user_id) + "|" + b["title_id"].as_string())) {
                        Json x = Json::object(); x.set("format", fmt); x.set("user_id", la.user_id); x.set("account_id", la.account_id); x.set("account_name", la.name);
                        legacy_accounts.push(x);
                    }
                if (legacy_accounts.size() == 0 && !local_accounts.empty()) {
                    const auto& la = local_accounts.front();
                    Json x = Json::object(); x.set("format", fmt); x.set("user_id", la.user_id); x.set("account_id", la.account_id); x.set("account_name", la.name);
                    legacy_accounts.push(x);
                }
                list = &legacy_accounts;
            }
            for (const auto& a : list->items()) {
                identities_->note(a["account_id"].as_string(), a["account_name"].as_string(), a["user_id"].as_string(), b["created_unix"].as_int());
                std::string k = acc_key(a["format"].as_string(), a["user_id"].as_string());
                bool aliased = false;
                if (const auto sp = same_person.find(k.substr(0, 3) + "|" + norm_aid(a["account_id"].as_string())); sp != same_person.end() && sp->second != k) { k = sp->second; aliased = true; }
                Acc& acc = accs[k];
                if (acc.key.empty()) {
                    acc.key = k; acc.platform = k.substr(0, 3) == "ps4" ? "PS4" : "PS5";
                    if (aliased) {  // le compte de la console : son nom et son numéro, pas ceux de l'autre console
                        for (const auto& la : local_accounts) if (k.substr(4) == la.user_id) { acc.name = la.name; acc.user_id = la.user_id; acc.account_id = la.account_id; }
                    } else { acc.name = a["account_name"].as_string(); acc.user_id = a["user_id"].as_string(); acc.account_id = a["account_id"].as_string(); }
                }
                Entry& e = entries[k + "|" + b["title_id"].as_string()];
                if (e.account.empty()) { e.account = k; e.title_id = b["title_id"].as_string(); e.title = b["title"].as_string(); e.item_key = b["key"].as_string(); }
                Json v = Json::object();
                v.set("place", p.id);
                v.set("place_label", p.label);
                v.set("bundle", b["bundle"]);
                v.set("created", b["created"]);
                v.set("created_unix", b["created_unix"]);
                v.set("complete", b["complete"]);
                v.set("bytes", b["bytes"]);  // taille de la copie : une grosse copie illisible n'est pas une copie vide
                if (b["legacy"].as_bool()) v.set("legacy", true);
                // Heure de la partie : celle écrite DANS la partie quand on l'a lue (manifeste + lecture gardée), pas celle
                // du fichier image — une image remontée puis refermée (copie « complète ») change d'heure sans que la partie
                // change, et une partie identique passait pour « plus récente » (Taxi Chaos 2, 18/11).
                std::int64_t saved = a["save_mtime"].as_int();
                std::string fp;
                if (a["raw"].is_string()) {
                    const Json k = saves::known_by_raw(dir_, a["raw"].as_string(), b["title_id"].as_string());
                    if (k.is_object()) {
                        if (k["newest_inner_mtime"].as_int() > 0) saved = k["newest_inner_mtime"].as_int();
                        fp = k["fingerprint"].as_string();
                    }
                }
                if (saved) v.set("save_mtime", saved);
                if (a["progress"].is_object()) v.set("progress", a["progress"]);  // avancée notée à la copie
                if (a["raw"].is_string()) v.set("raw", a["raw"]);  // empreinte du contenu (manifeste)
                if (!fp.empty()) v.set("content_fp", fp);
                e.backups.push(v);
                if (b["complete"].as_bool()) {
                    e.newest = std::max<std::int64_t>(e.newest, b["created_unix"].as_int());
                    // Heure de la sauvegarde du jeu contenue (connue pour nos backups ; pas pour les anciens faits par script).
                    e.newest_save = std::max<std::int64_t>(e.newest_save, saved);
                    e.seen.push_back({saved, b["created_unix"].as_int(), a["progress"]["text"].as_string(),
                                      a["progress"]["play_time_seconds"].is_number() ? a["progress"]["play_time_seconds"].as_int() : -1, fp});
                    cross[k.substr(0, 3) + "|" + b["title_id"].as_string()].push_back(e.seen.back());
                }
            }
        }
    }
    // Copies rangées sur les PS5 jumelées (cache de fond) : une partie jouée et copiée là-bas, plus récente que celle d'ici,
    // fait passer le jeu en « backup plus récent » (à restaurer). Elles ne s'ajoutent pas à la liste des versions d'ici.
    {
        Json pb;
        { MuGuard l(mu_, __FILE__, __LINE__); pb = peer_backups_; }
        for (const auto& [inst, x] : pb.members()) {
            std::map<std::string, std::string> peer_aid;
            for (const auto& pa : x["accounts"].items()) peer_aid[pa["user_id"].as_string()] = norm_aid(pa["account_id"].as_string());
            for (const auto& g : x["summary"]["games"].items()) {
                const std::string acc = g["account"].as_string();
                if (acc.size() < 5 || g["full"].as_bool()) continue;
                for (const auto& c : g["copies"].items()) {  // 3.2.64 : tous comptes, pour « même contenu ailleurs »
                    if (!c["complete"].as_bool(true) || c["place"].as_string().rfind("peer:", 0) == 0) continue;
                    cross[acc.substr(0, 3) + "|" + g["title_id"].as_string()].push_back(
                        {c["game_saved_at"].as_int() > 0 ? c["game_saved_at"].as_int() : c["save_mtime"].as_int(), c["created_unix"].as_int(), c["progress_text"].as_string(),
                         c["play_time_seconds"].is_number() && c["play_time_seconds"].as_int() > 0 ? c["play_time_seconds"].as_int() : -1, c["content_fp"].as_string()});
                }
                const auto pa = peer_aid.find(acc.substr(4));
                const auto sp = same_person.find(acc.substr(0, 3) + "|" + (pa == peer_aid.end() ? std::string() : pa->second));
                if (sp == same_person.end()) continue;
                const auto en = entries.find(sp->second + "|" + g["title_id"].as_string());
                if (en == entries.end()) continue;
                for (const auto& c : g["copies"].items()) {
                    if (!c["complete"].as_bool(true) || c["place"].as_string().rfind("peer:", 0) == 0) continue;
                    // L'heure écrite dans la partie quand l'autre PS5 l'a lue ; sinon celle du fichier.
                    const std::int64_t saved = c["game_saved_at"].as_int() > 0 ? c["game_saved_at"].as_int() : c["save_mtime"].as_int();
                    en->second.seen.push_back({saved, c["created_unix"].as_int(), c["progress_text"].as_string(),
                                               c["play_time_seconds"].is_number() && c["play_time_seconds"].as_int() > 0 ? c["play_time_seconds"].as_int() : -1,
                                               c["content_fp"].as_string()});
                    if (saved > en->second.newest_save) { en->second.newest_save = saved; en->second.newest = std::max(en->second.newest, c["created_unix"].as_int()); }
                }
            }
        }
    }
    // Avancée des sauvegardes de la console (base de la console, sans monter les images), par compte.
    std::map<std::string, std::map<std::string, std::vector<progress::SaveText>>> prog;
    for (const auto& [k, a] : accs) if (a.on_console) prog[k] = progress::console(a.user_id, a.platform == "PS4");
    std::map<std::string, std::int64_t> played;
    {
        Json all;
        { std::lock_guard<std::mutex> l(playtime_mu_); all = playtime_->all(); }  // copie gardée : pas de boucle sur un temporaire
        for (const auto& [k, v] : all.members()) played[k] = v.as_int();
    }
    Json out = Json::object(), al = Json::array(), el = Json::array();
    std::map<std::string, std::int64_t> to_save_by;  // 3.2.64 : « à sauvegarder », compté ici une fois pour tous les écrans
    std::int64_t to_save_all = 0;
    // Restaurations (ici et sur les PS5 jumelées) : « compte|jeu » → restaurations.
    std::map<std::string, std::vector<Restored>> restores;
    { std::lock_guard<std::mutex> l(restored_mu_); restores = restored_; }
    {
        Json pb;
        { MuGuard l(mu_, __FILE__, __LINE__); pb = peer_backups_; }
        for (const auto& [inst, x] : pb.members())
            for (const auto& r : x["summary"]["restores"].items()) {
                const auto sp = same_person.find(r["platform"].as_string() + "|" + norm_aid(r["account_id"].as_string()));
                if (sp == same_person.end()) continue;
                Restored rr;
                rr.at = r["at"].as_int();
                if (rr.at) restores[sp->second + "|" + r["title_id"].as_string()].push_back(rr);
            }
    }
    for (auto& [key, e] : entries) {
        if (!include_ignored && (cfg.is_ignored(e.title_id) || cfg.is_ignored(e.item_key))) continue;  // ignoré : ni listé ni compté
        // Origine d'une partie : une copie dont l'heure de partie est celle d'une restauration (à 10 min près) n'est pas
        // une partie jouée, c'est la copie restaurée. Elle prend l'heure de la partie d'origine (connue si la copie d'où
        // venait la restauration est listée), sinon 0 : jamais « plus récente » à cause d'un aller-retour.
        std::int64_t console_origin = -1;  // partie de la console = restaurée sans être rejouée (heure d'origine, 0 si inconnue)
        if (const auto rs = restores.find(e.account + "|" + e.title_id); rs != restores.end()) {
            auto origin_of = [&](const Restored& r) -> std::int64_t {
                if (r.place.empty() || r.bundle.empty()) return 0;
                for (const auto& v : e.backups.items())
                    if (v["place"].as_string() == r.place && std::string(fs::basename(v["bundle"].as_string())) == r.bundle) return v["save_mtime"].as_int();
                return 0;
            };
            auto restored_at = [&](std::int64_t t, std::int64_t& origin) {
                if (t <= 0) return false;
                for (const auto& r : rs->second) if (t >= r.at - 600 && t <= r.at + 600) { origin = origin_of(r); if (origin >= r.at - 600) origin = 0; return true; }
                return false;
            };
            for (int pass = 0; pass < 2; ++pass) {  // deux passes : une restauration d'une copie elle-même restaurée
                Json fixed = Json::array();
                for (auto v : e.backups.items()) {
                    std::int64_t o;
                    if (restored_at(v["save_mtime"].as_int(), o)) { v.set("save_mtime", o); v.set("restored_copy", true); }
                    fixed.push(v);
                }
                e.backups = fixed;
            }
            for (auto& s : e.seen) { std::int64_t o; if (restored_at(s.saved, o)) s.saved = o; }
            std::int64_t o;
            if (e.console.is_object() && restored_at(e.console["mtime"].as_int(), o)) console_origin = o;
        }
        if (e.console.is_object()) {
            const auto pa = prog.find(e.account);
            if (pa != prog.end()) {
                const auto pt = pa->second.find(e.title_id);
                if (pt != pa->second.end()) {
                    Json pg = progress::summary(pt->second);
                    // Le nom du jeu devant le texte n'apprend rien : « Grand Theft Auto V — Daddy's… » → « Daddy's… ».
                    std::string txt = pg["text"].as_string();
                    const std::string name = !e.title.empty() ? e.title : titles::name(e.title_id);
                    if (!name.empty() && txt.rfind(name, 0) == 0) { txt = txt.substr(name.size()); while (!txt.empty() && (txt[0] == ' ' || txt.rfind("—", 0) == 0)) txt = txt[0] == ' ' ? txt.substr(1) : txt.substr(std::string("—").size()); }
                    pg.set("text", txt);
                    e.console.set("progress", pg);
                }
            }
        }
        const bool console = e.console.is_object();
        std::string status;
        bool j_elsewhere = false;  // protégée seulement par une copie d'un autre compte ou de l'autre PS5
        // Sauvegarde d'une appli du système (LAPY…, NPXS… : mémoire de sauvegarde d'un écran de la console), pas un jeu :
        // listée, jamais comptée « à sauvegarder ».
        const bool system_title = e.title_id.rfind("LAPY", 0) == 0 || e.title_id.rfind("NPXS", 0) == 0;
        if (console && system_title) status = "system";
        else if (!console) status = "backup_only";
        // Plus d'une minute d'écart : l'un des deux côtés est plus récent (sinon : à jour).
        // « Plus récent dans un backup » : seulement si la sauvegarde de jeu qu'il contient est plus récente que
        // celle de la console (heure notée dans nos backups). L'heure d'une copie ne prouve rien sur le contenu.
        else {
            // Témoin de contenu : la même avancée (texte du jeu et temps de jeu) = la même partie, quelle que soit l'heure.
            // Une partie restaurée (heure = restauration) ou copiée ailleurs plus tard n'est ni « à sauvegarder » ni
            // « plus récente » : seule une partie réellement jouée change l'avancée.
            const std::string ctext = e.console["progress"]["text"].as_string();
            const std::int64_t cplay = e.console["progress"]["play_time_seconds"].is_number() ? e.console["progress"]["play_time_seconds"].as_int() : -1;
            // Et quand le jeu ne dit rien de son avancée : l'empreinte du contenu lu (même fichier de partie = même partie).
            std::string cfp;
            bool cfp_read = false;  // lue seulement si une copie a une empreinte (évite de lister le dossier de chaque jeu)
            auto console_fp = [&]() -> const std::string& {
                if (!cfp_read) { cfp_read = true; if (e.account.rfind("ps5:", 0) == 0) cfp = saves::console_cached(dir_, e.title_id, e.account.substr(4))["fingerprint"].as_string(); }
                return cfp;
            };
            auto same = [&](const Seen& s) {
                if (!s.fp.empty() && !console_fp().empty()) return s.fp == console_fp();
                if (ctext.empty() || s.text.empty() || s.text != ctext) return false;
                return cplay < 0 || s.play < 0 || cplay == s.play;
            };
            bool backed = false;  // une copie de cette même partie existe quelque part
            std::int64_t newer = 0;  // heure de la copie d'une partie DIFFÉRENTE, plus récente que celle de la console
            // 3.2.64 : la même partie copiée sous un autre compte ou depuis l'autre PS5 : une copie (même empreinte, ou même
            // avancée avec un temps de jeu connu des deux côtés). Une partie différente d'un autre compte ne compte pas.
            bool elsewhere = false;
            if (const auto cr = cross.find(e.account.substr(0, 3) + "|" + e.title_id); cr != cross.end())
                for (const auto& s : cr->second) {
                    const bool by_fp = !s.fp.empty() && !console_fp().empty() && s.fp == console_fp();
                    const bool by_text = (s.fp.empty() || console_fp().empty()) && !ctext.empty() && s.text == ctext && cplay > 0 && s.play == cplay;
                    if (by_fp || by_text) { elsewhere = true; break; }
                }
            for (const auto& s : e.seen) {
                if (same(s)) { backed = true; continue; }
                // Partie différente : plus récente seulement si elle va plus loin (temps de jeu connus des deux côtés),
                // sinon d'après l'heure de la partie.
                if (cplay >= 0 && s.play >= 0) { if (s.play > cplay) newer = std::max(newer, s.saved); }
                else newer = std::max(newer, s.saved);
            }
            std::int64_t cm = e.console["mtime"].as_int();
            // Restaurée et pas rejouée depuis (heure du fichier = celle de la restauration) : c'est une copie ; elle vaut
            // l'heure de sa partie d'origine (une copie jouée plus loin reste « plus récente »).
            if (console_origin >= 0) { backed = true; if (console_origin > 0) cm = console_origin; else newer = 0; }
            if (backed || elsewhere) status = newer > cm + 60 ? "backup_newer" : "up_to_date";
            else if (!e.newest) status = "not_backed_up";
            else status = cm > e.newest + 60 ? "console_newer" : newer > cm + 60 ? "backup_newer" : "up_to_date";
            if (elsewhere && !backed) j_elsewhere = true;
        }
        ++accs[e.account].titles;
        Json j = Json::object();
        j.set("account", e.account);
        j.set("title_id", e.title_id);
        // Jeu absent de la console (seulement dans un backup) : vrai nom depuis la table des titres, et une
        // jaquette officielle par son numéro (clé « tid:ps5:PPSA… », comme pour la Switch).
        std::string title = e.title;
        if ((title.empty() || title == e.title_id) && !e.title_id.empty()) { const std::string n = titles::name(e.title_id); if (!n.empty()) title = n; }
        j.set("title", title);
        const bool ps4 = e.account.rfind("ps4:", 0) == 0;
        j.set("item", !e.item_key.empty() && e.item_key.rfind("save:", 0) != 0 ? e.item_key : !e.title_id.empty() ? std::string(ps4 ? "tid:ps4:" : "tid:ps5:") + e.title_id : e.item_key);
        j.set("console", console ? e.console : Json());
        j.set("backups", e.backups);
        j.set("status", status);
        // 3.2.64 : la même source pour le nombre et la liste « à sauvegarder », partout (Backup Center, PS5 Center, télé, web).
        const bool to_save = (status == "console_newer" || status == "not_backed_up") && !cfg.is_ignored(e.title_id) && !cfg.is_ignored(e.item_key);
        j.set("to_save", to_save);
        if (to_save) { ++to_save_by[e.account]; ++to_save_all; }
        if (j_elsewhere) j.set("copy_elsewhere", true);
        if (const auto pl = played.find(e.title_id); pl != played.end()) j.set("play_time_tracked", pl->second);
        el.push(j);
    }
    for (const auto& [key, a] : accs) {
        Json j = Json::object();
        j.set("key", a.key);
        j.set("name", a.name.empty() ? a.user_id : a.name);
        j.set("user_id", a.user_id);
        j.set("account_id", a.account_id);
        j.set("platform", a.platform);
        j.set("on_console", a.on_console);
        j.set("titles", static_cast<std::uint64_t>(a.titles));
        j.set("to_save", to_save_by[a.key]);
        al.push(j);
    }
    out.set("to_save", to_save_all);
    out.set("accounts", al);
    out.set("entries", el);
    return sync_profiles::with_local_accounts(std::move(out), accounts::to_json(local_accounts));
}

bool Engine::authorized(const std::string& t) const {
    if (t.empty()) return false;
    if (t == token_) return true;
    MuGuard l(mu_, __FILE__, __LINE__);
    for (const auto& d : devices_.items()) if (d["token"].as_string() == t) return true;
    return false;
}

Engine::Access Engine::access(const std::string& t) const {
    Access a;
    if (t.empty()) return a;
    if (t == token_) { a.ok = true; return a; }
    MuGuard l(mu_, __FILE__, __LINE__);
    for (const auto& d : devices_.items()) {
        if (d["token"].as_string() != t) continue;
        a.ok = true;
        a.device = d["id"].as_string();
        a.name = d["name"].as_string();
        a.is_friend = d["scope"].as_string() == "friend";
        for (const auto& r : d["rights"].items()) a.rights.push_back(r.as_string());
        a.expires = d["expires"].as_int();
        return a;
    }
    return a;
}

bool Engine::friend_allows(const Access& a, const std::string& method, const std::string& path, std::string& why) {
    if (!a.is_friend) return true;
    if (a.expires && now_unix() >= a.expires) { why = "accès d'ami terminé"; return false; }
    auto has = [&](const char* r) { return std::find(a.rights.begin(), a.rights.end(), r) != a.rights.end(); };
    if (method == "GET" && path == "/api/v2/status") return true;  // santé de la liaison (jamais de détail en plus)
    if (has("see") && method == "GET" && (path == "/api/v2/places" || path == "/api/v2/app/foreground")) return true;
    if (has("send") && ((method == "POST" && (path == "/api/v2/friend/offer" || path == "/api/v2/friend/offer-cancel")) || (method == "GET" && path == "/api/v2/friend/offer"))) return true;
    if (has("library") && method == "GET" && (path == "/api/v2/items" || path.rfind("/api/v2/covers/", 0) == 0 || path.rfind("/api/v2/cover/", 0) == 0)) return true;
    why = "droit manquant";
    return false;
}

Json Engine::invite_friend(const Json& body, std::string& error) {
    std::vector<std::string> rights;
    for (const auto& r : body["rights"].items()) {
        const std::string x = r.as_string();
        if ((x == "see" || x == "library" || x == "send" || x == "receive") && std::find(rights.begin(), rights.end(), x) == rights.end()) rights.push_back(x);
    }
    if (rights.empty()) { error = "choisissez au moins un droit"; return Json(); }
    const std::int64_t days = body["days"].as_int(-1);
    if (days < 0 || days > 3650) { error = "choisissez une durée (0 : sans fin)"; return Json(); }
    const std::int64_t now = now_unix();
    MuGuard l(mu_, __FILE__, __LINE__);
    Json kept = Json::array();
    for (const auto& c : friend_codes_.items()) if (c["valid_until"].as_int() > now) kept.push(c);
    friend_codes_ = kept;
    if (friend_codes_.size() >= 5) { error = "trop d'invitations en cours : attendez qu'elles expirent"; return Json(); }
    std::string code;
    for (int i = 0; i < 20 && (code.empty() || code == pair_code_); ++i) {
        unsigned v = 0;
        for (char c : random_id(4)) v = v * 16 + static_cast<unsigned>(c <= '9' ? c - '0' : c - 'a' + 10);
        char b[8];
        std::snprintf(b, sizeof b, "%06u", v % 1000000u);
        code = b;
    }
    Json c = Json::object(), rr = Json::array();
    for (const auto& r : rights) rr.push(r);
    c.set("code", code);
    c.set("rights", rr);
    c.set("until", days ? now + days * 86400 : static_cast<std::int64_t>(0));
    c.set("valid_until", now + 600);
    friend_codes_.push(c);
    log("friend invitation created rights=%zu days=%lld", rights.size(), static_cast<long long>(days));
    Json out = Json::object();
    out.set("code", code);
    out.set("valid_s", static_cast<std::int64_t>(600));
    out.set("until", c["until"]);
    out.set("rights", rr);
    return out;
}

bool Engine::set_friend(const std::string& device, const Json& body, std::string& error) {
    MuGuard l(mu_, __FILE__, __LINE__);
    Json next = Json::array();
    bool found = false;
    for (const auto& src : devices_.items()) {
        Json d = src;
        if (d["id"].as_string() == device) {
            found = true;
            if (d["scope"].as_string() != "friend") { error = "cet appareil n'est pas un ami"; return false; }
            if (body.has("rights")) {
                Json rr = Json::array();
                for (const auto& r : body["rights"].items()) { const std::string x = r.as_string(); if (x == "see" || x == "library" || x == "send" || x == "receive") rr.push(x); }
                d.set("rights", rr);
            }
            if (body.has("days")) { const std::int64_t days = body["days"].as_int(0); d.set("expires", days > 0 ? now_unix() + days * 86400 : static_cast<std::int64_t>(0)); }
        }
        next.push(d);
    }
    if (!found) { error = "appareil inconnu"; return false; }
    devices_ = next;
    fs::write_atomic(fs::host(fs::join(dir_, "devices.json")), devices_.dump(true) + "\n");
    return true;
}

void Engine::friend_journal(const Access& a, const std::string& what, bool allowed, const std::string& why) {
    if (!a.is_friend) return;
    Json j = Json::object();
    j.set("t", now_unix());
    j.set("device", a.device);
    j.set("what", what.substr(0, 160));
    j.set("ok", allowed);
    if (!why.empty()) j.set("why", why);
    std::lock_guard<std::mutex> l(journal_mu_);
    const std::string path = fs::host(fs::join(dir_, "friends-journal.jsonl"));
    fs::Entry e;
    if (fs::stat(path, e) && e.size > (2u << 20)) {  // 2 Mo au plus : on garde les 90 derniers jours
        std::string text, kept;
        fs::read(path, text, 4u << 20);
        const std::int64_t limit = now_unix() - 90 * 86400;
        std::size_t p = 0;
        while (p < text.size()) {
            const auto nl = text.find('\n', p);
            const std::string line = text.substr(p, nl == std::string::npos ? std::string::npos : nl - p);
            Json x;
            if (Json::parse(line, x) && x["t"].as_int() >= limit) kept += line + "\n";
            if (nl == std::string::npos) break;
            p = nl + 1;
        }
        fs::write_atomic(path, kept.size() > (1u << 20) ? kept.substr(kept.size() - (1u << 20)) : kept);
    }
    if (FILE* f = std::fopen(path.c_str(), "a")) { const std::string line = j.dump() + "\n"; std::fwrite(line.data(), 1, line.size(), f); std::fclose(f); }
}

namespace {
bool friend_has(const Engine::Access& a, const char* r) { return std::find(a.rights.begin(), a.rights.end(), r) != a.rights.end(); }
}  // namespace

// Fichiers : <état>/friend-offers-in.json et -out.json. Appelée sous friend_mu_.
void Engine::friend_load() {
    if (friend_loaded_) return;
    friend_loaded_ = true;
    for (const char* which : {"in", "out"}) {
        std::string text;
        Json j;
        if (fs::read(fs::host(fs::join(dir_, std::string("friend-offers-") + which + ".json")), text, 1u << 20) && Json::parse(text, j) && j.is_array())
            (std::string(which) == "in" ? friend_in_ : friend_out_) = j;
    }
}
void Engine::friend_save() {
    fs::write_atomic(fs::host(fs::join(dir_, "friend-offers-in.json")), friend_in_.dump() + "\n");
    fs::write_atomic(fs::host(fs::join(dir_, "friend-offers-out.json")), friend_out_.dump() + "\n");
}

Json Engine::friend_offer_receive(const Access& from, const Json& body, std::string& error) {
    if (!from.is_friend || !friend_has(from, "send")) { error = "droit manquant"; return Json(); }
    const std::string kind = body["kind"].as_string(), title = body["title"].as_string().substr(0, 120), tid = body["title_id"].as_string().substr(0, 16);
    const std::int64_t size = body["size"].as_int(0);
    if ((kind != "save" && kind != "game") || title.empty() || size <= 0) { error = "proposition invalide"; return Json(); }
    const std::int64_t now = now_unix();
    Json o = Json::object();
    {
        std::lock_guard<std::mutex> l(friend_mu_);
        friend_load();
        int waiting = 0;
        Json kept = Json::array();
        for (const auto& x : friend_in_.items()) {
            Json y = x;
            if (y["state"].as_string() == "waiting" && y["expires"].as_int() <= now) y.set("state", "expired");
            if (now - y["created"].as_int() > 30 * 86400) continue;  // 30 jours d'historique
            if (y["state"].as_string() == "waiting" && y["device"].as_string() == from.device) ++waiting;
            kept.push(y);
        }
        friend_in_ = kept;
        if (waiting >= 5) { error = "trop de propositions en attente chez cet ami"; return Json(); }
        o.set("id", "fo-" + random_id(6));
        o.set("device", from.device);
        o.set("from", from.name);
        o.set("kind", kind);
        o.set("title", title);
        o.set("title_id", tid);
        o.set("size", size);
        o.set("created", now);
        o.set("expires", now + 86400);
        o.set("state", "waiting");
        friend_in_.push(o);
        friend_save();
    }
    notify::send(ui_text("Un ami veut vous envoyer « %s »", title), ui_text("Accepter ou refuser : PS5 Center, Amis."));
    log("friend offer received id=%s kind=%s", o["id"].as_string().c_str(), kind.c_str());
    ++revision_;
    Json out = Json::object();
    out.set("id", o["id"]);
    out.set("expires", o["expires"]);
    return out;
}

Json Engine::friend_offer_state(const Access& from, const std::string& id, std::string& error) {
    std::lock_guard<std::mutex> l(friend_mu_);
    friend_load();
    for (const auto& x : friend_in_.items()) {
        if (x["id"].as_string() != id || x["device"].as_string() != from.device) continue;
        Json o = Json::object();
        o.set("id", id);
        o.set("state", x["state"].as_string() == "waiting" && x["expires"].as_int() <= now_unix() ? std::string("expired") : x["state"].as_string());
        if (x["state"].as_string() == "accepted") { o.set("place", x["place"]); o.set("user_id", x["user_id"]); }
        return o;
    }
    error = "proposition inconnue";
    return Json();
}

bool Engine::friend_offer_cancel_in(const Access& from, const std::string& id, std::string& error) {
    std::lock_guard<std::mutex> l(friend_mu_);
    friend_load();
    Json next = Json::array();
    bool found = false;
    for (const auto& x : friend_in_.items()) {
        Json y = x;
        if (y["id"].as_string() == id && y["device"].as_string() == from.device && y["state"].as_string() == "waiting") { y.set("state", "cancelled"); found = true; }
        next.push(y);
    }
    if (!found) { error = "proposition inconnue ou déjà traitée"; return false; }
    friend_in_ = next;
    friend_save();
    ++revision_;
    return true;
}

bool Engine::friend_offer_answer(const std::string& id, bool accept, const std::string& user_id, std::string& error) {
    std::lock_guard<std::mutex> l(friend_mu_);
    friend_load();
    Json next = Json::array();
    bool found = false;
    for (const auto& x : friend_in_.items()) {
        Json y = x;
        if (y["id"].as_string() == id) {
            if (y["state"].as_string() != "waiting" || y["expires"].as_int() <= now_unix()) { error = "proposition expirée ou déjà traitée"; return false; }
            y.set("state", accept ? "accepted" : "refused");
            if (accept && !user_id.empty()) y.set("user_id", user_id.substr(0, 32));
            if (accept) {  // le disque qui reçoit : celui par défaut de cette console (le dossier « PBC Backup »)
                Place pl;
                std::string e2;
                if (!resolve_place("", pl, e2)) { error = msgf("aucun disque pour recevoir : %s", msg_text(e2)); return false; }
                y.set("place", pl.id);
            }
            y.set("answered", now_unix());
            found = true;
        }
        next.push(y);
    }
    if (!found) { error = "proposition inconnue"; return false; }
    friend_in_ = next;
    friend_save();
    ++revision_;
    log("friend offer %s %s", id.c_str(), accept ? "accepted" : "refused");
    return true;
}

bool Engine::friend_transfer_allows(const Access& a, const std::string& method, const std::string& path, const std::string& place,
                                    const std::string& rel, const Json& body, std::uint64_t stream_bytes, std::string& user_override, std::string& why) {
    if (!a.is_friend) return false;
    const bool fs_chunk = method == "PUT" && path == "/api/v2/link/fs/chunk";
    const bool fs_op = method == "POST" && path == "/api/v2/link/fs";
    const bool fs_read = method == "GET" && path == "/api/v2/link/fs/read";
    const bool restore = method == "POST" && path == "/api/v2/tasks" && body["type"].as_string() == "restore_save";
    const bool install = method == "POST" && path == "/api/v2/backups/install";
    const bool fg = method == "GET" && path == "/api/v2/app/foreground";
    if (!fs_chunk && !fs_op && !fs_read && !restore && !install && !fg) return false;
    const std::int64_t now = now_unix();
    std::lock_guard<std::mutex> l(friend_mu_);
    friend_load();
    Json next = Json::array();
    bool allowed = false, changed = false;
    for (const auto& x : friend_in_.items()) {
        Json y = x;
        if (!allowed && y["device"].as_string() == a.device && y["state"].as_string() == "accepted" && now - y["answered"].as_int() < 86400) {
            if (fg) allowed = true;
            const std::string where = fs_chunk || fs_read ? place : body["place"].as_string();
            const std::string r = fs_chunk || fs_read ? rel : fs_op ? body["rel"].as_string() : body["bundle"].as_string();
            const std::string seg = r.substr(0, r.find('/'));
            if (!allowed && where == y["place"].as_string() && !seg.empty() && seg.size() <= 160) {
                std::string bundle = y["bundle"].as_string();
                if (bundle.empty() && (fs_chunk || fs_op)) { bundle = seg; y.set("bundle", seg); changed = true; }  // le premier dossier écrit est celui de l'envoi
                if (seg == bundle) {
                    const std::string op = body["op"].as_string();
                    if (fs_op && op != "mkdirs" && op != "commit" && op != "abort" && op != "stat" && op != "list" && op != "space") { why = "opération refusée pour un ami"; }
                    else if (fs_chunk) {
                        const std::uint64_t got = static_cast<std::uint64_t>(y["bytes"].as_int(0)) + stream_bytes;
                        const std::uint64_t cap = static_cast<std::uint64_t>(y["size"].as_int(0)) + y["size"].as_int(0) / 10 + (64u << 20);
                        if (got > cap) why = "plus que la taille annoncée";
                        else { y.set("bytes", static_cast<std::int64_t>(got)); changed = true; allowed = true; }
                    } else if (restore || install) {
                        const bool want_save = y["kind"].as_string() == "save";
                        if (restore != want_save) why = "ce n'est pas ce qui a été accepté";
                        else {
                            user_override = y["user_id"].as_string();
                            y.set("state", "done");
                            y.set("done", now);
                            changed = allowed = true;
                        }
                    } else allowed = true;
                }
            }
        }
        next.push(y);
    }
    if (changed) { friend_in_ = next; friend_save(); }
    if (allowed && (restore || install)) {
        log("friend transfer %s from device=%s", restore ? "restore" : "install", a.device.c_str());
        notify::send(ui_text("Envoi d'un ami reçu"), restore ? ui_text("Remise de la partie : la partie actuelle est sauvegardée d'abord.") : ui_text("Installation du jeu reçu."));
    }
    if (!allowed && why.empty()) why = "aucun envoi accepté pour cet ami";
    return allowed;
}

Json Engine::friend_offer_start(const std::string& offer_id, std::string& error) {
    Json o;
    {
        std::lock_guard<std::mutex> l(friend_mu_);
        friend_load();
        for (const auto& x : friend_out_.items()) if (x["id"].as_string() == offer_id) o = x;
    }
    if (o.is_null()) { error = "proposition inconnue"; return Json(); }
    if (!link_) { error = "liaison indisponible"; return Json(); }
    Json st;
    if (!link_->call(o["instance"].as_string(), "GET", "/api/v2/friend/offer?id=" + offer_id, Json(), st, error, 10)) return Json();
    if (st["state"].as_string() != "accepted" || st["place"].as_string().empty()) { error = "pas encore acceptée par l'ami"; return Json(); }
    const std::string peer_place = "peer:" + o["instance"].as_string() + ":" + st["place"].as_string();
    std::string send_id;
    if (!send_item(peer_place, o["item"].as_string(), o["kind"].as_string() == "save", "auto", "", st["user_id"].as_string(), send_id, error, false, false)) return Json();
    {
        std::lock_guard<std::mutex> l(friend_mu_);
        Json next = Json::array();
        for (const auto& x : friend_out_.items()) { Json y = x; if (y["id"].as_string() == offer_id) { y.set("state", "sending"); y.set("send", send_id); } next.push(y); }
        friend_out_ = next;
        friend_save();
    }
    ++revision_;
    Json out = Json::object();
    out.set("send", send_id);
    return out;
}

Json Engine::guest_of_json() {
    Json out = Json::array();
    if (!link_) return out;
    const Json peers = link_->peers();
    for (const auto& p : peers.items()) {
        if (p["scope"].as_string() != "friend") continue;
        Json x = Json::object();
        x.set("instance", p["instance"]);
        x.set("name", p["name"]);
        x.set("online", p["online"]);
        x.set("rights", p["rights"]);
        x.set("expires", p["expires"]);
        x.set("can_send", [&] { for (const auto& r : p["rights"].items()) if (r.as_string() == "send") return true; return false; }());
        out.push(x);
    }
    return out;
}

Json Engine::friend_offer_send(const std::string& instance, const std::string& item_key, std::string& error, bool save_only) {
    if (!link_) { error = "liaison indisponible"; return Json(); }
    bool friend_ok = false;
    std::string peer_name;
    const Json guests = guest_of_json();
    for (const auto& g : guests.items())
        if (g["instance"].as_string() == instance) { friend_ok = g["can_send"].as_bool(); peer_name = g["name"].as_string(); }
    if (!friend_ok) { error = "cet ami ne vous a pas autorisé à lui envoyer des copies"; return Json(); }
    Item it;
    bool found = false;
    { MuGuard l(mu_, __FILE__, __LINE__); for (const auto& x : items_) if (x.key == item_key) { it = x; found = true; break; } }
    if (!found) { error = "élément introuvable"; return Json(); }
    const bool save = save_only || item_key.rfind("save:", 0) == 0;  // la partie seule d'un jeu installé aussi
    std::uint64_t size = 0;
    for (const auto& c : it.components) if (!save || c.part == Part::save) size += c.bytes;
    if (!size) { error = "taille inconnue : sauvegardez-le une fois d'abord"; return Json(); }
    Json b = Json::object(), r;
    b.set("kind", save ? "save" : "game");
    b.set("title", it.title);
    b.set("title_id", it.title_id);
    b.set("size", static_cast<std::int64_t>(size));
    if (!link_->call(instance, "POST", "/api/v2/friend/offer", b, r, error)) return Json();
    Json o = Json::object();
    o.set("id", r["id"]);
    o.set("instance", instance);
    o.set("to", peer_name);
    o.set("kind", b["kind"]);
    o.set("item", item_key);
    o.set("title", it.title);
    o.set("size", static_cast<std::int64_t>(size));
    o.set("created", now_unix());
    o.set("expires", r["expires"]);
    o.set("state", "waiting");
    o.set("checked", now_unix());
    {
        std::lock_guard<std::mutex> l(friend_mu_);
        friend_load();
        friend_out_.push(o);
        friend_save();
    }
    ++revision_;
    return o;
}

Json Engine::friend_offers_json() {
    Json in, out;
    {
        std::lock_guard<std::mutex> l(friend_mu_);
        friend_load();
        in = friend_in_;
        out = friend_out_;
    }
    const std::int64_t now = now_unix();
    Json in2 = Json::array(), out2 = Json::array();
    for (const auto& x : in.items()) { Json y = x; if (y["state"].as_string() == "waiting" && y["expires"].as_int() <= now) y.set("state", "expired"); in2.push(y); }
    bool stale = false;
    for (const auto& x : out.items()) {
        Json y = x;
        if (y["state"].as_string() == "waiting" && y["expires"].as_int() <= now) y.set("state", "expired");
        if (y["state"].as_string() == "waiting" && now - y["checked"].as_int() >= 10) stale = true;
        out2.push(y);
    }
    // États relus chez l'ami EN ARRIÈRE-PLAN (jamais pendant la réponse : un ami éteint ne bloque pas l'écran).
    if (stale && link_ && !friend_refreshing_.exchange(true)) {
        std::thread([this, out] {
            const std::int64_t t = now_unix();
            std::map<std::string, std::string> states;
            for (const auto& x : out.items()) {
                if (x["state"].as_string() != "waiting" || t - x["checked"].as_int() < 10) continue;
                Json r;
                std::string e;
                if (link_->call(x["instance"].as_string(), "GET", "/api/v2/friend/offer?id=" + x["id"].as_string(), Json(), r, e, 5)) states[x["id"].as_string()] = r["state"].as_string();
                else states[x["id"].as_string()] = "";
            }
            {
                std::lock_guard<std::mutex> l(friend_mu_);
                Json next = Json::array();
                for (const auto& x : friend_out_.items()) {
                    Json y = x;
                    const auto it = states.find(y["id"].as_string());
                    if (it != states.end()) { if (!it->second.empty() && y["state"].as_string() == "waiting") y.set("state", it->second); y.set("checked", t); }
                    next.push(y);
                }
                friend_out_ = next;
                friend_save();
            }
            ++revision_;
            friend_refreshing_ = false;
        }).detach();
    }
    Json j = Json::object();
    j.set("in", in2);
    j.set("out", out2);
    return j;
}

Json Engine::friend_journal_json(const std::string& device) const {
    std::string text;
    {
        std::lock_guard<std::mutex> l(journal_mu_);
        fs::read(fs::host(fs::join(dir_, "friends-journal.jsonl")), text, 4u << 20);
    }
    const std::int64_t limit = now_unix() - 90 * 86400;
    Json out = Json::array();
    std::vector<std::string> lines;
    std::size_t p = 0;
    while (p < text.size()) {
        const auto nl = text.find('\n', p);
        lines.push_back(text.substr(p, nl == std::string::npos ? std::string::npos : nl - p));
        if (nl == std::string::npos) break;
        p = nl + 1;
    }
    for (auto it = lines.rbegin(); it != lines.rend() && out.size() < 500; ++it) {
        Json x;
        if (!Json::parse(*it, x) || x["t"].as_int() < limit || (!device.empty() && x["device"].as_string() != device)) continue;
        out.push(x);
    }
    return out;
}

bool Engine::pair(const std::string& code, const std::string& name, std::string& device_token, std::string& error) {
    MuGuard l(mu_, __FILE__, __LINE__);
    const std::int64_t now = now_unix();
    if (now - pair_window_start_ > 60) { pair_window_start_ = now; pair_attempts_ = 0; }
    if (++pair_attempts_ > 5) { error = "trop d'essais, réessayez dans une minute"; return false; }
    Json friend_code;  // invitation d'ami (10 min, usage unique) : l'appareil ne reçoit que ces droits, jusqu'à cette date
    {
        Json kept = Json::array();
        for (const auto& c : friend_codes_.items()) {
            if (c["valid_until"].as_int() <= now) continue;
            if (friend_code.is_null() && c["code"].as_string() == code) { friend_code = c; continue; }
            kept.push(c);
        }
        friend_codes_ = kept;
    }
    if (friend_code.is_null() && code != pair_code_) { error = "code incorrect"; return false; }
    Json d = Json::object();
    d.set("id", random_id(4));
    d.set("name", name.empty() ? std::string("Navigateur") : name.substr(0, 48));
    if (!friend_code.is_null()) {
        d.set("scope", "friend");
        d.set("rights", friend_code["rights"]);
        d.set("expires", friend_code["until"]);
    }
    d.set("token", random_id(16));
    d.set("created", iso_time(now));
    device_token = d["token"].as_string();
    devices_.push(d);
    fs::write_atomic(fs::host(fs::join(dir_, "devices.json")), devices_.dump(true) + "\n");
    log("device paired name=%s", d["name"].as_string().c_str());
    return true;
}

std::string Engine::issue_device_token(const std::string& name) {
    MuGuard l(mu_, __FILE__, __LINE__);
    Json d = Json::object();
    d.set("id", random_id(4));
    d.set("name", name.substr(0, 48));
    d.set("token", random_id(16));
    d.set("created", iso_time(now_unix()));
    d.set("console", true);  // une autre PS5 (liaison), pas un navigateur
    const std::string t = d["token"].as_string();
    devices_.push(d);
    fs::write_atomic(fs::host(fs::join(dir_, "devices.json")), devices_.dump(true) + "\n");
    log("device issued for console name=%s", name.c_str());
    return t;
}

Json Engine::devices_json() const {
    MuGuard l(mu_, __FILE__, __LINE__);
    Json a = Json::array();
    for (const auto& d : devices_.items()) {
        Json x = Json::object();
        x.set("id", d["id"]);
        x.set("name", d["name"]);
        x.set("created", d["created"]);
        x.set("scope", d["scope"].as_string().empty() ? std::string("family") : d["scope"].as_string());
        if (d["scope"].as_string() == "friend") { x.set("rights", d["rights"]); x.set("expires", d["expires"]); }
        a.push(x);
    }
    return a;
}

bool Engine::forget_device(const std::string& id) {
    MuGuard l(mu_, __FILE__, __LINE__);
    Json kept = Json::array();
    bool found = false;
    for (const auto& d : devices_.items()) { if (d["id"].as_string() == id) found = true; else kept.push(d); }
    if (!found) return false;
    devices_ = kept;
    fs::write_atomic(fs::host(fs::join(dir_, "devices.json")), devices_.dump(true) + "\n");
    return true;
}

// À la fin d'un téléchargement BitTorrent : une copie vers l'endroit choisi (Paramètres › Réseau › Options BitTorrent),
// dans son dossier « Téléchargements » ; une tâche comme les autres (Transferts en cours, reprise, vérification).
void Engine::bt_after(const std::string& name, const std::string& dir) {
    const Settings s = settings();
    if (s.bt_done_copy.empty() || name.empty()) return;
    std::string src = "internal";
    {
        MuGuard l(mu_, __FILE__, __LINE__);
        std::size_t best = 0;
        for (const auto& p : places_)
            if (!p.mount.empty() && dir.rfind(p.mount, 0) == 0 && p.mount.size() > best) { src = p.id; best = p.mount.size(); }
    }
    // Tout connecteur : un disque de cette console, un NAS, le nuage, une Switch, une autre PS5 — la même liste que
    // « Fichiers » (Appareils › Parcourir), chacun avec sa racine (dossier réglé pour l'appareil) ; on range dans
    // <racine>/Téléchargements. Une autre PS5 arrive ici sous son identifiant de sauvegardes (« peer:… »).
    std::string dst = s.bt_done_copy;
    {
        std::string inst, place;
        if (dst.rfind("peer:", 0) == 0 && store::parse_peer_id(dst, inst, place)) dst = "peerfiles:" + inst + ":" + place;
    }
    std::string root;
    bool found = false;
    const Json all = files_places();  // gardée ici : itérer sur la liste d'un objet temporaire la lirait déjà détruite
    for (const auto& f : all.items())
        if (f["id"].as_string() == dst) { root = f["root"].as_string(); found = true; }
    if (!found) { log("bt: à la fin, copie de %s : destination %s introuvable", name.c_str(), dst.c_str()); return; }
    while (!root.empty() && root.back() == '/') root.pop_back();
    const std::string dst_dir = root + "/Téléchargements";
    Json b = Json::object();
    b.set("src_place", src);
    b.set("src_dir", dir);
    b.set("dst_place", dst);
    b.set("dst_dir", dst_dir);
    Json names = Json::array();
    names.push(name);
    b.set("names", names);
    std::string err;
    const std::string id = files_copy(b, err);
    log("bt: à la fin, copie de %s vers %s : %s", name.c_str(), s.bt_done_copy.c_str(), id.empty() ? err.c_str() : id.c_str());
}

// « Plein débit la nuit » : l'heure de la console dans la plage [de, à[ (qui peut passer minuit).
bool Engine::night_now(const Settings& s) const {
    if (!s.bt_night || s.bt_night_from == s.bt_night_to) return false;
    const std::int64_t t = now_unix() + utc_offset();
    const int h = static_cast<int>(((t % 86400) + 86400) % 86400 / 3600);
    return s.bt_night_from < s.bt_night_to ? (h >= s.bt_night_from && h < s.bt_night_to) : (h >= s.bt_night_from || h < s.bt_night_to);
}

// Débit de réception (Ko/s, 0 : sans limite) : le maximum réglé, sans limite la nuit, et pendant une partie le plus bas.
int Engine::dl_rate_kbps(const Settings& s) const {
    const int base = night_now(s) ? 0 : s.bt_rate_max;
    if (game_running_ && s.bt_rate_game > 0) return base > 0 ? std::min(s.bt_rate_game, base) : s.bt_rate_game;
    return base;
}

bt::Config Engine::bt_config(const Settings& s) const {
    bt::Config c;
    c.state_dir = fs::join(dir_, "bt");
    // Où ranger : un disque de cette console (interne, USB) ; ailleurs (NAS, nuage), l'interne pour l'instant.
    std::string root = "/data";
    {
        MuGuard l(mu_, __FILE__, __LINE__);
        for (const auto& p : places_) if (!s.dl_place.empty() && p.id == s.dl_place && !p.mount.empty()) root = p.mount;  // places_ : disques de cette console
    }
    c.save_dir = fs::join(root, "Téléchargements");
    c.port_from = s.bt_port_from; c.port_to = s.bt_port_to;
    c.tcp = s.bt_proto != "udp"; c.utp = s.bt_proto != "tcp";
    c.dht = s.bt_dht; c.upnp = s.bt_upnp;
    c.incoming = s.bt_accept_in;
    c.down_kbps = dl_rate_kbps(s);
    c.seed_ratio = s.bt_seed_ratio;
    c.seed_minutes = s.bt_seed_hours * 60;
    c.prealloc = s.bt_prealloc;
    c.space_check = s.bt_space_check;
    c.encrypt = s.bt_encrypt == "force" ? 1 : s.bt_encrypt == "off" ? 2 : 0;
    c.blocklist = s.bt_blocklist;
    {  // déplacer à la fin : un disque de cette console seulement
        MuGuard l(mu_, __FILE__, __LINE__);
        for (const auto& p : places_)
            if (!s.bt_done_move.empty() && p.id == s.bt_done_move && !p.mount.empty()) c.move_dir = fs::join(p.mount, "Téléchargements");
        for (const auto& p : places_)  // dossier surveillé : « Torrents à ajouter » sur le disque choisi (créé s'il manque)
            if (!s.bt_watch.empty() && p.id == s.bt_watch && !p.mount.empty()) { c.watch_dir = fs::join(p.mount, "Torrents à ajouter"); fs::mkdirs(fs::host(c.watch_dir)); }
    }
    c.up_kbps = s.bt_upload_max;
    c.active = s.bt_active;
    c.connections = s.bt_connections;
    return c;
}

Settings Engine::settings() const { MuGuard l(mu_, __FILE__, __LINE__); return settings_; }

bool Engine::update_settings(const std::function<void(Settings&)>& change) {
    std::lock_guard<std::recursive_mutex> w(settings_rw_mu_);
    Settings c = settings();
    change(c);
    return set_settings(c);
}

bool Engine::set_settings(const Settings& s) {
    std::lock_guard<std::recursive_mutex> w(settings_rw_mu_);
    {
        MuGuard l(mu_, __FILE__, __LINE__);
        settings_ = s;
    }
    autostart::write_launchers_file(dir_, s.launchers);  // lu par l'appli télé, même moteur arrêté
    updater_->set_channel(s.update_channel == "beta");
    updater_->set_source(s.update_source);
    center_updater_->set_channel(s.update_channel == "beta");
    center_updater_->set_source(s.update_source);
    fetcher_->set_enabled(s.covers_online);
    if (link_) link_->wan_configure(s.wan_enabled, static_cast<std::uint16_t>(s.wan_port), s.wan_public_host, s.wan_upnp);
    if (bt_) bt_->configure(bt_config(s));
    ++revision_;
    return fs::write_atomic(fs::host(fs::join(dir_, "settings.json")), s.to_json().dump(true) + "\n");
}

// --- Menu « Commencer » ---------------------------------------------------------------------------------------------

namespace {
bool full_task_has_vault(const tasks::Task& t) {
    for (const auto& c : t.request["item"]["components"].items())
        for (const auto& src : c["sources"].items()) if (src["relative"].as_string() == full::pbc_vault_rel) return true;
    return false;
}

// Fichiers de connexion d'applis (jf-token…) écartés de l'archive : chemins seulement, 200 au plus.
std::vector<std::string> full_task_secrets(const tasks::Task& t) {
    std::vector<std::string> out;
    for (const auto& c : t.request["item"]["components"].items())
        for (const auto& p : c["meta"]["left_out"].items())
            if (out.size() < 200 && p.as_string().rfind("/", 0) == 0 && full::secret_file(p.as_string())) out.push_back(p.as_string());
    return out;
}

Json strings_json(const std::vector<std::string>& v) {
    Json a = Json::array();
    for (const auto& x : v) a.push(x);
    return a;
}
}  // namespace

std::vector<std::string> Engine::full_last_secrets() {
    std::lock_guard<std::mutex> l(full_last_mu_);
    return full_last_secrets_;
}

std::int64_t Engine::full_last_note(const tasks::Task& t) {
    // Le nom de l'endroit, calculé avant de prendre le verrou : appareil réseau (son nom et son moyen), sinon le disque.
    std::string where;
    {
        const std::string rid = t.request["remote"].as_string(), did = t.request["disk_id"].as_string();
        store::Remote r;
        if (!rid.empty() && remotes_->find(rid, r)) where = r.tagged();
        else if (!did.empty()) { MuGuard m(mu_, __FILE__, __LINE__); for (const auto& p : places_) if (p.id == did) where = p.label; }
    }
    std::lock_guard<std::mutex> l(full_last_mu_);
    const std::int64_t at = t.finished ? t.finished : now_unix();
    if (at < full_last_at_) return 0;
    full_last_at_ = at;
    full_last_at_copy_.store(at);
    full_last_vault_ = full_task_has_vault(t);
    full_last_where_ = where;
    full_last_verified_ = false;  // le bilan (full_report) le dira, depuis le fil qui suit la fin de la tâche
    full_last_secrets_ = full_task_secrets(t);
    full_last_save();
    return at;
}

// Le petit fichier full-last.json (sous full_last_mu_).
void Engine::full_last_save() {
    Json j = Json::object();
    j.set("at", full_last_at_);
    j.set("vault", full_last_vault_);
    j.set("where", full_last_where_);
    j.set("verified", full_last_verified_);
    j.set("secrets", strings_json(full_last_secrets_));
    (void)fs::write_atomic(fs::host(fs::join(dir_, "full-last.json")), j.dump() + "\n");
}

// Le bilan de la dernière sauvegarde complète est lu : « vérifiée » seulement s'il s'agit toujours de celle-là.
void Engine::full_last_verified(std::int64_t at, bool verified) {
    std::lock_guard<std::mutex> l(full_last_mu_);
    if (at != full_last_at_) return;  // une autre, plus récente, est arrivée entre-temps
    full_last_verified_ = verified;
    full_last_save();
}

// Au démarrage : le petit fichier, sinon les tâches gardées (une seule fois, avant que le service ne tourne pour de bon).
void Engine::full_last_load() {
    std::string text;
    Json j;
    std::lock_guard<std::mutex> l(full_last_mu_);
    if (fs::read(fs::host(fs::join(dir_, "full-last.json")), text, 256u << 10) && Json::parse(text, j) && j.is_object()) {
        full_last_at_ = j["at"].as_int();
        full_last_at_copy_.store(full_last_at_);
        full_last_vault_ = j["vault"].as_bool();
        full_last_where_ = j["where"].as_string();
        full_last_verified_ = j["verified"].as_bool();  // ancien fichier sans ce champ : non affirmé
        for (const auto& p : j["secrets"].items()) if (full_last_secrets_.size() < 200 && full::secret_file(p.as_string())) full_last_secrets_.push_back(p.as_string());
        return;
    }
    for (const auto& t : queue_->list())
        if (t.type == tasks::Type::backup && t.state == tasks::State::done && t.request["item"]["key"].as_string() == "system:full-backup" && t.finished >= full_last_at_) {
            full_last_at_ = t.finished;
            full_last_at_copy_.store(full_last_at_);
            full_last_vault_ = full_task_has_vault(t);
            full_last_verified_ = false;  // sans le petit fichier, le bilan n'est pas connu : rien d'affirmé
            full_last_secrets_ = full_task_secrets(t);
        }
}

// Huit étapes. state : « done » (fait), « todo » (à faire), « warn » (à refaire), « skip » (rien à faire ici), « tip »
// (conseil, jamais une alerte). Aucun secret, aucun nom de compte.
Json Engine::start_steps() {
    const auto rems = remotes_->list();
    const auto pls = plans_->list();
    std::int64_t paired = 0;
    if (link_) { const Json pr = link_->peers(); for (const auto& p : pr.items()) paired += p["paired"].as_bool() && p["scope"].as_string().empty() ? 1 : 0; }
    std::int64_t usb = 0, phones = 0;
    {
        MuGuard l(mu_, __FILE__, __LINE__);
        for (const auto& p : places_) usb += p.type == Place::Type::usb ? 1 : 0;
        for (const auto& d : devices_.items()) phones += d["scope"].as_string() == "friend" ? 0 : 1;
    }
    std::int64_t outside = usb, clouds = 0;
    for (const auto& r : rems) {
        if (r.type == "share" || r.type == "switch" || !r.for_backups()) continue;
        ++outside;
        clouds += r.type == "ftp" || r.type == "smb" || r.type == "sftp" || r.type == "nfs" || r.type == "webdav" ? 0 : 1;
    }
    std::int64_t auto_plans = 0;
    for (const auto& p : pls) auto_plans += p.enabled && p.timing != plans::Timing::manual ? 1 : 0;
    const bool has_vault = vault_exists();
    const bool fresh = rems.empty() && pls.empty() && paired == 0;
    std::int64_t last = 0;
    bool last_vault = false;
    std::string last_where;
    bool last_verified = false;
    { std::lock_guard<std::mutex> l(full_last_mu_); last = full_last_at_; last_vault = full_last_vault_; last_where = full_last_where_; last_verified = full_last_verified_; }
    const std::int64_t now = now_unix();
    const Settings cfg = settings();
    Json steps = Json::array();
    auto add = [&](const char* id, const char* state, Json extra = Json::object()) { extra.set("id", id); extra.set("state", state); steps.push(extra); };
    add("restore", fresh && !has_vault ? "todo" : "skip");
    { Json x = Json::object(); x.set("count", outside); add("places", outside > 0 ? "done" : "todo", x); }
    add("vault", has_vault ? "done" : "todo");
    {
        Json x = Json::object();
        x.set("at", last);
        x.set("vault", last_vault);
        x.set("where", last_where);  // nom de l'endroit seulement (fiche d'une console dans PS5 Center)
        x.set("verified", last_verified);
        const bool old = last && (now - last > 30 * 86400 || now < last);
        x.set("old", old);
        add("full", !last ? "todo" : old || (has_vault && !last_vault) ? "warn" : "done", x);
    }
    { Json x = Json::object(); x.set("count", auto_plans); add("plans", auto_plans ? "done" : "todo", x); }
    { Json x = Json::object(); x.set("ps5", paired); x.set("phones", phones); add("pair", paired + phones ? "done" : "todo", x); }
    { Json x = Json::object(); x.set("count", std::min<std::int64_t>(3, 1 + outside)); x.set("clouds", clouds); add("three", outside >= 2 ? "done" : "tip", x); }
    {   // Sauvegarde système de Sony sur clé USB (reprise guidée, sony_backup.cpp) : faite si l'utilisateur en a confirmé une
        // depuis moins de 90 jours ; sinon un conseil (elle efface la console à la restauration : jamais une alerte).
        std::int64_t sony_at = 0;
        {
            std::lock_guard<std::mutex> l(sony_mu_);
            sony_state_load_locked();
            for (const auto& c : sony_state_["confirmed"].items()) sony_at = std::max(sony_at, c["at"].as_int());
        }
        Json x = Json::object();
        x.set("at", sony_at);
        x.set("usb", usb);
        add("sony", sony_at && now - sony_at < 90 * 86400 ? "done" : "tip", x);
    }
    {   // C24 : l'autre appli de la suite, proposée tant qu'elle manque ici ; un conseil, jamais compté comme à faire.
        Json missing = Json::array();
        const std::string base(fs::dirname(app_dir_));
        for (const char* tid : {kBackupCenterTid, kPs5CenterTid})
            if (!fs::exists(fs::host(fs::join(fs::join(base, tid), "version.json")))) missing.push(std::string(tid));
        Json x = Json::object();
        x.set("missing", missing);
        const bool offer = missing.size() > 0 && !cfg.suite_suggest_off;
        add("suite", offer ? "tip" : "skip", x);
        if (offer && !cfg.home_ack.count("suite_notice")) {  // une seule fois par PS5 (la règle « pendant une partie » s'applique)
            if (update_settings([](Settings& c) { c.home_ack["suite_notice"] = {"1"}; })) {
                const bool bc = missing[std::size_t{0}].as_string() == kBackupCenterTid;
                notify::send(bc ? ui_text("Backup Center protège vos jeux et vos parties : l'installer ?") : ui_text("PS5 Center rassemble vos PS5 : l'installer ?"),
                             bc ? ui_text("PS5 Center › Accueil › À faire") : ui_text("Backup Center › Paramètres › Mises à jour"));
            }
        }
    }
    std::int64_t done = 0, left = 0;
    std::string next;
    for (const auto& s : steps.items()) {
        const std::string st = s["state"].as_string();
        if (st == "done" || st == "skip") ++done;
        else if (st != "tip") { ++left; if (next.empty()) next = s["id"].as_string(); }
    }
    Json out = Json::object();
    out.set("steps", steps);
    out.set("done", done);
    out.set("total", static_cast<std::int64_t>(steps.size()));
    out.set("left", left);   // étapes à faire, conseils non comptés
    out.set("next", next);
    out.set("fresh", fresh);
    out.set("hidden", cfg.home_ack.count("start_card") > 0);
    return out;
}

// 2/12 : l'écran de départ commun. Quatre écrans, dans cet ordre ; « L'essentiel » est propre à chaque appli, les trois
// autres sont communs (passés dans l'une, jamais reposés dans l'autre).
Json Engine::first_screen(const std::string& app, bool look) {
    const Settings cfg = settings();
    const std::string me = app == kPs5CenterTid ? kPs5CenterTid : kBackupCenterTid;
    Json left = Json::array();
    for (const std::string& id : {std::string("welcome"), "essentials:" + me, std::string("sister"), std::string("phone")})
        if (std::find(cfg.first_seen.begin(), cfg.first_seen.end(), id) == cfg.first_seen.end()) left.push(id.rfind("essentials:", 0) == 0 ? std::string("essentials") : id);
    Json out = Json::object();
    out.set("open", cfg.first_screen && left.size() > 0);
    out.set("left", left);
    Json seen = Json::array();
    for (const auto& id : cfg.first_seen) seen.push(id);
    out.set("seen", seen);
    out.set("auto_install", cfg.update_auto_install);
    std::int64_t vaults = 0, fulls = 0;
    if (look && cfg.first_screen && left.size() && left[std::size_t{0}].as_string() == "welcome") {
        // Seulement sur une console neuve, à l'écran de bienvenue : les coffres des disques d'ici (vault_find, chaque endroit
        // borné à 5 s) et les sauvegardes complètes qu'ils portent. Jamais un NAS ici : il n'y en a pas encore.
        Json f;
        if (vault_find(Json::object(), f).empty()) vaults = static_cast<std::int64_t>(f["files"].size());
        const Json arch = full_archives();  // gardée le temps de la boucle (pas un temporaire)
        for (const auto& a : arch["archives"].items()) fulls += a["state"].as_string() != "partial" ? 1 : 0;
    }
    out.set("vaults", vaults);
    out.set("fulls", fulls);
    return out;
}

bool Engine::first_seen_add(const std::string& id) {
    if (!first_screen_id(id)) return false;
    return update_settings([id](Settings& c) {
        if (std::find(c.first_seen.begin(), c.first_seen.end(), id) == c.first_seen.end() && c.first_seen.size() < 8) c.first_seen.push_back(id);
    });
}

bool Engine::start_hide(bool hide) {
    return update_settings([hide](Settings& c) {
        if (hide) c.home_ack["start_card"] = {"1"};
        else c.home_ack.erase("start_card");
    });
}

}  // namespace pbc
