// Où l'on écrit un backup : disque de la console (interne, USB) ou appareil réseau (FTP pour
// commencer ; SMB, WebDAV, cloud ensuite). Le moteur de sauvegarde ne connaît que cette interface.
// Les chemins sont ceux de l'appareil : chemin console pour le disque local, chemin distant sinon.
#pragma once
#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "core/fs.hpp"
#include "store/kept.hpp"

namespace pbc::store {

// Écriture d'un fichier : dans <chemin>.part, rendu visible seulement par commit().
struct Writer {
    virtual ~Writer() = default;
    virtual bool write(const char* p, std::size_t n) = 0;
    virtual bool commit(std::string& err) = 0;
    virtual void abort() = 0;
    // Taille finale annoncée avant d'écrire (OneDrive l'exige pour un gros fichier) ; sans effet ailleurs.
    virtual void size_hint(std::uint64_t) {}
    // Arrêt en cours de fichier : garder ce qui est déjà écrit pour reprendre plus tard (vrai si gardé ; sinon abandon).
    virtual bool keep() { abort(); return false; }
};

struct Reader {
    virtual ~Reader() = default;
    virtual long read(char* p, std::size_t n) = 0;  // 0 : fin ; <0 : erreur
};

class Store {
public:
    virtual ~Store() = default;
    virtual std::string label() const = 0;
    virtual bool mkdirs(const std::string& dir) = 0;
    virtual std::unique_ptr<Writer> create(const std::string& path, std::string& err) = 0;
    virtual std::unique_ptr<Reader> open(const std::string& path, std::string& err) = 0;
    // Lecture à partir d'un décalage (fin d'une archive, reprise) ; par défaut : lecture et saut.
    virtual std::unique_ptr<Reader> open_at(const std::string& path, std::uint64_t offset, std::string& err) {
        auto r = open(path, err);
        char buf[65536];
        while (r && offset) { const long n = r->read(buf, offset < sizeof buf ? static_cast<std::size_t>(offset) : sizeof buf); if (n <= 0) return nullptr; offset -= static_cast<std::uint64_t>(n); }
        return r;
    }
    // 64 Mio : le manifeste d'une sauvegarde complète (≈ 30 000 fichiers) dépasse 16 Mio.
    virtual bool read_small(const std::string& path, std::string& out, std::uint64_t limit = 64u << 20) = 0;
    // A bounded snapshot of one regular file; implementations must reject links and special files on the opened handle.
    virtual bool read_regular_small(const std::string&, std::string& out, std::uint64_t, const std::atomic<bool>&) { out.clear(); return false; }
    virtual bool write_small(const std::string& path, std::string_view data) = 0;  // atomique
    virtual bool stat(const std::string& path, fs::Entry& out) = 0;
    virtual bool list(const std::string& dir, std::vector<fs::Entry>& out) = 0;
    // Raison précise du dernier list() raté, quand l'appareil la connaît (ex. FTP : canal de données bloqué) ; vide sinon.
    virtual std::string list_error() const { return {}; }
    virtual bool space(const std::string& path, fs::Space& out) = 0;   // faux si l'appareil ne le dit pas
    virtual bool remove(const std::string& path) = 0;
    // Renommer / déplacer sur le même appareil (sans copie). Faux si l'appareil ne sait pas le faire.
    virtual bool rename(const std::string&, const std::string&) { return false; }
    // Native sync requires all three primitives. Other protocols remain unsupported.
    virtual bool native_coordination() const { return false; }
    virtual bool create_exclusive(const std::string&, std::string_view, std::string& err) { err = "exclusive creation unavailable"; return false; }
    virtual bool publish_immutable(const std::string&, std::string_view, const std::string&, std::string& err) { err = "immutable publication unavailable"; return false; }
    // Reprendre un fichier commencé et gardé (Writer::keep) : écrit à la suite, `have` = octets déjà là. nullptr : rien à reprendre.
    virtual std::unique_ptr<Writer> resume(const std::string&, std::uint64_t& have, std::string&) { have = 0; return nullptr; }
    // Lire le début déjà gardé d'un fichier commencé (pour l'empreinte de la copie reprise).
    virtual std::unique_ptr<Reader> open_partial(const std::string&, std::string& err) { err = "pas de reprise ici"; return nullptr; }
    // Envoi arrêté gardé chez le service (nuage : session d'envoi) : taille acceptée, état de l'empreinte de ce début
    // et empreinte de sa fin, sans rien relire depuis l'appareil. Faux s'il n'y a rien de gardé.
    virtual bool kept(const std::string&, Kept&) { return false; }
    // Envoi arrêté abandonné (annulation) : le .part est retiré, la session d'envoi refermée chez le service.
    virtual void drop_partial(const std::string& path) { remove(path + ".part"); }
    // Partager ma copie : lien du service (« toute personne qui a le lien », en lecture) vers ce fichier ou dossier ;
    // off : retirer ce lien. Faux si le service ne sait pas le faire ici.
    virtual bool share_link(const std::string&, bool, std::string&, std::string& err) { err = "pas de lien de partage pour cet appareil"; return false; }
};

// Disque de la console : chemins console (fs::host appliqué en interne).
std::unique_ptr<Store> local();

}  // namespace pbc::store
