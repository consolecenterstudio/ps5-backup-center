#include "backup/backup.hpp"
#include "backup/full.hpp"

#include <ctime>

#include <algorithm>
#include <cerrno>
#include <atomic>
#include <mutex>
#include <chrono>
#include <thread>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include "core/fs.hpp"
#include "core/perms.hpp"
#include "saves/inspect.hpp"
#include "saves/operations.hpp"
#include "core/util.hpp"
#include "core/ours.hpp"
#include "images/images.hpp"

namespace pbc::backup {

namespace {

constexpr std::size_t chunk = 1u << 20;  // 1 Mio

struct FileJob {
    Part part;
    std::string source;   // chemin console
    std::string rel;      // <composant>/<relatif>
    std::uint64_t size = 0;
};

bool wanted(const std::vector<Part>& parts, Part p) {
    return parts.empty() || std::find(parts.begin(), parts.end(), p) != parts.end();
}

// `full` : sauvegarde complète de la PS5 : ni identifiants, ni verrous, ni liens de montage (full::skip_file).
void expand(const Part part, const std::string& src, const std::string& rel, std::vector<FileJob>& out, bool full = false, int depth = 0) {
    fs::Entry e;
    if (depth > 24 || !fs::stat(fs::host(src), e)) return;
    if (!e.dir) { if (!(full && full::skip_file(src))) out.push_back({part, src, rel, e.size}); return; }
    std::vector<fs::Entry> entries;
    if (!fs::list(fs::host(src), entries)) return;
    for (const auto& c : entries) expand(part, fs::join(src, c.name), fs::join(rel, c.name), out, full, depth + 1);
}

// Copie d'un fichier de la console vers un appareil (disque ou réseau), avec SHA-256 au passage.
bool copy_to_store(const std::string& src_host, store::Store& st, const std::string& dst, std::uint64_t expect, std::string& sha,
                   const std::function<void(std::uint64_t)>& tick, const std::atomic<bool>& stop, std::string& err) {
    const int in = ::open(src_host.c_str(), O_RDONLY);
    if (in < 0) { err = msgf("lecture %s", std::string(std::strerror(errno))); return false; }
    std::vector<char> buf(chunk);
    Sha256 h;
    std::uint64_t copied = 0;
    // Fichier commencé avant un arrêt (pause, redémarrage) : on reprend à la suite au lieu de repartir de zéro. Le début
    // vient de l'original (empreinte) ; la fin du morceau gardé est comparée à l'original avant de continuer.
    // Ordre : relire d'abord le début gardé (FTP : une seule transmission à la fois), puis rouvrir l'envoi à la suite.
    std::uint64_t have = 0;
    std::unique_ptr<store::Writer> w;
    std::string mine;
    if (expect != UINT64_MAX) {
        if (auto pr = st.open_partial(dst, err)) {
            for (long n; (n = pr->read(buf.data(), buf.size())) > 0;) { have += static_cast<std::uint64_t>(n); mine.append(buf.data(), static_cast<std::size_t>(n)); if (mine.size() > 65536) mine.erase(0, mine.size() - 65536); }
        }
    }
    // Nuage : rien à relire, la session d'envoi est gardée sur la console avec l'empreinte du début (comparée plus bas).
    store::Kept kept;
    const bool cloud = expect != UINT64_MAX && have == 0 && st.kept(dst, kept) && kept.have > 0 && kept.have < expect;
    if (cloud) have = kept.have;
    if (have > 0 && have < expect) {
        const std::uint64_t k = std::min<std::uint64_t>(have, 65536);
        std::string theirs(static_cast<std::size_t>(k), '\0');
        const bool tail_read = ::pread(in, &theirs[0], static_cast<std::size_t>(k), static_cast<off_t>(have - k)) == static_cast<ssize_t>(k);
        bool same = tail_read && (cloud ? sha256_hex(theirs) == kept.tail_sha : mine.size() == k && mine == theirs);
        std::uint64_t at = 0;
        while (same && at < have) {  // empreinte du début, relu sur l'original (disque de la console : rapide)
            const ssize_t n = ::pread(in, buf.data(), static_cast<std::size_t>(std::min<std::uint64_t>(buf.size(), have - at)), static_cast<off_t>(at));
            if (n <= 0) { same = false; break; }
            h.add(buf.data(), static_cast<std::size_t>(n));
            at += static_cast<std::uint64_t>(n);
        }
        if (same && cloud) { Sha256 c = h, want; same = want.restore(kept.sha_state) && c.hex() == want.hex(); }  // tout le début, pas seulement sa fin
        std::uint64_t got = 0;
        auto rw = same ? st.resume(dst, got, err) : nullptr;
        if (rw && got == have && ::lseek(in, static_cast<off_t>(have), SEEK_SET) == static_cast<off_t>(have)) {
            w = std::move(rw);
            copied = have;
            tick(have);
            log("backup : reprise de %s à %llu Mo", dst.c_str(), static_cast<unsigned long long>(have >> 20));
        } else { if (rw) rw->abort(); h = Sha256(); }
    }
    err.clear();
    if (!w) w = st.create(dst, err);
    if (!w) { ::close(in); return false; }
    w->size_hint(expect);
    bool ok = true;
    for (;;) {
        if (stop.load()) { err = "arrêt demandé"; ok = false; break; }
        const ssize_t n = ::read(in, buf.data(), buf.size());
        if (n < 0) { if (errno == EINTR) continue; err = msgf("lecture %s", std::string(std::strerror(errno))); ok = false; break; }
        if (n == 0) break;
        h.add(buf.data(), static_cast<std::size_t>(n));
        if (!w->write(buf.data(), static_cast<std::size_t>(n))) { err = msgf("écriture sur %s", st.label()); ok = false; break; }
        copied += static_cast<std::uint64_t>(n);
        tick(static_cast<std::uint64_t>(n));
    }
    ::close(in);
    if (ok && expect != UINT64_MAX && copied != expect) { err = "taille modifiée pendant la copie"; ok = false; }
    if (!ok) { if (stop.load()) w->keep(); else w->abort(); return false; }  // arrêt : le début est gardé pour la reprise
    if (!w->commit(err)) return false;
    sha = h.hex();
    return true;
}

// Copie d'un fichier d'un appareil vers la console (restauration), vérifiée par SHA-256.
// Empreinte d'un fichier de la console (vide si illisible).
std::string sha256_file(const std::string& host_path) {
    const int in = ::open(host_path.c_str(), O_RDONLY);
    if (in < 0) return {};
    std::vector<char> buf(chunk);
    Sha256 h;
    ssize_t k;
    while ((k = ::read(in, buf.data(), buf.size())) > 0) h.add(buf.data(), static_cast<std::size_t>(k));
    ::close(in);
    return k < 0 ? std::string() : h.hex();
}

// Un fichier commencé avant un arrêt (« .part » gardé) reprend à la suite : la source est relue à partir de là (FTP, SMB,
// WebDAV, nuage, autre PS5 savent lire à partir d'un décalage) ; l'empreinte finale est comparée au manifeste par l'appelant.
bool copy_from_store(store::Store& st, const std::string& src, const std::string& dst_host, std::uint64_t expect, std::string& sha, std::uint64_t& copied,
                     const std::function<void(std::uint64_t)>& tick, const std::atomic<bool>& stop, std::string& err) {
    if (!fs::mkdirs(std::string(fs::dirname(dst_host)))) { err = msgf("mkdir %s", std::string(std::strerror(fs::last_error()))); return false; }
    const std::string tmp = dst_host + ".part";
    std::vector<char> buf(chunk);
    Sha256 h;
    copied = 0;
    std::uint64_t have = 0;
    {
        struct ::stat ps {};
        if (::stat(tmp.c_str(), &ps) == 0 && ps.st_size > 0 && static_cast<std::uint64_t>(ps.st_size) < expect) have = static_cast<std::uint64_t>(ps.st_size);
    }
    std::unique_ptr<store::Reader> r;
    if (have) {
        const int in = ::open(tmp.c_str(), O_RDONLY);
        std::uint64_t n = 0;
        if (in >= 0) { for (ssize_t k; (k = ::read(in, buf.data(), buf.size())) > 0;) { h.add(buf.data(), static_cast<std::size_t>(k)); n += static_cast<std::uint64_t>(k); } ::close(in); }
        if (n == have) r = st.open_at(src, have, err);
        if (!r) { h = Sha256(); have = 0; err.clear(); }
    }
    if (!r) r = st.open(src, err);
    if (!r) return false;
    const int out = ::open(tmp.c_str(), have ? (O_WRONLY | O_APPEND) : (O_WRONLY | O_CREAT | O_TRUNC), 0666);
    if (out < 0) { err = msgf("écriture %s", std::string(std::strerror(errno))); return false; }
    if (have) { copied = have; tick(have); log("restauration : reprise de %s à %llu Mo", dst_host.c_str(), static_cast<unsigned long long>(have >> 20)); }
    bool ok = true;
    for (;;) {
        if (stop.load()) { err = "arrêt demandé"; ok = false; break; }
        const long n = r->read(buf.data(), buf.size());
        if (n < 0) { err = msgf("lecture sur %s", st.label()); ok = false; break; }
        if (n == 0) break;
        h.add(buf.data(), static_cast<std::size_t>(n));
        std::size_t off = 0;
        while (ok && off < static_cast<std::size_t>(n)) {
            const ssize_t w = ::write(out, buf.data() + off, static_cast<std::size_t>(n) - off);
            if (w < 0) { if (errno == EINTR) continue; err = msgf("écriture %s", std::string(std::strerror(errno))); ok = false; break; }
            off += static_cast<std::size_t>(w);
        }
        copied += static_cast<std::uint64_t>(n);
        tick(static_cast<std::uint64_t>(n));
    }
    if (ok && ::fsync(out) != 0) { err = "fsync"; ok = false; }
    ::close(out);
    if (ok && ::rename(tmp.c_str(), dst_host.c_str()) != 0) { err = msgf("renommage %s", std::string(std::strerror(errno))); ok = false; }
    if (!ok) { if (!stop.load()) ::unlink(tmp.c_str()); return false; }  // arrêt : le début est gardé pour la reprise
    sha = h.hex();
    return true;
}

store::Store& local_store() {
    static std::unique_ptr<store::Store> s = store::local();
    return *s;
}

std::string parts_label(const Request& r) {
    if (r.parts.empty()) return "complet";
    std::string s;
    for (auto p : r.parts) { if (!s.empty()) s += '+'; s += to_string(p); }
    return s;
}

}  // namespace

// ---- Journal ----------------------------------------------------------------

bool Journal::load() {
    lines_.clear();
    std::string text;
    if (!fs::read(path_, text)) return errno == ENOENT;
    std::size_t start = 0;
    while (start < text.size()) {
        std::size_t end = text.find('\n', start);
        if (end == std::string::npos) break;  // dernière ligne incomplète : ignorée
        Json j;
        if (Json::parse(std::string_view(text).substr(start, end - start), j))
            lines_.push_back({j["rel"].as_string(), j["sha"].as_string(), static_cast<std::uint64_t>(j["size"].as_int())});
        start = end + 1;
    }
    return true;
}

bool Journal::done(const std::string& rel, std::uint64_t size, std::string* sha) const {
    for (const auto& l : lines_) if (l.rel == rel && l.size == size) { if (sha) *sha = l.sha; return true; }
    return false;
}

bool Journal::record(const std::string& rel, std::uint64_t size, const std::string& sha) {
    Json j = Json::object();
    j.set("rel", rel);
    j.set("size", size);
    j.set("sha", sha);
    std::string line = j.dump() + "\n";
    if (!fs::mkdirs(std::string(fs::dirname(path_)))) return false;
    int fd = ::open(path_.c_str(), O_WRONLY | O_CREAT | O_APPEND, 0666);
    if (fd < 0) return false;
    bool ok = ::write(fd, line.data(), line.size()) == static_cast<ssize_t>(line.size()) && ::fsync(fd) == 0;
    ::close(fd);
    if (ok) lines_.push_back({rel, sha, size});
    return ok;
}

// ---- Sauvegarde ---------------------------------------------------------------

std::string make_bundle_name(const Request& r) {
    std::string date = iso_time(now_unix()).substr(0, 10);
    return safe_name(r.item.title, 60) + " - " + parts_label(r) + " - " + date + " [" + random_id(4) + "].pbck";
}

std::string platform_bundle(const Item& item, const std::string& date) {
    const bool ps4 = item.kind == Kind::game_ps4;
    const std::string tag = ps4 ? "PS4" : item.platform == "Switch" ? "Switch" : "PS5";
    std::string name = safe_name(item.title, 80);
    return tag + " backup/[" + tag + "] " + name + " (" + item.title_id + ")/saves/" + date;
}

Result run(Request& req, Journal& journal, const ProgressFn& progress, const std::atomic<bool>& stop) {
    std::lock_guard<std::recursive_mutex> operation(saves::operation_mutex());
    Result res;
    if (req.bundle_name.empty()) req.bundle_name = make_bundle_name(req);
    const std::string bundle = fs::join(req.folder, req.bundle_name);
    res.bundle = bundle;
    store::Store& st = req.store ? *req.store : local_store();
    if (!journal.load()) { res.error = "journal illisible"; return res; }

    std::vector<FileJob> jobs;
    Json comps = Json::array();
    for (const auto& c : req.item.components) {
        if (!wanted(req.parts, c.part)) continue;
        Json cj = Json::object();
        cj.set("part", to_string(c.part));
        cj.set("label", c.label);
        cj.set("restore_to", c.restore_to);
        if (c.meta.is_object()) cj.set("meta", c.meta);  // ex. compte d'une sauvegarde PS5 : utilisateur, identifiant, nom
        comps.push(cj);
        for (const auto& s : c.sources) expand(c.part, s.source, fs::join(to_string(c.part), s.relative), jobs, req.item.key == "system:full-backup");
    }
    if (jobs.empty()) { res.error = "aucun fichier à sauvegarder pour ces composants"; return res; }

    Progress pr;
    pr.files_total = static_cast<unsigned>(jobs.size());
    for (const auto& j : jobs) pr.bytes_total += j.size;
    log("backup start item=%s files=%u bytes=%llu bundle=%s", req.item.key.c_str(), pr.files_total,
        static_cast<unsigned long long>(pr.bytes_total), bundle.c_str());

    Json files = Json::array();
    const bool full = req.item.key == "system:full-backup";
    auto dst_of = [&](const FileJob& j, std::string* stored_out) {
        const bool image = req.flat && j.rel.find("/images/") != std::string::npos;
        const std::string stored = !req.flat ? fs::join("data", j.rel) : image ? std::string(fs::basename(j.rel)) : fs::join("_pbc/data", j.rel);
        if (stored_out) *stored_out = stored;
        return fs::join(bundle, stored);
    };
    // B23 (29/11) : vers un appareil réseau, les petits fichiers (< 1 Mio) partent d'abord à trois connexions en parallèle.
    // Sur un NAS, chaque fichier coûte un temps fixe (ouvrir, envoyer, fermer) : des milliers de petites images de thèmes
    // tombaient à 5 Mo/s. Les gros restent un par un, après. Un fichier qui échoue ici est repris normalement plus bas
    // (bougé, illisible…). Le journal et l'avancement sont protégés ; rien ne change dans le manifeste.
    struct Pre { bool done = false, ok = false; std::string sha; };
    std::vector<Pre> pre(jobs.size());
    if (req.open_extra && req.store) {
        std::vector<std::size_t> small;
        for (std::size_t i = 0; i < jobs.size(); ++i) {
            std::string s0;
            if (jobs[i].size < (1u << 20) && !journal.done(jobs[i].rel, jobs[i].size, &s0)) small.push_back(i);
        }
        if (small.size() >= 64) {
            std::mutex jm;
            std::atomic<std::size_t> next{0};
            auto worker = [&] {
                std::string e;
                auto xs = req.open_extra(e);
                if (!xs) return;  // pas de connexion de plus : la boucle d'en dessous fera le reste
                for (;;) {
                    const std::size_t k = next.fetch_add(1);
                    if (k >= small.size() || stop.load()) break;
                    FileJob& j = jobs[small[k]];
                    std::string sha, err;
                    std::uint64_t sent = 0;  // ce que ce fichier a compté, à retirer s'il échoue
                    auto tick = [&](std::uint64_t n) { std::lock_guard<std::mutex> g(jm); sent += n; pr.bytes_done += n; if (progress) progress(pr); };
                    const bool ok = copy_to_store(fs::host(j.source), *xs, dst_of(j, nullptr), j.size, sha, tick, stop, err);
                    std::lock_guard<std::mutex> g(jm);
                    Pre& r = pre[small[k]];
                    r.done = true;
                    r.ok = ok && journal.record(j.rel, j.size, sha);
                    r.sha = sha;
                    if (!ok) pr.bytes_done -= std::min<std::uint64_t>(pr.bytes_done, sent);  // repris plus bas, compté une fois
                }
            };
            std::vector<std::thread> ts;
            for (int w = 0; w < 3; ++w) ts.emplace_back(worker);
            for (auto& t : ts) t.join();
            log("backup parallel small files=%zu done=%zu", small.size(), static_cast<std::size_t>(std::count_if(pre.begin(), pre.end(), [](const Pre& x) { return x.done && x.ok; })));
        }
    }
    for (std::size_t ji = 0; ji < jobs.size(); ++ji) {
        auto& j = jobs[ji];
        // Rangement par plateforme : images de sauvegarde à plat (rangement classique « PS5 backup/… »),
        // tout le reste (icônes, paramètres) dans « _pbc/data/ ».
        const bool image = req.flat && j.rel.find("/images/") != std::string::npos;
        const std::string stored = !req.flat ? fs::join("data", j.rel) : image ? std::string(fs::basename(j.rel)) : fs::join("_pbc/data", j.rel);
        const std::string dst = fs::join(bundle, stored);
        std::string sha;
        pr.current = j.rel;
        fs::Entry existing;
        if (pre[ji].done && pre[ji].ok) {  // B23 : déjà envoyé par une des connexions en parallèle
            sha = pre[ji].sha;
            ++res.files;
        } else if (journal.done(j.rel, j.size, &sha) && st.stat(dst, existing) && existing.size == j.size) {
            ++res.skipped;  // déjà copié avant l'interruption : ni relu ni rehaché
            pr.bytes_done += j.size;
        } else {
            std::string err;
            auto tick = [&](std::uint64_t n) { pr.bytes_done += n; if (progress) progress(pr); };
            const std::uint64_t done0 = pr.bytes_done;  // (b) : l'avancement d'avant ce fichier, si on le reprend
            bool ok = copy_to_store(fs::host(j.source), st, dst, j.size, sha, tick, stop, err);
            // Sauvegarde complète : un fichier qui bouge pendant la copie (journal d'une appli qui tourne) est repris une
            // fois à sa nouvelle taille, puis laissé de côté et nommé au bilan ; l'archive ne tombe pas pour lui.
            const auto moving = [&] { return full && !stop.load() && (err == "taille modifiée pendant la copie" || !fs::exists(fs::host(j.source))); };
            if (!ok && moving()) {
                fs::Entry now;
                if (fs::stat(fs::host(j.source), now) && !now.dir) {
                    pr.bytes_total = pr.bytes_total - j.size + now.size;
                    j.size = now.size;
                    err.clear();
                    ok = copy_to_store(fs::host(j.source), st, dst, j.size, sha, tick, stop, err);
                }
                if (!ok && moving()) {
                    log("backup changed file=%s : laissé de côté", j.rel.c_str());
                    res.changed.push_back(j.source);
                    ++pr.files_done;
                    if (progress) progress(pr);
                    continue;
                }
            }
            // Sauvegarde complète : un fichier que la console refuse de lire (droits d'une appli, 29/11 :
            // /data/ps5upload-play/room.txt) est laissé de côté et nommé au bilan ; l'archive ne tombe pas pour lui.
            // 4/12 : pareil pour les fichiers d'une appli homebrew (journal verrouillé : RPCS3.log.gz) ; un jeu et une partie
            // restent stricts (un fichier de jeu manquant donnerait une copie qui ne démarre pas).
            if (!ok && (full || (j.part == Part::app && req.item.kind == Kind::app)) && !stop.load() && err.rfind("lecture ", 0) == 0 && (errno == EACCES || errno == EPERM || err.find("Permission") != std::string::npos)) {
                log("backup unreadable file=%s : laissé de côté (%s)", j.rel.c_str(), err.c_str());
                res.unreadable.push_back(j.source);
                pr.bytes_done += j.size;
                ++pr.files_done;
                if (progress) progress(pr);
                continue;
            }
            // (b) 4/12 : la liaison avec l'appareil a coupé (« connexion perdue ») : il la rouvre au prochain appel. Le fichier
            // est repris, 3 essais au plus, après 5 s, 15 s puis 45 s ; jamais pendant une partie (on s'arrête là, comme
            // avant). Ce qui est déjà copié n'est pas recopié (journal) ; l'arrêt de la tâche est entendu pendant l'attente.
            static constexpr int kWait[] = {5, 15, 45};
            for (int attempt = 0; !ok && attempt < 3 && !stop.load() && msg_text(err).find("connexion perdue") != std::string::npos; ++attempt) {
                const std::string run = images::running_title_soon();
                if (!run.empty() && run != "?" && !is_ours(run) && run.rfind("NPXS", 0) != 0) {
                    log("backup connexion perdue file=%s : une partie est en cours, pas de nouvel essai", j.rel.c_str());
                    break;
                }
                log("backup connexion perdue file=%s : nouvel essai %d/3 dans %d s", j.rel.c_str(), attempt + 1, kWait[attempt]);
                for (int k = 0; k < kWait[attempt] * 10 && !stop.load(); ++k) std::this_thread::sleep_for(std::chrono::milliseconds(100));
                if (stop.load()) break;
                pr.bytes_done = done0;
                if (progress) progress(pr);
                err.clear();
                sha.clear();
                ok = copy_to_store(fs::host(j.source), st, dst, j.size, sha, tick, stop, err);
                if (ok) log("backup connexion perdue file=%s : repris", j.rel.c_str());
            }
            if (!ok) {
                res.error = j.rel + " : " + err;
                log("backup failed file=%s error=%s", j.rel.c_str(), err.c_str());
                return res;
            }
            if (!journal.record(j.rel, j.size, sha)) { res.error = "journal : écriture impossible"; return res; }
            ++res.files;
        }
        ++pr.files_done;
        res.bytes += j.size;
        if (progress) progress(pr);
        Json fj = Json::object();
        fj.set("part", to_string(j.part));
        fj.set("path", j.rel);
        fj.set("source", j.source);
        fj.set("size", j.size);
        fj.set("sha256", sha);
#if !defined(PBCK_PS5)
        // Mac (essais) : un bilan « incomplet » sans toucher au code de copie — l'empreinte du 1er fichier n'est pas notée.
        if (full && files.size() == 0 && std::getenv("PBC_TEST_FULL_UNVERIFIED")) fj.set("sha256", std::string());
#endif
        fj.set("stored", stored);
        {   // droits d'origine : le SHA-256 ne les garde pas, et un transport (FTP, autre PS5) peut les perdre
            struct ::stat sm {};
            if (::stat(fs::host(j.source).c_str(), &sm) == 0) {
                fj.set("mode", static_cast<std::int64_t>(sm.st_mode & 07777));
                fj.set("mtime", static_cast<std::int64_t>(sm.st_mtime));  // plan de restauration : plus récent ici ou non
            }
        }
        files.push(fj);
    }

    Json m = Json::object();
    m.set("format", "pbck");
    m.set("version", 2);
    m.set("created", iso_time(now_unix()));
    m.set("created_unix", now_unix());
    m.set("disk_id", req.disk_id);
    if (!req.console_id.empty()) {  // la PS5 qui a fait la copie (règle « dernière copie de chaque console »)
        Json c = Json::object();
        c.set("instance", req.console_id);
        c.set("name", req.console_name);
        if (!req.console_firmware.empty()) c.set("firmware", req.console_firmware);
        if (!req.console_link.empty()) c.set("link_id", req.console_link);
        m.set("console", c);
    }
    m.set("item", req.item.to_json());
    m.set("components", comps);
    m.set("files", files);
    m.set("bytes", res.bytes);
    if (!res.changed.empty()) {
        Json ch = Json::array();
        for (const auto& c : res.changed) ch.push(c);
        m.set("changed", std::move(ch));
    }
    if (!res.unreadable.empty()) {
        Json ur = Json::array();
        for (const auto& c : res.unreadable) ur.push(c);
        m.set("unreadable", std::move(ur));
    }
    const std::string meta_dir = req.flat ? fs::join(bundle, "_pbc") : bundle;
    // Lisible à la main tant qu'il est petit ; compact au-delà (sauvegarde complète : des dizaines de milliers de fichiers).
    if (!st.write_small(fs::join(meta_dir, "manifest.json"), m.dump(files.size() <= 2000) + "\n") ||
        !st.write_small(fs::join(meta_dir, "complete"), sha256_hex(m.dump()) + "\n")) {
        res.error = "manifeste : écriture impossible";
        return res;
    }
    if (!req.flat) rebuild_index(st, req.folder);  // par plateforme : pas d'index au milieu des dossiers de l'utilisateur
    res.ok = true;
    log("backup done bundle=%s files=%u skipped=%u bytes=%llu", bundle.c_str(), res.files, res.skipped,
        static_cast<unsigned long long>(res.bytes));
    return res;
}

// ---- Signature bon marché d'un jeu ------------------------------------------------

static std::string files_signature(std::vector<std::pair<std::string, std::uint64_t>> v) {
    if (v.empty()) return {};
    std::sort(v.begin(), v.end());
    Sha256 h;
    for (const auto& [rel, size] : v) { const std::string line = rel + "\t" + std::to_string(size) + "\n"; h.add(line.data(), line.size()); }
    return h.hex();
}

std::string item_signature(const Item& item, const std::vector<Part>& parts) {
    std::vector<FileJob> jobs;
    for (const auto& c : item.components) {
        if (c.part == Part::save || !wanted(parts, c.part)) continue;
        for (const auto& src : c.sources) expand(c.part, src.source, fs::join(to_string(c.part), src.relative), jobs, item.key == "system:full-backup");
    }
    std::vector<std::pair<std::string, std::uint64_t>> v;
    for (const auto& j : jobs) v.emplace_back(j.rel, j.size);
    return files_signature(std::move(v));
}

std::string manifest_signature(const Json& m) {
    std::vector<std::pair<std::string, std::uint64_t>> v;
    for (const auto& f : m["files"].items())
        if (f["part"].as_string() != "save") v.emplace_back(f["path"].as_string(), static_cast<std::uint64_t>(f["size"].as_int()));
    return files_signature(std::move(v));
}

// ---- Index du disque -----------------------------------------------------------

bool rebuild_index(const std::string& folder) { return rebuild_index(local_store(), folder); }

bool rebuild_index(store::Store& st, const std::string& folder) {
    std::vector<fs::Entry> entries;
    Json idx = Json::object();
    idx.set("format", "pbck-index");
    idx.set("version", 5);  // v4 : empreinte du contenu de chaque compte (« raw ») ; v5 : signature du jeu (« game_sig »)
    idx.set("updated", iso_time(now_unix()));
    Json list = Json::array();
    if (st.list(folder, entries)) {
        for (const auto& e : entries) {
            if (!e.dir || e.name.size() < 5 || e.name.substr(e.name.size() - 5) != ".pbck") continue;
            const std::string b = fs::join(folder, e.name);
            std::string text;
            Json m;
            if (!st.read_small(fs::join(b, "manifest.json"), text) || !Json::parse(text, m)) continue;
            Json entry = Json::object();
            entry.set("bundle", e.name);
            entry.set("title", m["item"]["title"].as_string());
            entry.set("key", m["item"]["key"].as_string());
            entry.set("kind", m["item"]["kind"].as_string());
            entry.set("created", m["created"].as_string());
            entry.set("created_unix", m["created_unix"].as_int());
            entry.set("title_id", m["item"]["title_id"].as_string());
            if (const std::string gs = manifest_signature(m); !gs.empty()) entry.set("game_sig", gs);  // tâches : « déjà à jour »
            if (m["console"].is_object()) entry.set("console", m["console"]);  // faite par quelle PS5
            // Comptes des sauvegardes PS5/PS4 contenues (vue « Sauvegardes par compte »).
            Json accounts = Json::array();
            for (const auto& c : m["components"].items()) {
                const Json& meta = c["meta"];
                if (!meta.is_object() || meta["user_id"].as_string().empty()) continue;
                Json a = Json::object();
                a.set("format", meta["format"]);
                a.set("user_id", meta["user_id"]);
                a.set("account_id", meta["account_id"]);
                a.set("account_name", meta["account_name"]);
                a.set("save_mtime", meta["mtime"]);  // heure de la sauvegarde du jeu (pas de la copie)
                if (meta["progress"].is_object()) a.set("progress", meta["progress"]);  // avancée au moment de la copie
                // Empreinte du contenu (SHA-256 des fichiers notés au manifeste) : deux copies identiques se
                // reconnaissent sans rien lire ni télécharger.
                const std::string raw = saves::manifest_raw_signature(m, m["item"]["title_id"].as_string(), meta["user_id"].as_string());
                if (!raw.empty()) a.set("raw", raw);
                accounts.push(a);
            }
            entry.set("accounts", accounts);
            entry.set("bytes", m["bytes"].as_int());
            fs::Entry done;
            entry.set("complete", st.stat(fs::join(b, "complete"), done));
            Json parts = Json::array();
            for (const auto& c : m["components"].items()) parts.push(c["part"].as_string());
            entry.set("parts", parts);
            list.push(entry);
        }
    }
    idx.set("backups", list);
    return st.write_small(fs::join(folder, "index.json"), idx.dump(true) + "\n");
}

Json read_index(const std::string& folder, bool rebuild_if_needed) { return read_index(local_store(), folder, rebuild_if_needed); }

Json read_index(store::Store& st, const std::string& folder, bool rebuild_if_needed) {
    std::string text;
    Json idx;
    // Index d'une version plus ancienne : reconstruit depuis les manifestes (rien n'est perdu).
    if (st.read_small(fs::join(folder, "index.json"), text) && Json::parse(text, idx) && idx["backups"].is_array() && idx["version"].as_int() >= 4) return idx;  // v4 suffit ; v5 ajoute « game_sig » (index refaits)
    if (rebuild_if_needed && rebuild_index(st, folder) && st.read_small(fs::join(folder, "index.json"), text) && Json::parse(text, idx)) return idx;
    return Json::object();
}

// ---- Rangement par plateforme : lecture ------------------------------------------

Json scan_platform(store::Store& st, const std::string& root) {
    Json idx = Json::object(), list = Json::array();
    idx.set("format", "pbck-index");
    idx.set("version", 2);
    idx.set("layout", "platform");
    std::vector<fs::Entry> platforms;
    if (st.list(root, platforms)) {
        for (const auto& pf : platforms) {
            if (!pf.dir || pf.name.size() < 8 || pf.name.compare(pf.name.size() - 7, 7, " backup") != 0) continue;
            const std::string pdir = fs::join(root, pf.name);
            std::vector<fs::Entry> games;
            if (!st.list(pdir, games)) continue;
            for (const auto& g : games) {
                // « [PS5] Nom (PPSA01234) », aussi avec des ajouts (« (2025) (PPSA17599) (US) v1.400 »), ou un
                // dossier sans crochets qui contient « saves » (« Split Fiction ») : plateforme tirée du dossier parent.
                if (!g.dir || g.name.empty() || g.name[0] == '_' || g.name[0] == '.') continue;
                std::string platform = pf.name.substr(0, pf.name.size() - 7), title = g.name, tid;
                if (g.name[0] == '[') {
                    const auto close = g.name.find("] ");
                    if (close == std::string::npos) continue;
                    platform = g.name.substr(1, close - 1);
                    title = g.name.substr(close + 2);
                }
                for (std::size_t i = 0; i + 9 <= g.name.size(); ++i) {  // PPSA01234 / CUSA01234 n'importe où
                    const std::string c = g.name.substr(i, 4);
                    if ((c == "PPSA" || c == "CUSA") && std::all_of(g.name.begin() + static_cast<long>(i) + 4, g.name.begin() + static_cast<long>(i) + 9, ::isdigit)) { tid = g.name.substr(i, 9); break; }
                }
                if (const auto cut = title.find(" ("); cut != std::string::npos && cut > 0) title = title.substr(0, cut);
                if (title.empty()) title = tid.empty() ? g.name : tid;
                const std::string sdir = fs::join(fs::join(pdir, g.name), "saves");
                std::vector<fs::Entry> dates;
                if (!st.list(sdir, dates)) continue;
                std::string last_date;  // la plus récente : on lit l'heure exacte de ses fichiers (comparaison avec la console)
                for (const auto& d : dates) if (d.dir && d.name.size() >= 10 && d.name > last_date) last_date = d.name;
                for (const auto& d : dates) {
                    if (!d.dir || d.name.size() < 10) continue;
                    const std::string b = fs::join(sdir, d.name);
                    Json entry = Json::object();
                    entry.set("bundle", b.substr(root == "/" ? 1 : root.size() + 1));  // relatif à la racine
                    entry.set("title", title);
                    entry.set("title_id", tid);
                    entry.set("kind", platform == "PS4" ? "game_ps4" : platform == "Switch" ? "rom" : "game_ps5");
                    entry.set("platform", platform);
                    // Date du dossier « AAAA-MM-JJ » (midi UTC), précisée par notre manifeste s'il existe.
                    std::tm tm{};
                    tm.tm_year = std::atoi(d.name.substr(0, 4).c_str()) - 1900;
                    tm.tm_mon = std::atoi(d.name.substr(5, 2).c_str()) - 1;
                    tm.tm_mday = std::atoi(d.name.substr(8, 2).c_str());
                    tm.tm_hour = 12;
                    std::int64_t when = static_cast<std::int64_t>(timegm(&tm));
                    std::string text;
                    Json m;
                    Json accounts = Json::array(), parts = Json::array();
                    parts.push("save");
                    const bool ours = st.read_small(fs::join(fs::join(b, "_pbc"), "manifest.json"), text) && Json::parse(text, m);
                    if (ours) {
                        when = m["created_unix"].as_int(when);
                        entry.set("key", m["item"]["key"].as_string());
                        entry.set("bytes", m["bytes"].as_int());
                        for (const auto& c : m["components"].items()) {
                            const Json& meta = c["meta"];
                            if (!meta.is_object() || meta["user_id"].as_string().empty()) continue;
                            Json a = Json::object();
                            a.set("format", meta["format"]);
                            a.set("user_id", meta["user_id"]);
                            a.set("account_id", meta["account_id"]);
                            a.set("account_name", meta["account_name"]);
                            a.set("save_mtime", meta["mtime"]);
                            if (meta["progress"].is_object()) a.set("progress", meta["progress"]);
                            accounts.push(a);
                        }
                    }
                    if (!ours && d.name == last_date) {  // heure exacte = fichier le plus récent du dossier
                        std::vector<fs::Entry> files;
                        std::int64_t newest = 0;
                        std::uint64_t total = 0;
                        if (st.list(b, files)) for (const auto& f : files) if (!f.dir) { newest = std::max(newest, f.mtime); total += f.size; }
                        if (newest > 0) when = newest;
                        if (total) entry.set("bytes", total);
                    }
                    entry.set("legacy", !ours);  // fait hors de l'app (script de l'utilisateur) : images seules
                    entry.set("created", iso_time(when));
                    entry.set("created_unix", when);
                    entry.set("accounts", accounts);
                    entry.set("parts", parts);
                    entry.set("complete", true);
                    list.push(entry);
                }
            }
        }
    }
    idx.set("backups", list);
    return idx;
}

// ---- Restauration ---------------------------------------------------------------

// Copie locale simple (mise de côté de l'état actuel avant une restauration guidée).
static bool keep_copy(const std::string& src, const std::string& dst) {
    const int in = ::open(src.c_str(), O_RDONLY);
    if (in < 0) return false;
    const std::string tmp = dst + ".part";
    const int out = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (out < 0) { ::close(in); return false; }
    char buf[1 << 16];
    bool ok = true;
    for (;;) {
        const ssize_t n = ::read(in, buf, sizeof buf);
        if (n == 0) break;
        if (n < 0 || ::write(out, buf, static_cast<size_t>(n)) != n) { ok = false; break; }
    }
    ::close(in);
    ok = ::fsync(out) == 0 && ok;
    ::close(out);
    if (!ok || ::rename(tmp.c_str(), dst.c_str()) != 0) { ::unlink(tmp.c_str()); return false; }
    return true;
}

Result restore(const RestoreRequest& req, const ProgressFn& progress, const std::atomic<bool>& stop) {
    std::lock_guard<std::recursive_mutex> operation(saves::operation_mutex());
    Result res;
    res.bundle = req.bundle;
    store::Store& st = req.store ? *req.store : local_store();
    std::string text;
    Json m;
    fs::Entry done;
    // Manifeste à la racine du .pbck, ou dans « _pbc/ » pour une sauvegarde rangée par plateforme.
    std::string meta_dir = req.bundle;
    if (!st.stat(fs::join(meta_dir, "complete"), done)) meta_dir = fs::join(req.bundle, "_pbc");
    if (!st.stat(fs::join(meta_dir, "complete"), done)) { res.error = "sauvegarde incomplète"; return res; }
    if (!st.read_small(fs::join(meta_dir, "manifest.json"), text) || !Json::parse(text, m)) { res.error = "manifeste illisible"; return res; }
    // Une sauvegarde complète de la PS5 ne se remet jamais fichier par fichier à son emplacement d'origine (fichiers
    // système, comptes, bases) : seulement dans un dossier choisi, pour consultation, en attendant l'assistant guidé.
    const bool full_backup = m["item"]["key"].as_string() == "system:full-backup";
    const bool assistant = full_backup && req.target.empty() && !req.categories.empty();
    if (full_backup && req.target.empty() && !assistant) {
        res.error = "sauvegarde complète de la PS5 : elle se remet par l'assistant de restauration guidée, pas fichier par fichier";
        return res;
    }
    // Assistant : les fichiers des catégories choisies et remettables, dans l'ordre sûr.
    std::vector<Json> picked;
    {
        static const char* order[] = {"settings", "accounts", "saves", "homebrew", "games", "images", "captures", "system"};
        for (const char* id : order) {
            if (assistant && (std::find(req.categories.begin(), req.categories.end(), id) == req.categories.end() || !full::restorable(id, req.same_console))) continue;
            if (assistant && std::string(id) == "saves") continue;  // importées une à une (saves::restore_save), voir Engine::full_restore
            for (const auto& f : m["files"].items()) {
                Part p;
                if (!parse_part(f["part"].as_string(), p) || !wanted(req.parts, p)) continue;
                if (assistant ? full::category_of(f["path"].as_string()) != id : std::string(id) != "settings") continue;  // hors assistant : une seule passe
                if (assistant && full::restore_rule(f) != 0) continue;  // liens de montage, réglages Backup Center, clé USB
                picked.push_back(f);
            }
        }
    }
    if (assistant && picked.empty()) { res.error = "rien à remettre dans les catégories choisies"; return res; }

    Progress pr;
    for (const auto& f : picked) { ++pr.files_total; pr.bytes_total += static_cast<std::uint64_t>(f["size"].as_int()); }
    for (const auto& f : picked) {
        Part p;
        parse_part(f["part"].as_string(), p);
        const std::string rel = f["path"].as_string();  // <composant>/<relatif>
        // Destination : dossier neuf demandé, sinon l'emplacement d'origine du fichier.
        std::string dst;
        if (!req.target.empty()) dst = fs::join(req.target, rel);
        else dst = f["source"].as_string();
        if (rel.find("..") != std::string::npos || dst.empty()) { res.error = msgf("chemin refusé : %s", rel); return res; }
        const std::uint64_t fsize = static_cast<std::uint64_t>(f["size"].as_int());
        pr.current = rel;
        {   // déjà restauré à l'identique (reprise après un arrêt) : sauté, rien n'est relu sur l'appareil
            struct ::stat ds {};
            if (::stat(fs::host(dst).c_str(), &ds) == 0 && static_cast<std::uint64_t>(ds.st_size) == fsize && sha256_file(fs::host(dst)) == f["sha256"].as_string()) {
                pr.bytes_done += fsize;
                ++pr.files_done;
                ++res.files;
                res.bytes += fsize;
                if (progress) progress(pr);
                continue;
            }
        }
        if (assistant) {  // plus récent sur la console : gardé ; sinon l'état actuel est mis de côté avant d'écrire
            struct ::stat cs {};
            if (::stat(fs::host(dst).c_str(), &cs) == 0) {
                const std::string fcat = full::category_of(f["path"].as_string());
                const bool force = std::find(req.force_newer.begin(), req.force_newer.end(), fcat) != req.force_newer.end();
                if (!force && f.has("mtime") && static_cast<std::int64_t>(cs.st_mtime) > f["mtime"].as_int()) {
                    pr.bytes_done += fsize;
                    ++pr.files_done;
                    ++res.skipped;
                    if (progress) progress(pr);
                    continue;
                }
                if (!req.safety_dir.empty()) {
                    const std::string keep = fs::host(fs::join(req.safety_dir, rel));
                    if (!fs::exists(keep)) {
                        fs::mkdirs(std::string(fs::dirname(keep)));
                        if (!keep_copy(fs::host(dst), keep)) { res.error = msgf("impossible de mettre de côté l'état actuel : %s", rel); return res; }
                    }
                }
                ::unlink(fs::host(dst).c_str());
            }
            fs::mkdirs(std::string(fs::dirname(fs::host(dst))));
        } else if (!req.overwrite && fs::exists(fs::host(dst))) { res.error = msgf("existe déjà : %s", dst); return res; }
        std::string sha, err;
        std::uint64_t copied = 0;
        auto tick = [&](std::uint64_t n) { pr.bytes_done += n; if (progress) progress(pr); };
        const std::string stored = f["stored"].as_string().empty() ? fs::join("data", rel) : f["stored"].as_string();
        const std::uint64_t before = pr.bytes_done;
        if (!copy_from_store(st, fs::join(req.bundle, stored), fs::host(dst), fsize, sha, copied, tick, stop, err)) {
            res.error = rel + " : " + err;
            return res;
        }
        if (sha != f["sha256"].as_string() && !stop.load()) {  // reprise sur un début qui n'allait pas : refait une fois depuis zéro
            ::unlink(fs::host(dst).c_str());
            pr.bytes_done = before;
            if (!copy_from_store(st, fs::join(req.bundle, stored), fs::host(dst), fsize, sha, copied, tick, stop, err)) { res.error = rel + " : " + err; return res; }
        }
        if (copied != static_cast<std::uint64_t>(f["size"].as_int())) { res.error = msgf("taille différente : %s", rel); return res; }
        if (sha != f["sha256"].as_string()) { res.error = msgf("empreinte différente : %s", rel); return res; }
        {   // Droits : ceux d'origine (manifeste), sinon la règle des paquets (exécutables et modules), puis relecture.
            unsigned want = 0;
            if (f.has("mode")) want = static_cast<unsigned>(f["mode"].as_int()) & 07777;
            else if (p == Part::app && perms::executable_name(rel)) want = 0777;
            if (want) {
                const std::string h = fs::host(dst);
                struct ::stat st {};
                if (::chmod(h.c_str(), static_cast<mode_t>(want)) != 0 || ::stat(h.c_str(), &st) != 0 || ((want & 0111) && (st.st_mode & 0111) != (want & 0111))) {
                    res.error = msgf("copie vérifiée, mais droits impossibles à appliquer : %s", rel);
                    return res;
                }
            }
        }
        ++pr.files_done;
        ++res.files;
        res.bytes += copied;
        if (progress) progress(pr);
    }
    res.ok = true;
    log("restore done bundle=%s files=%u bytes=%llu target=%s", req.bundle.c_str(), res.files,
        static_cast<unsigned long long>(res.bytes), req.target.empty() ? "origine" : req.target.c_str());
    return res;
}

}  // namespace pbc::backup
