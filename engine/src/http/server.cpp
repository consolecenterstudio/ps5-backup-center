#include "update/autostart.hpp"
#include "http/server.hpp"
#include "core/http_client.hpp"

#include <cctype>
#include <chrono>
#include <condition_variable>
#include <functional>

#include <map>
#include <mutex>
#include <ctime>

#include <algorithm>
#include <arpa/inet.h>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include "core/bounded.hpp"
#include "core/fs.hpp"
#include "core/json.hpp"
#include "core/ours.hpp"
#include "store/discover.hpp"
#include "core/notify.hpp"
#include "core/memory.hpp"
#include "core/util.hpp"
#include "accounts/accounts.hpp"
#include "engine.hpp"
#include "link/link.hpp"
#include "http/web_assets.hpp"
#include "http/vault_routes.hpp"
#include "vault/vault.hpp"
#include "images/images.hpp"
#include "core/image.hpp"

namespace pbc {

namespace {
// Version du contrat d'API entre le moteur et nos applis (Backup Center, PS5 Center) : +1 à chaque changement
// qu'une appli doit connaître. PS5 Center refuse un moteur plus ancien que ce qu'il demande (« mettez à jour Backup Center »).
constexpr int kApiVersion = 1;

// Qui parle au moteur : « tv/3.2.18 », « center/0.1.0 », « center-web/… » (en-tête X-PBC-Client). Dernier appel par sorte.
std::mutex g_clients_mu;
std::map<std::string, std::int64_t> g_clients_seen;
void note_client(const std::string& client) {
    const std::string kind = client.substr(0, client.find('/')).substr(0, 24);
    std::lock_guard<std::mutex> l(g_clients_mu);
    if (g_clients_seen.size() < 16 || g_clients_seen.count(kind)) g_clients_seen[kind] = static_cast<std::int64_t>(std::time(nullptr));
}
Json apps_seen() {
    const std::int64_t now = static_cast<std::int64_t>(std::time(nullptr));
    Json o = Json::object();
    std::lock_guard<std::mutex> l(g_clients_mu);
    for (const auto& [k, t] : g_clients_seen) o.set(k, now - t);
    return o;
}

// Adresse de cette PS5 sur le réseau local, relue au plus toutes les 30 s (/status est appelé souvent).
std::string local_address() {
    static std::mutex mu;
    static std::string cached;
    static std::int64_t at = 0;
    const std::int64_t now = static_cast<std::int64_t>(std::time(nullptr));
    std::lock_guard<std::mutex> l(mu);
    if (!at || now - at >= 30 || now < at) { cached = link::local_ipv4(); at = now; }
    return cached;
}

// Nos applis installées sur cette console : { "PPSA99950": "3.2.18", "PPSA99951": "" } (vide = absente), d'après le
// version.json de chaque paquet, voisin de notre dossier. Relu au plus toutes les 30 s : /status est appelé souvent.
Json suite_versions(const std::string& app_dir) {
    static std::mutex mu;
    static Json cached;
    static std::int64_t at = 0;
    const std::int64_t now = static_cast<std::int64_t>(std::time(nullptr));
    std::lock_guard<std::mutex> l(mu);
    if (at && now - at < 30 && now >= at) return cached;
    const std::string base = app_dir.substr(0, app_dir.rfind('/'));
    Json out = Json::object();
    for (const char* tid : {pbc::kBackupCenterTid, pbc::kPs5CenterTid}) {
        std::string body, v;
        Json j;
        if (pbc::fs::read(pbc::fs::host(base + "/" + tid + "/version.json"), body, 64u << 10) && Json::parse(body, j)) v = j["version"].as_string();
        out.set(tid, v);
    }
    cached = out;
    at = now;
    return out;
}


constexpr std::size_t max_request = 64 * 1024;
constexpr int max_clients = 16;

struct Request {
    std::string method, path, query, body, token, client;
    std::string peer;                // adresse IP de l'appelant
    std::string range;               // « Range: bytes=… » (clips de la galerie)
    bool stream = false;             // PUT /api/v2/link/inbox : le corps reste dans la socket (body = début déjà lu)
    std::uint64_t stream_length = 0; // taille totale annoncée
    std::string param(std::string_view name) const;
};

std::string url_encode(std::string_view s) {  // chemin d'adresse : lettres, chiffres et -._~ gardés, le reste en %XX
    static const char* hex = "0123456789ABCDEF";
    std::string o;
    for (unsigned char c : s) {
        if (std::isalnum(c) || c == '-' || c == '.' || c == '_' || c == '~') o += static_cast<char>(c);
        else { o += '%'; o += hex[c >> 4]; o += hex[c & 15]; }
    }
    return o;
}

std::string url_decode(std::string_view s) {
    std::string out;
    for (std::size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '+') out += ' ';
        else if (s[i] == '%' && i + 2 < s.size()) {
            auto hex = [](char c) { return c >= '0' && c <= '9' ? c - '0' : (c | 32) >= 'a' && (c | 32) <= 'f' ? (c | 32) - 'a' + 10 : -1; };
            int a = hex(s[i + 1]), b = hex(s[i + 2]);
            if (a < 0 || b < 0) { out += s[i]; continue; }
            out += static_cast<char>(a * 16 + b);
            i += 2;
        } else out += s[i];
    }
    return out;
}

std::string Request::param(std::string_view name) const {
    std::string_view q(query);
    while (!q.empty()) {
        auto amp = q.find('&');
        auto pair = q.substr(0, amp);
        auto eq = pair.find('=');
        if (pair.substr(0, eq) == name) return eq == std::string_view::npos ? std::string() : url_decode(pair.substr(eq + 1));
        if (amp == std::string_view::npos) break;
        q.remove_prefix(amp + 1);
    }
    return {};
}

template <class Stop> bool send_all(int fd, const char* p, std::size_t n, Stop stop) {
    // Sur la console, la socket acceptée hérite du mode non bloquant de l'écoute : une réponse plus grosse que le
    // tampon (≈ 8 Ko en local) renvoie EAGAIN. On attend que l'autre côté lise (60 s au plus), sans rien perdre.
    auto stalled = std::chrono::steady_clock::now();  // depuis le dernier octet parti
    while (n) {
        ssize_t w = ::send(fd, p, n, 0);
        if (w < 0) {
            if (errno == EINTR) continue;
            if (stop()) return false;  // l'arrêt du moteur n'attend pas un client qui ne lit plus
            if ((errno == EAGAIN || errno == EWOULDBLOCK) && std::chrono::steady_clock::now() - stalled < std::chrono::seconds(60)) {
                pollfd pw{fd, POLLOUT, 0};
                ::poll(&pw, 1, 500);
                continue;
            }
            return false;
        }
        stalled = std::chrono::steady_clock::now();
        p += w;
        n -= static_cast<std::size_t>(w);
    }
    return true;
}
bool send_all(int fd, const char* p, std::size_t n) { return send_all(fd, p, n, [] { return false; }); }

thread_local int t_status = 0;          // diagnostic : dernière réponse de ce fil
thread_local std::size_t t_bytes = 0;
thread_local bool t_sent = false;
void respond(int fd, int status, const char* type, const std::string& body) {
    t_status = status; t_bytes = body.size();
    const char* reason = status == 200 ? "OK" : status == 202 ? "Accepted" : status == 400 ? "Bad Request" : status == 401 ? "Unauthorized"
                       : status == 404 ? "Not Found" : status == 409 ? "Conflict" : status == 503 ? "Service Unavailable" : "Error";
    char head[256];
    int n = std::snprintf(head, sizeof head,
                          "HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\nCache-Control: no-store\r\n"
                          "Access-Control-Allow-Origin: *\r\nConnection: close\r\n\r\n",
                          status, reason, type, body.size());
    t_sent = send_all(fd, head, static_cast<std::size_t>(n)) && send_all(fd, body.data(), body.size());
}
// msgf : « français rempli \x1f texte fixe \x1e param… » → `field` (français), et `field_key` + `field_args` quand
// le message est seul (rien collé devant) : on refait le français depuis la clé et les paramètres, et on compare.
void split_msgf(Json& j, const std::string& field, const std::string& message) {
    const auto sep = message.find('\x1f');
    if (sep == std::string::npos) { j.set(field, message); return; }
    // msgf : « français rempli \x1f texte fixe \x1e param… ». La clé n'est donnée que si le message est seul (rien collé
    // devant) : on refait le français depuis la clé et les paramètres, et on compare.
    const std::string text = message.substr(0, sep), rest = message.substr(sep + 1);
    std::vector<std::string> parts;
    for (std::size_t p = 0;;) { const auto q = rest.find('\x1e', p); parts.push_back(rest.substr(p, q == std::string::npos ? q : q - p)); if (q == std::string::npos) break; p = q + 1; }
    std::string again;
    std::size_t k = 1;
    for (std::size_t i = 0; i < parts[0].size(); ++i) {
        if (parts[0][i] == '%' && i + 1 < parts[0].size() && (parts[0][i + 1] == 's' || parts[0][i + 1] == 'd')) { if (k < parts.size()) again += parts[k]; ++k; ++i; }
        else if (parts[0][i] == '%' && i + 1 < parts[0].size() && parts[0][i + 1] == '%') { again += '%'; ++i; }
        else again += parts[0][i];
    }
    j.set(field, text);
    if (again == text && text.find('\x1f') == std::string::npos) {
        j.set(field + "_key", parts[0]);
        Json a = Json::array();
        for (std::size_t i = 1; i < parts.size(); ++i) a.push(parts[i]);
        j.set(field + "_args", a);
    }
}
// Toute valeur texte d'une réponse qui porte un msgf : dans un objet, `champ`, `champ_key`, `champ_args` ; dans une
// liste, le français seul. Ne parcourt que si le texte produit contient le séparateur (rare).
Json clean_msgf(const Json& in) {
    if (in.is_object()) {
        Json o = Json::object();
        for (const auto& [k, v] : in.members()) {
            if (v.is_string() && v.as_string().find('\x1f') != std::string::npos) split_msgf(o, k, v.as_string());
            else o.set(k, clean_msgf(v));
        }
        return o;
    }
    if (in.is_array()) {
        Json a = Json::array();
        for (const auto& v : in.items()) a.push(v.is_string() ? Json(msg_text(v.as_string())) : clean_msgf(v));
        return a;
    }
    return in;
}
void json(int fd, int status, const Json& j) {
    std::string body = j.dump();
    if (body.find("\\u001f") != std::string::npos) body = clean_msgf(j).dump();
    respond(fd, status, "application/json; charset=utf-8", body);
}
void error(int fd, int status, const std::string& message) {
    Json j = Json::object();
    split_msgf(j, "error", message);
    json(fd, status, j);
}

bool read_request(int fd, Request& r) {
    std::string buf;
    char tmp[8192];
    std::size_t header_end = std::string::npos, content_length = 0;
    for (;;) {
        pollfd p{fd, POLLIN, 0};
        if (::poll(&p, 1, 5000) <= 0) return false;
        ssize_t n = ::recv(fd, tmp, sizeof tmp, 0);
        if (n <= 0) return false;
        buf.append(tmp, static_cast<std::size_t>(n));
        if (buf.size() > max_request && !(header_end != std::string::npos && r.stream)) return false;
        if (header_end == std::string::npos) {
            header_end = buf.find("\r\n\r\n");
            if (header_end == std::string::npos) continue;
            std::string_view head(buf.data(), header_end);
            auto line_end = head.find("\r\n");
            std::string_view line = head.substr(0, line_end);
            auto s1 = line.find(' '), s2 = line.find(' ', s1 + 1);
            if (s1 == std::string_view::npos || s2 == std::string_view::npos) return false;
            r.method = std::string(line.substr(0, s1));
            std::string_view target = line.substr(s1 + 1, s2 - s1 - 1);
            auto qm = target.find('?');
            r.path = url_decode(target.substr(0, qm));
            if (qm != std::string_view::npos) r.query = std::string(target.substr(qm + 1));
            std::size_t pos = line_end == std::string_view::npos ? head.size() : line_end + 2;
            while (pos < head.size()) {
                auto e = head.find("\r\n", pos);
                std::string_view h = head.substr(pos, e == std::string_view::npos ? head.size() - pos : e - pos);
                auto colon = h.find(':');
                if (colon != std::string_view::npos) {
                    std::string key(h.substr(0, colon));
                    for (auto& c : key) c = static_cast<char>(c | 32);
                    std::string_view val = h.substr(colon + 1);
                    while (!val.empty() && val.front() == ' ') val.remove_prefix(1);
                    if (key == "content-length") content_length = static_cast<std::size_t>(std::strtoull(std::string(val).c_str(), nullptr, 10));
                    else if (key == "x-pbc-token") r.token = std::string(val);
                    else if (key == "range") r.range = std::string(val).substr(0, 64);
                    else if (key == "x-pbc-client") r.client = std::string(val).substr(0, 64);
                }
                if (e == std::string_view::npos) break;
                pos = e + 2;
            }
            // Réception d'un fichier d'une autre console : flux jusqu'à 4 Go, lu par le gestionnaire (jamais en mémoire).
            if (r.method == "PUT" && (r.path == "/api/v2/link/inbox" || r.path == "/api/v2/link/fs/chunk" || r.path == "/api/v2/upload/chunk" || r.path == "/api/v2/vault/upload") && content_length <= (4ull << 30)) {
                r.stream = true;
                r.stream_length = content_length;
                r.body = buf.substr(header_end + 4);
                return true;
            }
            if (content_length > max_request) return false;
        }
        if (buf.size() >= header_end + 4 + content_length) {
            r.body = buf.substr(header_end + 4, content_length);
            return true;
        }
    }
}

std::vector<Part> parts_of(const Json& a) {
    std::vector<Part> v;
    for (const auto& p : a.items()) { Part x; if (parse_part(p.as_string(), x)) v.push_back(x); }
    return v;
}

}  // namespace

bool HttpServer::start() {
    quit_ = false;
    int err = 0;
    if (!listener_.open(port_, 32, true, &err)) {
        static int reported = 0;
        if (!reported++) log("http bind busy port=%u errno=%d (waiting)", port_, err);
        return false;
    }
    port_ = listener_.port();
    thread_ = std::thread([this] { accept_loop(); });
    log("http listening port=%u", port_);
    return true;
}

void HttpServer::stop() {
    if (quit_.exchange(true)) return;
    listener_.close();
    if (thread_.joinable()) thread_.join();
    // Les connexions en cours ont 3 s pour finir ; au-delà, on n'attend plus (elles mourront avec le processus).
    for (int i = 0; i < 300 && clients_.load() > 0; ++i) ::usleep(10 * 1000);
}

// Lectures sur disque lancées par des demandes (état des images, compatibilité…) : UNE SEULE à la fois par sorte.
// Si une lecture traîne (disque ou montage coincé), les demandes suivantes reçoivent tout de suite le dernier résultat
// connu, marqué « stale », au lieu de se coincer à leur tour — au pire un seul fil reste bloqué, jamais tout le serveur.
namespace {
struct Flight {
    std::mutex mu;
    std::condition_variable cv;
    bool running = false;
    std::uint64_t gen = 0, done = 0;  // done : la dernière lecture finie (3.2.63)
    std::map<std::string, Json> last;  // dernier résultat par clé (ex. élément)
};
Json single_flight(Flight& f, const std::string& key, int wait_ms, std::function<Json()> work) {
    std::unique_lock<std::mutex> l(f.mu);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(wait_ms);
    // 3.2.63 : une lecture d'une autre clé en cours (ex. le résumé d'un autre compte) : on attend sa fin, puis on lance
    // la nôtre dans le temps qui reste ; avant, la demande repartait sans rien.
    std::uint64_t mine = 0;
    for (;;) {
        if (!f.running) {
            if (mine && f.done >= mine) break;  // la nôtre est finie
            f.running = true;
            const std::uint64_t my = mine = ++f.gen;
            std::thread([&f, key, work, my] {
                Json r = work();
                std::lock_guard<std::mutex> g(f.mu);
                f.last[key] = r;
                f.done = my;
                if (f.gen == my) f.running = false;
                f.cv.notify_all();
            }).detach();
        }
        if (f.cv.wait_until(l, deadline) == std::cv_status::timeout) break;
    }
    auto it = f.last.find(key);
    if (it != f.last.end() && ((mine && f.done >= mine) || !f.running)) return it->second;  // la nôtre (ou rien en cours)
    // Toujours en cours (ou rien encore pour cette clé) : ce qu'on a, marqué comme pas à jour.
    Json r = it != f.last.end() ? it->second : Json::object();
    if (!r.is_object()) r = Json::object();
    r.set("stale", true);
    r.set("busy", true);
    return r;
}
Flight g_images_flight, g_compat_flight, g_overview_flight, g_summary_flight, g_players_flight;

// 3.2.63 (mémoire, PS5-02 : 939 Mo pris pendant « Tout comparer », avec le rapport de sauvegarde complète, la vue des
// parties, le plan des parties et deux listes de jeux en même temps ; le malloc de la console n'en rend qu'une partie) :
// UNE lecture lourde à la fois, pour tout le moteur. Les autres attendent sans rien allouer ; au-delà du délai, les vues
// relues sans cesse (parties, résumé, jeux) reçoivent leur dernier résultat, les autres un refus clair (503).
std::timed_mutex g_heavy;
thread_local bool t_heavy = false;  // ce fil tient déjà g_heavy : une lecture lourde appelée dessous ne le reprend jamais
// Tenir g_heavy le temps d'une lecture (fils des lectures en commun) ; rien si ce fil le tient déjà.
struct HeavyHold {
    std::unique_lock<std::timed_mutex> l;
    bool mine = false;
    HeavyHold() : l(g_heavy, std::defer_lock) { if (!t_heavy) { l.lock(); t_heavy = mine = true; } }
    ~HeavyHold() { if (mine) t_heavy = false; }
};
bool heavy_route(const std::string& method, const std::string& path) {
    static const char* const get_paths[] = {"/api/v2/fullbackup/report", "/api/v2/fullbackup/restore-plan", "/api/v2/sync/parties/plan", "/api/v2/sync/apps/plan",
                                            "/api/v2/sync/copies/plan", "/api/v2/apps/versions", "/api/v2/trash"};
    if (method == "POST") return path == "/api/v2/backups/compare-all";
    if (method != "GET") return false;
    for (const char* p : get_paths) if (path == p) return true;
    return false;
}
// Réponse d'une vue en commun : son dernier résultat (même ancien) ; rien encore et une autre lecture lourde en cours : 503
// (les applis gardent ce qu'elles montrent, jamais une liste vide).
bool busy_without_data(const Json& r) { return r["busy"].as_bool() && r.size() <= 2; }
}  // namespace

void HttpServer::accept_loop() {
    unsigned reopened = 0;
    while (!quit_) {
        sockaddr_in peer{};
        const int fd = listener_.wait(peer, 250);
        if (listener_.reopened() != reopened) { reopened = listener_.reopened(); log("http: réseau coupé puis revenu, nouvelle écoute port=%u (%u)", port_, reopened); }
        if (fd < 0) continue;
        // L'app télé tourne sur la console : ses requêtes arrivent par la boucle locale.
        const bool local = peer.sin_family == AF_INET && (ntohl(peer.sin_addr.s_addr) >> 24) == 127;
        if (clients_.load() >= max_clients) {
            // Saturé : passent quand même la demande d'arrêt (relais d'un nouveau moteur), l'état (« es-tu là ? », jamais
            // refusé : sinon l'appli télé croit le moteur parti) et, dans une petite marge, les demandes de l'appli télé.
            timeval ptv{0, 300 * 1000};
            ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &ptv, sizeof ptv);
            char head[48] = {0};
            const ssize_t n = ::recv(fd, head, sizeof head - 1, MSG_PEEK);
            const bool stop = n > 0 && std::strncmp(head, "POST /api/v2/engine/stop", 24) == 0;
            const bool status = n > 0 && std::strncmp(head, "GET /api/v2/status", 18) == 0;
            if (!stop && !status && !(local && clients_.load() < max_clients + 8)) { error(fd, 503, "serveur occupé"); ::close(fd); continue; }
        }
        // Une connexion muette ou très lente ne garde pas sa place indéfiniment : 20 s pour envoyer sa demande,
        // 60 s pour recevoir la réponse.
        timeval rtv{20, 0}, stv{60, 0};
        ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &rtv, sizeof rtv);
        ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &stv, sizeof stv);
        ++clients_;
        std::thread([this, fd, local] { handle(fd, local); ::close(fd); --clients_; }).detach();
    }
}

void HttpServer::serve(int fd) {
    timeval rtv{20, 0}, stv{60, 0};
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &rtv, sizeof rtv);
    ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &stv, sizeof stv);
    ++clients_;
    std::thread([this, fd] { handle(fd, false); ::shutdown(fd, SHUT_RDWR); ::close(fd); --clients_; }).detach();
}

namespace {
// Demandes en cours (diagnostic des saturations : « serveur occupé » sans savoir par qui).
std::mutex g_inflight_mu;
std::map<int, std::pair<std::string, std::int64_t>> g_inflight;  // descripteur → (« GET /api/v2/… [ip] », début)
struct Inflight {
    int fd;
    Inflight(int f, const std::string& what) : fd(f) { std::lock_guard<std::mutex> l(g_inflight_mu); g_inflight[f] = {what, now_unix()}; }
    ~Inflight() { std::lock_guard<std::mutex> l(g_inflight_mu); g_inflight.erase(fd); }
};
Json inflight_json() {
    std::vector<std::pair<std::int64_t, std::string>> v;
    { std::lock_guard<std::mutex> l(g_inflight_mu); for (const auto& [fd, x] : g_inflight) v.push_back({x.second, x.first}); }
    std::sort(v.begin(), v.end());
    Json a = Json::array();
    const std::int64_t now = now_unix();
    for (std::size_t i = 0; i < v.size() && i < 24; ++i) { Json j = Json::object(); j.set("what", v[i].second); j.set("age", now - v[i].first); a.push(j); }
    return a;
}
}  // namespace

void HttpServer::handle(int fd, bool local) {
    Request r;
    if (!read_request(fd, r)) return;
    {
        sockaddr_in a{};
        socklen_t al = sizeof a;
        char ip[INET_ADDRSTRLEN] = {0};
        if (::getpeername(fd, reinterpret_cast<sockaddr*>(&a), &al) == 0) ::inet_ntop(AF_INET, &a.sin_addr, ip, sizeof ip);
        r.peer = ip;
    }
    Engine& e = engine_;
    const std::string what_q = r.path.size() > 90 ? r.path.substr(0, 90) : r.path;
    const Inflight inflight(fd, r.method + " " + what_q + " [" + r.peer + "]");
    struct PeakNote {  // la requête qui fait battre le record de mémoire est notée dans le journal (diagnostic CE-15773-3)
        std::string what; std::uint64_t p0 = memory::peak_inuse();
        ~PeakNote() { if (!what.empty()) memory::note_peak(what.c_str(), p0); }
    } peak_note;
    peak_note.what = r.method + " " + r.path;
    // 3.2.63 : une lecture lourde à la fois (voir g_heavy) ; l'appli télé (locale) attend moins que la page.
    std::unique_lock<std::timed_mutex> heavy(g_heavy, std::defer_lock);
    if (heavy_route(r.method, r.path) && !t_heavy) {
        if (!heavy.try_lock_for(std::chrono::seconds(local ? 12 : 25))) {
            std::string err = "une autre lecture lourde est en cours : réessayez dans un moment";
            error(fd, 503, err);
            return;
        }
        t_heavy = true;
    }
    struct HeavyFlag { bool on; ~HeavyFlag() { if (on) t_heavy = false; } } heavy_flag{heavy.owns_lock()};  // le fil sert d'autres requêtes ensuite

    // Partager ma copie : /s/<jeton>/<nom>.zip, libre (le jeton, temporaire, ne donne que cette copie, en lecture).
    if (r.method == "GET" && r.path.rfind("/s/", 0) == 0) {
        std::string tok = r.path.substr(3);
        if (const auto sl = tok.find('/'); sl != std::string::npos) tok.resize(sl);
        Engine::ShareZip z;
        std::string err;
        if (tok.empty() || !e.share_zip(tok, z, err)) {
            respond(fd, 404, "text/plain; charset=utf-8", "PS5 Backup Center : " + err + "\n(link expired or stopped)\n");
            return;
        }
        std::string fname;
        for (char c : z.name) fname += (c == '"' || static_cast<unsigned char>(c) >= 128) ? '_' : c;
        const std::string head = "HTTP/1.1 200 OK\r\nContent-Type: application/zip\r\nContent-Length: " + std::to_string(z.size) +
                                 "\r\nContent-Disposition: attachment; filename=\"" + fname + "\"; filename*=UTF-8''" + url_encode(z.name) +
                                 "\r\nCache-Control: no-store\r\nConnection: close\r\n\r\n";
        t_status = 200; t_bytes = z.size;
        t_sent = send_all(fd, head.data(), head.size()) && z.write([fd](const char* p, std::size_t n) { return send_all(fd, p, n); });
        return;
    }
    // Pages web (libres : elles ne contiennent aucune donnée ; les données passent par l'API).
    if (r.method == "GET" && r.path.rfind("/api/", 0) != 0) {
        // Deux services distincts du même moteur : 52370 = Backup Center, 52372 = PS5 Center (sa page à l'adresse « / »).
        const bool home = r.path == "/" || (face_ == "center" && r.path == "/index.html");
        const std::string want = home ? (face_ == "center" ? "/center/index.html" : "/index.html") : r.path;
        for (unsigned i = 0; i < web::asset_count; ++i)
            if (want == web::assets[i].path) {
#if !defined(PBCK_PS5)
                // Mac seulement (essais du web) : la page lue dans son dossier, sans recompiler le moteur.
                if (const char* dir = std::getenv("PBC_WEB_DIR"); dir && want.find("..") == std::string::npos) {
                    std::string data;
                    if (fs::read(std::string(dir) + want, data, 32u << 20)) { respond(fd, 200, web::assets[i].type, data); return; }
                }
#endif
                respond(fd, 200, web::assets[i].type, std::string(reinterpret_cast<const char*>(web::assets[i].data), web::assets[i].size));
                return;
            }
        error(fd, 404, "page inconnue");
        return;
    }
    // Accès libre : état du moteur (version, santé) et appairage par code. Tout le reste exige un jeton.
    if (!r.client.empty()) note_client(r.client);  // qui parle au moteur (aussi pour /status, l'appel le plus fréquent)
    if (r.method == "GET" && r.path == "/api/v2/status") {
        Json st = e.status();
#if !defined(PBCK_PS5)
        if (const char* v = std::getenv("PBC_DEMO_VERSION")) st.set("version", v);  // captures de démonstration sur le Mac
#endif
        st.set("api", static_cast<std::int64_t>(kApiVersion));
        st.set("maintenance", true);  // automatisations (plans kind=maintenance) disponibles
        st.set("address", local_address());  // adresse de cette PS5 sur le réseau local (accueil et diagnostic de PS5 Center)  // contrat d'API : PS5 Center vérifie qu'il est assez récent
        st.set("apps_seen", apps_seen());  // nos applis qui parlent au moteur (dernier appel, en secondes)
        st.set("name", e.console_name());  // nom de cette console (PS5 Center, tableau des consoles)
        st.set("suite", suite_versions(e.app_dir()));  // nos applis installées ici et leur version (PS5 Center)
        st.set("center_update", e.center_update_brief());  // tuile de l'Accueil : seulement s'il y a quelque chose à faire
        st.set("inflight", inflight_json());
        st.set("clients", clients_.load());
        json(fd, 200, st);
        return;
    }
    if (r.method == "OPTIONS") { respond(fd, 200, "text/plain", ""); return; }
    if (e.token().empty()) { error(fd, 503, "moteur en cours de démarrage"); return; }

    Json body;
    if (!r.stream && !r.body.empty() && !Json::parse(r.body, body)) { error(fd, 400, "JSON invalide"); return; }

    if (r.method == "POST" && r.path == "/api/v2/pair") {
        std::string token, err;
        if (!e.pair(body["code"].as_string(), body["name"].as_string(), token, err)) { error(fd, 401, err); return; }
        Json j = Json::object();
        j.set("token", token);
        if (const Engine::Access pa = e.access(token); pa.is_friend) {  // code d'ami : la PS5 qui s'associe saura qu'elle est invitée
            Json rr = Json::array();
            for (const auto& x : pa.rights) rr.push(x);
            j.set("scope", "friend");
            j.set("rights", rr);
            j.set("expires", pa.expires);
        }
        json(fd, 200, j);
        return;
    }
    // Une autre PS5 télécharge notre version installée : jeton à usage limité dans le chemin (le client de mise à jour
    // ne garde pas les paramètres d'adresse). Lecture seule, seulement les fichiers de l'app.
    if (r.method == "GET" && r.path.rfind("/api/v2/update/self/", 0) == 0) {
        const std::string rest = r.path.substr(20);
        const auto sl = rest.find('/');
        if (sl == std::string::npos || !e.update_token_ok(rest.substr(0, sl))) { error(fd, 401, "jeton de mise à jour invalide"); return; }
        const std::string what = rest.substr(sl + 1);
        if (what == "manifest.json") { json(fd, 200, e.updater().self_manifest()); return; }
        std::string path;
        if (what.rfind("files/", 0) == 0 && e.updater().self_file_path(url_decode(what.substr(6)), path)) {
            // 3.2.63 (mémoire) : par morceaux de 64 Kio, jamais le fichier entier en mémoire (le moteur fait 40 Mo).
            FILE* f = std::fopen(path.c_str(), "rb");
            if (!f) { error(fd, 404, "fichier inconnu"); return; }
            std::fseek(f, 0, SEEK_END);
            const long size = std::ftell(f);
            std::fseek(f, 0, SEEK_SET);
            const std::string head = "HTTP/1.1 200 OK\r\nContent-Type: application/octet-stream\r\nContent-Length: " + std::to_string(size < 0 ? 0 : size) +
                                     "\r\nCache-Control: no-store\r\nConnection: close\r\n\r\n";
            t_status = 200; t_bytes = static_cast<std::size_t>(size < 0 ? 0 : size);
            bool ok = send_all(fd, head.data(), head.size());
            // Jamais sur la pile : handle() est une seule grande fonction, 64 Kio ici agrandissaient la pile de CHAQUE requête
            // (débordement vu par ASan dans le plan des applis du NAS, 3.2.63).
            std::vector<char> buf(64 * 1024);
            std::size_t n = 0;
            while (ok && (n = std::fread(buf.data(), 1, buf.size(), f)) > 0) ok = send_all(fd, buf.data(), n, [this] { return quit_.load() || engine_.stopping(); });
            std::fclose(f);
            t_sent = ok;
            return;
        }
        error(fd, 404, "fichier inconnu");
        return;
    }
    // Dropbox : la page de la console ouverte sur le téléphone par le code QR. L'identifiant du lien (à usage unique,
    // 30 min) tient lieu d'association ; rien d'autre n'est accessible ainsi.
    if (r.method == "GET" && r.path == "/api/v2/cloud/link/info") { json(fd, 200, e.cloud_link_info(r.param("id"))); return; }
    if (r.method == "POST" && r.path == "/api/v2/cloud/link/code") {
        std::string err;
        if (!e.cloud_link_code(body["id"].as_string(), body["code"].as_string(), err)) { error(fd, 409, err); return; }
        json(fd, 200, Json::object());
        return;
    }
    if (!local && !e.authorized(r.token) && !e.authorized(r.param("token"))) { error(fd, 401, "appareil non associé"); return; }
    // Amis : le moteur qui reçoit la demande vérifie ses droits ; tout le reste est refusé et noté au journal.
    const Engine::Access acc = local ? Engine::Access{} : e.access(r.token.empty() ? r.param("token") : r.token);
    if (acc.is_friend) {
        std::string why;
        bool allowed = Engine::friend_allows(acc, r.method, r.path, why);
        if (!allowed) {  // un envoi accepté ici : seulement son disque, son dossier, sa taille, puis sa remise / installation
            std::string user_override, why2;
            if (e.friend_transfer_allows(acc, r.method, r.path, r.param("place"), r.param("rel"), body, r.stream ? r.stream_length : 0, user_override, why2)) {
                allowed = true;
                why.clear();
                if (r.path == "/api/v2/tasks" || r.path == "/api/v2/backups/install") {
                    body.set("user_id", user_override);  // le compte choisi ICI, pas celui de l'ami
                    if (r.path == "/api/v2/backups/install") { body.set("drop_copy", true); body.set("replace", false); body.set("target", body["place"]); }
                }
            } else if (!why2.empty() && why2 != "aucun envoi accepté pour cet ami") why = why2;
        }
        if (r.path != "/api/v2/status" && r.path != "/api/v2/link/fs/chunk") e.friend_journal(acc, r.method + " " + r.path, allowed, why);
        if (!allowed) { error(fd, 403, why); return; }
    }
    // Inviter un ami, changer ses droits, lire le journal : jamais par un ami.
    if (r.method == "POST" && r.path == "/api/v2/link/invite-friend") {
        if (acc.is_friend) { error(fd, 403, "droit manquant"); return; }
        std::string err;
        const Json j = e.invite_friend(body, err);
        if (!err.empty()) { error(fd, 409, err); return; }
        json(fd, 200, j);
        return;
    }
    if (r.method == "POST" && r.path == "/api/v2/link/friend") {
        std::string err;
        if (!e.set_friend(body["device"].as_string(), body, err)) { error(fd, 409, err); return; }
        json(fd, 200, Json::object());
        return;
    }
    if (r.method == "GET" && r.path == "/api/v2/link/journal") { json(fd, 200, e.friend_journal_json(r.param("device"))); return; }
    // Envois entre amis, étape 1 : propositions (rien n'est transféré). Routes d'ami (droit « send », vérifié ci-dessus)…
    if (r.method == "POST" && r.path == "/api/v2/friend/offer") {
        if (!acc.is_friend) { error(fd, 403, "réservé à une PS5 amie"); return; }
        std::string err;
        const Json j = e.friend_offer_receive(acc, body, err);
        if (!err.empty()) { error(fd, 409, err); return; }
        json(fd, 200, j);
        return;
    }
    if (r.method == "GET" && r.path == "/api/v2/friend/offer") {
        if (!acc.is_friend) { error(fd, 403, "réservé à une PS5 amie"); return; }
        std::string err;
        const Json j = e.friend_offer_state(acc, r.param("id"), err);
        if (!err.empty()) { error(fd, 404, err); return; }
        json(fd, 200, j);
        return;
    }
    if (r.method == "POST" && r.path == "/api/v2/friend/offer-cancel") {
        if (!acc.is_friend) { error(fd, 403, "réservé à une PS5 amie"); return; }
        std::string err;
        if (!e.friend_offer_cancel_in(acc, body["id"].as_string(), err)) { error(fd, 409, err); return; }
        json(fd, 200, Json::object());
        return;
    }
    // … et routes de cette console (jamais par un ami : refusées plus haut) : invitée chez, proposer, suivre, répondre.
    if (r.method == "GET" && r.path == "/api/v2/link/guest-of") { json(fd, 200, e.guest_of_json()); return; }
    if (r.method == "POST" && r.path == "/api/v2/link/friend-offer") {
        std::string err;
        const Json j = e.friend_offer_send(body["instance"].as_string(), body["item"].as_string(), err, body["kind"].as_string() == "save");
        if (!err.empty()) { error(fd, 409, err); return; }
        json(fd, 200, j);
        return;
    }
    if (r.method == "GET" && r.path == "/api/v2/link/friend-offers") { json(fd, 200, e.friend_offers_json()); return; }
    if (r.method == "POST" && r.path.rfind("/api/v2/link/friend-offers/", 0) == 0) {  // …/<id>/accept | refuse
        const std::string rest = r.path.substr(27);
        const auto sl = rest.rfind('/');
        const std::string id = sl == std::string::npos ? std::string() : rest.substr(0, sl), act = sl == std::string::npos ? std::string() : rest.substr(sl + 1);
        if (act == "send") {  // côté qui envoie : la proposition est acceptée, on lance l'envoi
            std::string err;
            const Json j = e.friend_offer_start(id, err);
            if (!err.empty()) { error(fd, 409, err); return; }
            json(fd, 200, j);
            return;
        }
        if (act != "accept" && act != "refuse") { error(fd, 404, "action inconnue"); return; }
        std::string err;
        if (!e.friend_offer_answer(id, act == "accept", body["user_id"].as_string(), err)) { error(fd, 409, err); return; }
        json(fd, 200, Json::object());
        return;
    }
    if (r.client.rfind("tv/", 0) == 0) e.note_tv_app(r.client.substr(3));
    struct Done {  // diagnostic : réponse envoyée à l'appli de la console (code, taille, durée, envoi complet)
        Engine& e; std::string what; std::chrono::steady_clock::time_point t0 = std::chrono::steady_clock::now();
        ~Done() {
            if (what.empty()) return;
            const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
            e.note_local_request("  → " + std::to_string(t_status) + " " + std::to_string(t_bytes) + " o " + std::to_string(ms) + " ms" + (t_sent ? "" : " ENVOI INCOMPLET") + " · " + what);
        }
    } done_note{e, ""};
    t_status = 0; t_bytes = 0; t_sent = false;
    if (r.peer == "127.0.0.1" && r.path.rfind("/api/v2/", 0) == 0 && r.path != "/api/v2/status") {
        const std::string w = r.method + " " + r.path.substr(8) + (r.query.empty() ? "" : "?" + r.query.substr(0, 60));
        e.note_local_request(w);
        if (r.path.rfind("/api/v2/sync/", 0) == 0) done_note.what = r.path.substr(8);
    }
    if (r.method == "GET" && r.path == "/api/v2/pair-code") {  // affiché par l'app télé (boucle locale seulement)
        if (!local) { error(fd, 403, "réservé à la console"); return; }
        Json j = Json::object();
        j.set("code", e.pair_code());
        json(fd, 200, j);
        return;
    }
    if (r.method == "GET" && r.path == "/api/v2/devices") { json(fd, 200, e.devices_json()); return; }
    if (r.method == "POST" && r.path.rfind("/api/v2/devices/", 0) == 0 && r.path.size() > 23 && r.path.substr(r.path.size() - 7) == "/forget") {
        const std::string id = r.path.substr(16, r.path.size() - 16 - 7);
        if (!e.forget_device(id)) { error(fd, 404, "appareil inconnu"); return; }
        json(fd, 200, Json::object());
        return;
    }

    if (r.method == "POST" && r.path == "/api/v2/engine/stop") {
        json(fd, 202, Json::object());
        if (on_stop) on_stop();
        return;
    }
    if (r.method == "GET" && r.path == "/api/v2/plans") { json(fd, 200, e.plans_json()); return; }
    if (r.method == "POST" && r.path == "/api/v2/plans") {
        std::string err;
        const std::string id = e.save_plan(body, err);
        if (id.empty()) { error(fd, 409, err); return; }
        Json j = Json::object();
        j.set("id", id);
        json(fd, 200, j);
        return;
    }
    // /api/v2/plans/<id>/run | delete
    if (r.method == "POST" && r.path.rfind("/api/v2/plans/", 0) == 0) {
        const std::string rest = r.path.substr(14);
        const auto slash = rest.rfind('/');
        if (slash == std::string::npos) { error(fd, 404, "action manquante"); return; }
        const std::string id = rest.substr(0, slash), action = rest.substr(slash + 1);
        std::string err;
        if (action == "run") {
            const int n = e.run_plan(id, err);
            if (!n && !err.empty()) { error(fd, 409, err); return; }
            Json j = Json::object();
            j.set("queued", static_cast<std::int64_t>(n));
            json(fd, 200, j);
            return;
        }
        if (action == "delete") { if (!e.delete_plan(id)) { error(fd, 404, "plan inconnu"); return; } json(fd, 200, Json::object()); return; }
        if (action == "cancel-tonight") { if (!e.cancel_tonight(id, err)) { error(fd, 409, err); return; } json(fd, 200, Json::object()); return; }  // automatisation : pas cette fois
        error(fd, 404, "action inconnue");
        return;
    }
    if (r.method == "GET" && r.path == "/api/v2/sync/compare") {
        std::string err;
        const Json j = e.sync_compare(r.param("a"), r.param("b"), err);
        if (!err.empty()) { error(fd, 409, err); return; }
        json(fd, 200, j);
        return;
    }
    if (r.method == "GET" && r.path == "/api/v2/eden/profiles") { json(fd, 200, e.eden_profiles_json()); return; }
    // Ajout guidé : les NAS et ordinateurs du réseau local et ce qu'ils proposent (mDNS, SSDP), environ 3 s, à la demande.
    if (r.method == "GET" && r.path == "/api/v2/logs/tail") {  // la fin du journal du moteur, lignes « PBC » (PS5 Center)
        Json lines = Json::array();
        const std::string path = log_file_path();
        std::string text;
        auto tail_of = [](const std::string& f, std::size_t most) {
            std::string out;
            const int lf = ::open(f.c_str(), O_RDONLY);
            if (lf < 0) return out;
            const off_t size = ::lseek(lf, 0, SEEK_END);
            const off_t from = size > static_cast<off_t>(most) ? size - static_cast<off_t>(most) : 0;
            out.resize(static_cast<std::size_t>(size - from));
            const ssize_t n = out.empty() ? 0 : ::pread(lf, out.data(), out.size(), from);
            out.resize(n > 0 ? static_cast<std::size_t>(n) : 0);
            ::close(lf);
            if (from > 0) { const auto nl = out.find('\n'); out.erase(0, nl == std::string::npos ? out.size() : nl + 1); }
            return out;
        };
        constexpr std::size_t kMost = 256 * 1024;
        if (!path.empty()) {
            text = tail_of(path, kMost);
            if (text.size() < kMost / 2) text = tail_of(path + ".1", kMost - text.size()) + text;  // fichier neuf : le précédent aussi
        }
        std::vector<std::string> keep;
        for (std::size_t p0 = 0; p0 < text.size();) {
            const auto e = text.find('\n', p0);
            std::string line = text.substr(p0, e == std::string::npos ? std::string::npos : e - p0);
            if (line.find("PBC") != std::string::npos) keep.push_back(std::move(line));
            if (e == std::string::npos) break;
            p0 = e + 1;
        }
        for (std::size_t i = keep.size() > 400 ? keep.size() - 400 : 0; i < keep.size(); ++i) lines.push(msg_text(keep[i]));
        Json out = Json::object();
        out.set("lines", lines);
        out.set("file", !path.empty());
        json(fd, 200, out);
        return;
    }
    if (r.method == "GET" && r.path == "/api/v2/remotes/discover") { json(fd, 200, store::discover_devices(static_cast<int>(r.param("ms").empty() ? 2500 : std::atoi(r.param("ms").c_str())))); return; }
    if (r.method == "GET" && r.path == "/api/v2/remotes") { json(fd, 200, e.remotes_json()); return; }
    if (r.method == "POST" && r.path == "/api/v2/remotes") {
        std::string id, err;
        if (!e.add_remote(body, id, err)) { error(fd, 409, err); return; }
        Json j = Json::object();
        j.set("id", id);
        json(fd, 201, j);
        return;
    }
    // POST /api/v2/shares/probe {url} : ce que contient un lien de partage collé (service, dossier ou fichier, nombre)
    if (r.method == "POST" && r.path == "/api/v2/shares/probe") {
        std::string err;
        const Json j = e.probe_share(body, err);
        if (!err.empty()) { error(fd, 409, err); return; }
        json(fd, 200, j);
        return;
    }
    // POST /api/v2/remotes/test-config {mêmes réglages} : tester avant d'enregistrer (rien n'est gardé)
    if (r.method == "POST" && r.path == "/api/v2/remotes/test-config") {
        std::string err;
        if (!e.test_config(body, err)) { error(fd, 409, err); return; }
        json(fd, 200, Json::object());
        return;
    }
    // POST /api/v2/remotes/browse {type, host, port, user, password, tls, path, id?} : parcourir avant d'enregistrer
    if (r.method == "POST" && r.path == "/api/v2/remotes/browse") {
        std::string err;
        const Json j = e.browse_config(body, err);
        if (!err.empty()) { error(fd, 409, err); return; }
        json(fd, 200, j);
        return;
    }
    // POST /api/v2/remotes/<id>/mkdir {path} : « Nouveau dossier… » dans l'explorateur d'un appareil enregistré
    if (r.method == "POST" && r.path.rfind("/api/v2/remotes/", 0) == 0 && r.path.size() > 22 && r.path.substr(r.path.size() - 6) == "/mkdir") {
        std::string err;
        const Json j = e.mkdir_remote(r.path.substr(16, r.path.size() - 16 - 6), body["path"].as_string(), err);
        if (!err.empty()) { error(fd, 409, err); return; }
        json(fd, 200, j);
        return;
    }
    // /api/v2/remotes/<id>/list?path= : explorateur d'un appareil réseau
    if (r.method == "GET" && r.path.rfind("/api/v2/remotes/", 0) == 0 && r.path.size() > 21 && r.path.substr(r.path.size() - 5) == "/list") {
        std::string err;
        const Json j = e.browse_remote(r.path.substr(16, r.path.size() - 16 - 5), r.param("path"), err);
        if (!err.empty()) { error(fd, 409, err); return; }
        json(fd, 200, j);
        return;
    }
    // /api/v2/remotes/<id>/saves : sauvegardes d'une Switch (JKSV)
    if (r.method == "GET" && r.path.rfind("/api/v2/remotes/", 0) == 0 && r.path.size() > 22 && r.path.substr(r.path.size() - 6) == "/saves") {
        std::string err;
        const Json j = e.switch_saves(r.path.substr(16, r.path.size() - 16 - 6), err);
        if (!err.empty()) { error(fd, 409, err); return; }
        json(fd, 200, j);
        return;
    }
    // /api/v2/remotes/<id>/test | forget
    if (r.method == "POST" && r.path.rfind("/api/v2/remotes/", 0) == 0) {
        const std::string rest = r.path.substr(16);
        const auto slash = rest.rfind('/');
        if (slash == std::string::npos) { error(fd, 404, "action manquante"); return; }
        const std::string id = rest.substr(0, slash), action = rest.substr(slash + 1);
        std::string err;
        if (action == "adopt") { const Json j = e.adopt_backups(id, err); if (!err.empty()) { error(fd, 409, err); return; } json(fd, 200, j); return; }
        if (action == "test") { if (!e.test_remote(id, err)) { error(fd, 409, err); return; } json(fd, 200, Json::object()); return; }
        if (action == "update") { if (!e.update_remote(id, body, err)) { error(fd, 409, err); return; } json(fd, 200, Json::object()); return; }
        if (action == "forget") { if (!e.forget_remote(id)) { error(fd, 404, "appareil inconnu"); return; } json(fd, 200, Json::object()); return; }
        error(fd, 404, "action inconnue");
        return;
    }
    if (r.method == "GET" && r.path == "/api/v2/saves/overview") {  // 3.2.63 : en commun (une lecture à la fois), une lecture lourde à la fois
        images::note_interactive();
        const Json j = single_flight(g_overview_flight, "ov", 6000, [&e] { HeavyHold g; return e.saves_overview_view(); });
        if (busy_without_data(j)) { std::string err = "une autre lecture lourde est en cours : réessayez dans un moment"; error(fd, 503, err); return; }
        if (r.param("lite") == "1") {  // 3.2.64 : le plan des parties de l'autre PS5 : les parties de la console, sans les copies
            Json lite = Json::object(), ents = Json::array();
            for (const auto& [k, v] : j.members()) if (k != "entries") lite.set(k, v);
            for (const auto& en : j["entries"].items()) {
                if (!en["console"].is_object()) continue;
                Json x = Json::object();
                for (const auto& [k, v] : en.members()) if (k != "backups" && k != "progress_hint") x.set(k, v);
                ents.push(std::move(x));
            }
            lite.set("entries", ents);
            json(fd, 200, lite);
            return;
        }
        if (r.param("full") == "1") { json(fd, 200, j); return; }  // tout (appli télé, déploiement)
        // 3.2.65 (la plus grosse réponse du web) : par défaut, les 3 copies les plus récentes de chaque partie, en bref, et
        // leur nombre ; ?title=<jeu> : ce jeu avec toutes ses copies (restaurer, détails).
        const std::string title = r.param("title");
        if (!title.empty() && (title.size() > 16 || !std::all_of(title.begin(), title.end(), [](unsigned char c) { return std::isalnum(c); }))) { error(fd, 400, "jeu invalide"); return; }
        Json out = Json::object(), ents = Json::array();
        for (const auto& [k, v] : j.members()) if (k != "entries") out.set(k, v);
        for (const auto& en : j["entries"].items()) {
            if (!title.empty()) { if (en["title_id"].as_string() == title) ents.push(en); continue; }
            Json x = Json::object();
            for (const auto& [k, v] : en.members()) if (k != "backups") x.set(k, v);
            std::vector<const Json*> bs;
            std::int64_t complete = 0;
            for (const auto& b : en["backups"].items()) { bs.push_back(&b); complete += b["complete"].as_bool() ? 1 : 0; }
            std::sort(bs.begin(), bs.end(), [](const Json* a, const Json* b) { return (*a)["created_unix"].as_int() > (*b)["created_unix"].as_int(); });
            Json small = Json::array();
            for (std::size_t i = 0; i < bs.size() && i < 3; ++i) {
                Json c = Json::object();
                for (const char* f : {"place", "place_label", "bundle", "created_unix", "complete", "save_mtime"}) if ((*bs[i]).has(f)) c.set(f, (*bs[i])[f]);
                small.push(std::move(c));
            }
            x.set("backups", small);
            x.set("backups_total", static_cast<std::int64_t>(bs.size()));
            x.set("backups_complete", complete);
            ents.push(std::move(x));
        }
        out.set("entries", ents);
        if (title.empty()) out.set("compact", true);
        json(fd, 200, out);
        return;
    }
    if (r.method == "GET" && r.path == "/api/v2/playtime/sessions") {
        const std::string lim = r.param("limit");
        json(fd, 200, e.playtime_sessions(r.param("title"), lim.empty() ? 200 : static_cast<std::size_t>(std::max(1, std::atoi(lim.c_str())))));
        return;
    }
    // ---- PS5 Center : joueurs, galerie, trophées, santé (lecture seule ; refusé à un ami) ----
    // En retard ou plafond atteint (core/bounded.hpp) : 503, jamais un second lancement.
    auto late = [&] { error(fd, 503, "la console n'a pas répondu à temps : réessayez plus tard"); };
    bounded::missed() = false;
    if (r.method == "GET" && r.path == "/api/v2/family") { const Json j = e.family(); if (bounded::missed()) late(); else json(fd, 200, j); return; }
    if (r.method == "POST" && r.path == "/api/v2/family/ask") { Json out; std::string err; if (!e.family_ask(body, out, err)) { if (bounded::missed()) late(); else error(fd, 409, err); return; } json(fd, 200, out); return; }
    if (r.method == "POST" && r.path == "/api/v2/family/answer") { std::string err; if (!e.family_answer(body, err)) { if (bounded::missed()) late(); else error(fd, 409, err); return; } json(fd, 200, Json::object()); return; }
    if (r.method == "POST" && r.path == "/api/v2/family/pin") { std::string err; if (!e.family_pin(body, err, local)) { if (bounded::missed()) late(); else error(fd, 409, err); return; } json(fd, 200, Json::object()); return; }  // C21
    if (r.method == "POST" && r.path == "/api/v2/family/save-before") { std::string err; if (!e.family_save_before(body, err)) { if (bounded::missed()) late(); else error(fd, 409, err); return; } json(fd, 200, Json::object()); return; }  // C29g
    if (r.method == "POST" && r.path == "/api/v2/family/rule") {
        std::string err;
        if (!e.family_set_rule(body, err)) { if (bounded::missed()) late(); else error(fd, 409, err); return; }
        json(fd, 200, Json::object());
        return;
    }
    if (r.method == "GET" && r.path == "/api/v2/gallery") {
        const std::string n = r.param("count"), from = r.param("from");
        const Json g = e.gallery(r.param("kind"), r.param("title"), from.empty() ? 0 : static_cast<std::size_t>(std::max(0, std::atoi(from.c_str()))), n.empty() ? 60 : static_cast<std::size_t>(std::max(1, std::atoi(n.c_str()))), r.param("source"));
        if (bounded::missed()) late(); else json(fd, 200, g);
        return;
    }
    if (r.method == "GET" && r.path == "/api/v2/gallery/thumb") {
        std::string png;
        if (!e.gallery_thumb(r.param("id"), std::max(64, std::min(1280, std::atoi(r.param("size").c_str()))), png)) { if (bounded::missed()) late(); else error(fd, 404, "pas d'aperçu"); return; }
        respond(fd, 200, "image/png", png);
        return;
    }
    if (r.method == "GET" && r.path == "/api/v2/gallery/view") {  // C28 : la visionneuse (télé, web) : 1920 au plus
        std::string png;
        const int max = r.param("size").empty() ? 1920 : std::max(640, std::min(1920, std::atoi(r.param("size").c_str())));
        if (!e.gallery_view(r.param("id"), max, png)) { if (bounded::missed()) late(); else error(fd, 404, "pas d'aperçu"); return; }
        respond(fd, 200, "image/png", png);
        return;
    }
    if (r.method == "GET" && r.path == "/api/v2/gallery/file") {
        std::string path, type;
        std::uint64_t size = 0;
        if (!e.gallery_file(r.param("id"), path, size, type)) { if (bounded::missed()) late(); else error(fd, 404, "fichier introuvable"); return; }
        std::uint64_t from = 0, to = size ? size - 1 : 0;
        const bool part = r.range.rfind("bytes=", 0) == 0 && r.range.find(',') == std::string::npos;
        if (part) {  // une seule plage : les lecteurs vidéo n'en demandent qu'une
            const std::string s = r.range.substr(6);
            const auto dash = s.find('-');
            if (dash == std::string::npos) { error(fd, 400, "plage invalide"); return; }
            const std::string a = s.substr(0, dash), b = s.substr(dash + 1);
            if (a.empty()) { const std::uint64_t n = std::strtoull(b.c_str(), nullptr, 10); from = n >= size ? 0 : size - n; }
            else { from = std::strtoull(a.c_str(), nullptr, 10); if (!b.empty()) to = std::min<std::uint64_t>(to, std::strtoull(b.c_str(), nullptr, 10)); }
            if (from >= size || from > to) { error(fd, 416, "plage invalide"); return; }
        }
        std::string head = std::string("HTTP/1.1 ") + (part ? "206 Partial Content" : "200 OK") + "\r\nContent-Type: " + type + "\r\nContent-Length: " + std::to_string(size ? to - from + 1 : 0) + "\r\nAccept-Ranges: bytes\r\nCache-Control: no-store\r\nConnection: close\r\n";
        if (part) head += "Content-Range: bytes " + std::to_string(from) + "-" + std::to_string(to) + "/" + std::to_string(size) + "\r\n";
        head += "\r\n";
        t_status = part ? 206 : 200; t_bytes = size ? to - from + 1 : 0;
        // L'en-tête part avec le premier morceau : si le disque ne répond pas, la réponse est un vrai 503.
        timeval tick{1, 0};  // l'arrêt est vu dans la seconde
        ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tick, sizeof tick);
        bool sent_head = false;
        const bool ok = !size ? send_all(fd, head.data(), head.size()) : Engine::gallery_stream(path, from, to, [this] { return quit_.load() || engine_.stopping(); }, [&](const char* p, std::size_t n) {
            auto stop = [this] { return quit_.load() || engine_.stopping(); };
            if (!sent_head) { sent_head = true; if (!send_all(fd, head.data(), head.size(), stop)) return false; }
            return send_all(fd, p, n, stop);
        });
        if (size && !sent_head) { if (!quit_) late(); return; }
        t_sent = ok;
        return;
    }
    if (r.method == "POST" && (r.path == "/api/v2/gallery/rename" || r.path == "/api/v2/gallery/crop" || r.path == "/api/v2/gallery/trim")) {  // Éditer (jamais l'original)
        std::string err;
        const Json j = r.path == "/api/v2/gallery/rename" ? e.gallery_rename(body, err) : r.path == "/api/v2/gallery/crop" ? e.gallery_crop(body, err) : e.gallery_trim(body, err);
        if (j.is_null()) { if (bounded::missed()) late(); else error(fd, 409, err.empty() ? std::string("refusé") : err); return; }
        json(fd, 200, j);
        return;
    }
    if (r.method == "POST" && r.path == "/api/v2/gallery/copy") {
        std::string err;
        const Json j = e.gallery_copy(body, err);
        if (j.is_null()) { if (bounded::missed()) late(); else error(fd, 409, err.empty() ? std::string("refusé") : err); return; }
        json(fd, 202, j);
        return;
    }
    if (r.method == "GET" && r.path == "/api/v2/power/history") { const Json j = e.uptime_json(); if (bounded::missed() || j.is_null()) late(); else json(fd, 200, j); return; }
    if (r.method == "GET" && r.path == "/api/v2/events/rules") { const Json j = e.event_rules(); if (bounded::missed() || j.is_null()) late(); else json(fd, 200, j); return; }
    if (r.method == "POST" && r.path == "/api/v2/events/rules") {
        std::string err;
        if (!e.event_rule_set(body, err)) { if (bounded::missed()) late(); else error(fd, 409, err); return; }
        json(fd, 200, e.event_rules());
        return;
    }
    if (r.method == "POST" && r.path.rfind("/api/v2/events/rules/", 0) == 0 && r.path.size() > 28 && r.path.compare(r.path.size() - 7, 7, "/delete") == 0) {
        std::string err;
        if (!e.event_rule_delete(r.path.substr(21, r.path.size() - 28), err)) { if (bounded::missed()) late(); else error(fd, 409, err); return; }
        json(fd, 200, e.event_rules());
        return;
    }
    // 0.4 « Jouer » : associer ce moteur à une PS5 par son PIN (refusé à un ami : hors de sa liste blanche). Aucune clé rendue.
    if (r.method == "POST" && r.path == "/api/v2/remoteplay/pair") {
        std::string err;
        if (!e.rp_pair_start(body, err)) { if (bounded::missed()) late(); else error(fd, 409, err); return; }
        json(fd, 202, e.rp_pair_state());
        return;
    }
    // C29c : couper la partie des amis (jeu dans la page) seulement après la question de la télé ou du web (« cut_play »).
    const auto cuts_play = [&]() {
        if (body["cut_play"].as_bool(false)) return false;
        if (e.play_friends() <= 0) return false;  // la page de l'hôte lui-même ne compte pas : seulement des amis acceptés
        error(fd, 409, "des amis jouent ou regardent sur cette PS5 : leur partie s'arrête");
        return true;
    };
    if (r.method == "POST" && r.path == "/api/v2/play/start") { Json out; std::string err; if (!e.play_start(body, out, err)) { error(fd, 409, err); return; } json(fd, 200, out); return; }
    if (r.method == "POST" && r.path == "/api/v2/play/invite") { Json out; std::string err; if (!e.play_invite(body, out, err)) { error(fd, 409, err); return; } json(fd, 200, out); return; }
    if (r.method == "GET" && r.path == "/api/v2/play/invites") { json(fd, 200, e.play_invites()); return; }
    // C29b : la salle (demandes, présents, bloqués, verrou) et le code QR d'une invitation.
    if (r.method == "GET" && r.path == "/api/v2/play/room") { json(fd, 200, e.play_room()); return; }
    if (r.method == "POST" && r.path == "/api/v2/play/room") { std::string err; if (!e.play_room_act(body, err)) { error(fd, 409, err); return; } json(fd, 200, e.play_room()); return; }
    if (r.method == "GET" && r.path == "/api/v2/play/qr") { Json out; if (!e.play_qr(r.param("id"), out)) { error(fd, 404, "invitation inconnue"); return; } json(fd, 200, out); return; }
    if (r.method == "POST" && r.path == "/api/v2/play/invites/revoke") { std::string err; if (!e.play_revoke(body, err)) { error(fd, 409, err); return; } json(fd, 200, e.play_invites()); return; }
    if (r.method == "GET" && r.path == "/api/v2/play/state") { json(fd, 200, e.play_state()); return; }
    if (r.method == "POST" && r.path == "/api/v2/play/stop") { if (cuts_play()) return; e.play_stop(); json(fd, 200, e.play_state()); return; }
    if (r.method == "POST" && r.path == "/api/v2/remoteplay/session-test") { std::string err; if (!e.rp_session_test(body, err)) { error(fd, 409, err); return; } json(fd, 202, e.rp_session_state()); return; }
    if (r.method == "GET" && r.path == "/api/v2/remoteplay/session-test") { json(fd, 200, e.rp_session_state()); return; }
    if (r.method == "GET" && r.path == "/api/v2/remoteplay/pair") { json(fd, 200, e.rp_pair_state()); return; }
    if (r.method == "GET" && r.path == "/api/v2/remoteplay/hosts") { json(fd, 200, e.rp_hosts()); return; }
    if (r.method == "POST" && r.path == "/api/v2/remoteplay/forget") { std::string err; if (!e.rp_forget(body, err)) { error(fd, 409, err); return; } json(fd, 200, e.rp_hosts()); return; }
    if (r.method == "GET" && r.path == "/api/v2/remoteplay") { const Json j = e.remoteplay(); if (bounded::missed()) late(); else json(fd, 200, j); return; }
    // Les Switch de la maison : envoi vérifié d'un .nro, association d'Akira (jamais une clé dans une réponse).
    if (r.method == "GET" && r.path == "/api/v2/switch") { json(fd, 200, e.switch_list()); return; }
    if (r.method == "POST" && r.path == "/api/v2/switch/plan") { std::string err; const Json j = e.switch_plan(body, err); if (!err.empty()) { error(fd, 409, err); return; } json(fd, 200, j); return; }
    if (r.method == "POST" && r.path == "/api/v2/switch/deploy") { Json out; std::string err; if (!e.switch_deploy(body, out, err)) { error(fd, 409, err); return; } json(fd, 202, out); return; }
    if (r.method == "GET" && r.path == "/api/v2/switch/jobs") { json(fd, 200, e.switch_jobs()); return; }
    if (r.method == "POST" && r.path == "/api/v2/switch/setup") { std::string err; if (!e.switch_setup(body, err)) { error(fd, 409, err); return; } json(fd, 202, e.switch_setup_state()); return; }
    if (r.method == "GET" && r.path == "/api/v2/switch/setup") { json(fd, 200, e.switch_setup_state()); return; }
    // « Associer un téléphone » : le code PIN d'Elf-Arsenal, l'adresse et l'identifiant du compte (cette PS5 seulement).
    if (r.method == "POST" && r.path == "/api/v2/phone/pair") { std::string err; if (!e.phone_pair_start(body, err)) { error(fd, 409, err); return; } json(fd, 202, e.phone_pair_state()); return; }
    if (r.method == "GET" && r.path == "/api/v2/phone/pair") { json(fd, 200, e.phone_pair_state()); return; }
    if (r.method == "POST" && r.path == "/api/v2/phone/pair/stop") { e.phone_pair_stop(); json(fd, 200, e.phone_pair_state()); return; }
    if (r.method == "GET" && r.path == "/api/v2/body") { const Json j = e.body(); if (bounded::missed()) late(); else json(fd, 200, j); return; }  // 0.7, à l'ouverture de Santé
    if (r.method == "GET" && r.path == "/api/v2/moments") {  // 0.6 : la frise des moments forts, lecture seule
        const std::string n = r.param("limit");
        const Json j = e.moments(n.empty() ? 60 : static_cast<std::size_t>(std::clamp(std::atoi(n.c_str()), 1, 200)));
        if (bounded::missed()) late(); else json(fd, 200, j);
        return;
    }
    // Reprise guidée, lot 0 : sauvegarde système de Sony sur clé USB. Lecture seule : rien n'est écrit sur la clé.
    if (r.method == "GET" && r.path == "/api/v2/recovery-cards") { const Json j = e.recovery_cards(); if (bounded::missed()) late(); else json(fd, 200, j); return; }
    if (r.method == "GET" && r.path == "/api/v2/sony-backup") { const Json j = e.sony_backups(); if (bounded::missed()) late(); else json(fd, 200, j); return; }
    if (r.method == "POST" && r.path == "/api/v2/sony-backup/put-back") {
        std::string err;
        const Json j = e.sony_backup_put_back(body, err);
        if (!err.empty()) { error(fd, 409, err); return; }
        json(fd, 200, j); return;
    }
    if (r.method == "POST" && r.path == "/api/v2/sony-backup/copy") {
        std::string err;
        const Json j = e.sony_backup_copy(body, err);
        if (bounded::missed()) late(); else if (!err.empty()) error(fd, 409, err); else json(fd, 202, j);
        return;
    }
    if (r.method == "POST" && (r.path == "/api/v2/sony-backup/before" || r.path == "/api/v2/sony-backup/confirm")) {
        std::string err;
        const Json j = r.path == "/api/v2/sony-backup/before" ? e.sony_backup_before(err) : e.sony_backup_confirm(body, err);
        if (bounded::missed()) late(); else if (!err.empty()) error(fd, 409, err); else json(fd, 200, j);
        return;
    }
    if (r.method == "GET" && r.path == "/api/v2/session/recap") { json(fd, 200, e.session_recap()); return; }  // 0.6.12 : bilan de fin de session
    if (r.method == "GET" && r.path == "/api/v2/recap") {  // 0.6 : bilan de la maison (mois ou année), lecture seule
        std::string err;
        const Json j = e.recap(r.param("period").empty() ? "month" : r.param("period"), r.param("at"), err);
        if (bounded::missed()) late(); else if (!err.empty()) error(fd, 409, err); else json(fd, 200, j);
        return;
    }
    if (r.method == "GET" && r.path == "/api/v2/trophies") { const Json j = e.trophies(); if (bounded::missed()) late(); else json(fd, 200, j); return; }
    if (r.method == "GET" && r.path == "/api/v2/trophies/list") {
        std::string err;
        const Json j = e.trophy_list(r.param("set"), r.param("user"), err);
        if (j.is_null() && bounded::missed()) { late(); return; }
        if (j.is_null()) { error(fd, 409, err); return; }
        json(fd, 200, j);
        return;
    }
    if (r.method == "GET" && r.path == "/api/v2/trophies/icon") {
        std::string png;
        if (!e.trophy_icon(r.param("set"), r.param("id"), png)) { if (bounded::missed()) late(); else error(fd, 404, "pas d'image"); return; }
        respond(fd, 200, "image/png", png);
        return;
    }
    if (r.method == "GET" && r.path == "/api/v2/center/features") { const Json j = e.center_features(); if (bounded::missed()) late(); else json(fd, 200, j); return; }
    if (r.method == "POST" && r.path == "/api/v2/center/features") {
        std::string err;
        if (!e.center_feature_set(body, err)) { error(fd, err == "le disque n'a pas répondu" ? 503 : 409, err); return; }
        json(fd, 200, e.center_features());
        return;
    }
    if (r.method == "GET" && r.path == "/api/v2/notices") { const Json j = e.notices(); if (j.is_null()) late(); else json(fd, 200, j); return; }
    if (r.method == "POST" && r.path.rfind("/api/v2/notices/", 0) == 0) {
        std::string err;
        if (!e.notices_act(r.path.substr(16), body, err)) { if (bounded::missed()) late(); else error(fd, 409, err); return; }
        json(fd, 200, e.notices());
        return;
    }
    if (r.method == "GET" && r.path == "/api/v2/help/checks") { json(fd, 200, e.help_checks()); return; }
    if (r.method == "GET" && r.path == "/api/v2/help/qr") { json(fd, 200, e.help_qr()); return; }
    if (r.method == "GET" && r.path == "/api/v2/help/report") { const std::string z = e.help_report(); if (z.empty()) late(); else respond(fd, 200, "application/zip", z); return; }
    // 0.3 « Vivant » (vivant.cpp) : un message vers la télé de cette PS5, ou d'une de mes PS5 jumelées (jamais un ami).
    if (r.method == "POST" && r.path == "/api/v2/notify") {
        std::string err;
        if (!e.notify_text(body, err)) { error(fd, 409, err); return; }
        json(fd, 202, Json::object());
        return;
    }
    if (r.method == "POST" && r.path == "/api/v2/link/notify") {  // {instance, text} : vers une de MES PS5, signé du nom de celle-ci
        const std::string inst = body["instance"].as_string();
        bool mine = false;
        const Json peers = e.link() ? e.link()->peers() : Json::array();  // gardée : jamais une boucle sur un Json temporaire
        for (const auto& p : peers.items()) if (p["instance"].as_string() == inst && p["paired"].as_bool() && p["scope"].as_string() != "friend") mine = true;
        if (!mine) { error(fd, 409, "PS5 inconnue ou pas jumelée"); return; }
        Json out, b = Json::object();
        b.set("text", body["text"]);
        b.set("from", e.console_name());
        std::string err;
        if (!e.link()->call(inst, "POST", "/api/v2/notify", b, out, err, 8)) { error(fd, 409, err.empty() ? "autre PS5 injoignable" : err); return; }
        json(fd, 202, Json::object());
        return;
    }
    // Lancer un titre de cette PS5 : route cachée (aucun bouton), coupée par défaut (fonction « launch »), pour l'essai.
    if (r.method == "POST" && r.path == "/api/v2/launch-app") {
        if (cuts_play()) return;
        std::string err;
        if (!e.launch_app(body["title_id"].as_string(), err, body["pause_task"].as_bool(false))) { if (bounded::missed()) late(); else error(fd, 409, err); return; }
        json(fd, 202, e.launch_state());
        return;
    }
    if (r.method == "GET" && r.path == "/api/v2/launch-app") { json(fd, 200, e.launch_state()); return; }
    if (r.method == "POST" && r.path == "/api/v2/launch-app/back") {  // 0.6.15 : revenir à notre appli après Lancer
        if (cuts_play()) return;
        std::string err;
        if (!e.launch_back(body["to"].as_string(), err)) { if (bounded::missed()) late(); else error(fd, 409, err); return; }
        json(fd, 200, e.launch_state());
        return;
    }
    if (r.method == "GET" && r.path == "/api/v2/trophies/write") { json(fd, 200, e.trophy_write_status()); return; }  // 0.6.19 : trophées en écriture (essai)
    if (r.method == "POST" && (r.path == "/api/v2/trophies/write/arm" || r.path == "/api/v2/trophies/write/disarm" || r.path == "/api/v2/trophies/write/unlock" || r.path == "/api/v2/trophies/write/restore")) {
        std::string err;
        const bool ok = r.path == "/api/v2/trophies/write/arm" ? e.trophy_write_arm(body, err) : r.path == "/api/v2/trophies/write/disarm" ? e.trophy_write_disarm(err)
                        : r.path == "/api/v2/trophies/write/unlock" ? e.trophy_unlock(body, err) : e.trophy_restore(body, err);
        if (!ok) { error(fd, 409, err); return; }
        json(fd, 200, e.trophy_write_status());
        return;
    }
    if (r.method == "GET" && r.path == "/api/v2/led") { json(fd, 200, e.led_status()); return; }  // 0.6.17 : LED de la console (essai)
    if (r.method == "POST" && (r.path == "/api/v2/led/arm" || r.path == "/api/v2/led/disarm" || r.path == "/api/v2/led/try" || r.path == "/api/v2/led/restore")) {
        std::string err;
        const bool ok = r.path == "/api/v2/led/arm" ? e.led_arm(body["console_name"].as_string(), err) : r.path == "/api/v2/led/disarm" ? e.led_disarm(err)
                        : r.path == "/api/v2/led/try" ? e.led_try(body["color"].as_string(), err) : e.led_restore(err);
        if (!ok) { error(fd, 409, err); return; }
        json(fd, 200, e.led_status());
        return;
    }
    if (r.method == "POST" && r.path == "/api/v2/wake") {  // 0.6.15 : réveiller une PS5 associée en repos (essai)
        std::string err;
        if (!e.rp_wake(body, err)) { error(fd, 409, err); return; }
        Json j = Json::object(); j.set("sent", true); json(fd, 200, j);
        return;
    }
    // C18 : la Soirée jeu. ready : cette PS5 ; prepare : toutes ; start : le lancement existant sur chaque PS5 choisie.
    if (r.method == "GET" && r.path == "/api/v2/night/ready") { json(fd, 200, e.night_ready(r.param("title_id"))); return; }
    if (r.method == "GET" && r.path == "/api/v2/night/prepare") { const Json j = e.night_prepare(r.param("title_id")); if (bounded::missed()) late(); else json(fd, 200, j); return; }
    if (r.method == "GET" && r.path == "/api/v2/night") { const Json j = e.night(r.param("recap") == "1"); if (!j.is_object()) late(); else json(fd, 200, j); return; }
    if (r.method == "POST" && r.path == "/api/v2/night/start") {
        if (cuts_play()) return;
        Json out;
        std::string err;
        if (!e.night_start(body, out, err)) { Json j = out.is_object() ? out : Json::object(); j.set("error", err); json(fd, 409, j); return; }
        json(fd, 200, out);
        return;
    }
    // C22 : regarder une autre PS5 depuis la télé (étape 1, sans décodeur).
    if (r.method == "POST" && r.path == "/api/v2/watch/ask") { Json out; std::string err; if (!e.watch_ask(body, out, err)) { error(fd, 409, err); return; } json(fd, 200, out); return; }
    if (r.method == "GET" && r.path == "/api/v2/watch/ask") { json(fd, 200, e.watch_ask_state(r.param("id"))); return; }
    if (r.method == "POST" && r.path == "/api/v2/watch/start") { std::string err; if (!e.watch_start(body, err)) { error(fd, 409, err); return; } json(fd, 200, e.watch_state()); return; }
    if (r.method == "GET" && r.path == "/api/v2/watch") { json(fd, 200, e.watch_state()); return; }
    if (r.method == "POST" && r.path == "/api/v2/watch/page") { Json out; std::string err; if (!e.watch_page(out, err)) { error(fd, 409, err); return; } json(fd, 200, out); return; }
    if (r.method == "POST" && r.path == "/api/v2/watch/stop") { e.watch_stop(); json(fd, 200, e.watch_state()); return; }
    if (r.method == "GET" && r.path == "/api/v2/overlay") { const Json j = e.overlay_tools(); json(fd, 200, j); return; }  // C30 : lecture seule
    if (r.method == "POST" && r.path == "/api/v2/overlay") { std::string err; if (!e.overlay_set(body, err)) { error(fd, 409, err); return; } json(fd, 200, e.overlay_tools()); return; }
    if (r.method == "GET" && r.path == "/api/v2/onionhen") { const Json j = e.onion_settings(); json(fd, 200, j); return; }  // lecture seule
    if (r.method == "POST" && r.path == "/api/v2/onionhen") { std::string err; if (!e.onion_set(body, err)) { error(fd, 409, err); return; } json(fd, 200, e.onion_settings()); return; }
    if (r.method == "GET" && r.path == "/api/v2/health/history") { json(fd, 200, e.health_history(r.param("range"))); return; }  // C41 : points déjà calculés
    if (r.method == "GET" && r.path == "/api/v2/ingame") { const Json j = e.ingame_state(); json(fd, 200, j); return; }  // C39b : lecture seule, bornée
    if (r.method == "POST" && r.path == "/api/v2/ingame/banner") { Json out; std::string err; if (!e.ingame_banner(body, out, err)) { error(fd, 409, err); return; } json(fd, 200, out); return; }
    if (r.method == "GET" && r.path == "/api/v2/fan") { const Json j = e.fan_native(); json(fd, 200, j); return; }  // C39 : état, lecture seule
    if (r.method == "POST" && r.path == "/api/v2/fan") { std::string err; if (!e.fan_native_set(body, err)) { error(fd, 409, err); return; } json(fd, 200, e.fan_native()); return; }
    if (r.method == "POST" && r.path == "/api/v2/night/end") { Json out; std::string err; if (!e.night_end(out, err)) { error(fd, 409, err); return; } json(fd, 200, out); return; }
    if (r.method == "GET" && r.path == "/api/v2/storage") { const Json j = e.storage_json(); json(fd, 200, j); return; }  // cartes de la Maison
    if (r.method == "GET" && r.path == "/api/v2/health") { json(fd, 200, e.health()); return; }  // capteurs en retard : dit dans « sensors_late »
    if (r.method == "GET" && r.path == "/api/v2/health/report") {
        if (r.param("format") == "csv") respond(fd, 200, "text/csv; charset=utf-8", e.health_csv());
        else respond(fd, 200, "application/json; charset=utf-8", e.health().dump());
        return;
    }
    if (r.method == "GET" && r.path == "/api/v2/playtime") { json(fd, 200, e.playtime()); return; }  // notre compteur, par jeu
    // Versions d'une sauvegarde déjà comparées par leur contenu (cache de la tâche « inspect_save »).
    if (r.method == "GET" && r.path == "/api/v2/saves/inspect") { json(fd, 200, e.save_inspections(r.param("title_id"), r.param("user_id"))); return; }
    if (r.method == "GET" && r.path == "/api/v2/accounts") { json(fd, 200, accounts::to_json(accounts::list())); return; }
    if (r.method == "GET" && r.path == "/api/v2/emulators") { json(fd, 200, e.emulators_json()); return; }
    // /api/v2/emulators/<id> : réglages manuels ({roms, config, saves}) ; /api/v2/emulators/<id>/reset : automatique.
    if (r.method == "POST" && r.path.rfind("/api/v2/emulators/", 0) == 0) {
        std::string id = r.path.substr(18);
        const bool reset = id.size() > 6 && id.compare(id.size() - 6, 6, "/reset") == 0;
        if (reset) id.resize(id.size() - 6);
        if (!e.set_emulator_settings(id, reset ? Json::object() : body)) { error(fd, 404, "émulateur inconnu"); return; }
        json(fd, 200, e.emulators_json());
        return;
    }
    if (r.method == "GET" && r.path == "/api/v2/fs/list") {
        std::string err;
        const Json j = e.browse(r.param("path"), err);
        if (!err.empty()) { error(fd, 404, err); return; }
        json(fd, 200, j);
        return;
    }
    if (r.method == "GET" && r.path == "/api/v2/places") { json(fd, 200, e.places_json()); return; }
    if (r.method == "GET" && r.path == "/api/v2/items") { json(fd, 200, e.items_view(r.param("kind"), r.param("place"))); return; }
    if (r.method == "POST" && r.path == "/api/v2/scan") { e.request_scan(); json(fd, 202, Json::object()); return; }
    if (r.method == "GET" && r.path == "/api/v2/cover" && !r.param("size").empty()) {
        const int max = std::max(64, std::min(512, std::atoi(r.param("size").c_str())));
        std::string png, key = r.param("key");
        if (r.param("local") == "1") { key = e.local_cover_key(key); if (key.empty()) { error(fd, 404, "pas de jaquette ici"); return; } }
        if (!e.cover_thumbnail(key, max, png)) { error(fd, 404, "pas de jaquette"); return; }
        respond(fd, 200, "image/png", png);
        return;
    }
    if (r.method == "GET" && r.path == "/api/v2/cover") {
        std::string p = e.cover_path(r.param("key")), data;
        if (p.empty() || !fs::read(p, data, 8u << 20)) { error(fd, 404, "pas de jaquette"); return; }
        const bool tga = p.size() > 4 && p.compare(p.size() - 4, 4, ".tga") == 0;
        const bool webp = p.size() > 5 && p.compare(p.size() - 5, 5, ".webp") == 0;
        std::string png;
        if (tga && !image::tga_to_png(data, png)) { error(fd, 415, "format d'image non pris en charge"); return; }
        if (webp) {  // le navigateur lit le WebP, on l'envoie tel quel
            respond(fd, 200, "image/webp", data);
            return;
        }
        const bool jpg = p.size() > 4 && (p.compare(p.size() - 4, 4, ".jpg") == 0 || p.compare(p.size() - 5, 5, ".jpeg") == 0);
        respond(fd, 200, jpg ? "image/jpeg" : "image/png", tga ? png : data);
        return;
    }
    if (r.method == "GET" && r.path == "/api/v2/backups") { images::note_interactive(); json(fd, 200, e.backups_json(r.param("place"))); return; }
    // Liaison par Internet (« PS5 à distance ») : état, invitation, rejoindre, test. Réglages : wan_enabled, wan_port,
    // wan_public_host dans /api/v2/settings.
    if (r.path.rfind("/api/v2/wan", 0) == 0 && e.link()) {
        auto* lk = e.link();
        if (r.method == "GET" && r.path == "/api/v2/wan") {
            Json j = lk->wan_status();
            j.set("public_host", e.settings().wan_public_host);
            j.set("upnp", e.settings().wan_upnp);  // C29a : ouvrir le port sur la box tout seul
            json(fd, 200, j);
            return;
        }
        if (r.method == "POST" && r.path == "/api/v2/wan/invite") {
            std::string err, host = body["host"].as_string().empty() ? e.settings().wan_public_host : body["host"].as_string();
            if (host.empty()) host = lk->wan_status()["observed_ip"].as_string();
            const Json j = lk->wan_invite(host, err);
            if (!err.empty()) { error(fd, 409, err); return; }
            json(fd, 200, j);
            return;
        }
        if (r.method == "POST" && r.path == "/api/v2/wan/invite/cancel") { lk->wan_cancel_invites(); json(fd, 200, Json::object()); return; }
        if (r.method == "POST" && r.path == "/api/v2/wan/join") {
            std::string inst, name, err;
            if (!lk->wan_join(body["code"].as_string(), inst, name, err)) { error(fd, 409, err); return; }
            Json j = Json::object();
            j.set("instance", inst);
            j.set("name", name);
            json(fd, 200, j);
            return;
        }
        if (r.method == "POST" && r.path == "/api/v2/wan/box/retry") { lk->wan_box_retry(); json(fd, 202, Json::object()); return; }  // C29a
        if (r.method == "POST" && r.path == "/api/v2/wan/test") { json(fd, 200, lk->wan_test(body["instance"].as_string())); return; }
        if (r.method == "POST" && r.path == "/api/v2/wan/detect-ip") {  // à la demande : adresse publique vue d'Internet
            std::string text;
            const auto resp = http::get_text("https://api.ipify.org", text, 256);
            while (!text.empty() && (text.back() == '\n' || text.back() == '\r' || text.back() == ' ')) text.pop_back();
            if (resp.status != 200 || text.empty() || text.size() > 64) { error(fd, 409, resp.error.empty() ? "adresse publique introuvable" : resp.error); return; }
            Json j = Json::object();
            j.set("ip", text);
            json(fd, 200, j);
            return;
        }
    }
    // Démarrage du moteur : chargeurs présents sur la console (ordre choisi) et option « Démarrer avec la console ».
    if (r.method == "GET" && r.path == "/api/v2/launch") { json(fd, 200, autostart::status(e.app_dir(), e.settings().launchers)); return; }
    if (r.method == "POST" && r.path == "/api/v2/launch/autostart") {
        std::string err;
        if (!autostart::set_pldmgr(body["enabled"].as_bool(), e.app_dir(), e.state_dir(), err)) { error(fd, 409, err); return; }
        json(fd, 200, autostart::status(e.app_dir(), e.settings().launchers));
        return;
    }
    if (r.method == "GET" && r.path == "/api/v2/settings") { json(fd, 200, e.settings().to_json()); return; }
    // 29/11 : une carte de l'Accueil masquée jusqu'au prochain changement : {card, keys} remplace les clés de CETTE carte seule
    // (POST /settings remplacerait tout home_ack, donc les cartes de l'autre appli) ; keys vide : la carte revient.
    if (r.method == "POST" && r.path == "/api/v2/home-ack") {
        const std::string card = body["card"].as_string();
        if (card.empty() || card.size() > 32 || !body["keys"].is_array() || body["keys"].size() > 500) { error(fd, 400, "carte invalide"); return; }
        std::vector<std::string> v;
        for (const auto& k : body["keys"].items()) if (k.is_string() && !k.as_string().empty() && k.as_string().size() <= 200) v.push_back(k.as_string());
        bool full = false;
        e.update_settings([&](Settings& c) {  // d'un seul tenant : rien d'enregistré entre-temps n'est perdu
            if (v.empty()) c.home_ack.erase(card);
            else if (!c.home_ack.count(card) && c.home_ack.size() >= 16) full = true;
            else c.home_ack[card] = v;
        });
        if (full) { error(fd, 409, "trop de cartes masquées"); return; }
        json(fd, 200, Json::object());
        return;
    }
    if (r.method == "POST" && r.path == "/api/v2/settings") {
        // Réglages partiels : on part des réglages actuels et on remplace seulement les clés envoyées.
        Json merged = e.settings().to_json();
        for (const auto& [k, v] : body.members()) {
            if (k.rfind("center_", 0) == 0 && !Settings::center_valid(k, v)) { error(fd, 400, "réglage de PS5 Center invalide : " + k); return; }
            merged.set(k, v);
        }
        const std::string src = merged["update_source"].as_string();
        if (!src.empty() && src.rfind("http://", 0) != 0 && src.rfind("https://", 0) != 0 && src[0] != '/') { error(fd, 400, "la source doit être une adresse http:// ou https://, ou un dossier de la console (/data/…, /mnt/usb0/…)"); return; }
        const std::string channel_before = e.settings().update_channel;
        e.set_settings(Settings::from_json(merged));
        if (e.settings().update_channel != channel_before && e.settings().update_auto_check) e.updater().check_auto(0);  // nouveau canal : regarder tout de suite
        json(fd, 200, e.settings().to_json());
        return;
    }
    // BitTorrent (Téléchargements) : la liste, ajouter un lien magnet ou un .torrent, pause / reprise / retirer.
    if (r.method == "GET" && r.path == "/api/v2/torrents") {
        Json out = Json::object();
        bt::Session* b = e.torrents();
        out.set("available", b && b->available());
        out.set("port", static_cast<std::int64_t>(b ? b->port() : 0));
        out.set("torrents", b ? b->list() : Json::array());
        out.set("creating", b ? b->creating() : Json::array());  // « Créer un lien » : les calculs en cours
        json(fd, 200, out);
        return;
    }
    if (r.path == "/api/v2/public-address" && (r.method == "GET" || r.method == "POST")) { json(fd, 200, e.public_address(body["refresh"].as_bool() || r.param("refresh") == "1")); return; }
    if (r.method == "GET" && r.path == "/api/v2/mega-keys") {  // diagnostic, lecture seule : {remote} d'un compte MEGA
        std::string err;
        const Json out = e.mega_keys(r.param("remote"), err);
        if (!err.empty()) { Json x = out.is_object() ? out : Json::object(); x.set("error", err); json(fd, 409, x); return; }
        json(fd, 200, out);
        return;
    }
    if (r.method == "GET" && r.path == "/api/v2/shares/out") { json(fd, 200, e.shares_out()); return; }
    if (r.method == "GET" && r.path == "/api/v2/links") { json(fd, 200, e.links()); return; }  // « Mes liens » : tous les liens donnés
    if (r.method == "POST" && r.path == "/api/v2/shares/out") {  // Partager ma copie : {place, bundle, kind, hours, title}
        std::string err;
        const Json j = e.share_create(body, err);
        if (!j.is_object()) { error(fd, 409, err); return; }
        json(fd, 201, j);
        return;
    }
    if (r.method == "POST" && r.path == "/api/v2/shares/out/stop") {  // {token} (.zip) ou {kind, id} (bt, mega, service)
        std::string err;
        if (!body["kind"].as_string().empty() && body["kind"].as_string() != "local") {
            if (!e.link_stop(body, err)) { error(fd, 409, err.empty() ? "lien inconnu" : err); return; }
            json(fd, 200, Json::object());
            return;
        }
        if (!e.share_stop(body["token"].as_string())) { error(fd, 404, "lien inconnu"); return; }
        json(fd, 200, Json::object());
        return;
    }
    if (r.method == "POST" && r.path == "/api/v2/torrents/create") {  // {path} : créer un lien ; {cancel: job} : l'annuler
        bt::Session* b = e.torrents();
        if (!b || !b->available()) { error(fd, 409, "BitTorrent indisponible"); return; }
        std::string err;
        if (!body["cancel"].as_string().empty()) {
            if (!b->cancel_create(body["cancel"].as_string(), err)) { error(fd, 404, err); return; }
            json(fd, 200, Json::object());
            return;
        }
        const std::string job = b->create(body["path"].as_string(), err);
        if (job.empty()) { error(fd, 409, err); return; }
        Json j = Json::object();
        j.set("job", job);
        json(fd, 201, j);
        return;
    }
    if (r.method == "GET" && r.path.rfind("/api/v2/torrents/", 0) == 0 && r.path.size() > 25 && r.path.substr(r.path.size() - 8) == "/torrent") {
        bt::Session* b = e.torrents();  // /api/v2/torrents/<id>/torrent : le fichier .torrent
        std::string name;
        const std::string data = b ? b->torrent_file(r.path.substr(17, r.path.size() - 25), name) : std::string();
        if (data.empty()) { error(fd, 404, "fichier .torrent indisponible (liste des fichiers pas encore connue)"); return; }
        respond(fd, 200, "application/x-bittorrent", data);
        return;
    }
    if (r.method == "POST" && r.path == "/api/v2/torrents") {  // {source: "magnet:…" ou chemin d'un .torrent sur la console}
        bt::Session* b = e.torrents();
        std::string err;
        const std::string id = b ? b->add(body["source"].as_string(), body["save"].as_string(), err) : std::string();
        if (id.empty()) { error(fd, 409, err.empty() ? "BitTorrent indisponible" : err); return; }
        Json j = Json::object();
        j.set("id", id);
        json(fd, 201, j);
        return;
    }
    if (r.method == "GET" && r.path.rfind("/api/v2/torrents/", 0) == 0) {  // /api/v2/torrents/<id> : la fiche
        const Json t = e.torrent_link(r.path.substr(17));
        if (t.is_null()) { error(fd, 404, "torrent introuvable"); return; }
        json(fd, 200, t);
        return;
    }
    if (r.method == "POST" && r.path.rfind("/api/v2/torrents/", 0) == 0) {  // /api/v2/torrents/<id>/pause|resume|remove|force|…
        const std::string rest = r.path.substr(17);
        const auto slash = rest.find('/');
        bt::Session* b = e.torrents();
        if (!b || slash == std::string::npos) { error(fd, 404, "introuvable"); return; }
        const std::string id = rest.substr(0, slash), what = rest.substr(slash + 1);
        std::string err;
        if (what == "export") {  // enregistrer le .torrent à côté des fichiers (dans leur dossier)
            std::string name;
            const std::string data = b->torrent_file(id, name);
            const Json t = b->detail(id);
            if (data.empty() || t.is_null()) { error(fd, 409, "fichier .torrent indisponible (liste des fichiers pas encore connue)"); return; }
            std::string save = t["save"].as_string();
            const std::string hp = fs::host("");
            if (!hp.empty() && save.rfind(hp, 0) == 0) save = save.substr(hp.size());  // banc de test : chemin vu de la console
            for (char& c : name) if (c == '/' || c == '\\') c = '_';
            const std::string path = (save.empty() || save == "/" ? std::string() : save) + "/" + name + ".torrent";
            if (!fs::write_atomic(fs::host(path), data)) { error(fd, 409, "écriture impossible : " + path); return; }
            Json j = Json::object();
            j.set("path", path);
            json(fd, 200, j);
            return;
        }
        const bool ok = what == "pause" ? b->pause(id, err) : what == "resume" ? b->resume(id, err)
                      : what == "remove" ? b->remove(id, body["files"].as_bool(false), err) : b->act(id, what, body, err);
        if (!ok) { error(fd, 409, err); return; }
        json(fd, 200, Json::object());
        return;
    }
    if (r.method == "GET" && r.path == "/api/v2/network/test") {  // Paramètres › Réseau › Tester les ports (depuis cette console)
        // Chaque port TCP : on s'y connecte sur notre propre adresse du réseau local (ce que voit un autre appareil, au
        // pare-feu de la console près). UDP 52371 : la découverte tourne-t-elle. BitTorrent : pas encore dans le moteur.
        auto tcp_open = [](const std::string& ip, int port) {
            const int s2 = ::socket(AF_INET, SOCK_STREAM, 0);
            if (s2 < 0) return false;
            ::fcntl(s2, F_SETFL, ::fcntl(s2, F_GETFL, 0) | O_NONBLOCK);
            sockaddr_in a{};
            a.sin_family = AF_INET;
            a.sin_port = htons(static_cast<std::uint16_t>(port));
            ::inet_pton(AF_INET, ip.c_str(), &a.sin_addr);
            bool ok = ::connect(s2, reinterpret_cast<sockaddr*>(&a), sizeof a) == 0;
            if (!ok && errno == EINPROGRESS) {
                pollfd p{s2, POLLOUT, 0};
                int err = 0;
                socklen_t el = sizeof err;
                ok = ::poll(&p, 1, 1500) > 0 && ::getsockopt(s2, SOL_SOCKET, SO_ERROR, &err, &el) == 0 && err == 0;
            }
            ::close(s2);
            return ok;
        };
        const Settings st = e.settings();
        std::string ip = link::local_ipv4();
        if (ip.empty()) ip = "127.0.0.1";
        Json out = Json::object();
        out.set("address", ip);
        Json ports = Json::array();
        auto add = [&](const char* what, const char* proto, int port, const char* state) {
            Json x = Json::object();
            x.set("what", what); x.set("proto", proto); x.set("port", static_cast<std::int64_t>(port)); x.set("state", state);
            ports.push(x);
        };
        add("web", "TCP", 52370, tcp_open(ip, 52370) ? "open" : "closed");
        add("center", "TCP", 52372, tcp_open(ip, 52372) ? "open" : "closed");  // PS5 Center : sa page et son API
        add("discovery", "UDP", 52371, e.link() ? "open" : "closed");
        add("wan", "TCP", st.wan_port, !st.wan_enabled ? "off" : tcp_open(ip, st.wan_port) ? "open" : "closed");
        {
            const int bp = e.torrents() ? e.torrents()->port() : 0;
            const char* proto = st.bt_proto == "tcp" ? "TCP" : st.bt_proto == "udp" ? "UDP" : "TCP+UDP";
            add("bittorrent", proto, bp ? bp : st.bt_port_from, !e.torrents() || !e.torrents()->available() ? "not_yet" : !bp ? "closed" : tcp_open(ip, bp) ? "open" : "closed");
        }
        out.set("ports", ports);
        json(fd, 200, out);
        return;
    }
    if (r.method == "GET" && r.path == "/api/v2/changelog") {
        // 3.2.64 (253 Ko pour 464 versions) : ?limit=N&offset=M, les plus récentes d'abord ; sans limite : tout (anciennes applis).
        const Json all = e.updater().changelog();
        const std::string ls = r.param("limit"), os = r.param("offset");
        if (ls.empty()) { json(fd, 200, all); return; }
        const std::size_t lim = static_cast<std::size_t>(std::clamp(std::atoi(ls.c_str()), 1, 200)), off = static_cast<std::size_t>(std::max(0, std::atoi(os.c_str())));
        Json page = Json::array();
        for (std::size_t i = off; i < all.size() && i < off + lim; ++i) page.push(all[i]);
        json(fd, 200, page);
        return;
    }
    if (r.method == "GET" && r.path == "/api/v2/update") { json(fd, 200, e.updater().status()); return; }
    // Nos applis (Backup Center, PS5 Center) : état, et installer / mettre à jour l'une depuis l'autre.
    if (r.method == "GET" && r.path == "/api/v2/apps/suite") { json(fd, 200, e.apps_suite()); return; }
    if (r.method == "POST" && r.path == "/api/v2/apps/install") {
        std::string err;
        if (!e.apps_install(body["tid"].as_string(), body["instance"].as_string(), err)) { error(fd, 409, err); return; }
        Json j = Json::object(); j.set("started", true); j.set("tid", body["tid"]);  // 0.6.18 : dit ce qui a commencé
        json(fd, 202, j);
        return;
    }
    if (r.method == "GET" && r.path == "/api/v2/update/push") { json(fd, 200, e.update_peer_status()); return; }
    if (r.method == "POST" && r.path == "/api/v2/update/push") {  // mettre à jour une autre PS5 avec notre version
        std::string err;
        std::string peer = body["peer"].as_string();
        // Demandé par une PS5 jumelée qui se présente mal (« Récupérer » des versions 2.88.8–2.88.9 envoyait l'instance de
        // son moteur au lieu de son identifiant de liaison) : on la reconnaît à son adresse.
        if (e.link()) {
            bool known = false;
            const Json peers = e.link()->peers();
            for (const auto& p : peers.items()) if (p["instance"].as_string() == peer && p["paired"].as_bool()) known = true;
            if (!known) {
                sockaddr_in a{};
                socklen_t al = sizeof a;
                char ip[INET_ADDRSTRLEN] = {0};
                if (::getpeername(fd, reinterpret_cast<sockaddr*>(&a), &al) == 0) ::inet_ntop(AF_INET, &a.sin_addr, ip, sizeof ip);
                for (const auto& p : peers.items()) if (ip[0] && p["host"].as_string() == ip && p["paired"].as_bool()) peer = p["instance"].as_string();
            }
        }
        if (!e.update_peer(peer, err)) { error(fd, 409, err); return; }
        json(fd, 202, e.update_peer_status());
        return;
    }
    // À distance, sur une PS5 jumelée : relancer son moteur (version installée pas encore en marche), ouvrir Backup Center.
    // Le miroir de « mettre à jour une autre PS5 » : récupérer ici la version (plus récente) d'une PS5 jumelée. On lui
    // demande de nous la pousser — même mécanisme, mêmes vérifications (taille + SHA-256 de chaque fichier, ancienne gardée).
    // Qui ouvre la session avec une PS5 à distance : choisi ici (POST /wan/peer), ou reçu de l'autre (son choix inversé).
    if (r.method == "POST" && (r.path == "/api/v2/wan/peer" || r.path == "/api/v2/link/wan-dir")) {
        if (!e.link()) { error(fd, 409, "liaison indisponible"); return; }
        const bool from_peer = r.path == "/api/v2/link/wan-dir";
        std::string err;
        const std::string inst = from_peer ? body["peer"].as_string() : body["instance"].as_string();
        if (!e.link()->wan_set_peer(inst, body["dir"].as_string(), body["host"].as_string(),
                                    static_cast<std::uint16_t>(body["port"].as_int(0)), from_peer, err)) { error(fd, 409, err); return; }
        Json o = Json::object(); o.set("ok", true);
        json(fd, 200, o);
        return;
    }
    if (r.method == "POST" && r.path == "/api/v2/link/peer-update-me") {
        if (!e.link()) { error(fd, 409, "liaison indisponible"); return; }
        Json out, b = Json::object();
        b.set("peer", e.link_id());  // l'identifiant de liaison (celui que l'autre PS5 connaît), pas l'instance du moteur
        std::string err;
        if (!e.link()->call(body["instance"].as_string(), "POST", "/api/v2/update/push", b, out, err, 20)) { error(fd, 409, err.empty() ? "autre PS5 injoignable" : err); return; }
        json(fd, 202, out);
        return;
    }
    if (r.method == "POST" && (r.path == "/api/v2/link/peer-restart-engine" || r.path == "/api/v2/link/peer-open-app")) {
        if (!e.link()) { error(fd, 409, "liaison indisponible"); return; }
        Json out;
        std::string err;
        const bool restart = r.path == "/api/v2/link/peer-restart-engine";
        Json b = Json::object();
        if (!restart) b.set("delay", 0);
        if (!e.link()->call(body["instance"].as_string(), "POST", restart ? "/api/v2/update/restart-engine" : "/api/v2/update/relaunch-app", b, out, err, 20)) {
            // Relance : la connexion coupée pendant le remplacement est normale ; un refus clair est rapporté.
            if (!(restart && (err.find("connexion") != std::string::npos || err.find("délai") != std::string::npos))) { error(fd, 409, err); return; }
        }
        json(fd, 200, Json::object());
        return;
    }
    if (r.method == "POST" && r.path == "/api/v2/update/from") {  // une autre PS5 nous propose sa version
        std::string err;
        if (!e.update_from(body["source"].as_string(), err)) { error(fd, 409, err); return; }
        e.updater().note_received_from(body["from"].as_string());
        json(fd, 202, e.updater().status());
        return;
    }
    if (r.method == "GET" && r.path == "/api/v2/update/versions") {  // « Versions disponibles »
        std::string err;
        const Json j = e.updater().versions(err);
        if (!err.empty()) { error(fd, 409, err); return; }
        json(fd, 200, j);
        return;
    }
    if (r.method == "POST" && r.path == "/api/v2/update/version") {  // {"version":"2.90.7"}
        std::string err;
        if (!e.updater().install_version(body["version"].as_string(), err)) { error(fd, 409, err); return; }
        json(fd, 202, e.updater().status());
        return;
    }
    // /api/v2/update/check | install | restart-engine | relaunch-app
    if (r.method == "POST" && r.path.rfind("/api/v2/update/", 0) == 0) {
        const std::string action = r.path.substr(15);
        std::string err;
        bool ok = false;
        if (action == "check" && body["auto"].as_bool(false)) {  // ouverture de l'appli (télé, web), entrée dans Paramètres
            if (e.settings().update_auto_check) {
                e.updater().check_auto(60);
                if (!e.center_updater().installed_version().empty()) e.center_updater().check_auto(60);  // lot 77 : PS5 Center aussi
            }
            json(fd, 202, e.updater().status());
            return;
        }
        if (action == "check") {
            ok = e.updater().check(err);
            // Lot 77 : « Rechercher » regarde aussi PS5 Center, s'il est installé (son état : /api/v2/apps/suite).
            std::string e2;
            if (!e.center_updater().installed_version().empty()) (void)e.center_updater().check(e2);
        }
        else if (action == "install") ok = e.updater().install(err);
        else if (action == "rollback") ok = e.updater().rollback(err);
        else if (action == "restart-engine") ok = e.updater().restart_engine(err);
        else if (action == "relaunch-app") ok = e.updater().relaunch_app(static_cast<int>(body["delay"].as_int(3)), err, body["title_id"].as_string().empty() ? std::string(kBackupCenterTid) : body["title_id"].as_string());
        else err = "action inconnue";
        if (!ok) { error(fd, 409, err); return; }
        json(fd, 202, e.updater().status());
        return;
    }

    // Images de jeux (compression .ffpfsc, images exFAT / PFS, validation, transferts) : d'après PS5 Game Compressor.
    if (r.method == "GET" && r.path == "/api/v2/images") {
        const bool measure = r.param("measure") != "0";
        // 3.2.62 (PS5-02 : 20 s, puis « moteur injoignable ») : la requête attend 4 s au plus ; ensuite le dernier
        // résultat connu (ou rien), marqué « busy » : les pages et les applis redemandent, la lecture continue à part.
        json(fd, 200, single_flight(g_images_flight, measure ? "m" : "q", 4000, [&e, measure] { HeavyHold g; return e.images_json(measure); }));
        return;
    }
    if (r.method == "POST" && r.path == "/api/v2/images/plan") {
        std::string err;
        const Json j = e.image_plan(body, err);
        if (!err.empty()) { error(fd, 409, err); return; }
        json(fd, 200, j);
        return;
    }

    if (r.method == "GET" && r.path == "/api/v2/tasks/summary") {  // PS5 Center › Tâches : en cours et en attente, puis 30 finies (7 jours), sans rapport
        const std::int64_t week = static_cast<std::int64_t>(std::time(nullptr)) - 7 * 86400;
        Json live = Json::array(), done = Json::array();
        auto add = [&](const Json& t, double pct) {
            const std::string st = t["state"].as_string();
            const bool on = st == "running" || st == "queued" || st == "paused";
            const std::int64_t at = t["finished"].as_int() ? t["finished"].as_int() : t["created"].as_int();
            if (!on && at < week) return;
            Json x = Json::object();
            for (const char* k : {"id", "type", "state", "title", "error", "created", "started", "finished", "step"}) if (t.has(k)) x.set(k, t[k]);
            x.set("pct", pct);
            (on ? live : done).push(std::move(x));
        };
        const auto hidden = e.install_children();
        for (const auto& t : e.queue().list()) {
            if (hidden.count(t.id)) continue;
            const Json x = t.to_json();
            const auto& p = t.progress;
            add(x, p.bytes_total ? 100.0 * static_cast<double>(p.bytes_done) / static_cast<double>(p.bytes_total) : p.files_total ? 100.0 * static_cast<double>(p.files_done) / static_cast<double>(p.files_total) : -1);
        }
        const Json sends = e.link_sends();
        for (const auto& [id, sd] : sends.members()) {
            Json x = Json::object();
            x.set("id", "send-" + id); x.set("type", "link_send"); x.set("title", sd["game"].as_string() + " → " + sd["peer"].as_string());
            x.set("state", sd["state"].as_string() == "running" ? "running" : sd["state"].as_string() == "done" ? "done" : "failed");
            x.set("error", sd["error"]); x.set("created", sd["started"]); x.set("finished", sd["finished"]);
            const double tot = sd["bytes_total"].as_number();
            add(x, tot > 0 ? 100.0 * sd["bytes_done"].as_number() / tot : -1);
        }
        const Json jobs = e.install_jobs();
        for (const auto& j : jobs.items()) { const double tot = j["progress"]["bytes_total"].as_number(); add(j, tot > 0 ? 100.0 * j["progress"]["bytes_done"].as_number() / tot : -1); }
        std::vector<Json> d(done.items().begin(), done.items().end());
        std::sort(d.begin(), d.end(), [](const Json& a2, const Json& b2) { return a2["finished"].as_int() > b2["finished"].as_int(); });
        Json out = Json::object(), recent = Json::array();
        for (std::size_t i = 0; i < d.size() && i < 30; ++i) recent.push(d[i]);
        out.set("live", live); out.set("recent", recent);
        json(fd, 200, out);
        return;
    }
    if (r.method == "GET" && r.path == "/api/v2/tasks") {
        // ?brief=1 (app télé, tas de 13 Mo) : un gros rapport (comparaison de contenu…) est réduit à ses valeurs
        // simples ; le détail reste dans la liste complète (web) et dans GET /api/v2/saves/inspect.
        const bool brief = r.param("brief") == "1";
        Json a = Json::array();
        const auto hidden = e.install_children();  // copies et conversions d'une installation : sa tâche les montre
        for (const auto& t : e.queue().list()) {
            if (hidden.count(t.id)) continue;
            Json x = t.to_json();
            // 3.2.64 (218 Ko en brief) : une tâche finie garde un rapport de 4 Kio au plus, une tâche en cours 32 Kio.
            if (brief && x["report"].is_object() && x["report"].dump().size() > (x["state"].as_string() == "running" || x["state"].as_string() == "queued" ? 32768u : 4096u)) {
                Json small = Json::object();
                for (const auto& [k, v] : x["report"].members())
                    if (!v.is_object() && !v.is_array()) small.set(k, v);
                small.set("truncated", true);
                x.set("report", small);
            }
            a.push(std::move(x));
        }
        const Json sends = e.link_sends();  // copie gardée en vie pendant la boucle
        for (const auto& [id, s] : sends.members()) {  // envois vers une autre PS5 : des tâches comme les autres
            Json x = Json::object(), p = Json::object();
            x.set("id", "send-" + id);
            x.set("type", "link_send");
            x.set("state", s["state"].as_string() == "running" ? "running" : s["state"].as_string() == "done" ? "done" : "failed");
            x.set("title", s["game"].as_string() + " → " + s["peer"].as_string());
            x.set("item", s["item"]);
            x.set("title_id", s["title_id"]);
            x.set("step", s["step"]);
            x.set("error", s["error"]);
            p.set("files_done", s["files_done"]); p.set("files_total", s["files_total"]);
            p.set("bytes_done", s["bytes_done"]); p.set("bytes_total", s["bytes_total"]);
            x.set("progress", p);
            x.set("created", s["started"]);
            Json rep = Json::object();
            rep.set("instance", s["instance"]);
            rep.set("peer", s["peer"]);
            if (s["foreground"].is_object()) rep.set("foreground", s["foreground"]);
            x.set("report", rep);
            a.push(std::move(x));
        }
        const Json jobs = e.install_jobs();  // installations par étapes (gardée : jamais de boucle sur un temporaire)
        for (const auto& j : jobs.items()) a.push(j);
        {   // désinstallation en cours ou dernière faite : une tâche comme les autres (Tâches, Accueil)
            const Json u = e.uninstall_status();
            if (u["state"].is_string()) {
                Json x = Json::object();
                x.set("id", "uninstall-" + u["title_id"].as_string() + "-" + std::to_string(u["started"].as_int()));
                x.set("type", "game_uninstall");
                x.set("state", u["state"]);
                x.set("title", u["title"]);
                x.set("title_id", u["title_id"]);
                x.set("item", "title:" + u["title_id"].as_string());
                x.set("step", u["step"]);
                x.set("error", u["error"]);
                x.set("created", u["started"]);
                x.set("started", u["started"]);
                x.set("finished", u["finished"]);
                Json rep = Json::object();
                rep.set("removed", u["removed"]);
                rep.set("backup_task", u["backup_task"]);
                if (u["note"].is_string()) rep.set("note", u["note"]);
                x.set("report", rep);
                x.set("progress", Json::object());
                a.push(std::move(x));
            }
        }
        Json j = Json::object();
        j.set("revision", e.revision());
        j.set("tasks", a);
        json(fd, 200, j);
        return;
    }
    // Corbeille : GET /api/v2/trash?place= (liste), POST /api/v2/trash/restore {place, path} (remettre en place).
    if (r.method == "GET" && r.path == "/api/v2/players") {
        // 3.2.64 : Utilisateurs s'ouvre tout de suite : les comptes de la console d'abord (« pending »), les copies et les
        // autres identifiants à la demande suivante ; une seule lecture à la fois, son dernier résultat en attendant.
        const Json j = single_flight(g_players_flight, "p", 1200, [&e] { return e.players(); });
        json(fd, 200, busy_without_data(j) ? e.players(true) : j);
        return;
    }
    // Boîte de réception de la liaison : un fichier envoyé par une console jumelée (jeton), écrit au fil de l'eau
    // dans <état>/inbox/<transfert>/<nom>, puis vérifié (SHA-256 annoncé). Rien n'est installé ici.
    if (r.method == "PUT" && r.path == "/api/v2/link/inbox") {
        const std::string tr = r.param("transfer"), name = r.param("name"), want = r.param("sha256");
        auto ok_id = [](const std::string& x, std::size_t max) { return !x.empty() && x.size() <= max && x.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-.") == std::string::npos && x[0] != '.'; };
        if (!r.stream || !ok_id(tr, 40) || !ok_id(name, 120) || want.size() != 64) { error(fd, 400, "envoi invalide"); return; }
        const std::string dir = fs::join(fs::join(e.state_dir(), "inbox"), tr);
        fs::mkdirs(fs::host(dir));
        const std::string path = fs::join(dir, name);
        FILE* f = std::fopen(fs::host(path).c_str(), "wb");
        if (!f) { error(fd, 500, "écriture impossible"); return; }
        self_update_sha256 ctx;
        self_update_sha256_start(&ctx);
        std::uint64_t got = 0;
        bool ok = true;
        auto put = [&](const char* p, std::size_t n) { self_update_sha256_add(&ctx, p, n); ok = ok && std::fwrite(p, 1, n, f) == n; got += n; };
        put(r.body.data(), std::min<std::size_t>(r.body.size(), r.stream_length));
        char buf[65536];
        while (ok && got < r.stream_length) {
            pollfd p{fd, POLLIN, 0};
            if (::poll(&p, 1, 30000) <= 0) { ok = false; break; }
            const ssize_t n = ::recv(fd, buf, static_cast<std::size_t>(std::min<std::uint64_t>(sizeof buf, r.stream_length - got)), 0);
            if (n <= 0) { ok = false; break; }
            put(buf, static_cast<std::size_t>(n));
        }
        std::fclose(f);
        unsigned char dg[32];
        self_update_sha256_finish(&ctx, dg);
        std::string hex;
        for (unsigned char c : dg) { static const char* h = "0123456789abcdef"; hex += h[c >> 4]; hex += h[c & 15]; }
        if (!ok || got != r.stream_length || hex != want) { fs::remove_tree(fs::host(path)); error(fd, 409, "fichier incomplet ou empreinte différente"); return; }
        Json j = Json::object();
        j.set("bytes", static_cast<std::int64_t>(got));
        json(fd, 200, j);
        return;
    }
    // Autre PS5 = destination de backup : morceau d'un fichier écrit dans <dossier PBC Backup du disque>/<rel>.part
    // Envoi depuis le navigateur du PC : un morceau (64 Mo) écrit à sa place dans « <fichier>.part », lu en flux (jamais
    // en mémoire) ; GET upload/status donne la taille déjà reçue (reprise) ; POST upload/done range et installe.
    // Coffre (docs/CONCEPTION-coffre.md) : télécharger le fichier chiffré, en envoyer un, et le reste (http/vault_routes.cpp).
    if (r.method == "GET" && r.path == "/api/v2/vault/file") {
        std::string data, name;
        if (!e.vault_file(data, name)) { error(fd, 404, "pas encore de coffre"); return; }
        std::string fname;
        for (char c : name) fname += (c == '"' || static_cast<unsigned char>(c) >= 128 || static_cast<unsigned char>(c) < 32) ? '_' : c;
        const std::string head = "HTTP/1.1 200 OK\r\nContent-Type: application/octet-stream\r\nContent-Length: " + std::to_string(data.size()) +
                                 "\r\nContent-Disposition: attachment; filename=\"" + fname + "\"; filename*=UTF-8''" + url_encode(name) +
                                 "\r\nCache-Control: no-store\r\nConnection: close\r\n\r\n";
        t_status = 200; t_bytes = data.size();
        t_sent = send_all(fd, head.data(), head.size()) && send_all(fd, data.data(), data.size());
        return;
    }
    if (r.method == "PUT" && r.path == "/api/v2/vault/upload") {
        if (!r.stream || r.stream_length > vault::kMaxFile) { error(fd, 400, "ce fichier est trop gros pour un coffre"); return; }
        std::string data = r.body.substr(0, static_cast<std::size_t>(r.stream_length));
        char buf[16384];
        while (data.size() < r.stream_length) {
            pollfd p{fd, POLLIN, 0};
            if (::poll(&p, 1, 30000) <= 0) break;
            const ssize_t n = ::recv(fd, buf, static_cast<std::size_t>(std::min<std::uint64_t>(sizeof buf, r.stream_length - data.size())), 0);
            if (n <= 0) break;
            data.append(buf, static_cast<std::size_t>(n));
        }
        std::string name, err;
        if (data.size() != r.stream_length) { error(fd, 409, "fichier incomplet"); return; }
        if (!e.vault_upload(data, name, err)) { error(fd, 409, err); return; }
        Json j = Json::object();
        j.set("file", name);
        json(fd, 200, j);
        return;
    }
    if (r.method == "GET" && r.path == "/api/v2/start") { json(fd, 200, e.start_steps()); return; }  // menu « Commencer »
    // 2/12 : l'écran de départ commun aux deux applis (?app=PPSA99950|PPSA99951, look=1 : coffre ou sauvegarde complète
    // trouvés ici) ; POST {app, seen} : un écran passé, pour les deux applis.
    if (r.method == "GET" && r.path == "/api/v2/start/screen") { json(fd, 200, e.first_screen(r.param("app"), r.param("look") == "1")); return; }
    if (r.method == "POST" && r.path == "/api/v2/start/screen") {
        std::string id = body["seen"].as_string();
        if (id == "essentials") id += ":" + std::string(body["app"].as_string() == kPs5CenterTid ? kPs5CenterTid : kBackupCenterTid);
        if (!e.first_seen_add(id)) { error(fd, 400, "écran inconnu"); return; }
        json(fd, 200, e.first_screen(body["app"].as_string(), false));
        return;
    }
    if (r.method == "POST" && r.path == "/api/v2/start/hide") {
        if (!e.start_hide(body["hide"].as_bool(true))) { error(fd, 500, "écriture impossible"); return; }
        json(fd, 200, e.start_steps());
        return;
    }
    if (r.path == "/api/v2/vault" || r.path.rfind("/api/v2/vault/", 0) == 0) {
        int status = 200;
        Json j;
        const std::string action = r.path.size() > 14 ? r.path.substr(14) : std::string();
        const bool known = !r.stream && vault_route(e, r.method, action, body, local, status, j);
        // Le mot de passe ne reste pas dans la demande (au mieux).
        vault::wipe(r.body);
        for (const char* k : {"password", "code"}) vault::wipe(const_cast<std::string&>(body[k].as_string()));
        if (!known) { error(fd, 404, "action inconnue"); return; }
        if (status >= 400) { error(fd, status, j["error"].as_string()); return; }
        json(fd, status, j);
        return;
    }
    if (r.method == "PUT" && r.path == "/api/v2/upload/chunk") {
        std::string path, err;
        if (!r.stream || !e.upload_path(r.param("place"), r.param("name"), path, err)) { error(fd, 400, err.empty() ? "envoi invalide" : err); return; }
        const std::uint64_t offset = std::strtoull(r.param("offset").c_str(), nullptr, 10);
        fs::mkdirs(std::string(fs::dirname(fs::host(path))));
        fs::Entry have;
        const std::uint64_t cur = fs::stat(fs::host(path + ".part"), have) ? have.size : 0;
        if (offset > cur) { error(fd, 409, "morceau hors d'ordre : reprenez l'envoi"); return; }
        FILE* f = std::fopen(fs::host(path + ".part").c_str(), offset ? "r+b" : "wb");
        if (!f) { error(fd, 500, "écriture impossible"); return; }
        bool ok = ::fseeko(f, static_cast<off_t>(offset), SEEK_SET) == 0;
        std::uint64_t got = 0;
        auto put = [&](const char* p, std::size_t n) { ok = ok && std::fwrite(p, 1, n, f) == n; got += n; };
        put(r.body.data(), std::min<std::size_t>(r.body.size(), r.stream_length));
        static thread_local char ubuf[262144];
        while (ok && got < r.stream_length) {
            pollfd p{fd, POLLIN, 0};
            if (::poll(&p, 1, 30000) <= 0) { ok = false; break; }
            const ssize_t n = ::recv(fd, ubuf, static_cast<std::size_t>(std::min<std::uint64_t>(sizeof ubuf, r.stream_length - got)), 0);
            if (n <= 0) { ok = false; break; }
            put(ubuf, static_cast<std::size_t>(n));
        }
        ok = ok && std::fflush(f) == 0;
        std::fclose(f);
        if (!ok || got != r.stream_length) { error(fd, 409, "morceau incomplet"); return; }
        Json j = Json::object();
        j.set("size", static_cast<std::int64_t>(offset + got));
        json(fd, 200, j);
        return;
    }
    if (r.method == "PUT" && r.path == "/api/v2/link/fs/chunk") {
        std::string path, err;
        if (!r.stream || !e.peer_fs_path(r.param("place"), r.param("rel"), path, err)) { error(fd, 400, err.empty() ? "chemin invalide" : err); return; }
        const std::uint64_t offset = std::strtoull(r.param("offset").c_str(), nullptr, 10);
        fs::mkdirs(std::string(fs::dirname(fs::host(path))));
        FILE* f = std::fopen(fs::host(path + ".part").c_str(), offset ? "r+b" : "wb");
        if (!f) { error(fd, 500, "écriture impossible"); return; }
        bool ok = ::fseeko(f, static_cast<off_t>(offset), SEEK_SET) == 0;
        std::uint64_t got = 0;
        auto put = [&](const char* p, std::size_t n) { ok = ok && std::fwrite(p, 1, n, f) == n; got += n; };
        put(r.body.data(), std::min<std::size_t>(r.body.size(), r.stream_length));
        char buf[65536];
        while (ok && got < r.stream_length) {
            pollfd p{fd, POLLIN, 0};
            if (::poll(&p, 1, 30000) <= 0) { ok = false; break; }
            const ssize_t n = ::recv(fd, buf, static_cast<std::size_t>(std::min<std::uint64_t>(sizeof buf, r.stream_length - got)), 0);
            if (n <= 0) { ok = false; break; }
            put(buf, static_cast<std::size_t>(n));
        }
        ok = ok && std::fflush(f) == 0;
        std::fclose(f);
        if (!ok || got != r.stream_length) { error(fd, 409, "morceau incomplet"); return; }
        json(fd, 200, Json::object());
        return;
    }
    if (r.stream) { error(fd, 400, "flux inattendu"); return; }
    if (r.method == "GET" && r.path == "/api/v2/link/fs/read") {
        std::string path, err, data;
        if (!e.peer_fs_path(r.param("place"), r.param("rel"), path, err)) { error(fd, 400, err); return; }
        const std::uint64_t offset = std::strtoull(r.param("offset").c_str(), nullptr, 10);
        const std::uint64_t limit = std::min<std::uint64_t>(std::strtoull(r.param("limit").c_str(), nullptr, 10), 8u << 20);
        FILE* f = std::fopen(fs::host(path).c_str(), "rb");
        if (!f) { error(fd, 404, "fichier introuvable"); return; }
        if (::fseeko(f, static_cast<off_t>(offset), SEEK_SET) == 0) { data.resize(limit); data.resize(std::fread(data.data(), 1, limit, f)); }
        std::fclose(f);
        respond(fd, 200, "application/octet-stream", data);
        return;
    }
    if (r.method == "POST" && r.path == "/api/v2/link/fs") {
        Json out;
        std::string err;
        if (!e.peer_fs_op(body, out, err)) { error(fd, 409, err); return; }
        json(fd, 200, out);
        return;
    }
    // Liaison entre consoles : pairs vus / jumelés, jumelage par code, oubli, lecture chez un pair.
    if (r.method == "POST" && r.path == "/api/v2/link/hello") {  // une console jumelée avec notre code se présente
        std::string err;
        if (!e.link() || !e.link()->accept(r.peer, body, err)) { error(fd, 409, err.empty() ? "liaison indisponible" : err); return; }
        json(fd, 200, Json::object());
        return;
    }
    if (r.method == "GET" && r.path == "/api/v2/link/peers") { json(fd, 200, e.link() ? e.link()->peers() : Json::array()); return; }
    if (r.method == "POST" && r.path == "/api/v2/link/pair") {
        std::string inst, err;
        if (!e.link() || !e.link()->pair(body["host"].as_string(), static_cast<std::uint16_t>(body["port"].as_int(52370)), body["code"].as_string(), inst, err)) { error(fd, 409, err.empty() ? "liaison indisponible" : err); return; }
        e.refresh_peer_places();  // ses disques deviennent tout de suite des destinations
        Json j = Json::object();
        j.set("instance", inst);
        json(fd, 200, j);
        return;
    }
    if (r.method == "POST" && r.path == "/api/v2/link/forget") {
        if (!e.link() || !e.link()->forget(body["instance"].as_string())) { error(fd, 404, "console inconnue"); return; }
        json(fd, 200, Json::object());
        return;
    }
    if (r.method == "POST" && r.path == "/api/v2/link/send-save") {  // envoyer une copie à une console jumelée
        std::string id, err;
        if (!e.send_save(body["instance"].as_string(), body["place"].as_string(), body["bundle"].as_string(), body["title_id"].as_string(), body["user_id"].as_string(), id, err)) { error(fd, 409, err); return; }
        Json j = Json::object();
        j.set("send", id);
        json(fd, 200, j);
        return;
    }
    if (r.method == "GET" && r.path == "/api/v2/link/sends") { json(fd, 200, e.link_sends()); return; }
    if (r.method == "POST" && r.path == "/api/v2/backups/install") {  // installer un jeu depuis une copie (ici ou demandé par une autre PS5)
        Json tasks;
        std::string err;
        // Remote callers can be paired engines from older releases whose tokens
        // predate any caller classification. Local manual installs stay available.
        const bool allow_save_restore = e.legacy_inbound_save_restore_allowed(local);
        if (!e.install_backup(body["place"].as_string(), body["bundle"].as_string(), body["target"].as_string(), body["format"].as_string(), body["user_id"].as_string(), tasks, err, body["drop_copy"].as_bool(), body["replace"].as_bool(), allow_save_restore, local)) { error(fd, 409, err); return; }
        Json j = Json::object();
        j.set("tasks", tasks);
        json(fd, 200, j);
        return;
    }
    if (r.method == "GET" && r.path == "/api/v2/compat/console") { json(fd, 200, e.compat_console()); return; }  // aussi lu par une PS5 jumelée
    if (r.method == "GET" && r.path == "/api/v2/compat") {
        const std::string item = r.param("item");
        json(fd, 200, single_flight(g_compat_flight, item, 15000, [&e, item] { return e.compat_item(item); }));
        return;
    }
    if (r.method == "POST" && r.path == "/api/v2/link/send-check") { json(fd, 200, e.send_check(body["place"].as_string(), body["item"].as_string())); return; }
    if (r.method == "POST" && r.path == "/api/v2/backups/install-check") { json(fd, 200, e.install_check(body["place"].as_string(), body["bundle"].as_string())); return; }
    if (r.method == "GET" && r.path == "/api/v2/link/peer-list") {  // parcourir un dossier de l'autre PS5 (lecture seule)
        Json out;
        std::string err;
        std::string enc;
        for (unsigned char ch : r.param("path")) {
            if (std::isalnum(ch) || ch == '/' || ch == '-' || ch == '_' || ch == '.' || ch == '~') enc += static_cast<char>(ch);
            else { char h[4]; std::snprintf(h, sizeof h, "%%%02X", ch); enc += h; }
        }
        if (!e.link() || !e.link()->call(r.param("instance"), "GET", "/api/v2/fs/list?path=" + enc, Json::object(), out, err)) { error(fd, 409, err.empty() ? "liaison indisponible" : err); return; }
        json(fd, 200, out);
        return;
    }
    if (r.method == "GET" && r.path == "/api/v2/app/foreground") {
        if (images::running_title_soon() == "?") { error(fd, 503, msgf("la console ne dit pas quelle application est ouverte")); return; }  // jamais « rien d'ouvert » par défaut
        json(fd, 200, e.foreground_app());
        return;
    }
    // « Fichiers » (Transferts) : endroits, contenu d'un dossier, nouveau dossier, copier / déplacer (tâche).
    if (r.method == "GET" && r.path == "/api/v2/files/places") { json(fd, 200, e.files_places()); return; }
    if (r.method == "GET" && r.path == "/api/v2/files/list") {
        Json out;
        std::string err;
        if (!e.files_list(r.param("place"), r.param("path"), out, err)) { error(fd, 409, err); return; }
        json(fd, 200, out);
        return;
    }
    if (r.method == "POST" && r.path == "/api/v2/files/mkdir") {
        std::string err;
        if (!e.files_mkdir(body["place"].as_string(), body["path"].as_string(), err)) { error(fd, 409, err); return; }
        json(fd, 200, Json::object());
        return;
    }
    if (r.method == "POST" && r.path == "/api/v2/games/uninstall") {  // {title_id, delete_source, confirm:"DESINSTALLER"}
        std::string err;
        if (!e.uninstall_game(body, err)) { error(fd, 409, err); return; }
        json(fd, 202, e.uninstall_status());
        return;
    }
    if (r.method == "GET" && r.path == "/api/v2/games/uninstall") { json(fd, 200, e.uninstall_status()); return; }
    if (r.method == "GET" && r.path == "/api/v2/games/uninstall-info") { json(fd, 200, e.uninstall_info(r.param("title_id"))); return; }
    if (r.method == "GET" && r.path == "/api/v2/link/peer-uninstall-info") {  // la même chose pour un jeu d'une PS5 jumelée
        Json out;
        std::string err;
        if (!e.link() || !e.link()->call(r.param("instance"), "GET", "/api/v2/games/uninstall-info?title_id=" + r.param("title_id"), Json(), out, err)) { error(fd, 409, err.empty() ? "autre PS5 injoignable" : err); return; }
        json(fd, 200, out);
        return;
    }
    if (r.method == "POST" && r.path == "/api/v2/link/peer-uninstall") {  // désinstaller un jeu sur une PS5 jumelée (locale ou à distance)
        Json out, req = Json::object();
        std::string err;
        req.set("title_id", body["title_id"]); req.set("delete_source", body["delete_source"]); req.set("confirm", body["confirm"]);
        if (!e.link() || !e.link()->call(body["instance"].as_string(), "POST", "/api/v2/games/uninstall", req, out, err)) { error(fd, 409, err.empty() ? "autre PS5 injoignable" : err); return; }
        json(fd, 202, out);
        return;
    }
    if (r.method == "POST" && r.path == "/api/v2/files/delete") {  // {place, dir, names, confirm:"SUPPRIMER"}
        std::string err;
        const std::string id = e.files_delete(body, err);
        if (id.empty()) { error(fd, 409, err); return; }
        Json j = Json::object();
        j.set("task", id);
        json(fd, 202, j);
        return;
    }
    if (r.method == "POST" && r.path == "/api/v2/storage/copy") {  // 2/12 : Stockage › copier un dossier (essai, copie seulement)
        std::string err;
        const std::string id = e.storage_copy(body, err);
        if (id.empty()) { error(fd, 409, err); return; }
        Json j = Json::object();
        j.set("task", id);
        json(fd, 202, j);
        return;
    }
    if (r.method == "POST" && r.path == "/api/v2/files/copy") {
        std::string err;
        const std::string id = e.files_copy(body, err);
        if (id.empty()) { error(fd, 409, err); return; }
        Json j = Json::object();
        j.set("task", id);
        json(fd, 202, j);
        return;
    }
    if (r.method == "POST" && r.path == "/api/v2/power") {  // {"action":"reboot"|"rest"|"off","force":false}
        if (cuts_play()) return;
        std::string err;
        if (!e.power(body["action"].as_string(), body["force"].as_bool(false), err)) { error(fd, 409, err); return; }
        json(fd, 202, Json::object());
        return;
    }
    // 29/11 : les réglages d'un joueur d'une autre PS5 jumelée (contrôle parental, sauvegarder avant de jouer, code parent) :
    // la demande passe par la liaison et c'est le moteur de SA PS5 qui l'applique et vérifie le code parent (jamais ici). Ni
    // un ami, ni une PS5 invitée ou pas jumelée ; « Code oublié » ne se demande qu'à la télé de cette PS5-là.
    if (r.method == "POST" && r.path == "/api/v2/link/family") {
        if (acc.is_friend) { error(fd, 403, "droit manquant"); return; }
        const std::string op = body["op"].as_string(), inst = body["instance"].as_string();
        if (op != "rule" && op != "save-before" && op != "pin") { error(fd, 409, "réglage inconnu"); return; }
        if (!body["body"].is_object()) { error(fd, 409, "réglage invalide"); return; }
        if (op == "pin" && body["body"]["action"].as_string() == "reset") { error(fd, 409, "« Code oublié » se demande à la télé de la PS5 du joueur"); return; }
        if (!e.link()) { error(fd, 409, "liaison indisponible"); return; }
        std::string name;
        bool paired = false, online = false;
        {
            const Json peers = e.link()->peers();
            for (const auto& p : peers.items())
                if (p["instance"].as_string() == inst && p["paired"].as_bool() && !p["guest"].as_bool()) { paired = true; online = p["online"].as_bool(); name = p["name"].as_string(); }
        }
        if (!paired) { error(fd, 409, "PS5 inconnue ou pas jumelée"); return; }
        if (!online) { error(fd, 409, msgf("%s est injoignable : réessayez quand elle est allumée", name)); return; }  // rien n'est fait à moitié
        Json out;
        std::string err;
        if (!e.link()->call(inst, "POST", "/api/v2/family/" + op, body["body"], out, err, 10)) { error(fd, 409, err.empty() ? msgf("%s est injoignable : réessayez quand elle est allumée", name) : err); return; }
        json(fd, 200, Json::object());
        return;
    }
    if (r.method == "POST" && r.path == "/api/v2/link/power") {  // la même chose, demandée à une PS5 jumelée
        Json out, b = Json::object();
        b.set("action", body["action"]);
        b.set("force", body["force"]);
        b.set("cut_play", body["cut_play"]);  // la question est posée ici, la règle tenue là-bas
        std::string err;
        if (!e.link() || !e.link()->call(body["instance"].as_string(), "POST", "/api/v2/power", b, out, err)) { error(fd, 409, err.empty() ? "liaison indisponible" : err); return; }
        json(fd, 202, Json::object());
        return;
    }
    if (r.method == "POST" && r.path == "/api/v2/app/close") {  // fermer l'application ouverte (celle confirmée, sinon rien)
        if (cuts_play()) return;
        std::string err;
        if (!e.close_foreground(body["title_id"].as_string(), err)) { error(fd, 409, err); return; }
        json(fd, 200, Json::object());
        return;
    }
    if (r.method == "POST" && r.path == "/api/v2/link/launch-app") {  // C17 : reprendre un jeu sur une PS5 jumelée (comme la Soirée jeu)
        Json out, b = Json::object();
        b.set("title_id", body["title_id"]);
        if (body.has("cut_play")) b.set("cut_play", body["cut_play"]);
        if (body.has("pause")) b.set("pause", body["pause"]);
        std::string err;  // l'autre PS5 garde ses règles : Lancer en essai, jamais pendant une partie, une tâche sur ce jeu
        if (!e.link() || !e.link()->call(body["instance"].as_string(), "POST", "/api/v2/launch-app", b, out, err, 12)) { error(fd, 409, err.empty() ? "liaison indisponible" : err); return; }
        json(fd, 200, out.is_object() ? out : Json::object());
        return;
    }
    if (r.method == "POST" && r.path == "/api/v2/link/launch-app/back") {  // 0.6.18 : revenir à PS5 Center sur une PS5 jumelée (ses règles à elle)
        Json out, b = Json::object();
        if (body.has("to")) b.set("to", body["to"]);
        std::string err;
        if (!e.link() || !e.link()->call(body["instance"].as_string(), "POST", "/api/v2/launch-app/back", b, out, err, 12)) { error(fd, 409, err.empty() ? "liaison indisponible" : err); return; }
        json(fd, 200, out.is_object() ? out : Json::object());
        return;
    }
    if (r.method == "POST" && r.path == "/api/v2/link/close-app") {  // la même chose, demandée à une PS5 jumelée
        Json out, b = Json::object();
        b.set("title_id", body["title_id"]);
        b.set("cut_play", body["cut_play"]);
        std::string err;
        if (!e.link() || !e.link()->call(body["instance"].as_string(), "POST", "/api/v2/app/close", b, out, err)) { error(fd, 409, err.empty() ? "liaison indisponible" : err); return; }
        json(fd, 200, Json::object());
        return;
    }
    if (r.method == "POST" && r.path == "/api/v2/link/send-current-save") {  // la sauvegarde actuelle d'un jeu → autre PS5, sur un compte
        std::string id, err;
        if (!e.legacy_save_sync_allowed()) { error(fd, 409, "native save sync owns save transfers; use Sync before playing"); return; }
        if (!e.send_item(body["place"].as_string(), body["item"].as_string(), true, "", body["account"].as_string(), body["user_id"].as_string(), id, err)) { error(fd, 409, err); return; }
        Json j = Json::object();
        j.set("send", id);
        json(fd, 200, j);
        return;
    }
    if (r.method == "POST" && r.path == "/api/v2/link/send-game") {  // envoyer un jeu à une autre PS5 et l'y installer
        std::string id, err;
        if (!e.send_game(body["place"].as_string(), body["item"].as_string(), body["format"].as_string(), body["user_id"].as_string(), id, err, body["keep_copy"].as_bool(), body["replace"].as_bool())) { error(fd, 409, err); return; }
        Json j = Json::object();
        j.set("send", id);
        json(fd, 200, j);
        return;
    }
    if (r.method == "POST" && r.path == "/api/v2/link/inbox/restore") {  // appelé par la console qui envoie
        std::string id, err;
        if (!e.legacy_save_sync_allowed()) { error(fd, 409, "native save sync owns save transfers; use Sync before playing"); return; }
        if (!e.restore_inbox(body["transfer"].as_string(), body["title_id"].as_string(), body["user_id"].as_string(), id, err)) { error(fd, 409, err); return; }
        Json j = Json::object();
        j.set("task", id);
        json(fd, 200, j);
        return;
    }
    if (r.method == "GET" && r.path == "/api/v2/link/peer") {  // lecture seule chez un pair jumelé : état, endroits, bibliothèque, parties
        static const std::map<std::string, std::string> what = {{"status", "/api/v2/status"}, {"places", "/api/v2/places"}, {"items", "/api/v2/items"}, {"overview", "/api/v2/saves/overview"}, {"accounts", "/api/v2/accounts"}, {"foreground", "/api/v2/app/foreground"}, {"tools", "/api/v2/tools"}, {"apps", "/api/v2/apps/versions"}, {"playtime", "/api/v2/playtime"}, {"tasks", "/api/v2/tasks"}, {"tasks-summary", "/api/v2/tasks/summary"}, {"dlc", "/api/v2/dlc/list"}, {"events", "/api/v2/events/rules"}, {"uptime", "/api/v2/power/history"}, {"logs", "/api/v2/logs/tail"}, {"sessions", "/api/v2/playtime/sessions"}, {"family", "/api/v2/family"}, {"trophies", "/api/v2/trophies"}, {"trophy-list", "/api/v2/trophies/list"}, {"remoteplay", "/api/v2/remoteplay"}, {"health", "/api/v2/health"}, {"start", "/api/v2/start"}, {"recap", "/api/v2/recap?period=month"}, {"session-recap", "/api/v2/session/recap"}, {"recap-year", "/api/v2/recap?period=year"}, {"moments", "/api/v2/moments"}, {"storage", "/api/v2/storage"}, {"body", "/api/v2/body"}, {"overlay", "/api/v2/overlay"}, {"health-1h", "/api/v2/health/history?range=1h"}, {"health-24h", "/api/v2/health/history?range=24h"}, {"health-7d", "/api/v2/health/history?range=7d"}};  // C41 : historique de Santé ; tools, apps : PS5 Center (processus, versions)
        const auto w = what.find(r.param("what"));
        if (!e.link() || w == what.end()) { error(fd, 400, "demande inconnue"); return; }
        Json out;
        std::string err;
        std::string target = w->second;
        if (w->first == "sessions") {
            const std::string t = r.param("title"), lim = r.param("limit");
            const bool t_ok = t.size() <= 16 && std::all_of(t.begin(), t.end(), [](unsigned char c) { return std::isalnum(c); });
            const bool l_ok = lim.size() <= 4 && std::all_of(lim.begin(), lim.end(), [](unsigned char c) { return std::isdigit(c); });
            if (!t_ok || !l_ok) { error(fd, 400, "demande inconnue"); return; }
            std::string q;
            if (!t.empty()) q += "title=" + t;
            if (!lim.empty()) q += (q.empty() ? "" : "&") + std::string("limit=") + lim;
            if (!q.empty()) target += "?" + q;
        }
        if (w->first == "trophy-list") {  // jeu et joueur : des lettres, des chiffres et « _ », revérifiés par l'autre PS5
            const std::string set = r.param("set"), user = r.param("user");
            const auto plain = [](const std::string& x) { return !x.empty() && x.size() <= 16 && std::all_of(x.begin(), x.end(), [](unsigned char c) { return std::isalnum(c) || c == '_'; }); };
            if (!plain(set) || !plain(user)) { error(fd, 400, "demande inconnue"); return; }
            target += "?set=" + set + "&user=" + user;
        }
        const int wait_s = w->first == "recap" || w->first == "recap-year" ? 6 : 0;  // le Bilan : une PS5 lente ne bloque pas l'écran
        if (!e.link()->call(r.param("instance"), "GET", target, Json(), out, err, wait_s)) { error(fd, 502, err); return; }
        if (w->first == "status") e.link()->note_installed(r.param("instance"), out["update"]["installed"].as_string());
        json(fd, 200, out);
        return;
    }
    if (r.method == "GET" && r.path == "/api/v2/accounts/registry") { json(fd, 200, accounts::registry_slots()); return; }  // lecture seule
    if (r.path == "/api/v2/players/takeover" && (r.method == "GET" || r.method == "POST")) {  // aperçu (GET) ou reprise (POST)
        if (r.method == "POST" && !e.legacy_inbound_save_restore_allowed(local)) {
            error(fd, 409, "native save sync owns save transfers; use Sync before playing"); return;
        }
        std::string err;
        const Json j = r.method == "GET" ? e.takeover(r.param("from"), r.param("user_id"), Json::array(), err)
                                         : e.takeover(body["from"].as_string(), body["user_id"].as_string(), body["title_ids"], err, local);
        if (!err.empty()) { error(fd, 409, err); return; }
        json(fd, 200, j);
        return;
    }
    if (r.method == "POST" && (r.path == "/api/v2/players/link" || r.path == "/api/v2/players/name")) {
        std::string err;
        const Json j = e.player_action(r.path.substr(r.path.rfind('/') + 1), body, err);
        if (!err.empty()) { error(fd, 409, err); return; }
        json(fd, 200, j);
        return;
    }
    if (r.method == "GET" && r.path == "/api/v2/link/peer-games") { json(fd, 200, e.peer_games()); return; }
    if (r.method == "GET" && r.path == "/api/v2/link/peer-library") { json(fd, 200, e.peer_library(r.param("instance"), r.param("fresh") == "1")); return; }
    if (r.method == "POST" && r.path == "/api/v2/link/peer-action") {
        std::string err;
        const Json j = e.peer_action(body, err);
        if (!err.empty()) { error(fd, 409, err); return; }
        json(fd, 202, j);
        return;
    }
    if (r.path.rfind("/api/v2/sync/native/", 0) == 0) {
        std::string err;
        Json native_body = body;
        if (r.method == "GET" && r.param("refresh") == "1") { native_body = Json::object(); native_body.set("refresh", true); }
        const Json result = e.native_sync_api(r.method, r.path.substr(std::string("/api/v2/sync/native/").size()), native_body, err);
        if (!err.empty()) { error(fd, 409, err); return; }
        json(fd, r.method == "POST" ? 202 : 200, result); return;
    }
    if (r.method != "GET" && r.path.rfind("/api/v2/sync/", 0) == 0) e.plans_invalidate();  // un choix ou une mise à niveau : plans à refaire
    if (r.method == "GET" && r.path == "/api/v2/sync/copies/plan") { json(fd, 200, e.plan_cached("copies", r.param("peer"), r.param("full") == "1", r.param("fresh") == "1")); return; }
    if (r.method == "GET" && r.path == "/api/v2/sync/copies/status") { json(fd, 200, e.sync_copies_status()); return; }
    if (r.method == "GET" && r.path == "/api/v2/sync/copies/prefs") { json(fd, 200, e.sync_prefs(r.param("peer"))); return; }
    if (r.method == "POST" && r.path == "/api/v2/sync/copies/prefs") {
        std::string err;
        const Json j = e.set_sync_prefs(body, err);
        if (!err.empty()) { error(fd, 409, err); return; }
        json(fd, 200, j);
        return;
    }
    if (r.method == "POST" && r.path == "/api/v2/sync/copies/cancel") { e.sync_copies_cancel(); json(fd, 200, Json::object()); return; }
    // Parties actives : plan (lecture), réglages (jeux choisis), départ (toujours demandé par l'utilisateur), état.
    if (r.method == "GET" && r.path == "/api/v2/sync/parties/plan") { json(fd, 200, e.plan_cached("parties", r.param("peer"), false, r.param("fresh") == "1")); return; }
    // Applis : versions installées ici (lues par l'autre PS5), plan, départ ; réglages : /sync/parties/prefs avec section « apps ».
    if (r.method == "GET" && r.path == "/api/v2/apps/versions") { json(fd, 200, e.apps_versions()); return; }
    if (r.method == "GET" && r.path == "/api/v2/dlc/list") { json(fd, 200, e.dlc_list()); return; }
    if (r.method == "POST" && (r.path == "/api/v2/apps-downloads/move" || r.path == "/api/v2/apps-downloads/free")) {  // Orbit / BlackBox : ranger
        std::string err;
        const std::string id = r.path.back() == 'e' && r.path.substr(r.path.size() - 4) == "move" ? e.apps_dl_move(body, err) : e.apps_dl_free(body, err);
        if (id.empty()) { error(fd, 409, err); return; }
        Json j = Json::object();
        j.set("task", id);
        json(fd, 202, j);
        return;
    }
    if (r.method == "POST" && r.path == "/api/v2/packages/send") {  // Transferts › Paquets .pkg : vers un NAS, le nuage, une autre PS5
        std::string err;
        const std::string id = e.package_send(body, err);
        if (id.empty()) { error(fd, 409, err); return; }
        Json j = Json::object();
        j.set("task", id);
        json(fd, 202, j);
        return;
    }
    if (r.method == "POST" && r.path == "/api/v2/packages/delete") {  // Transferts › Paquets .pkg
        std::string err;
        if (!e.package_delete(body, err)) { error(fd, 409, err); return; }
        json(fd, 200, Json::object());
        return;
    }
    if (r.method == "GET" && r.path == "/api/v2/arrivals") { json(fd, 200, e.arrivals(r.param("fresh") == "1")); return; }  // Orbit / BlackBox, étape 3
    if (r.method == "POST" && r.path == "/api/v2/packages/install") {  // « Installer… › Installer par la console »
        std::string err;
        const Json j = e.package_install(body, err);
        if (!err.empty()) { error(fd, 409, err); return; }
        json(fd, 200, j);
        return;
    }
    if (r.method == "GET" && r.path == "/api/v2/kraken") { json(fd, 200, e.kraken_titles()); return; }  // nos jeux lancés depuis leur .pkg
    if (r.method == "GET" && r.path == "/api/v2/mounting") { json(fd, 200, e.mounting()); return; }  // Paramètres › Montage des jeux
    // Paramètres › Outils de la console : payloads installés et en marche ; lancer, arrêter, ouvrir une appli outil.
    if (r.method == "GET" && r.path == "/api/v2/tools") { json(fd, 200, e.tools_json()); return; }
    // Installer par étapes : les façons possibles (format, étapes, temps, place), annuler une installation.
    if (r.method == "POST" && r.path == "/api/v2/install/options") { json(fd, 200, e.install_options(body)); return; }
    if (r.method == "POST" && r.path == "/api/v2/installs/cancel") {
        std::string err;
        if (!e.install_cancel(body["id"].as_string(), err)) { error(fd, 409, err); return; }
        json(fd, 200, Json::object());
        return;
    }
    // Bibliothèques de jeux non installés : les dossiers déclarés, leurs jeux (l'index), ajouter, retirer, relire.
    if (r.method == "GET" && r.path == "/api/v2/gamelibs") { json(fd, 200, e.gamelib_list()); return; }
    if (r.method == "GET" && r.path == "/api/v2/gamelibs/games") { json(fd, 200, e.gamelib_games()); return; }
    if (r.method == "POST" && (r.path == "/api/v2/gamelibs/add" || r.path == "/api/v2/gamelibs/remove")) {
        std::string err;
        const std::string place = body["place"].as_string(), path = body["path"].as_string();
        const bool ok = r.path == "/api/v2/gamelibs/add" ? e.gamelib_add(place, path, err) : e.gamelib_remove(place, path, err);
        if (!ok) { error(fd, 409, err); return; }
        json(fd, 200, e.gamelib_list());
        return;
    }
    if (r.method == "POST" && r.path == "/api/v2/gamelibs/rescan") { e.gamelib_rescan(body["place"].as_string(), body["path"].as_string()); json(fd, 200, e.gamelib_list()); return; }
    if (r.method == "POST" && (r.path == "/api/v2/tools/start" || r.path == "/api/v2/tools/stop" || r.path == "/api/v2/tools/open")) {
        std::string err;
        const Json j = r.path == "/api/v2/tools/start" ? e.tool_start(body["key"].as_string(), err, body["sha256"].as_string())
                     : r.path == "/api/v2/tools/stop" ? e.tool_stop(body["pid"].as_int(), body["name"].as_string(), err)
                                                      : e.tool_open_app(body["title_id"].as_string(), err);
        if (j.is_null()) { error(fd, 409, err.empty() ? std::string("refusé") : err); return; }
        json(fd, 200, j);
        return;
    }
    if (r.method == "GET" && r.path == "/api/v2/upload/status") {
        std::string path, err;
        if (!e.upload_path(r.param("place"), r.param("name"), path, err)) { error(fd, 400, err); return; }
        fs::Entry st;
        Json j = Json::object();
        j.set("size", static_cast<std::int64_t>(fs::stat(fs::host(path + ".part"), st) ? st.size : 0));
        j.set("exists", fs::exists(fs::host(path)));
        json(fd, 200, j);
        return;
    }
    if (r.method == "POST" && r.path == "/api/v2/upload/done") {
        std::string err;
        const Json j = e.upload_done(body, err);
        if (j.is_null()) { error(fd, 409, err.empty() ? std::string("refusé") : err); return; }
        json(fd, 200, j);
        return;
    }
    if (r.method == "POST" && r.path == "/api/v2/tools/import") {
        std::string err;
        const Json j = e.payload_import(body, err);
        if (j.is_null()) { error(fd, 409, err); return; }
        json(fd, 200, j);
        return;
    }
    if (r.method == "POST" && (r.path == "/api/v2/tools/rollback" || r.path == "/api/v2/tools/remove")) {
        std::string err;
        const bool ok = r.path == "/api/v2/tools/rollback" ? e.payload_rollback(body["key"].as_string(), body["sha256"].as_string(), err) : e.payload_remove(body["key"].as_string(), err);
        if (!ok) { error(fd, 409, err); return; }
        json(fd, 200, Json::object());
        return;
    }
    // Boutique homebrew, en lecture (PS5 Center). Refusée à un ami, comme le reste.
    if (r.method == "GET" && r.path == "/api/v2/shop/apps") { json(fd, 200, e.shop_apps()); return; }
    if (r.method == "GET" && r.path == "/api/v2/shop/app") {
        std::string err;
        Json j = e.shop_app(r.param("id"), err);
        if (j.is_null()) { error(fd, 409, err); return; }
        // D'avance : déjà installé hors de la boutique, jeu ouvert, copie en cours… « Installer ici » désactivé avec la raison
        // (la même vérification qu'à l'installation ; l'adoption d'un titre venu d'ailleurs attend la décision du propriétaire).
        if (std::string why; j["installable"].as_bool() && !e.shop_may_install(j["titleid"].as_string(), why)) { j.set("installable", false); j.set("why", why); }
        json(fd, 200, j);
        return;
    }
    if (r.method == "GET" && r.path == "/api/v2/shop/icon") {
        std::string body2, type, err;
        if (!e.shop_icon(r.param("id"), body2, type, err)) { error(fd, 404, err); return; }
        respond(fd, 200, type.c_str(), body2);
        return;
    }
    // « instance » : une autre de nos PS5 ; seules ces routes passent, et elle refait tous ses contrôles.
    if (r.path.rfind("/api/v2/shop/", 0) == 0) {
        const std::string inst = r.method == "GET" ? r.param("instance") : body["instance"].as_string(), what = r.path.substr(13);
        const bool get = r.method == "GET" && (what == "jobs" || what == "installed");
        const bool post = r.method == "POST" && (what == "install" || what == "cancel" || what == "rollback" || what == "refresh");
        if (!inst.empty() && inst != "here" && (get || post)) {
            Json b = Json::object(), out;
            for (const char* k : {"id", "acknowledge", "title_id"}) if (post && body.has(k)) b.set(k, body[k]);
            std::string err;
            if (!e.shop_remote(inst, r.method.c_str(), what, b, out, err)) { error(fd, 409, err); return; }
            json(fd, post && what == "install" ? 202 : 200, out);
            return;
        }
    }
    if (r.method == "GET" && r.path == "/api/v2/shop/jobs") { json(fd, 200, e.shop_jobs()); return; }
    if (r.method == "GET" && r.path == "/api/v2/shop/installed") { json(fd, 200, e.shop_installed()); return; }
    if (r.method == "POST" && r.path == "/api/v2/shop/adopt") { std::string err; if (!e.shop_adopt(body, err)) { error(fd, 409, err); return; } json(fd, 200, e.shop_installed()); return; }  // C13
    if (r.method == "POST" && (r.path == "/api/v2/shop/install" || r.path == "/api/v2/shop/cancel" || r.path == "/api/v2/shop/rollback")) {
        std::string err;
        if (r.path == "/api/v2/shop/install") {
            const Json j = e.shop_install(body, err);
            if (j.is_null()) { error(fd, 409, err); return; }
            json(fd, 202, j);
            return;
        }
        const bool ok = r.path == "/api/v2/shop/cancel" ? e.shop_cancel(err) : e.shop_rollback(body["title_id"].as_string(), err);
        if (!ok) { error(fd, 409, err); return; }
        json(fd, 200, Json::object());
        return;
    }
    if (r.method == "POST" && r.path == "/api/v2/shop/refresh") {
        std::string err;
        if (!e.shop_refresh(err)) { error(fd, 409, err); return; }
        json(fd, 200, e.shop_apps());
        return;
    }
    // Déploiement vers plusieurs PS5 (PS5 Center). Refusé à un ami, comme /install/from.
    if (r.method == "GET" && r.path == "/api/v2/deploy") { json(fd, 200, e.deploys_json()); return; }
    if (r.method == "POST" && (r.path == "/api/v2/deploy/plan" || r.path == "/api/v2/deploy")) {
        std::string err;
        const bool plan = r.path == "/api/v2/deploy/plan";
        const Json j = plan ? e.deploy_plan(body, err) : e.deploy_start(body, err);
        if (j.is_null()) { error(fd, 409, err.empty() ? std::string("refusé") : err); return; }
        json(fd, plan ? 200 : 202, j);
        return;
    }
    if (r.method == "POST" && r.path.rfind("/api/v2/deploy/", 0) == 0) {  // …/<id>/cancel | retry | remove
        const std::string rest = r.path.substr(15);
        const auto sl = rest.rfind('/');
        std::string err;
        if (sl == std::string::npos || !e.deploy_action(rest.substr(0, sl), rest.substr(sl + 1), body["instance"].as_string(), err)) { error(fd, 409, err.empty() ? std::string("refusé") : err); return; }
        json(fd, 202, Json::object());
        return;
    }
    if (r.method == "POST" && r.path == "/api/v2/install/from") {  // « Installer… » d'un jeu sur le NAS, le nuage, l'autre PS5
        std::string err;
        const std::string id = e.install_from(body, err);
        if (id.empty()) { error(fd, 409, err.empty() ? std::string("refusé") : err); return; }
        Json j = Json::object();
        j.set("task", id);
        json(fd, 202, j);
        return;
    }
    if (r.method == "POST" && r.path == "/api/v2/install/here") {  // « Installer… › Le monter là où il est »
        std::string err;
        const Json j = e.install_here(body, err);
        if (!err.empty()) { error(fd, 409, err); return; }
        json(fd, 200, j);
        return;
    }
    if (r.method == "POST" && r.path == "/api/v2/arrivals/later") { e.arrivals_later(); json(fd, 200, Json::object()); return; }
    if (r.method == "POST" && r.path == "/api/v2/arrivals/backup") {
        std::string err;
        const Json j = e.arrivals_backup(body, err);
        if (!err.empty()) { error(fd, 409, err); return; }
        json(fd, 202, j);
        return;
    }
    if (r.method == "GET" && r.path == "/api/v2/apps-downloads") { json(fd, 200, e.apps_downloads(r.param("fresh") == "1")); return; }  // Orbit / BlackBox
    if (r.method == "GET" && r.path == "/api/v2/dlc/library") { json(fd, 200, e.pkg_library(r.param("fresh") == "1")); return; }
    if (r.method == "GET" && r.path == "/api/v2/diag/mounts") { json(fd, 200, images::mounts_json(r.param("prefix"))); return; }  // lecture seule
    if (r.method == "POST" && r.path == "/api/v2/diag/tv") {  // l'appli télé signale une réponse inutilisable
        e.note_local_request("ERREUR " + body["what"].as_string() + " : " + body["error"].as_string().substr(0, 160));
        json(fd, 200, Json::object());
        return;
    }
    if (r.method == "GET" && r.path == "/api/v2/sync/dlc/plan") { json(fd, 200, e.plan_cached("dlc", r.param("peer"), false, r.param("fresh") == "1")); return; }
    if (r.method == "POST" && r.path == "/api/v2/sync/dlc/start") {
        std::string err;
        const Json j = e.dlc_start(body, err);
        if (!err.empty()) { error(fd, 409, err); return; }
        json(fd, 200, j);
        return;
    }
    if (r.method == "GET" && r.path == "/api/v2/link/dlc/read") {  // une PS5 jumelée vient chercher un DLC déclaré
        std::string data, err;
        if (!e.dlc_read(r.param("title_id"), r.param("id"), std::strtoull(r.param("offset").c_str(), nullptr, 10), std::strtoull(r.param("limit").c_str(), nullptr, 10), data, err)) { error(fd, 404, err); return; }
        respond(fd, 200, "application/octet-stream", data);
        return;
    }
    // Même progression des émulateurs : sauvegardes d'ici, plan, mise à niveau ; l'autre PS5 lit les fichiers par clé.
    // Google Drive, OneDrive : services disponibles, connexion par code (début, puis état).
    if (r.method == "GET" && r.path == "/api/v2/cloud/services") { json(fd, 200, e.cloud_services()); return; }
    if (r.method == "POST" && r.path == "/api/v2/cloud/link") {
        std::string err;
        const Json j = e.cloud_link_start(body["provider"].as_string(), err);
        if (!err.empty()) { error(fd, 409, err); return; }
        json(fd, 200, j);
        return;
    }
    if (r.method == "GET" && r.path == "/api/v2/cloud/link") { json(fd, 200, e.cloud_link_status(r.param("id"))); return; }
    if (r.method == "GET" && r.path == "/api/v2/web-link") { json(fd, 200, e.web_link(r.param("place"))); return; }
    if (r.method == "GET" && r.path == "/api/v2/support") { json(fd, 200, e.support(r.param("fresh") == "1")); return; }
    if (r.method == "GET" && r.path == "/api/v2/emu/saves") { json(fd, 200, e.emu_saves()); return; }
    if (r.method == "GET" && r.path == "/api/v2/sync/emu/plan") { json(fd, 200, e.plan_cached("emu", r.param("peer"), false, r.param("fresh") == "1")); return; }
    if (r.method == "POST" && r.path == "/api/v2/sync/emu/start") {
        std::string err;
        const Json j = e.emu_start(body, err);
        if (!err.empty()) { error(fd, 409, err); return; }
        json(fd, 200, j);
        return;
    }
    if (r.method == "GET" && r.path == "/api/v2/link/emu/files") {
        std::string err;
        const Json j = e.emu_files(r.param("key"), err);
        if (!err.empty()) { error(fd, 404, err); return; }
        json(fd, 200, j);
        return;
    }
    if (r.method == "GET" && r.path == "/api/v2/link/emu/read") {
        std::string data, err;
        if (!e.emu_read(r.param("key"), r.param("path"), std::strtoull(r.param("offset").c_str(), nullptr, 10), std::strtoull(r.param("limit").c_str(), nullptr, 10), data, err)) { error(fd, 404, err); return; }
        respond(fd, 200, "application/octet-stream", data);
        return;
    }
    // Réglages d'une appli : lus (avec leur contenu, pour l'autre PS5 jumelée) ; reçus (profil d'ici, copie de sécurité).
    if (r.method == "GET" && r.path == "/api/v2/apps/config") { json(fd, 200, e.app_config(r.param("title_id"), r.param("title"), r.param("data") != "0")); return; }
    if (r.method == "POST" && r.path == "/api/v2/apps/config/receive") {
        std::string err;
        if (!e.app_config_receive(body, err)) { error(fd, 409, err); return; }
        json(fd, 200, Json::object());
        return;
    }
    if (r.method == "GET" && r.path == "/api/v2/sync/apps/plan") { json(fd, 200, e.plan_cached("apps", r.param("peer"), false, r.param("fresh") == "1")); return; }
    if (r.method == "POST" && r.path == "/api/v2/sync/apps/start") {
        std::string err;
        const Json j = e.apps_start(body, err);
        if (!err.empty()) { error(fd, 409, err); return; }
        json(fd, 200, j);
        return;
    }
    if (r.method == "GET" && r.path == "/api/v2/sync/parties/status") {
        // 3.2.64 : relu toutes les 2 s pendant une synchro : sans la liste des résultats (aucun écran ne la lit), leur nombre
        // seulement, et les 10 dernières erreurs ; ?full=1 : tout.
        const Json all = e.parties_status();
        if (r.param("full") == "1" || !all.is_object()) { json(fd, 200, all); return; }
        Json j = Json::object();
        for (const auto& [k, v] : all.members()) {
            if (k == "results") { j.set("results_count", static_cast<std::int64_t>(v.size())); continue; }
            if (k == "errors" && v.size() > 10) { Json last = Json::array(); for (std::size_t i = v.size() - 10; i < v.size(); ++i) last.push(v[i]); j.set(k, last); continue; }
            j.set(k, v);
        }
        json(fd, 200, j);
        return;
    }
    if (r.method == "POST" && (r.path == "/api/v2/sync/parties/prefs" || r.path == "/api/v2/sync/parties/start")) {
        std::string err;
        const Json j = r.path.back() == 's' ? e.set_parties_prefs(body, err) : e.parties_start(body, err);
        if (!err.empty()) { error(fd, 409, err); return; }
        json(fd, 200, j);
        return;
    }
    if (r.method == "POST" && r.path == "/api/v2/sync/copies/start") {
        std::string err;
        const Json j = e.sync_copies_start(body, err);
        if (!err.empty()) { error(fd, 409, err); return; }
        json(fd, 200, j);
        return;
    }
    if (r.method == "POST" && r.path == "/api/v2/link/pull-game") {  // recevoir ici un jeu de l'autre PS5
        std::string err;
        const Json j = e.pull_peer_game(body, err);
        if (!err.empty()) { error(fd, 409, err); return; }
        json(fd, 200, j);
        return;
    }
    if (r.method == "POST" && r.path == "/api/v2/link/pull-save") {  // {peer, place, bundle, title_id, user_id} : récupérer ici une copie de l'autre PS5
        std::string err;
        const Json j = e.pull_peer_save(body, err);
        if (!err.empty()) { error(fd, 409, err); return; }
        json(fd, 200, j);
        return;
    }
    if (r.method == "POST" && r.path == "/api/v2/saves/delete") {  // {title_id, user_id}
        std::string err;
        const Json j = e.delete_console_save(body, err);
        if (!err.empty()) { error(fd, 409, err); return; }
        json(fd, 200, j);
        return;
    }
    if (r.method == "POST" && r.path == "/api/v2/ignore") {  // {title_id, on, trash}
        std::string err;
        const Json j = e.ignore_title(body, err);
        if (!err.empty()) { error(fd, 409, err); return; }
        json(fd, 200, j);
        return;
    }
    if (r.method == "POST" && r.path == "/api/v2/link/plan-note") { json(fd, 200, e.plan_note(body)); return; }  // une autre PS5 commence / finit un plan
    if (r.method == "GET" && r.path == "/api/v2/plans/dest-key") { Json j = Json::object(); const std::string k = e.dest_key(r.param("place")); std::string who; j.set("key", k); j.set("busy", e.dest_busy(k, who) ? who : std::string()); json(fd, 200, j); return; }  // diagnostic
    if (r.method == "POST" && r.path == "/api/v2/backups/peer-changed") { e.peer_changed(); json(fd, 200, Json::object()); return; }  // l'autre PS5 a changé ses copies
    if (r.method == "POST" && r.path == "/api/v2/backups/compare-all") {
        std::string err;
        const Json j = e.compare_all(body["account"].as_string(), err);
        if (!err.empty()) { error(fd, 409, err); return; }
        json(fd, 200, j);
        return;
    }
    if (r.method == "GET" && r.path == "/api/v2/backups/summary") {  // 3.2.63 : en commun, une lecture lourde à la fois
        images::note_interactive();
        const std::string account = r.param("account");
        const bool exact = r.param("local") != "1";
        const Json j = single_flight(g_summary_flight, account + (exact ? "|x" : "|l"), 45000, [&e, account, exact] { return e.backups_summary(account, exact); });  // sans g_heavy : le résumé a déjà son calcul unique (il n'attend pas en tenant le verrou)
        if (busy_without_data(j)) { std::string err = "une autre lecture lourde est en cours : réessayez dans un moment"; error(fd, 503, err); return; }
        json(fd, 200, j);
        return;
    }
    if (r.method == "GET" && r.path == "/api/v2/trash") {
        std::string err;
        const Json j = e.trash_list(r.param("place"), err);
        if (!err.empty()) { error(fd, 409, err); return; }
        json(fd, 200, j);
        return;
    }
    if (r.method == "POST" && r.path == "/api/v2/trash/delete") {
        std::string err;
        const Json j = e.trash_delete(body, err);
        if (!err.empty()) { error(fd, 409, err); return; }
        json(fd, 200, j);
        return;
    }
    if (r.method == "POST" && r.path == "/api/v2/trash/restore-day") {  // 3.2.63 : {place, day} → tout ce qui est parti ce jour-là
        std::string err;
        const Json j = e.trash_restore_day(body["place"].as_string(), body["day"].as_string(), err);
        if (!err.empty()) { error(fd, 409, err); return; }
        json(fd, 200, j);
        return;
    }
    if (r.method == "POST" && r.path == "/api/v2/trash/restore") {
        std::string err;
        const Json j = e.trash_restore(body, err);
        if (!err.empty()) { error(fd, 409, err); return; }
        json(fd, 200, j);
        return;
    }
    // POST /api/v2/backups/protect|measure|delete {place, bundle, on?, confirm?} : gestion d'une version
    if (r.method == "POST" && r.path.rfind("/api/v2/backups/", 0) == 0) {
        std::string err;
        const Json j = e.version_action(r.path.substr(16), body, err);
        if (!err.empty()) { error(fd, 409, err); return; }
        json(fd, 200, j);
        return;
    }
    if (r.method == "GET" && r.path == "/api/v2/fullbackup") { json(fd, 200, e.full_plan()); return; }
    if (r.method == "GET" && r.path == "/api/v2/fullbackup/archives") { json(fd, 200, e.full_archives()); return; }
    if (r.method == "POST" && r.path == "/api/v2/fullbackup/verify") {  // {place, bundle, cancel?} : relit l'archive en arrière-plan
        std::string err;
        if (!e.full_verify(body["place"].as_string(), body["bundle"].as_string(), body["cancel"].as_bool(), err)) { error(fd, 409, err); return; }
        json(fd, 202, Json::object());
        return;
    }
    // « Restaurer sur une autre PS5 » : {on} ou ?on= → la même demande, faite par elle (voir Engine::full_on_peer).
    if (r.path == "/api/v2/fullbackup/peer-restore") { json(fd, 200, e.full_peer_restore(r.method == "POST" && body["cancel"].as_bool())); return; }
    if (r.method == "POST" && r.path == "/api/v2/fullbackup/match-remote") {
        Json j = Json::object();
        j.set("place", e.full_match_remote(body));
        json(fd, 200, j);
        return;
    }
    {
        const bool get = r.method == "GET" && (r.path == "/api/v2/fullbackup/restore-plan" || r.path == "/api/v2/fullbackup/details" || r.path == "/api/v2/fullbackup/todo") && !r.param("on").empty();
        const bool post = r.method == "POST" && !body["on"].as_string().empty() &&
                          (r.path == "/api/v2/fullbackup/activate" || r.path == "/api/v2/fullbackup/todo/usb" || r.path == "/api/v2/fullbackup/licenses" || (r.path == "/api/v2/tasks" && body["type"].as_string() == "full_restore"));
        if (get || post) {
            Json b = Json::object(), out;  // la demande, sans « on » (chez elle, c'est elle qui fait)
            if (get) { b.set("place", r.param("place")); b.set("bundle", r.param("bundle")); b.set("cat", r.param("cat")); }
            else for (const auto& [k, v] : body.members()) if (k != "on") b.set(k, v);
            const std::string on = get ? r.param("on") : body["on"].as_string();
            std::string err;
            if (!e.full_on_peer(on, r.method, r.path, b, out, err)) { error(fd, 409, err); return; }
            json(fd, post && r.path == "/api/v2/tasks" ? 202 : 200, out);
            return;
        }
    }
    if (r.method == "GET" && r.path == "/api/v2/fullbackup/trophies") {  // B8 : plan à blanc
        std::string err;
        const Json j = e.full_trophies(r.param("place"), r.param("bundle"), r.param("from"), r.param("to"), err);
        if (!err.empty()) { error(fd, 400, err); return; }
        json(fd, 200, j); return;
    }
    if (r.method == "POST" && r.path == "/api/v2/fullbackup/trophies/restore") {
        std::string err;
        const Json j = e.full_trophies_restore(body["place"].as_string(), body["bundle"].as_string(), body["from"].as_string(), body["to"].as_string(), body["sets"], err);
        if (!err.empty()) { error(fd, 409, err); return; }
        json(fd, 200, j); return;
    }
    if (r.method == "POST" && r.path == "/api/v2/fullbackup/trophies/undo") {
        std::string err;
        const Json j = e.full_trophies_undo(body["journal"].as_string(), err);
        if (!err.empty()) { error(fd, 404, err); return; }
        json(fd, 200, j); return;
    }
    if (r.method == "GET" && r.path == "/api/v2/fullbackup/todo") {  // « À faire toi-même » : étapes, état vérifié ici
        std::string err;
        const Json j = e.full_todo(r.param("place"), r.param("bundle"), err);
        if (!err.empty()) { error(fd, 409, err); return; }
        json(fd, 200, j);
        return;
    }
    if (r.method == "POST" && r.path == "/api/v2/fullbackup/todo/usb") {  // {place, bundle, usb} : chaîne de démarrage → clé
        std::string err;
        const Json j = e.full_todo_usb(body["place"].as_string(), body["bundle"].as_string(), body["usb"].as_string(), err);
        if (!err.empty()) { error(fd, 409, err); return; }
        json(fd, 200, j);
        return;
    }
    if (r.method == "POST" && r.path == "/api/v2/fullbackup/licenses") {  // {place, bundle} : licences manquantes ajoutées
        std::string err;
        const Json j = e.full_licenses(body["place"].as_string(), body["bundle"].as_string(), err);
        if (!err.empty()) { error(fd, 409, err); return; }
        json(fd, 200, j);
        return;
    }
    if (r.method == "POST" && r.path == "/api/v2/fullbackup/activate") {  // {place, bundle, name, confirm} : écrit le registre
        if (!body["confirm"].as_bool()) { error(fd, 400, "confirmation requise"); return; }
        std::string err;
        const Json j = e.full_activate(body["place"].as_string(), body["bundle"].as_string(), body["name"].as_string(), err);
        if (!err.empty()) { error(fd, 409, err); return; }
        json(fd, 200, j);
        return;
    }
    if (r.method == "GET" && r.path == "/api/v2/fullbackup/details") {  // ?cat= (avant) ou ?place=&bundle=&cat= (restauration)
        if (r.param("bundle").empty()) { json(fd, 200, e.full_details(r.param("cat"))); return; }
        std::string err;
        const Json j = e.full_restore_details(r.param("place"), r.param("bundle"), r.param("cat"), err);
        if (!err.empty()) { error(fd, 409, err); return; }
        json(fd, 200, j);
        return;
    }
    if (r.method == "GET" && (r.path == "/api/v2/fullbackup/report" || r.path == "/api/v2/fullbackup/restore-plan")) {
        std::string err;
        const Json j = r.path == "/api/v2/fullbackup/report" ? e.full_report(r.param("place"), r.param("bundle"), err)
                                                                                      : e.full_restore_plan(r.param("place"), r.param("bundle"), err);
        if (!err.empty()) { error(fd, 409, err); return; }
        json(fd, 200, j);
        return;
    }
    if (r.method == "POST" && r.path == "/api/v2/tasks") {
        std::string id, err;
        bool ok = false, is_full = false, with_vault = false;
        const std::string type = body["type"].as_string();
        if (type == "backup") ok = e.backup(body["item"].as_string(), parts_of(body["parts"]), body["place"].as_string(), id, err, body["account"].as_string());
        else if (type == "import_switch") ok = e.import_switch(body, id, err);
        else if (type == "export_switch") ok = e.export_switch(body, id, err);
        else if (type == "inspect_save") ok = e.inspect_save(body, id, err);
        else if (type == "restore_save") {
            // Do not rely on a token flag: preexisting paired consoles have
            // ordinary device tokens in one direction of the pairing.
            if (!e.legacy_inbound_save_restore_allowed(local)) err = "native save sync owns save transfers; use Sync before playing";
            else ok = e.restore_save(body["place"].as_string(), body["bundle"].as_string(), body["user_id"].as_string(), body["title_id"].as_string(), body["allow_resign"].as_bool(), id, err, body["check_only"].as_bool(), body["source_user_id"].as_string(), local);
        }
        else if (type == "full_backup") {
            std::vector<std::string> cats;
            for (const auto& c : body["categories"].items()) cats.push_back(c.as_string());
            std::vector<std::string> excl;
            for (const auto& x : body["exclude"].items()) excl.push_back(x.as_string());
            with_vault = body["vault"].as_bool(true) && e.vault_exists();
            ok = e.full_backup(cats, body["place"].as_string(), id, err, excl, with_vault);
            is_full = true;
        }
        else if (type == "full_restore") {
            std::vector<std::string> cats;
            for (const auto& c : body["categories"].items()) cats.push_back(c.as_string());
            const bool restores_saves = std::find(cats.begin(), cats.end(), "saves") != cats.end();
            if (restores_saves && !e.legacy_inbound_save_restore_allowed(local)) err = "native save sync owns save transfers; use Sync before playing";
            else ok = e.full_restore(body["place"].as_string(), body["bundle"].as_string(), cats, id, err, body["profiles"], body["force_newer"], local);
        }
        else if (type == "restore") {
            const auto parts = parts_of(body["parts"]);
            const bool restores_saves = parts.empty() || std::find(parts.begin(), parts.end(), Part::save) != parts.end();
            if (restores_saves && !e.legacy_inbound_save_restore_allowed(local)) err = "native save sync owns save transfers; use Sync before playing";
            else ok = e.restore(body["place"].as_string(), body["bundle"].as_string(), parts, body["target"].as_string(), id, err, body["overwrite"].as_bool(), local);
        }
        else if (images::Op op; images::parse_task_type(type, op)) ok = e.image_task(body, id, err);
        else err = "type inconnu";
        if (!ok) { error(fd, 409, err); return; }
        Json j = Json::object();
        j.set("id", id);
        if (is_full) j.set("vault", with_vault);  // faux : les connexions ne seront pas dans l'archive
        json(fd, 202, j);
        return;
    }
    // /api/v2/tasks/<id>/<action>
    if (r.method == "POST" && r.path == "/api/v2/tasks/clear") {  // « Vider la liste » (terminées, échecs ou annulées)
        int removed = 0, kept = 0;
        if (!e.queue().clear(body["state"].as_string(), removed, kept)) { error(fd, 400, "état inconnu"); return; }
        removed += e.install_jobs_clear(body["state"].as_string());  // installations par étapes terminées
        Json out = Json::object();
        out.set("removed", removed);
        out.set("kept", kept);
        json(fd, 200, out);
        return;
    }
    if (r.method == "POST" && r.path.rfind("/api/v2/tasks/", 0) == 0) {
        std::string rest = r.path.substr(14);
        auto slash = rest.find('/');
        if (slash == std::string::npos) { error(fd, 404, "action manquante"); return; }
        std::string id = rest.substr(0, slash), action = rest.substr(slash + 1);
        if (action == "backup") {  // sauvegarde faite par cette tâche : {place, bundle, title_id, item, title}
            std::string err;
            Json j = e.task_backup(id, err);
            if (!err.empty()) { error(fd, 409, err); return; }
            json(fd, 200, j);
            return;
        }
        if (action == "skip-verify") {  // « Arrêter la vérification » : la copie est gardée, marquée non vérifiée
            std::string rid, title;
            if (!e.queue().running(rid, title) || rid != id) { error(fd, 409, "ce transfert ne vérifie rien en ce moment"); return; }
            images::skip_verification();
            json(fd, 200, Json::object());
            return;
        }
        if (action == "cleanup") {  // « Fichiers » : retirer ce que la copie a créé
            std::string err;
            if (!e.queue().cleanup_files(id, err)) { error(fd, 409, err); return; }
            json(fd, 202, Json::object());
            return;
        }
        if (id.rfind("inst-", 0) == 0 && action == "cancel") {  // une installation par étapes : sa tâche en cours s'arrête, ce qui a été copié est retiré
            std::string err;
            if (!e.install_cancel(id, err)) { error(fd, 409, err); return; }
            json(fd, 200, Json::object());
            return;
        }
        bool ok = action == "pause" ? e.queue().pause(id) : action == "resume" ? e.queue().resume(id, local)
                : action == "cancel" ? e.queue().cancel(id) : action == "remove" ? e.queue().remove(id)
                : action == "first" ? e.queue().first_in_line(id, local) : false;  // « Passer en premier » (gestionnaire des transferts)
        if (!ok) { error(fd, 409, "action impossible dans l'état actuel"); return; }
        json(fd, 200, Json::object());
        return;
    }
    error(fd, 404, "route inconnue");
}

}  // namespace pbc
