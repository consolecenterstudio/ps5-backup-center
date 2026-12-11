// Le démon : seule source de vérité. Inventaire mis en cache sur disque (affichage
// immédiat au démarrage), scan en arrière-plan, file de tâches, réglages.
#pragma once
#include "core/async_write.hpp"
#include "core/bounded.hpp"
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <map>
#include <chrono>
#include <condition_variable>
#include <set>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "core/json.hpp"
#include "model/model.hpp"
#include "scan/emulators.hpp"
#include "scan/recognizers/title_dir.hpp"
#include "scan/scanner.hpp"
#include "tasks/tasks.hpp"
#include "covers/fetch.hpp"
#include "plans/plans.hpp"
#include "saves/progress.hpp"
#include "accounts/identities.hpp"
#include "link/link.hpp"
#include "bt/bt.hpp"
#include "store/remotes.hpp"
#include "update/updater.hpp"
#include "play/play.hpp"
#include "native_sync/controller.hpp"

namespace pbc {

// Verrou principal du moteur, surveillé : une prise de plus de 250 ms est notée (fichier:ligne, durée) et visible dans
// /status (« slow_locks »). Diagnostic des lenteurs ; ne coûte qu'une lecture d'horloge.
void note_slow_lock(const char* file, int line, std::int64_t ms);
Json slow_locks_json();
Json qr_code(const std::string& text);  // une ligne par rangée, « 1 » = case noire ; vide au-delà de 400 caractères
class MuGuard {
public:
    MuGuard(std::mutex& m, const char* file, int line) : m_(m), file_(file), line_(line) { m_.lock(); t0_ = now(); }
    ~MuGuard() { const std::int64_t ms = now() - t0_; m_.unlock(); if (ms > 250) note_slow_lock(file_, line_, ms); }
    MuGuard(const MuGuard&) = delete;
    MuGuard& operator=(const MuGuard&) = delete;
private:
    static std::int64_t now() { return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
    std::mutex& m_;
    const char* file_;
    int line_;
    std::int64_t t0_ = 0;
};

#if defined(PBC_VERSION)
inline constexpr const char* engine_version = PBC_VERSION;
#else
inline constexpr const char* engine_version = "2.0.0";
#endif

// C39b (En jeu) : lectures courtes, à appeler dans un fil à part borné (health.cpp, body.cpp).
int sensors_cpu_temp();  // la chaleur du processeur seule (jamais celle du SoC), 0 : inconnue
int body_fan_pct();      // la vitesse du ventilateur en %, -1 : non lue

struct Settings {
    std::string default_place = "auto";   // « auto » : premier USB, sinon interne
    std::string send_place;               // « Envoyer vers… » (Bibliothèque) : endroit proposé en premier ; vide : demander
    bool ask_where = true;                // demander où ranger à chaque action (le défaut en premier) ; sinon toujours le défaut
    bool transfers_expert = false;       // B13 : Transferts en mode expert (sinon le mode simple : Copier / Déplacer)
    std::string custom_folder;            // vide : « PBC Backup » à la racine du disque
    std::string update_source;            // adresse du manifeste de mises à jour (http://…)
    std::string update_channel = "stable";  // « stable » (recommandé) ou « beta » : les bêtas ne sont jamais des Releases GitHub
    bool update_auto_install = false;     // installer seul ce qui est trouvé, puis relancer le moteur — jamais pendant une partie
    bool update_auto_check = true;        // rechercher seul : démarrage du moteur, ouverture de l'appli (télé, web), Paramètres, toutes les heures
    // PS5 Center › Paramètres (lot 77) : réglages propres à PS5 Center (télé et web). Les communs (langue, thème, sons,
    // mises à jour automatiques) sont ceux de Backup Center ci-dessus et ci-dessous.
    std::string center_start_tab = "consoles";  // onglet à l'ouverture : « consoles » ou « games »
    bool center_show_offline = true;      // consoles éteintes affichées (grisées) ; non : masquées
    bool center_covers = true;            // jaquettes dans les listes de jeux
    bool center_compact = false;          // listes compactes (lignes plus basses)
    bool center_games_list = false;       // onglet Jeux : en liste (sinon grille de jaquettes)
    int center_refresh = 15;              // relecture des consoles : 15 ou 60 secondes
    bool center_task_toast = true;        // message à la fin d'une tâche
    int center_showcase = 3;              // 0.3 : vitrine de la télé après 3 ou 10 min sans touche, 0 : jamais
    bool suite_suggest_off = false;       // C24 : ne plus proposer l'autre appli (Backup Center / PS5 Center), les deux applis
    int center_play_q = 720;              // C29c : qualité du jeu dans la page (1080, 720, 540) ; 720 comme avant
    bool center_ingame_alerts = false;    // C39b : alertes en jeu (bandeaux), coupées par défaut
    int center_ingame_heat = 85;          // C39b : chaleur du processeur qui déclenche une alerte : 0 (jamais), 80, 85 ou 90 °C
    bool center_ingame_fan = true;        // C39b : alerte si le seuil des ventilateurs de PS5 Center s'arrête
    int center_ingame_minutes = 0;        // C39b : une alerte toutes les N minutes de partie : 0 (jamais), 60, 90, 120 ou 180
    bool covers_online = true;            // jaquettes manquantes des ROM depuis libretro-thumbnails
    std::string tv_seen_version;          // « Quoi de neuf » déjà montré sur la télé pour cette version
    std::string theme = "nuit";           // thème de l'interface (télé et web) : nuit, oled, playstation, aurore…
    bool sound_ui = true;                 // sons de l'interface sur la télé (déplacement, valider, retour, messages)
    bool music = false;                   // musique d'ambiance dans l'app télé
    int volume = 70;                      // volume des sons de la télé, 0 à 100
    std::string language = "auto";        // langue de l'interface (télé et web) : « auto » ou un code (en, de, pt-BR…)
    std::string system_language;          // langue de la console, signalée par l'app télé (le web la suit en « auto »)
    std::vector<std::string> ignored;     // jeux ignorés (numéros) : ni sauvegardés, ni listés dans Sauvegardes et Backups
    std::vector<std::string> my_accounts; // anciens identifiants de compte qui sont aussi « moi » (ex. avant un formatage)
    std::map<std::string, std::string> account_names;  // nom donné par l'utilisateur à un identifiant (ex. « ancien compte »)
    // Liaison par Internet (« PS5 à distance ») : désactivée par défaut ; port TCP ; adresse publique ou nom (invitations).
    bool wan_enabled = false;
    int wan_port = 52373;
    std::string wan_public_host;
    bool wan_upnp = true;                 // C29a : ouvrir le port de la liaison sur la box (UPnP / NAT-PMP)
    // Paramètres › Réseau (16/11) : BitTorrent (téléchargements, synchro — pas encore dans le moteur : réglages gardés
    // pour son arrivée) et l'endroit où ranger les téléchargements (n'importe quel endroit connu ; vide : interne).
    std::string bt_proto = "both";        // « both », « tcp » ou « udp » (uTP)
    int bt_port_from = 6891, bt_port_to = 6899;  // un port ou une plage : le premier libre est pris
    bool bt_incoming = false;             // ancien réglage (jamais appliqué) : remplacé par bt_accept_in en 3.1.40
    bool bt_accept_in = true;             // accepter les connexions entrantes (non : sortant seulement)
    bool bt_upnp = false;                 // ouvrir le port sur la box (UPnP / NAT-PMP)
    bool bt_dht = true;                   // trouver des sources sur Internet (liens magnet) ; jamais pour nos sauvegardes
    int bt_rate_max = 0;                  // Ko/s, 0 : illimité
    int bt_rate_game = 2048;              // Ko/s pendant une partie, 0 : illimité
    int bt_upload_max = 1024;             // Ko/s d'envoi, 0 : illimité
    int bt_active = 3;                    // téléchargements actifs en même temps (les autres attendent leur tour)
    int bt_connections = 200;             // connexions au plus
    // Options BitTorrent (3.1.35) : arrêter de partager un torrent terminé après un ratio (×100) ou une durée (heures) ;
    // 0 : jamais. Les liens créés ici ne s'arrêtent pas seuls. Réserver l'espace au départ ; refuser un torrent trop gros
    // pour le disque ; la nuit (de bt_night_from à bt_night_to heures), téléchargements sans limite.
    int bt_seed_ratio = 0;
    int bt_seed_hours = 0;
    bool bt_prealloc = false;
    bool bt_space_check = true;
    bool bt_night = false;
    int bt_night_from = 1, bt_night_to = 7;
    // À la fin d'un téléchargement (3.1.36) : le copier vers un endroit (NAS, nuage, USB… ; vide : non) dans son dossier
    // « Téléchargements », et / ou déplacer ses fichiers vers un autre disque de cette console (il reste partagé).
    std::string bt_done_copy, bt_done_move;
    std::string bt_watch;  // dossier surveillé : disque de la console (id) ; son dossier « Torrents à ajouter »
    // Réseau BitTorrent (3.1.39) : chiffrement « prefer » | « force » | « off » ; adresses refusées (200 au plus).
    std::string bt_encrypt = "prefer";
    std::vector<std::string> bt_blocklist;
    std::string dl_place;                 // identifiant de l'endroit des téléchargements (vide : interne)
    std::string pkg_mount = "auto";      // .pkg Kraken : « auto » (Kraken Mount s'il tourne, sinon le nôtre), « theirs », « ours »
    std::string img_mount = "auto";      // images et dossiers : « auto » (ShadowMountPlus s'il tourne, sinon le nôtre) ou « theirs »
    // Démarrage du moteur par l'appli télé : chargeurs à essayer, dans l'ordre (vide : aucun). Voir update/autostart.hpp.
    std::vector<std::string> launchers{"elfldr"};
    // Cartes de l'Accueil acquittées (« Pas maintenant ») : ce qu'elles montraient à ce moment-là (télé et web). Une carte
    // revient dès qu'elle montre quelque chose qui n'y est pas. Clé : la carte (« sync ») ; valeur : ses lignes vues.
    std::map<std::string, std::vector<std::string>> home_ack;
    // PS5 Center : nom et couleur choisis pour chaque console (affichage seulement) : {instance ou link_id: {name, color}}.
    Json center_console_names = Json::object();
    // PS5 Center : groupes de consoles {"groups": [{id, name}], "members": {console: id}} (affichage seulement).
    Json center_console_groups = Json::object();
    bool center_welcome_seen = false;  // PS5 Center : cartes d'accueil déjà vues sur cette console
    std::string center_seen_version;    // 1/12 : « PS5 Center X est installé » déjà montré (télé ou web) pour cette version
    // 2/12 : l'écran de départ commun aux deux applis. Vrai seulement pour un moteur né sans aucun réglage (première
    // installation) : un settings.json d'avant (mise à jour) le lit faux, et c'est « Quoi de neuf ». Écrans déjà passés,
    // pour les deux applis (welcome, sister, phone ; essentials:<appli>) : la deuxième appli ne les repose pas.
    bool first_screen = true;
    std::vector<std::string> first_seen;
    bool is_ignored(const std::string& title_id) const { return !title_id.empty() && std::find(ignored.begin(), ignored.end(), title_id) != ignored.end(); }
    Json to_json() const;
    static Settings from_json(const Json&);
    static bool center_valid(const std::string& key, const Json& v);  // lot 77 : valeur acceptable pour une option center_* de Paramètres
};

// L'utilisateur local au premier plan, en hexadécimal comme /user/home/<id> (vide hors console ou si aucun).
std::string foreground_user_hex();

class Engine {
public:
    Json native_sync_api(const std::string& method, const std::string& operation, const Json& body, std::string& error);
    // Legacy timestamp-based save sync must not run beside a configured native workflow.
    bool legacy_save_sync_allowed() const;
    // A local user may still perform a reviewed manual restore. Network callers
    // must use the native workflow once it owns save synchronization.
    bool legacy_inbound_save_restore_allowed(bool local) const;
    // `state_dir` : dossier console de l'état du moteur, ex. /data/PPSA99950/engine2
    explicit Engine(std::string state_dir, std::string app_dir = "/data/homebrew/PPSA99950");
    ~Engine();

    bool start();
    void stop();

    // Inventaire
    void request_scan();
    Json status() const;
    // Nom de cette console (réglages du système, sinon « PS5 · <premier compte> », sinon « PS5 ») : celui de l'annonce aux pairs.
    std::string console_name() const { std::lock_guard<std::mutex> l(console_name_mu_); return console_name_.empty() ? std::string("PS5") : console_name_; }
    void note_tv_app(const std::string& version);
    // Mise à jour d'une autre PS5 depuis celle-ci : elle télécharge NOTRE version installée (manifeste + fichiers,
    // empreintes vérifiées chez elle), l'installe, puis relance son moteur par la voie normale. Jeton à usage limité
    // (2 h, en mémoire seulement) dans le chemin des fichiers servis.
    bool update_peer(const std::string& instance, std::string& error);
    Json update_peer_status();
    bool update_token_ok(const std::string& token);
    // Côté qui reçoit : rechercher puis installer depuis l'adresse donnée (sans changer la source réglée).
    bool update_from(const std::string& source, std::string& error);
    void note_local_request(const std::string& what);  // diagnostic : les 40 dernières demandes de l'appli de la console  // version de l'appli télé qui nous parle (en-tête X-PBC-Client)
    Json places_json();
    Json items_json(const std::string& kind_filter, const std::string& place_filter) const;
    Json emulators_json() const;
    bool find_item(const std::string& key, Item& out) const;
    // Où vit un élément : le dossier du jeu, le dossier de son image ou de sa ROM, sinon son inscription.
    static std::string item_location(const Item& it);
    // Le jeu lui-même, à partager : son dossier ou son image (partie « app »), sinon le fichier ou dossier de la ROM.
    static std::string item_game_path(const Item& it);
    std::string cover_path(const std::string& key) const;
    // Demande d'une PS5 jumelée (« local=1 ») : la clé de l'élément d'ICI qui a la jaquette de ce jeu, sinon vide
    // (jamais de nouvel appel vers les pairs : pas d'aller-retour en boucle).
    std::string local_cover_key(const std::string& key) const;
    void official_cover(Item& it);  // chemin hôte, vide si aucun
    // Jaquette réduite (max×max, PNG), mise en cache sur disque ; vide si aucune.
    bool cover_thumbnail(const std::string& key, int max, std::string& png);

    // Sauvegardes sur un disque
    Json backups_json(const std::string& place_id);
    // Appareils réseau (FTP…) : liste sans mot de passe, ajout (testé), test, oubli.
    Json remotes_json() const;
    bool add_remote(const Json& body, std::string& id, std::string& error);
    bool set_emulator_settings(const std::string& id, const Json& settings);
    Json browse(const std::string& path, std::string& error) const;
    Json browse_remote(const std::string& id, const std::string& path, std::string& error);
    // Parcourir avec des réglages pas encore enregistrés (choisir le dossier avant d'enregistrer).
    Json browse_config(const Json& body, std::string& error);
    struct OriginScope { explicit OriginScope(std::string o); ~OriginScope(); std::string prev; };  // « lancée par »
    static std::string task_origin();
    Json mkdir_remote(const std::string& id, const std::string& path, std::string& error);  // explorateur : « Nouveau dossier… »
    bool mkdir_in(pbc::store::Store& st, const std::string& path, std::string& error);
    bool read_only_place(const std::string& id) const;  // partage reçu : lecture seule
    Json probe_share(const Json& body, std::string& error);
    bool test_config(const Json& body, std::string& error);  // tester avant d'enregistrer
    // Gestion des backups : action « protect » {on}, « measure », « delete » {confirm:true} sur {place, bundle}.
    // Une tâche de sauvegarde terminée : où est la version qu'elle a faite ({place, bundle} au format de version_action).
    Json task_backup(const std::string& task_id, std::string& error);
    Json version_action(const std::string& action, const Json& body, std::string& error);
    // 3.2.63 (défaut grave, PS5-02 : toutes les copies de 10 jeux à la Corbeille) : vrai si, cette copie partie, chaque
    // jeu qui la contient garde au moins une autre copie complète, et chaque partie au moins une copie de son contenu.
    bool delete_keeps_copies(const std::string& place_id, const std::string& bundle, std::string& error);
    // 3.2.64 : copies complètes d'un jeu rangées par les PS5 jumelées (leur résumé gardé) : {nom de la copie, contenu}.
    std::map<std::string, std::vector<std::pair<std::string, std::string>>> peer_copies();  // par jeu
    Json backups_summary(const std::string& account, bool with_peers = true, bool exact = false);  // exact : attend le calcul en cours (partagé) plutôt que la dernière liste connue  // with_peers : copies rangées sur les PS5 jumelées                 // résumé par jeu + proposition
    void peer_changed() { peer_backups_at_ = 0; }  // l'autre PS5 a changé ses copies : relue au prochain tour
    Json compare_all(const std::string& account, std::string& error);  // une comparaison par jeu pas encore lu
    Json players(bool quick = false);  // quick (3.2.64) : les comptes tout de suite, sans les copies ; joueurs : identifiants regroupés + suggestions
    Json player_action(const std::string& action, const Json& body, std::string& error);  // link / name
    // « Tout reprendre sur ce compte » : pour chaque jeu, la meilleure copie faite sous l'identifiant « from » comparée à
    // la partie de la console du compte user_id ; titles vide = aperçu, sinon une restauration (re-signée) par jeu choisi.
    // Envoyer une copie de sauvegarde (backup local ou NAS) à une console jumelée : ses images partent dans la boîte
    // de réception de l'autre, qui la restaure (re-signée) sur le compte choisi là-bas. Suivi : link_sends().
    bool send_save(const std::string& instance, const std::string& place, const std::string& bundle, const std::string& title_id,
                   const std::string& target_user, std::string& send_id, std::string& error);
    Json link_sends() const;
    // Côté qui reçoit : restaurer ce qu'une console jumelée a déposé dans la boîte de réception.
    // Côté qui reçoit (autre PS5 = destination de backup) : chemin réel d'un fichier relatif au dossier « PBC Backup »
    // d'un de NOS disques (refus de tout ce qui en sortirait), et opérations de fichiers sur ce dossier.
    bool peer_fs_path(const std::string& place, const std::string& rel, std::string& path, std::string& error);
    bool peer_fs_op(const Json& body, Json& out, std::string& error);
    // Installer un jeu depuis une copie (backup complet, local) : son image va dans le dossier de jeux du disque
    // « target » puis ShadowMountPlus l'inscrit ; sa sauvegarde est restaurée re-signée pour le compte de la console.
    // tasks : identifiants des tâches créées.
    // format : « auto » (selon le système), « keep » (tel quel), « ffpfsc » (compressé), « exfat » (image non compressée).
    bool install_backup(const std::string& place, const std::string& bundle, const std::string& target, const std::string& format, const std::string& user_id, Json& tasks, std::string& error, bool drop_copy = false, bool replace = false, bool allow_save_restore = true, bool local_reviewed = false);
    // Envoyer un jeu à une PS5 jumelée et l'y installer : copie vers son disque (« peer:<inst>:<disque> »), puis
    // installation demandée là-bas. Suivi dans les tâches (« Gex → PS5-Salon »).
    // Compatibilité (Backup Center : constat et avertissement, jamais de correctif — la gestion avancée est
    // dans PS5 Center). Identité du jeu lue sans monter (images/identify.hpp), console visée, puis un état :
    // system_ok | backport_present | backport_insufficient (backport fait pour un système plus récent) | no_backport | insufficient (verified / incompatible_known : verdicts prouvés, PS5 Center),
    // avec ses preuves (codes, traduits par l'interface). compat_item ajoute « peers » : le constat pour chaque PS5 jumelée.
    // Application ouverte au premier plan : {open, title_id, title, game, ours} ; fermer celle qu'on a confirmée.
    Json foreground_app();
    bool close_foreground(const std::string& expected_title_id, std::string& error);
    Json compat_console();                                                    // cette console : système, montages observés, backports
    Json compat_item(const std::string& item_key);                            // identité + état pour cette console
    Json send_check(const std::string& peer_place, const std::string& item_key);  // pour la PS5 jumelée visée
    Json install_check(const std::string& place, const std::string& bundle);      // pour cette console, depuis une copie
    bool send_item(const std::string& peer_place, const std::string& item_key, bool save_only, const std::string& format,
                   const std::string& account, const std::string& remote_user, std::string& send_id, std::string& error, bool keep_copy = false, bool replace = false);
    bool send_game(const std::string& peer_place, const std::string& item_key, const std::string& format, const std::string& remote_user, std::string& send_id, std::string& error, bool keep_copy = false, bool replace = false);
    bool restore_inbox(const std::string& transfer, const std::string& title_id, const std::string& user_id, std::string& task_id, std::string& error);
    Json takeover(const std::string& from, const std::string& user_id, const Json& titles, std::string& error, bool local_reviewed = false);
    Json trash_list(const std::string& place_id, std::string& error);   // corbeille d'un appareil
    Json trash_delete(const Json& body, std::string& error);   // supprimer pour de bon (une version, ou toute la corbeille d'un endroit)
    Json trash_restore(const Json& body, std::string& error, bool reindex = true);  // reindex false : la remise d'un jour entier relit l'index une fois à la fin (3.2.64)           // {place, path} → remise en place
    Json trash_restore_day(const std::string& place_id, const std::string& day, std::string& error);  // 3.2.63 : toutes les copies d'un jour
    static constexpr const char* trash_dir = "Corbeille";
    void pbc_root(const std::string& place_id, const std::string& path, std::string& root, std::string& rel);
    void purge_trash(store::Store& st, const std::string& trash, std::int64_t now);
    std::unique_ptr<store::Store> version_store(const std::string& place_id, const std::string& bundle, std::string& path, std::string& error);
    // Ranger sous « PBC Backup » les dossiers « PS5 backup »… de la racine d'un appareil (renommage).
    Json adopt_backups(const std::string& id, std::string& error);
    static Json list_store(store::Store& st, const std::string& path, std::string& error);
    bool update_remote(const std::string& id, const Json& body, std::string& error);
    bool test_remote(const std::string& id, std::string& error);
    bool forget_remote(const std::string& id);
    // Sauvegardes JKSV d'une Switch (lecture seule), associées aux jeux Switch connus d'Eden.
    Json switch_saves(const std::string& id, std::string& error);
    // Profils des Eden installés (et « Appareil »), pour choisir où importer.
    Json eden_profiles_json() const;
    // Import d'une sauvegarde JKSV dans Eden (check_only : vérification sans rien écrire).
    bool import_switch(const Json& body, std::string& task_id, std::string& error);
    bool export_switch(const Json& body, std::string& task_id, std::string& error);
    // Synchronisation : sauvegardes de deux « côtés » (« switch:<appareil> », « eden:/data/prosperoeden »…)
    // comparées par jeu et par profil. Conçu pour d'autres côtés ensuite (PS5/PS4 de la console, cartes mémoire PS1/PS2…).
    Json sync_compare(const std::string& a, const std::string& b, std::string& error);

    // Plans de sauvegarde (calendrier, contenu par règle, rétention).
    Json plans_json();
    std::string save_plan(const Json& body, std::string& error);
    bool delete_plan(const std::string& id);
    // Crée les tâches du plan maintenant ; renvoie le nombre de sauvegardes ajoutées.
    // only_tid (B25) : seulement la partie de ce jeu (plan « aussi après chaque partie »).
    int run_plan(const std::string& id, std::string& error, const std::string& only_tid = "");
    // Verrou d'un plan à sa destination (docs/PLAN-taches-automatiques.md, règle 4) : un petit fichier « .pbc-en-cours.json »
    // (console, plan, fin prévue). SEULEMENT pour les plans lancés seuls : sauvegardes à la main, synchros, restaurations
    // et envois ne le regardent jamais. take : le poser (faux si une autre PS5 le tient encore, holder = son nom) ;
    // sinon : le retirer s'il est à nous. Un verrou expiré (console coupée) ne compte plus.
    bool plan_lock(const plans::Plan& p, bool take, std::string& holder);
    // « Garder N » d'un plan (docs/PLAN-taches-automatiques.md, règle 3), sur tout endroit : disque de la console, NAS,
    // nuage. Compté par jeu à cette destination, toutes consoles ensemble (le dossier est commun) : les N contenus les
    // plus récents restent (une copie de chacun) ; le reste part à la CORBEILLE de l'endroit (30 jours, récupérable),
    // jamais effacé d'un coup. Une copie protégée ou pas encore terminée n'est jamais touchée.
    void stamp_console(backup::Request& req);  // la PS5 qui fait la copie (manifeste)
    bool from_here(const Json& m) const;      // archive faite par cette PS5 (identifiant stable, sinon nom système)
    // Messages entre PS5 pour les plans (docs/PLAN-taches-automatiques.md, règle 4) — autant de PS5 qu'on veut :
    // dest_key : la même destination vue par n'importe quelle console (type, adresse, dossier ; un disque de la console :
    // vide, il n'est pas partagé). plan_note_peers : prévenir toutes les PS5 jumelées en ligne (« start » / « done »).
    // plan_note : reçu d'une autre PS5 ; « done » fait relire tout de suite les copies de cette destination.
    std::string dest_key(const std::string& place_id);
    void plan_note_peers(const std::string& event, const std::string& key, const std::string& plan);
    Json plan_note(const Json& body);
    bool dest_busy(const std::string& key, std::string& who);
    std::mutex dest_busy_mu_;
    std::map<std::string, std::map<std::string, std::pair<std::int64_t, std::string>>> dest_busy_;  // clé → console → (jusqu'à, nom)
    void apply_retention_at(const std::string& place_id, const std::string& item_key, int keep, const Json& parts, const std::string& marker = "");
    std::map<std::string, std::int64_t> plan_locks_;  // plans dont nous tenons le verrou → heure de pose
    // Vue « Sauvegardes par compte » : comptes (console et backups) et, par jeu, état console + versions sur les disques.
    Json saves_overview(bool include_ignored = false);
    // La même vue pour les écrans : une avancée (« progress_hint ») pour les jeux dont la partie ne la dit pas d'elle-même
    // (lue dans le contenu, comme dans Sauvegardes) ou qui ne sont pas sur cette console (la copie la plus avancée).
    Json saves_overview_view();
    Json ignore_title(const Json& body, std::string& error);
    // {title_id, user_id} : supprime la sauvegarde de ce jeu sur la console — seulement si une copie à jour est dans Backups.
    Json delete_console_save(const Json& body, std::string& error);
    // {peer, place, bundle, title_id, user_id} : demande à l'autre PS5 d'envoyer ici une sauvegarde rangée chez elle, restaurée
    // sur le compte choisi de cette console.
    Json pull_peer_save(const Json& body, std::string& error);
    Json peer_games();                                        // jeux des PS5 jumelées absents d'ici
    // Bibliothèque d'une PS5 jumelée (vue « autre console ») : ses éléments depuis le cache de fond, chacun comparé à ici
    // (« here » : both / missing ; « save » : here / there / same / conflict, depuis le plan des parties déjà calculé).
    // fresh : relit ses éléments maintenant (un seul appel), seulement si elle est en ligne. Hors ligne : aucun appel.
    Json peer_library(const std::string& instance, bool fresh);
    // Actions faites PAR une PS5 jumelée sur ses propres éléments (liste fermée) : backup, backup_saves. Elle refait ses
    // propres vérifications ; on ne fait que transmettre.
    Json peer_action(const Json& body, std::string& error);
    // Synchro des copies avec une PS5 jumelée : ce qui manque de chaque côté (sans réseau, depuis le cache de fond), puis
    // copie en arrière-plan, fichier par fichier, sans jamais rien écraser ni supprimer.
    Json sync_copies_plan(const std::string& peer, bool include_full);
    Json sync_copies_start(const Json& body, std::string& error);  // {peer, include_full, here_place?, peer_place?}
    Json sync_copies_status();
    // Jeux suivis par la synchro des copies, par PS5 : {mode: "chosen" (défaut, seulement les jeux choisis) | "all"
    // (tous sauf les exclus), games: [numéros], excluded: [numéros]} — gardé dans <état>/sync-prefs.json.
    Json sync_prefs(const std::string& peer);
    Json set_sync_prefs(const Json& body, std::string& error);  // {peer, mode?, follow?: {numéro: bool}}
    bool sync_followed(const Json& prefs, const std::string& title_id) const;
    bool sync_configured(const std::string& peer);  // au moins un jeu / une partie / une appli suivis avec cet appareil
    void sync_copies_cancel();
    // Synchro des PARTIES ACTIVES (sync_parties.cpp) : la plus récente gagne, version gardée avant d'écraser.
    Json parties_plan(const std::string& peer);
    Json parties_start(const Json& body, std::string& error);   // {peer, title_ids?, here_place?, peer_place?}
    Json parties_status();
    // Synchro automatique des parties (maquette docs/maquettes/synchro-auto.html, validée le 19/11) : réglage par cible
    // (« off », « close », « close_night ») ; à la fermeture d'un jeu suivi, la partie qu'on vient de jouer part ; la nuit
    // à 4 h, tous les jeux suivis dans les deux sens. Jamais pendant une partie, jamais un conflit.
    void parties_auto_tick(const std::string& running, std::int64_t now);
    // B25 : les plans « aussi après chaque partie » : la partie du jeu qu'on vient de fermer, 1 min après.
    void plans_after_game_tick(const std::string& running, std::int64_t now);
    void parties_auto_run(const std::string& why, const std::string& only_tid);
    Json parties_auto_last(const std::string& peer);
    Json set_parties_prefs(const Json& body, std::string& error);  // {peer, follow?: {numéro: bool}, follow_all?}
    // Synchro des APPLIS (sync_parties.cpp) : même version → rien ; plus récente → remplace l'ancienne de l'autre côté.
    Json apps_versions();                           // applis installées ici et leur version (param.json), empreinte, réglages
    Json app_config(const std::string& title_id, const std::string& title, bool with_data);  // réglages de l'appli ici (sync_config.cpp)
    bool app_config_receive(const Json& body, std::string& error);                            // réglages reçus : profil d'ici, copie de sécurité
    Json dlc_list();                                // DLC installés ici (Switch dans Eden, PS5 / PS4 dans /user/addcont)
    Json dlc_plan(const std::string& peer);         // comparaison avec l'autre PS5
    // Étape B : DLC / mises à jour Switch qui manquent. direction « here » : cette console va chercher chez le pair ;
    // « there » : on demande au pair de venir chercher chez nous. Chaque console n'écrit que dans SES dossiers de jeux.
    Json dlc_start(const Json& body, std::string& error);
    // Bibliothèque de paquets (.pkg) rangés sur les points de stockage de cette console (clés USB, dossiers de
    // téléchargement) : identifiant de contenu, jeu, DLC ou jeu / mise à jour. Lecture seule, relue toutes les 5 min.
    Json pkg_library(bool fresh = false);
    Json apps_downloads(bool fresh = false);
    // Orbit / BlackBox, étape 3 : les jeux qu'ils ont amenés (téléchargement terminé, numéro connu), l'élément de la
    // bibliothèque qui y correspond, et s'il en existe déjà une copie complète quelque part (disques, NAS, nuage).
    Json arrivals(bool fresh = false);
    Json items_view(const std::string& kind, const std::string& place);  // items_json + « via » (arrivé par Orbit / BlackBox)
    Json arrivals_backup(const Json& body, std::string& error);  // {place?, title_ids?} → sauvegarde de ceux pas encore sauvegardés
    bool arrivals_later();
    // « Installer… » (maquette docs/maquettes/installer.html) : un jeu qui se monte (image, dossier) rangé dans le dossier de
    // jeux de son propre disque, sans copie — ShadowMount le monte. Déjà dans un dossier de jeux ou déjà monté : rien à faire.
    Json install_here(const Json& body, std::string& error);
    // « Installer… » d'un jeu qui est ailleurs (NAS, nuage, autre PS5 — la source) vers une PS5 et ses disques (la cible) :
    // {src_place, path, dir, dst_place, how: "mount" | "console"} ; copie vérifiée (tâche), puis montage ou console.
    std::string install_from(const Json& body, std::string& error);
    // Installer par étapes (install_jobs.cpp) : façons d'installer (format, étapes, temps, place), tâches en cours.
    struct InstallJobSpec {
        std::string title, as, how, src_place, src_label, dst, dst_dir, name, target_label, copy_task;
        std::uint64_t bytes = 0;
        bool peer = false;
    };
    // Payloads rangés par nous (payloads.cpp) : importer, versions, revenir, retirer.
    Json payloads_ours();
    Json payload_import(const Json& body, std::string& error);
    bool payload_rollback(const std::string& key, const std::string& sha, std::string& error);
    bool payload_remove(const std::string& key, std::string& error);
    // Boutique homebrew, en lecture (shop.cpp) : catalogue signé, fiche, icône. Rien n'est installé ici.
    Json shop_apps();
    Json shop_app(const std::string& id, std::string& error);
    // Ce titre peut-il s'installer ici maintenant (rien d'ouvert, pas une appli d'une autre origine…) ; aussi montré d'avance
    // sur la fiche de la boutique (« Installer ici » désactivé avec la raison).
    bool shop_may_install(const std::string& title_id, std::string& error);
    bool shop_icon(const std::string& id, std::string& body, std::string& type, std::string& error);
    bool shop_refresh(std::string& error);
    // Installer ici (shop_install.cpp) : empreinte, archive contrôlée, version d'avant gardée.
    Json shop_install(const Json& body, std::string& error);
    Json shop_jobs();
    // Une autre de nos PS5 (jumelée, jamais une amie) : elle lit et vérifie le catalogue elle-même, d'ici on ne fait que demander.
    bool shop_remote(const std::string& instance, const char* method, const std::string& what, const Json& body, Json& out, std::string& error);
    Json shop_installed();
    bool shop_cancel(std::string& error);
    bool shop_rollback(const std::string& title_id, std::string& error);
    // C13 : « Gérer ce titre » : une appli du catalogue installée ailleurs reçoit notre reçu (rien d'autre n'est écrit).
    bool shop_adopt(const Json& body, std::string& error);
    // Déploiement (deploy.cpp) : une source vers une ou plusieurs PS5 ; aperçu, lancement, suivi, arrêter / relancer / retirer.
    Json deploy_plan(const Json& body, std::string& error);
    Json deploy_start(const Json& body, std::string& error);
    Json deploys_json();
    bool deploy_action(const std::string& id, const std::string& act, const std::string& instance, std::string& error);
    Json install_options(const Json& body);
    Json install_jobs();
    std::set<std::string> install_children();  // tâches de la file cachées derrière une installation
    bool install_cancel(const std::string& id, std::string& error);
    int install_jobs_clear(const std::string& state);
    // Envoi depuis le navigateur du PC (Fichiers › « Installer depuis ce PC… ») : le fichier arrive par morceaux sur le
    // disque choisi (ou, pour une autre PS5, dans un dossier d'attente d'ici), puis s'installe comme install_from.
    bool upload_path(const std::string& place, const std::string& name, std::string& path, std::string& error);
    Json upload_done(const Json& body, std::string& error);
    // Lancer depuis un .pkg Kraken (engine/src/kraken.cpp) : préparer + inscrire en fond ; l'état de nos jeux .pkg.
    Json kraken_mount(const std::string& pkg_path, const std::string& title_id, std::string& error);
    Json kraken_titles();
    void kraken_note(const std::string& tid, const Json& entry);
    void kraken_start();
    // Paramètres › Montage des jeux : ShadowMountPlus et Kraken Mount installés / en marche, nos versions intégrées, et
    // qui monte les .pkg (« theirs » : Kraken Mount installé, « ours » : notre moteur) d'après le réglage pkg_mount.
    Json mounting();
    std::string pkg_uses();
    // Images et dossiers (smp.cpp) : le ShadowMountPlus installé ou notre version intégrée, jamais les deux.
    bool smp_installed_running();
    std::string images_uses();
    void set_quiet(bool q) { quiet_ = q; }  // la console se ferme ou se met en veille : rien de neuf
    std::atomic<bool> quiet_{false};
    std::string smp_state();
    void smp_tick(const std::string& running_title);
    std::string kstuff_conflict();  // un kstuff au démarrage qui monte lui-même les applis (et ignore notre demande) : son fichier
    unsigned net_seen_ = 0;  // dernier changement de réseau traité (boucle du moteur)
    void smp_scan_now();
    void smp_shutdown();
    // Paramètres › Outils de la console (tools.cpp) : payloads installés et en marche, les lancer, les arrêter.
    Json payload_processes();
    Json tools_json();
    Json tool_start(const std::string& key, std::string& error, const std::string& sha = "");
    Json tool_stop(std::int64_t pid, const std::string& name, std::string& error);
    Json tool_open_app(const std::string& title_id, std::string& error);
    // Un paquet .pkg installé par l'installeur de la console (cas 3) : jamais pendant une partie, un seul à la fois.
    Json package_install(const Json& body, std::string& error);  // « Pas maintenant » : la carte de l'Accueil revient seulement pour un nouveau jeu
    bool package_delete(const Json& body, std::string& error);
    std::string package_send(const Json& body, std::string& error);  // {path, place} : un .pkg vers un NAS, le nuage ou une autre PS5 (copie vérifiée)  // {path, confirm:"SUPPRIMER"} : un paquet .pkg, jamais son jeu ouvert
    std::string apps_dl_move(const Json& body, std::string& error);  // {app, id, place} → tâche de déplacement
    std::string apps_dl_free(const Json& body, std::string& error);  // {path, confirm:"SUPPRIMER"} → tâche de suppression  // Orbit / BlackBox : leurs téléchargements et fichiers de passage (apps_dl.cpp, lecture seule)
    // Lecture d'un morceau d'un fichier DLC / mise à jour déclaré par dlc_list (rien d'autre n'est servi).
    bool dlc_read(const std::string& title_id, const std::string& id, std::uint64_t offset, std::uint64_t limit, std::string& out, std::string& error);
    // Même progression des émulateurs (ProsperoEden, Églantine) entre deux PS5 — sync_emu.cpp
    // Google Drive, OneDrive : connexion par code. start → {id, user_code, url, qr, expires_in} ; status → {state, account,
    // free, total, error} (state : pending, ok, denied, expired, error). Le jeton reste ici, repris par add_remote (« link »).
    Json cloud_link_start(const std::string& provider, std::string& error);
    Json cloud_link_status(const std::string& id);
    // Dropbox (pas de code court) : le téléphone ouvre la page de la console (lien à usage unique, 30 min), y trouve
    // l'adresse d'autorisation et y colle le code que Dropbox affiche. Sans association : l'identifiant du lien suffit.
    Json cloud_link_info(const std::string& id);
    bool cloud_link_code(const std::string& id, const std::string& code, std::string& error);
    Json cloud_services();  // {gdrive: bool, onedrive: bool} : déclarés dans cette version
    Json web_link(const std::string& place);  // adresse de la page web (+ code QR), ex. « #cloud »
    // Partager ma copie (share_out.cpp) : {place, bundle, kind: local | bt | mega, hours, title} → lien (+ code QR) ou job.
    Json share_create(const Json& body, std::string& error);
    Json shares_out();                         // {shares: [{token, title, place, bundle, expires, downloads, url, qr}]}
    bool share_stop(const std::string& token);
    // « Mes liens » : tous les liens donnés depuis cette console, quelle que soit leur sorte — .zip de la console,
    // BitTorrent (en préparation ou partagé), MEGA, lien du service (OneDrive…). Chacun avec son adresse et son code QR.
    Json links();
    bool link_stop(const Json& b, std::string& error);   // {kind:"bt", id} (les fichiers restent) ; {kind:"mega"|"service", place, bundle}
    Json torrent_link(const std::string& id);            // la fiche d'un torrent + magnet (avec nos adresses x.pe) et son QR
    Json public_address(bool refresh);
    Json mega_keys(const std::string& remote, std::string& error);  // coffre ^!keys d'un compte MEGA : lecture seule (diagnostic)         // {host, set_by_hand} : adresse publique (redemandée si refresh)
    struct ShareZip {                          // GET /s/<jeton>/… : la copie en .zip, taille connue d'avance
        std::string name;
        std::uint64_t size = 0;
        std::function<bool(const std::function<bool(const char*, std::size_t)>&)> write;
    };
    bool share_zip(const std::string& token, ShareZip& out, std::string& error);
    Json support(bool fresh);  // « Soutenir le projet » : moyens de soutien + codes QR (support.cpp)
    Json emu_saves();                                                        // sauvegardes d'émulateurs d'ici (aussi lue par l'autre PS5)
    Json emu_files(const std::string& key, std::string& error);              // fichiers d'une sauvegarde (chemin, taille, heure)
    bool emu_read(const std::string& key, const std::string& path, std::uint64_t offset, std::uint64_t limit, std::string& out, std::string& error);
    Json emu_plan(const std::string& peer);                                  // la plus récente gagne, journal, conflits
    Json emu_start(const Json& body, std::string& error);                    // {peer, keys?} ou {peer, direction:"here", keys} (demandé par l'autre PS5)
    std::string emu_pull_one(const std::string& peer, const std::string& key, const Json& here, std::int64_t& here_at, std::int64_t& there_at);
    Json apps_plan(const std::string& peer);
    Json apps_start(const Json& body, std::string& error);
    // NAS = dépôt (mêmes écrans, mêmes règles qu'entre deux PS5) : parties actives ↔ dernière copie du NAS, applis ↔
    // dépôt d'applis du NAS (« PBC Backup/pbc-apps.json »). Appelées par parties_* / apps_* quand l'autre côté est « remote:… ».
    Json nas_parties_plan(const std::string& nas);
    Json nas_parties_start(const Json& body, std::string& error);
    Json nas_apps_plan(const std::string& nas);
    Json nas_apps_start(const Json& body, std::string& error);
    Json nas_apps_depot(const std::string& nas, std::string& error);                 // { tid: {version, hash, bundle, title, at} }
    bool nas_apps_depot_set(const std::string& nas, const std::string& tid, const Json& entry, std::string& error);
    Json parties_journal(const std::string& peer);   // parties déjà synchronisées : pas d'aller-retour en boucle
    void config_remember(const std::string& peer, const std::string& tid, const std::string& here_hash, const std::string& there_hash);
    void parties_remember(const std::string& peer, const std::string& key, std::int64_t here_at, std::int64_t there_at);
    Json pull_peer_game(const Json& body, std::string& error);  // {peer, item, place, format, user_id}  // {title_id, on, trash} : ignorer un jeu (+ ses copies à la corbeille)
    // PS5 Center : joueurs (family.cpp), galerie (gallery.cpp), trophées (trophies.cpp), santé (health.cpp) ; lecture seule.
    Json family();
    bool family_set_rule(const Json& body, std::string& error);
    bool family_ask(const Json& b, Json& out, std::string& error);  // 0.6 : demander du temps en plus (family.cpp)
    bool family_answer(const Json& b, std::string& error);          // le parent répond oui ou non
    // C21 : le code parent {action: set|clear|check|reset, pin, old, confirm} (haché, 5 essais puis 15 min d'attente).
    bool family_pin(const Json& b, std::string& error, bool local);  // « Code oublié » : à la télé seulement (local), 24 h après
    bool family_pin_check(const std::string& pin, std::string& error);  // C21 P1 : le code parent, s'il y en a un (fonctions, etc.)
    bool family_blocks(const std::string& title_id, std::string& error);  // C21 P14 : un jeu bloqué par une règle ne se lance pas
    bool family_save_before(const Json& b, std::string& error);  // C29g : {user, on} « sauvegarder avant de jouer » (sans code parent)
    bool family_wants_save(const std::string& user);             // C29g : ce joueur veut une copie de ses parties avant de jouer
    // C29g G6 : 0 = copier ; 1 = la dernière copie a moins de 30 min ; 2 = déjà 5 copies (notifié une fois). Les copies retirées
    // dans Backup Center ne comptent plus (vérifié seulement quand il y en a 5, 5 s au plus).
    int save_before_check(const std::string& user, const std::string& tid, const std::string& game);
    void save_before_note(const std::string& user, const std::string& tid, const std::string& bundle, const std::string& remote);
    std::int64_t family_now();  // C21 P5 : l'heure corrigée des sauts de l'horloge de la console
    // C18 : la Soirée jeu (night.cpp) : préparer, lancer partout, récap ; à la demande seulement.
    Json night_ready(const std::string& title_id);    // cette PS5 pour ce jeu
    Json night_prepare(const std::string& title_id);  // cette PS5 et chaque PS5 jumelée
    bool night_start(const Json& b, Json& out, std::string& error);
    Json night(bool recap);
    bool night_end(Json& out, std::string& error);
    Json night_recap(const Json& n, std::int64_t to);
    // C30 (voie A) : la barre d'infos en jeu des outils installés (overlay.cpp) ; le réglage est coupé par défaut.
    Json overlay_tools();
    // C22, étape 1 (watch.cpp) : regarder une autre PS5 depuis la télé, sans décodeur (images comptées). Coupé par défaut.
    bool watch_ask(const Json& b, Json& out, std::string& error);  // la PS5 regardée : une demande « X veut regarder »
    Json watch_ask_state(const std::string& id);
    Json watch_asks_pending();
    bool watch_ask_act(const std::string& id, const std::string& action);
    bool watch_start(const Json& b, std::string& error);           // la PS5 qui regarde
    Json watch_state();
    void watch_stop();
    bool watch_page(Json& out, std::string& error);  // l'adresse de la page en spectateur (le navigateur, lui, décode)
    bool overlay_set(const Json& b, std::string& error);
    // Réglages d'onionHEN (liste blanche, overlay.cpp) : lecture, puis écriture derrière le même réglage Dépannage.
    Json onion_settings();
    // C39 : seuil des ventilateurs écrit par le moteur lui-même (fan_native.cpp), coupé par défaut, jamais avec onionHEN.
    // C41 : l'historique de Santé (health_history.cpp), une mesure par minute si « Lire les capteurs » est allumé.
    void health_history_start();
    void health_history_load();
    void health_history_save();
    void health_history_sample(std::int64_t now);
    Json health_history(const std::string& range);
    int fan_pct_now();  // la vitesse du ventilateur en % (lecture gardée de body.cpp), -1 si non disponible
    Json fan_native();
    bool fan_native_set(const Json& b, std::string& error);
    void fan_native_start();
    void fan_native_kick();
    void fan_native_loop();
    bool onion_set(const Json& b, std::string& error);
    Json gallery(const std::string& kind, const std::string& title, std::size_t from, std::size_t count, const std::string& source = "");  // 30/11 : source « copies » : nos copies
    static std::string gallery_path(const std::string& id);  // 30/11 : le chemin sur la console (galerie ou nos copies), vide : refusé
    Json gallery_rename(const Json& body, std::string& error);  // 30/11 : Éditer › Renommer (nos copies seulement)
    Json gallery_trim(const Json& body, std::string& error);    // 2/12 : Éditer › Couper une vidéo WebM (une copie, jamais l'original)
    Json gallery_crop(const Json& body, std::string& error);    // 30/11 : Éditer › Recadrer (une copie PNG, jamais l'original)
    // C39b « En jeu » (ingame.cpp) : l'état de la partie, un bandeau système à la demande, des alertes ; sans injection.
    Json ingame_state();
    bool ingame_banner(const Json& body, Json& out, std::string& error);
    void ingame_tick(const std::string& run, std::int64_t now);  // boucle, toutes les 30 s : la partie, les alertes
    void ingame_due(std::int64_t now);                           // boucle : un bandeau demandé avec un délai
    void ingame_send(std::int64_t now, const std::string& tid, std::int64_t since);  // fil à part (bounded::start)
    bool gallery_thumb(const std::string& id, int max, std::string& png);
    bool gallery_view(const std::string& id, int max, std::string& png);  // C28 : l'image en grand (640 à 1920), PNG mis en cache
    bool gallery_file(const std::string& id, std::string& path, std::uint64_t& size, std::string& type);
    static bool gallery_stream(const std::string& path, std::uint64_t from, std::uint64_t to, const std::function<bool()>& stopping, const std::function<bool(const char*, std::size_t)>& out);
    Json gallery_copy(const Json& body, std::string& error);
    Json trophies();
    Json trophies_known();
    // 0.6.19 (essai du propriétaire sur la PS5-01) : débloquer UN trophée bronze d'un jeu de test, en écrivant son fichier
    // TRPTITLE.DAT (aucun processus touché), après une copie du dossier ; « Revenir en arrière » remet la copie. Coupé par
    // défaut (« trophy_write ») ; seulement sur la console armée par son nom ; jamais ASTRO's Playroom ; rien vers PSN.
    Json trophy_write_status();
    bool trophy_write_arm(const Json& body, std::string& error);
    bool trophy_write_disarm(std::string& error);
    bool trophy_unlock(const Json& body, std::string& error);
    bool trophy_restore(const Json& body, std::string& error);  // 3.2.62 : la dernière lecture, sans relire (null si aucune, ou si une lecture est en cours)
    Json recap(const std::string& period, const std::string& at, std::string& error);  // 0.6 : bilan de la maison (recap.cpp)
    Json session_recap();
    // 0.6.17 (essai du propriétaire sur la PS5-01, « oui essaie sur l 1 ») : la LED de la console (body.cpp). Coupée par
    // défaut (« led ») ; seulement sur la console « armée » par son nom ; une seule couleur, puis remise d'origine.
    Json led_status();
    bool led_arm(const std::string& name, std::string& error);
    bool led_disarm(std::string& error);  // 0.6.18 : plus aucun essai possible tant qu'elle n'est pas réarmée
    bool led_try(const std::string& color, std::string& error);
    bool led_restore(std::string& error);  // 0.6.12 : bilan de la dernière session de jeu finie (jeu, joueur, durée, trophées gagnés pendant)
    Json moments(std::size_t limit);  // 0.6 : la frise des moments forts (recap.cpp)
    // Reprise guidée, lot 0 : sauvegarde système de Sony sur clé USB, en lecture seule (sony_backup.cpp)
    Json sony_backups();
    Json sony_backup_before(std::string& error);
    Json sony_backup_confirm(const Json& body, std::string& error);
    Json sony_backup_copy(const Json& body, std::string& error);  // lot 2 : copie vérifiée vers un NAS ou un nuage
    Json recovery_cards();  // fiches de récupération des applis (recovery_cards.cpp), lecture seule
    // B6 : les mêmes fiches, mais contre une archive complète (son manifeste) : chaque fichier « dans l'archive »,
    // « par le coffre » (coffre joint ou pas), ou « absent ». Lecture seule, sans toucher au disque.
    static Json recovery_cards_in(const Json& manifest, const std::vector<Item>& items = {});  // B18 : + une fiche par appli installée
    Json body();  // 0.7 « Le corps » : ventilateur et joueur au premier plan, lecture seule (body.cpp)
    // Les Switch de la maison (switch_center.cpp) : catalogue et Switch enregistrées (sans réseau), aperçu d'un envoi,
    // envoi vérifié d'un .nro (une Switch par confirmation), suivi ; association d'Akira à une PS5 (code PIN).
    Json switch_list();
    Json switch_plan(const Json& b, std::string& error);
    bool switch_deploy(const Json& b, Json& out, std::string& error);
    Json switch_jobs();
    // « Configurer pour jouer à distance » : Akira installée ou mise à jour, akira.toml créé ou complété, une association par
    // PS5 (code PIN d'Elf-Arsenal, ou donné), vérifiée ; suivi par étapes.
    Json storage_json();  // disques de cette PS5 (interne, USB, étendu, M.2 ; libre et total) pour les cartes de la Maison
    bool switch_setup(const Json& b, std::string& error);
    Json switch_setup_state();
    // « Associer un téléphone » (phone.cpp) : adresse, identifiant du compte et code PIN d'Elf-Arsenal pour l'appli du téléphone.
    bool phone_pair_start(const Json& b, std::string& error);
    Json phone_pair_state();
    void phone_pair_stop();
    Json uptime_json();                           // périodes où cette PS5 a tourné (uptime.cpp)
    Json event_rules();                           // automatisations sur événement (events.cpp)
    bool event_rule_set(const Json& b, std::string& error);
    bool event_rule_delete(const std::string& id, std::string& error);
    Json remoteplay();                            // assistant « Jouer à distance » (remoteplay.cpp), lecture seule
    // 0.4 « Jouer » (jouer.cpp) : associer ce moteur à une PS5 par son PIN ; clés gardées ici et dans le coffre, jamais rendues.
    bool rp_pair_start(const Json& b, std::string& error);
    Json rp_pair_state() const;
    Json rp_hosts() const;
    bool rp_forget(const Json& b, std::string& error);
    std::string rp_hosts_file() const;
    // Étape 2 (prototype, play/play.hpp) : le jeu dans la page web, https du moteur ouvert à la demande seulement.
    bool play_start(const Json& b, Json& out, std::string& error);
    Json play_state();
    void play_stop();
    // Étapes 3 et 4 : inviter par un lien (« play » ou « watch », 15 min à 24 h, 5 au plus), retirable.
    bool play_invite(const Json& b, Json& out, std::string& error);
    Json play_invites();
    bool play_revoke(const Json& b, std::string& error);
    std::string play_invites_file() const;
    // C29b : la salle du jeu dans la page. GET : {locked, requests, people, blocked} (jamais une adresse) ;
    // act {action: accept|refuse|block|kick|unblock|lock|unlock, id} ; le verrou et les bloqués gardés (play-room.json).
    Json play_room();
    int play_friends();  // C29c : amis acceptés en train de jouer ou de regarder (pas la page de l'hôte)
    bool play_room_act(const Json& b, std::string& error);
    bool play_qr(const std::string& id, Json& out);  // {url, code, qr} d'une invitation valable
    // Session Takion, lot A : demande de session et canal de contrôle avec une PS5 associée, puis fermeture (essai).
    bool rp_session_test(const Json& b, std::string& error);
    bool rp_target(const std::string& inst, const std::string& uid, Json& host, std::string& ip, int& port, std::string& error);  // PS5 associée → adresse
    bool rp_wake(const Json& b, std::string& error);  // 0.6.15 : réveiller une PS5 associée en repos (message Remote Play « WAKEUP »)
    Json rp_session_state() const;
    Json trophy_list(const std::string& set, const std::string& user, std::string& error);
    bool trophy_icon(const std::string& set, const std::string& id, std::string& png);
    Json health();
    // PS5 Center 0.3 (vivant.cpp) : message vers la télé, lancer un titre de /items (caché, coupé par défaut).
    bool notify_text(const Json& b, std::string& error);
    // pause_task : la tâche en cours qui touche ce jeu est mise en pause d'abord (après la question de la télé ou du web).
    bool launch_app(const std::string& title_id, std::string& error, bool pause_task = false);
    // Lancer (29/11) : la tâche en cours touche-t-elle ce jeu ? Son id et ce qu'elle fait (« La copie de sa partie »…).
    bool game_busy(const std::string& title_id, std::string& task_id, std::string& what);
    Json launch_state() const;
    bool launch_back(const std::string& to, std::string& error);
    void launch_remember(const std::string& title_id, std::int64_t at);  // 0.6.16 : le dernier lancement sur disque (Revenir après une relance)  // 0.6.15 : revenir à notre appli, seulement si l'appli ouverte est celle que nous avons lancée
    void launch_save_tick();  // C29g : la copie d'avant le lancement finie (ou trop longue) : le jeu se lance (boucle du moteur, mémoire seule)
    std::string health_csv();
    Json center_features();                       // ce qui lit la console, que l'on peut couper (help.cpp)
    bool center_feature(const std::string& k);
    bool center_feature_now(const std::string& k);  // sans attendre le disque : le réglage déjà lu, sinon coupé
    static Json bounded_state();
    bool center_feature_set(const Json& b, std::string& error);
    Json notices();
    // (c) 4/12 : la prochaine notification de ce fil porte ce groupe (« plan:<nom> ») ; une notification du groupe, encore
    // là, reprend un nouveau détail et redevient non vue (vrai si trouvée).
    void notices_tag_group(const std::string& group);
    bool notices_group_bump(const std::string& group, const std::string& detail);
    void notices_tag_update(const std::string& tid, const std::string& version);  // 2/12 : la prochaine notification de ce fil est « mise à jour <version> » de cette appli
    bool notices_act(const std::string& act, const Json& b, std::string& error);
    Json help_checks();
    std::string help_report();
    bool help_scrub(std::vector<std::string>& texts);
    Json help_qr();
    Json playtime();
    // (voir foreground_user_hex, tools.cpp)
    // Sessions de jeu datées (voir progress::Tracker::sessions), avec le nom du jeu et du compte.
    Json playtime_sessions(const std::string& title, std::size_t limit);
    // 1/12 (C17) : ce qui n'est PAS un jeu, comme Jeux : rangé en appli par notre bibliothèque (base système des applis,
    // homebrew, appli de la boutique), et nos propres applis. Un titre inconnu reste (un jeu d'un disque pas encore lu).
    // Prend mu_ ; jamais appelé sous mu_.
    std::set<std::string> app_titles();

    // Tâches
    tasks::Queue& queue() { return *queue_; }
    Updater& updater() { return *updater_; }
    Updater& center_updater() { return *center_updater_; }
    // Nos applis sur cette console : {"PPSA99950": {installed, version, engine, update}, "PPSA99951": {…}}.
    Json apps_suite();
    // Automatisations (plans kind=maintenance) : jamais pendant une partie ni une copie (remise de 30 min, 3 fois au plus,
    // puis « pas faite »), une à la fois, prévenir 5 min avant un redémarrage ; « Annuler cette nuit » (cancel_tonight).
    void maintenance_step(const plans::Plan& p, std::int64_t now);
    bool cancel_tonight(const std::string& plan_id, std::string& error);
    // Installer ou mettre à jour l'une de nos applis ici (depuis sa source de mise à jour), ou sur une PS5 jumelée
    // (demande relayée : elle l'installe depuis sa propre source). Une appli installée pour la première fois est inscrite.
    bool apps_install(const std::string& tid, const std::string& instance, std::string& error);
    // Crée une tâche de sauvegarde ; `place_id` vide = disque par défaut. Renvoie l'id ou une erreur.
    // `account` (utilisateur local) : ne garde que les sauvegardes PS5/PS4 de ce compte.
    bool backup(const std::string& item_key, const std::vector<Part>& parts, const std::string& place_id,
                std::string& task_id, std::string& error, const std::string& account = "", int keep = 0);
    bool backup_item(Item item, const std::vector<Part>& parts, const std::string& place_id,
                     std::string& task_id, std::string& error, const std::string& account = "", int keep = 0);
    // Sauvegarde complète (onglet Transferts) : catégories cochées → un disque USB ou le NAS.
    bool full_backup(const std::vector<std::string>& categories, const std::string& place_id, std::string& task_id, std::string& error,
                     const std::vector<std::string>& exclude = {}, bool with_vault = true, const std::string& plan_id = "", int keep = 0);
    // « Vérifier l'archive » : relit chaque fichier (SHA-256 du manifeste), en arrière-plan, une à la fois.
    // L'état apparaît dans full_archives() (« check » : running, done/total, missing, bad, at).
    bool full_verify(const std::string& place_id, const std::string& bundle, bool cancel, std::string& error);
    // Tailles par catégorie, calculées en arrière-plan (« computing » tant que ce n'est pas fini).
    Json full_plan();
    void full_write_report(const std::string& place_id, const std::string& bundle, const Json& report);
    // Assistant « Restaurer » d'une sauvegarde complète : archives trouvées (disques, NAS), bilan d'une
    // archive, plan en lecture seule, puis restauration des catégories choisies.
    Json full_archives();
    Json full_report(const std::string& place_id, const std::string& bundle, std::string& error);
    Json full_restore_plan(const std::string& place_id, const std::string& bundle, std::string& error);
    Json full_games(const Json& manifest);  // jeux de l'archive : déjà inscrits ici, retrouvés sur un disque, introuvables
    void full_reregister(const Json& games);
    // Réglages de Backup Center dans une sauvegarde complète (sans mot de passe ni jeton) : écrits avant la copie,
    // lus dans l'archive, puis remis sans rien écraser de plus récent ici (voir full_pbc_apply).
    Json full_pbc_export();
    bool full_attach_vault(std::string& file);  // copie figée du coffre à jour, pour l'archive
public:
    // Menu « Commencer » : sept étapes, chacune avec son état, tirées de ce que le moteur sait déjà (rien lu en plus).
    Json start_steps();
    Json center_update_brief();  // 29/11 : état de la mise à jour de PS5 Center (en mémoire), pour la tuile de l'Accueil
    Json sony_backup_put_back(const Json& body, std::string& error);  // B17 : une copie remise sur une clé USB
    // B8 : trophées d'une sauvegarde complète vers un profil de CETTE console (plan à blanc, remise, retour arrière).
    Json full_trophies(const std::string& place_id, const std::string& bundle, const std::string& from_uid, const std::string& to_uid, std::string& error);
    Json full_trophies_restore(const std::string& place_id, const std::string& bundle, const std::string& from_uid, const std::string& to_uid, const Json& sets, std::string& error);
    Json full_trophies_undo(const std::string& journal, std::string& error);
    bool start_hide(bool hide);  // la carte de l'Accueil : cachée ou remise
    // 2/12 : l'écran de départ commun (GET /start/screen) : ouvert ou non pour cette appli, les écrans qui restent ; look :
    // aussi un coffre ou une sauvegarde complète trouvés ici (seulement tant que l'écran de bienvenue reste à passer).
    Json first_screen(const std::string& app, bool look);
    bool first_seen_add(const std::string& id);  // un écran passé (« Plus tard » compris), pour les deux applis
private:
    void native_sync_init();
    bool native_archive_protected(const std::string& remote) const;
    bool native_archive_configured(const std::string& remote) const;
    void native_enforce_configured_retention();
    bool legacy_task_admitted(const tasks::Task& task, std::string& error) const;
    std::shared_ptr<void> legacy_transfer_reservation_locked();
    bool native_sync_inspect(const Json& config, Json& result, const std::atomic<bool>& stop, std::string& error);
    native_sync::TransferOps native_sync_operations(const Json& config, const std::function<bool()>& window, const std::atomic<bool>& stop);
    bool native_sync_reconcile(const Json& config, const Json& active, const std::function<bool()>& window,
                               const native_sync::Depot::Observation& observed, std::string& error);
    mutable std::mutex native_sync_mu_;
    std::condition_variable native_sync_cv_;
    std::shared_ptr<native_sync::Controller> native_sync_;
    bool native_sync_ready_ = false;
    bool native_sync_stopping_ = false;
    std::size_t native_sync_calls_ = 0;
    std::int64_t full_last_note(const tasks::Task& t);  // dernière sauvegarde complète réussie : date, endroit, coffre joint ; rend sa date (0 : plus ancienne)
    void full_last_verified(std::int64_t at, bool verified);  // le bilan lu (full_report) : « vérifiée » ou non, pour cette sauvegarde-là
    void full_last_load();
    void full_last_save();  // sous full_last_mu_
    std::vector<std::string> full_last_secrets();
    std::mutex full_last_mu_;
    std::int64_t full_last_at_ = 0;
    std::atomic<std::int64_t> full_last_at_copy_{0};  // copie de full_last_at_ pour /status : lue sans verrou, jamais d'attente (aussi dans « busy »)
    bool full_last_vault_ = false;
    std::string full_last_where_;
    bool full_last_verified_ = false;  // le bilan de cette sauvegarde (full_report › verified) ; faux tant qu'il n'est pas lu  // le nom de l'endroit (« USB 0 », « NAS (FTP) ») : jamais une adresse ni un identifiant
    std::vector<std::string> full_last_secrets_;  // fichiers de connexion écartés par la dernière sauvegarde complète : le coffre les garde
    // --- Coffre (vault/vault_engine.cpp, docs/CONCEPTION-coffre.md) : réglages et connexions, chiffrés ---
    struct VaultState;
public:
    Json vault_status();                     // sans aucun secret
    bool vault_exists();
    bool vault_start_seen();
    bool vault_post(const std::string& kind, const Json& body, std::string& id, std::string& error);  // create, change, refresh, find, open, apply
    bool vault_options(const Json& body, std::string& error);
    bool vault_forget();
    bool vault_refresh(bool force, bool copy);  // le coffre suit l'état (aussi avant une sauvegarde complète)
    std::string vault_pending_code();        // code de secours pas encore confirmé (en mémoire seulement, montré à la télé)
    void vault_drop_pending();               // pas confirmé : rien n'a été créé
    void vault_close();
    bool vault_file(std::string& data, std::string& name);
    bool vault_upload(const std::string& data, std::string& name, std::string& error);
private:
    void vault_recover();   // remise coupée au milieu : l'état d'avant revient (avant toute lecture de réglage)
    void vault_init();
    void vault_start();
    void vault_stop();      // 1,5 s au plus, quoi que fasse le fil
    void vault_loop();
    void vault_thread_start_locked();
    void vault_copy();
    bool vault_save_locked();
    bool vault_io(int ms, std::function<void()> fn);
    bool vault_derive(std::function<void()> fn);
    bool vault_target(const std::string& id, struct VaultTarget& t, std::string& error);
    bool vault_places(const Json& in, const Json& known, Json& out, Json& labels, std::string& error);
    std::string vault_signature() const;
    std::string vault_job(const std::string& kind, const Json& body, Json& out);
    std::string vault_find(const Json& body, Json& out);
    std::string vault_open(const Json& body, Json& out);
    std::string vault_apply(const Json& body, Json& out);
    Json vault_collect(bool mega, std::set<std::string>& odd);
    std::shared_ptr<VaultState> vault_;
    std::thread vault_thread_;
    std::mutex vault_make_mu_;
public:
    std::mutex fv_mu_;
    Json fv_ = Json::object();            // place|bundle → état de la dernière vérification
    bool fv_busy_ = false;
    std::atomic<bool> fv_stop_{false};
    bool full_pbc_read(const std::string& place_id, const std::string& bundle, const Json& manifest, Json& out);
    Json full_pbc_preview(const Json& x, bool same_console);
    Json full_pbc_apply(const Json& x, bool same_console, bool force, std::int64_t created, const std::string& safety_dir);
    bool full_restore(const std::string& place_id, const std::string& bundle, const std::vector<std::string>& categories,
                      std::string& task_id, std::string& error, const Json& profiles = Json(), const Json& force_newer = Json(), bool local_reviewed = false);  // force_newer : « Remplacer quand même »
    bool full_manifest(const std::string& place_id, const std::string& bundle, Json& manifest, std::string& error);
    Json full_activate(const std::string& place_id, const std::string& bundle, const std::string& name, std::string& error);
    Json full_details(const std::string& cat);  // avant la sauvegarde : calculé en arrière-plan, gardé 2 min
    Json full_restore_details(const std::string& place_id, const std::string& bundle, const std::string& cat, std::string& error);
    // « Restaurer sur une autre PS5 » : c'est elle qui lit l'archive et restaure ; cette PS5 relaie (plan, détails,
    // lancement, identifiants) et suit ses tâches. Lieu traduit pour elle : un disque d'ici → « peer:<nous>:<disque> »
    // (lu à travers la liaison) ; un NAS ou un nuage → le même appareil enregistré chez elle.
    bool full_peer_place(const std::string& on, const std::string& place_id, std::string& out, std::string& error);
    bool full_on_peer(const std::string& on, const std::string& method, const std::string& path, Json body, Json& out, std::string& error);
    std::string full_match_remote(const Json& want);  // chez elle : l'appareil d'ici qui pointe sur le même dossier
    // « À faire vous-même » après une restauration : chaîne de démarrage (clé USB), identifiants, vidéo et repos,
    // NanoDNS, Lecture à distance. Chaque étape dit quoi faire ; « Vérifier » regarde vraiment (une vraie requête DNS,
    // le port de la Lecture à distance). Rien n'est écrit dans les réglages système.
    Json full_todo(const std::string& place_id, const std::string& bundle, std::string& error);
    // « Copier sur la clé USB » : la chaîne de démarrage de l'archive sur la clé choisie ; ce qui y est déjà est mis
    // de côté (renommé), jamais effacé.
    Json full_todo_usb(const std::string& place_id, const std::string& bundle, const std::string& usb_place, std::string& error);
    Json full_licenses(const std::string& place_id, const std::string& bundle, std::string& error);
    Json full_peer_restore(bool cancel);              // suivi : tâches de la restauration lancée chez elle
    std::mutex fpr_mu_;
    Json fpr_ = Json::object();                       // {on, name, place, first} : la dernière lancée d'ici
    std::map<std::string, std::pair<std::int64_t, Json>> full_details_;  // catégorie → (heure, détails)
    std::set<std::string> full_details_busy_;
    // Sauvegarde PS5 d'un backup remise sur un compte de la console (portage si allow_resign).
    bool restore_save(const std::string& place_id, const std::string& bundle_name, const std::string& user_id, const std::string& title_id,
                      bool allow_resign, std::string& task_id, std::string& error, bool check_only = false, const std::string& source_user_id = "", bool local_reviewed = false);
    bool restore(const std::string& place_id, const std::string& bundle_name, const std::vector<Part>& parts,
                 const std::string& target, std::string& task_id, std::string& error, bool overwrite = false, bool local_reviewed = false);
    // Comparaison de versions d'une sauvegarde PS5 par leur contenu (tâche « inspect_save », saves/inspect.hpp) :
    // body = {title_id, user_id, force?, sources:[{kind:"console"} | {place, bundle}]}.
    bool inspect_save(const Json& body, std::string& task_id, std::string& error);
    // Versions déjà analysées d'un jeu (cache), comparées : GET /api/v2/saves/inspect.
    Json save_inspections(const std::string& title_id, const std::string& user_id);

    // Images de jeux (d'après PS5 Game Compressor ; src/images/engine_images.cpp) :
    // liste des dossiers / images, place nécessaire, création des tâches compress, uncompress, make_image,
    // extract_image, validate_image, read_speed_test, build_ampr_index, set_read_only, transfer.
    Json images_json(bool measure);
    Json image_plan(const Json& body, std::string& error);
    bool image_task(const Json& body, std::string& task_id, std::string& error);

    // Identité et arrêt (fiche /status) : identifiant d'instance aléatoire, arrêt en cours.
    const std::string& instance() const { return instance_; }
    link::Link* link() { return link_.get(); }
    bt::Session* torrents() { return bt_.get(); }
    const std::string& state_dir() const { return dir_; }
    const std::string& app_dir() const { return app_dir_; }
    void set_http_port(std::uint16_t p) { http_port_ = p; }
    const std::string& link_id() const { return link_id_; }
    bool stopping() const { return stopping_since_.load() != 0; }
    void set_stopping() { stopping_since_ = now_unix_engine(); }
    static std::int64_t now_unix_engine();
    Settings settings() const;
    void auto_install_step();
    bool power(const std::string& action, bool force, std::string& error);  // reboot, rest, off
    // « Fichiers » (Transferts) : endroits navigables, contenu d'un dossier, nouveau dossier, copier / déplacer.
    Json files_places();
    bool files_list(const std::string& place, const std::string& path, Json& out, std::string& error);
    bool files_mkdir(const std::string& place, const std::string& path, std::string& error);
    std::string files_copy(const Json& body, std::string& error, bool connect = true);
    std::string storage_copy(const Json& body, std::string& error);  // 2/12 : Stockage › copier un dossier (essai « foldercopy », copie seulement)  // connect : essayer les deux côtés tout de suite (réseau)  // id de la tâche
    std::string files_delete(const Json& body, std::string& error);
    // Désinstaller un jeu de CETTE PS5 (moteur : utilisable à distance par l'autre PS5, puis PS5 Center).
    // body : {title_id, delete_source, confirm:"DESINSTALLER"}. Jeu fermé ; sauvegardes du jeu sauvegardées d'abord ;
    // retiré de la liste de ShadowMountPlus puis désinstallé par lui ; image / dossier supprimés seulement si demandé.
    bool uninstall_game(const Json& body, std::string& error);
    Json uninstall_info(const std::string& title_id);  // par qui, et ce qui peut partir avec (menu « Désinstaller… »)
    bool kraken_owns(const std::string& title_id);
    Json uninstall_status() const;  // id de la tâche ; body.confirm == "SUPPRIMER"
    std::unique_ptr<store::Store> open_files_place(const std::string& id, std::string& error);
    // Bibliothèques de jeux non installés (gamelib.cpp) : dossiers déclarés, lus en fond, index gardé.
    Json gamelib_list();
    Json gamelib_games();
    bool gamelib_add(const std::string& place, const std::string& path, std::string& error);
    bool gamelib_remove(const std::string& place, const std::string& path, std::string& error);
    void gamelib_rescan(const std::string& place, const std::string& path);
    std::string ui_text(const std::string& fr, const std::string& arg = "") const;  // texte traduit (notifications)
    // 4/12 : le catalogue d'une langue (gardé en mémoire après la première lecture ; nul pour le français) et la langue
    // affichée ; le français d'origine d'un texte que ui_text vient de traduire (vide : inconnu).
    static const Json* ui_catalog(const std::string& code);
    std::string ui_code() const;
    static bool ui_source(const std::string& shown, std::string& fr, std::string& arg);
    std::string notice_text(const std::string& s) const;  // un détail de notification, traduit morceau par morceau
    bool set_settings(const Settings&);
    // Lire, changer, écrire les réglages d'un seul tenant : un changement fait par le moteur lui-même (carte masquée,
    // avis donné une fois) ne remet plus en arrière un réglage enregistré entre-temps (29/11).
    bool update_settings(const std::function<void(Settings&)>& change);
    std::recursive_mutex settings_rw_mu_;

    const std::string& token() const { return token_; }
    // Appairage d'un navigateur / téléphone : code à 6 chiffres affiché sur la télé (et dans
    // /data/pbc-backup-center/pair-code), échangé contre un jeton d'appareil.
    const std::string& pair_code() const { return pair_code_; }
    bool pair(const std::string& code, const std::string& name, std::string& device_token, std::string& error);
    bool authorized(const std::string& token) const;
    // Amis (PS5 Center, docs/CONCEPTION-ps5-center-amis.md) : un appareil associé a une portée. « family » (par défaut :
    // tout, comme avant) ou « friend » : seulement ses droits (see, library ; send et receive plus tard), jusqu'à une date.
    // Les droits sont vérifiés ICI, par le moteur qui reçoit la demande, jamais par l'appli.
    struct Access { bool ok = false, is_friend = false; std::string device, name; std::vector<std::string> rights; std::int64_t expires = 0; };
    Access access(const std::string& token) const;
    // Une demande d'ami est-elle permise ? Sinon `why` (« droit manquant », « accès terminé »).
    static bool friend_allows(const Access& a, const std::string& method, const std::string& path, std::string& why);
    Json invite_friend(const Json& body, std::string& error);       // {rights, days (0 : sans fin)} → {code, valid_s, until}
    bool set_friend(const std::string& device, const Json& body, std::string& error);  // changer droits / fin
    void friend_journal(const Access& a, const std::string& what, bool allowed, const std::string& why = "");
    Json friend_journal_json(const std::string& device) const;    // 90 jours, le plus récent d'abord
    // Envois entre amis (docs/CONCEPTION-ps5-center-envoi-amis.md), étape 1 : des PROPOSITIONS, rien n'est transféré.
    // Côté qui reçoit : un ami avec le droit « send » propose (titre, taille) ; la télé prévient ; accepter / refuser ici.
    Json friend_offer_receive(const Access& from, const Json& body, std::string& error);       // POST /friend/offer
    Json friend_offer_state(const Access& from, const std::string& id, std::string& error);    // GET /friend/offer
    bool friend_offer_cancel_in(const Access& from, const std::string& id, std::string& error); // POST /friend/offer-cancel
    bool friend_offer_answer(const std::string& id, bool accept, const std::string& user_id, std::string& error);
    // Côté qui envoie : les PS5 chez qui on est invité (ami), proposer un élément, suivre ses propositions.
    Json guest_of_json();
    Json friend_offer_send(const std::string& instance, const std::string& item_key, std::string& error, bool save_only = false);
    Json friend_offers_json();  // {in: […], out: […]} (états « out » relus chez l'ami, au plus toutes les 10 s)
    // Étape 2 : le transfert d'une proposition ACCEPTÉE. Chez qui reçoit : une demande d'ami hors de ses droits n'est
    // permise que pour cet envoi (son disque, un seul dossier, la taille annoncée, puis la remise / l'installation sur
    // le compte choisi ici) ; `user_override` : compte à imposer dans la demande. Chez qui envoie : lancer l'envoi.
    bool friend_transfer_allows(const Access& a, const std::string& method, const std::string& path, const std::string& place,
                                const std::string& rel, const Json& body, std::uint64_t stream_bytes, std::string& user_override, std::string& why);
    Json friend_offer_start(const std::string& offer_id, std::string& error);
    Json devices_json() const;
    void refresh_peer_places();  // disques des PS5 jumelées (destinations), relus aussi juste après un jumelage
    std::string issue_device_token(const std::string& name);  // appareil ajouté sans code (jumelage mutuel des consoles)
    bool forget_device(const std::string& id);
    std::uint64_t revision() const { return revision_.load() + queue_->revision() + updater_->revision(); }
    // Comme revision(), sans l'avancement des tâches et du téléchargement : inchangée = seules les tâches sont à relire.
    // L'avancement est lu d'abord : une course donne au pire une relecture complète de trop, jamais une de moins.
    std::uint64_t base_revision() const {
        const std::uint64_t p = queue_->progress() + updater_->progress();
        return revision() - p;
    }

private:
    void scan_loop();
    // Synchro « quasi instantanée » : les plans (sauvegardes, parties, applis, DLC) de chaque appareil sont préparés
    // en continu dans un fil à part ; une demande reçoit tout de suite le dernier plan s'il a moins de 20 s, que rien
    // n'a changé depuis (choix, mise à niveau, nouveau scan), sinon il est recalculé.
    void plans_loop();
    std::thread plans_thread_;
    std::string install_job_start(const InstallJobSpec& spec);
    void install_job_run(const std::string& id, InstallJobSpec spec);
    void job_update(const std::string& id, const std::function<void(Json&)>& f, bool persist = false);
    void install_jobs_resume();
    std::string payloads_dir() const;
    static bool tool_protected(const std::string& file);
    std::mutex payloads_mu_;
    void shop_refresh_async();
    void shop_recover();
    void shop_run(const Json& detail);
    void shop_job_set(const std::function<void(Json&)>& f);
    Json shop_installed_locked();
    void shop_installed_save_locked();
    std::mutex shop_job_mu_;
    Json shop_job_, shop_installed_;
    std::atomic<bool> shop_cancel_{false};
    std::thread shop_thread_;
    void shop_load_locked();
    std::string shop_dir() const;
    std::mutex shop_mu_, shop_fetch_mu_;
    bool shop_loaded_ = false;
    Json shop_manifest_, shop_index_, shop_details_ = Json::object();
    std::int64_t shop_sequence_ = 0, shop_at_ = 0, shop_tried_ = 0;
    std::string shop_error_;
    std::atomic<bool> shop_busy_{false};
    bool deploy_resolve(const Json& source, Json& file, std::string& error);
    bool deploy_source(const Json& source, Json& out, std::string& error);
    Json deploy_target_state(const std::string& instance, const std::string& title_id);
    Json deploy_plan_target(const Json& src, const Json& target);
    void deploy_update(const std::string& id, const std::string& instance, const std::function<bool(Json&)>& f);
    void deploy_step(const Json& job);
    void deploy_loop();
    void deploy_load();
    void deploy_save_locked();
    std::string deploy_file() const;
    std::thread deploy_thread_;
    std::mutex deploy_mu_;
    Json deploys_ = Json::array();    // envois, le plus récent d'abord (deploys.json)
    bool pkg_ok_at(const std::string& dst, std::string& why);
    double install_speed(const std::string& step, const std::string& src);
    void learn_speed(const std::string& step, const std::string& src, double bps);
    std::string speeds_file() const;
    std::mutex jobs_mu_;
    Json jobs_ = Json::object();      // id → installation (étapes, état)
    std::mutex speeds_mu_;
    Json speeds_;                     // vitesses mesurées (octets/s) : « copy:<endroit> », « verify », « convert »
    std::atomic<int> jobs_seq_{0};
    void gamelib_loop();
    void gamelib_load();
    void gamelib_save_locked();
    void gamelib_scan(const std::string& place, const std::string& path);
    std::string gamelib_file() const;
    std::thread gamelib_thread_;
    std::mutex gamelib_mu_;
    Json gamelib_;                    // {libs:[{place, path, games, scanned_at, error, rescan}]}
    std::string gamelib_scanning_;    // « place|path » en cours de lecture
    std::atomic<std::uint64_t> gamelib_rev_{0};
    std::mutex plans_mu_;
    struct CachedPlan { Json plan; std::int64_t at = 0; std::uint64_t gen = 0, rev = 0; std::int64_t took_s = 0; };
    std::map<std::string, CachedPlan> plans_cache_;
    std::set<std::string> plans_running_;      // calculs en cours : un seul à la fois par plan
    std::condition_variable plans_cv_;
    std::atomic<std::uint64_t> plans_gen_{0};
public:
    Json plan_cached(const std::string& kind, const std::string& peer, bool full, bool fresh = false);
    Json plan_peek(const std::string& kind, const std::string& peer);  // plan déjà en cache (quel que soit son âge), sinon null
    void plans_invalidate() { ++plans_gen_; }
private:
    void save_items();
    void load_items();
    bool resolve_place(const std::string& place_id, Place& out, std::string& error);

    std::string dir_;             // chemin console
    std::string app_dir_;         // dossier de l'app installée (table des noms Switch…)
    std::string token_;
    std::string pair_code_;
    Json devices_ = Json::array();
    std::int64_t maint_busy_until_ = 0;  // une automatisation à la fois (mise à jour en cours : 30 min)
    Json friend_codes_ = Json::array();
    Json friend_in_ = Json::array(), friend_out_ = Json::array();  // propositions reçues / envoyées (fichiers friend-offers-*.json)
    std::mutex friend_mu_;
    bool friend_loaded_ = false;
    std::atomic<bool> friend_refreshing_{false};  // états « out » relus chez l'ami en arrière-plan
    void friend_load();
    void friend_save();  // invitations d'ami en cours : {code, rights, until, valid_until} (10 min, usage unique)
    mutable std::mutex journal_mu_;
    std::int64_t pair_window_start_ = 0;
    int pair_attempts_ = 0;
    mutable std::mutex mu_;
    std::mutex full_mu_;
    mutable std::mutex uninstall_mu_;
    Json uninstall_status_;
    bool uninstall_running_ = false;
    Json full_cache_;
    std::int64_t full_at_ = 0;
    bool full_busy_ = false;
    std::vector<Item> items_;
    std::vector<Place> places_;
    scan::Scanner scanner_;
    scan::Catalog catalog_;
    mutable std::mutex catalog_mu_;
    scan::TitleDirRecognizer* titles_ = nullptr;
    scan::RomRecognizer* roms_ = nullptr;
    scan::Stats last_scan_;
    std::int64_t scanned_at_ = 0;
    bool scanning_ = false;
    Settings settings_;
    std::unique_ptr<tasks::Queue> queue_;
    std::unique_ptr<Updater> updater_;
    std::unique_ptr<Updater> center_updater_;  // PS5 Center (PPSA99951) : ses fichiers seulement, jamais le moteur qui tourne
    std::unique_ptr<covers::Fetcher> fetcher_;
    std::unique_ptr<store::Remotes> remotes_;
    struct CloudLink { std::string provider, device_code, user_code, url, state = "pending", refresh, account, error, verifier, authorize; int interval = 5;
                       std::int64_t expires = 0, next = 0; std::uint64_t free = 0, total = 0;
                       bool checking = false; };  // une seule question au service à la fois (un code ne sert qu'une fois)
    std::mutex links_mu_;
    std::map<std::string, CloudLink> links_;
    bool take_link(const Json& body, store::Remote& r, std::string& error);  // jeton d'une connexion par code
    std::unique_ptr<plans::Store> plans_;
    std::unique_ptr<progress::Tracker> playtime_;  // notre compteur de temps de jeu par jeu
    std::atomic<bool> night_{false};  // la plage « plein débit la nuit » est en cours (relevé toutes les 30 s)
    bool night_now(const Settings& s) const;
    int dl_rate_kbps(const Settings& s) const;
    void bt_after(const std::string& name, const std::string& dir);  // à la fin d'un téléchargement : copie  // débit de réception : maximum, la nuit, pendant une partie
    std::atomic<bool> game_running_{false};  // un jeu au premier plan (relevé toutes les 30 s) : téléchargements plus lents
    std::shared_ptr<link::Link> link_;  // liaison entre consoles (module réutilisable, docs/PROTOCOLE-link.md)
    std::unique_ptr<bt::Session> bt_;  // BitTorrent (Téléchargements) ; indisponible sur le banc de test du Mac
    bt::Config bt_config(const Settings& s) const;  // Paramètres › Réseau → réglages de la session
    std::string link_id_;
    std::uint16_t http_port_ = 52370;
    std::string shares_out_path() const;
    std::string share_public_host(bool refresh = false);
    Json shares_out_load() const;
    std::string links_path() const;                     // liens MEGA / du service donnés (pour les retrouver)
    void links_note(const Json& rec, bool off);
    void bt_name_note(const std::string& path, const std::string& title);
    // Backups des PS5 jumelées (leurs copies, sur LEURS disques) : relus en arrière-plan toutes les 2 min, jamais pendant
    // une demande. { instance: {name, summary, accounts, at} }.
    Json peer_backups_ = Json::object();
    std::mutex sync_mu_;
    Json sync_status_ = Json::object();   // état de la synchro des copies en cours / dernière
    std::atomic<bool> sync_running_{false}, sync_stop_{false};
    Json parties_status_ = Json::object();  // mise à niveau des parties actives en cours / dernière
    std::atomic<bool> parties_running_{false};
    // Serializes legacy save-sync admission with native-workflow takeover.
    std::recursive_mutex legacy_sync_mu_;
    std::size_t legacy_sync_inflight_ = 0;
    // Set before native setup is accepted and retained until native ownership
    // is explicitly released. Queue admission reads it without lock inversion.
    std::atomic<bool> legacy_save_handoff_blocked_{true};
    std::string auto_last_game_;                       // jeu ouvert au dernier relevé (synchro automatique)
    std::map<std::string, std::int64_t> auto_closed_;  // jeux fermés → heure (la partie part 1 min après)
    std::int64_t auto_night_day_ = 0;                  // jour (heure de la console) de la dernière synchro de nuit
    std::atomic<bool> auto_running_{false};
    std::string plan_game_last_;                       // B25 : jeu ouvert au dernier relevé (plans « après chaque partie »)
    std::map<std::string, std::int64_t> plan_closed_;  // B25 : jeux fermés → heure
    std::atomic<bool> plan_game_busy_{false};
    std::int64_t peer_backups_at_ = 0;
    void refresh_peer_backups();
    // Après une sauvegarde, une restauration ou une comparaison : l'autre PS5 relit nos copies tout de suite
    // (avant : jusqu'à 10 min). Un seul appel en attente à la fois.
    void notify_peers_later();
    std::atomic<bool> notify_pending_{false};
    Json peer_places_ = Json::array();  // disques des PS5 jumelées (destinations « peer:… »), relus toutes les 30 s
    std::int64_t peer_places_at_ = 0;
    std::string peer_online_sig_;  // PS5 jumelées en ligne au dernier rafraîchissement de leurs disques
    mutable std::mutex sends_mu_;
    Json sends_ = Json::object();       // envois vers une autre console : état par envoi
    mutable std::mutex console_name_mu_;
    std::string console_name_;
    bool console_name_system_ = false;  // nom lu dans les réglages de la console (prioritaire)          // « PS5 · <premier compte> », noté par la boucle de relevé               // identifiant stable de cette installation (état « link-id »)
    std::unique_ptr<accounts::Identities> identities_;  // registre des identifiants de compte et de leurs noms
    std::mutex playtime_mu_;
    // Ce que les fils à part gardent d'eux-mêmes : ils peuvent revenir après le moteur (family.cpp, notices.cpp, help.cpp).
    struct Small {  // un petit fichier de réglages, lu une fois (dans un fil à part), écrit par AsyncWriter
        std::mutex mu;
        std::string path;
        Json data;
        bool loaded = false;
    };
    std::shared_ptr<AsyncWriter> writer_ = std::make_shared<AsyncWriter>();
    std::shared_ptr<Small> night_s_ = std::make_shared<Small>(), family_s_ = std::make_shared<Small>(), features_s_ = std::make_shared<Small>(), notices_s_ = std::make_shared<Small>();
    std::shared_ptr<std::atomic<bool>> in_game_ = std::make_shared<std::atomic<bool>>(false);
    static void small_read(Small& s);
    static bool small_ready(const std::shared_ptr<Small>& s, Gate& g, int ms);  // faux : pas lu à temps
    void family_tick(std::int64_t now, const std::string& run = {});
    // 29/11 (cap du propriétaire) : un jeu bloqué est fermé tout de suite. Relevé toutes les 2 s, seulement s'il existe au moins
    // un jeu bloqué et que la fermeture douce est allumée ; joueur inconnu : bloqué si un des profils le bloque.
    void family_block_watch(std::int64_t now);
    void family_note_close(std::int64_t now, const std::string& user, const std::string& tid, const std::string& why);
    std::string fam_block_tid_, fam_seen_tid_;  // le jeu bloqué déjà fermé (et dit), le dernier jeu vu (journal : une ligne par changement)
    std::int64_t fam_block_at_ = 0;
    // C21 : la fermeture douce en cours (seul le fil du moteur s'en sert, dans family_tick).
    struct FamilyClose { std::string user, tid, why; std::int64_t deadline = 0, close_at = 0, wait_since = 0; bool warned5 = false, warned0 = false; };
    // C21 P5 : l'horloge du contrôle parental (fil du moteur seulement) : la dernière heure murale et la dernière heure qui ne
    // recule pas, la dernière écriture de l'heure sûre, et le temps joué mesuré par le moteur.
    std::int64_t fam_wall_ = 0, fam_steady_ = 0, fam_saved_ = 0, fam_play_steady_ = 0;
    std::string fam_play_user_;
    FamilyClose family_close_;
    void family_close_tick(std::int64_t now, const std::string& user, const std::string& tid, const Json& rule, std::int64_t limit, std::int64_t played, bool only_blocked = false);
    void family_blocked_off(const std::string& user, const std::string& tid, std::int64_t now);  // 29/11 : bloqué, fermeture douce coupée : le dire
    std::string fam_blocked_said_;  // jeu, joueur, jour déjà dits (boucle du moteur seulement)
    void events_tick(const std::string& run, std::int64_t now);
    void uptime_tick(std::int64_t now);
    std::shared_ptr<Small> uptime_s_ = std::make_shared<Small>();
    // vivant.cpp : le dernier lancement ; C29g : « saving » = la copie des parties d'abord (task), puis le lancement.
    struct LaunchS { std::mutex mu; std::string state = "idle", title_id, task, game, why, user; std::int64_t at = 0, since = 0, polled = 0; bool already = false; };  // already (0.6.15) : déjà ouverte, mise au premier plan
    bool launch_now(const std::string& title_id, std::string& error, bool after_save);
    struct RpPairS { std::mutex mu; std::string state = "idle", why, instance, console, user; unsigned reason = 0; std::int64_t at = 0; int server_type = -1; std::string stream; };
    std::shared_ptr<RpPairS> rp_pair_s_ = std::make_shared<RpPairS>();
    std::shared_ptr<RpPairS> rp_test_s_ = std::make_shared<RpPairS>();  // essai de session (lot A)
    struct RpStore { std::mutex mu; };  // remoteplay-hosts.json : un écrivain à la fois
    std::shared_ptr<RpStore> rp_store_ = std::make_shared<RpStore>();
    std::mutex recap_mu_;
    std::map<std::string, std::pair<std::int64_t, Json>> recap_cache_;  // période → (calculé à, bilan)
    struct WatchAsks { std::mutex mu; Json list = Json::array(); };  // C22 : les demandes reçues (60 s chacune)
    std::shared_ptr<WatchAsks> watch_asks_ = std::make_shared<WatchAsks>();
    struct WatchState {  // C22 : ce que cette PS5 regarde (un seul à la fois)
        std::mutex mu;
        std::string state = "idle", reason, instance, name;
        std::int64_t frames = 0, last_frame = 0, since = 0;
        int q = 720, fd = -1;
        std::shared_ptr<std::atomic<bool>> stop;
        bool tv = false, opened = false;  // C29e : l'appli télé reçoit les images elle-même ; opened : la session ouverte pour regarder
    };
    void watch_close_if_alone(const std::shared_ptr<WatchState>& w, const std::shared_ptr<std::atomic<bool>>& stop);
    std::shared_ptr<WatchState> watch_ = std::make_shared<WatchState>();
    std::mutex play_mu_;
    // C29d : les manettes virtuelles des invités 2 à 4 (vpad.cpp) : un fil par session, l'essai « multipad » allumé.
    struct VpadState { std::mutex mu; std::string status = "off"; std::vector<int> slots; std::shared_ptr<std::atomic<bool>> quit; };
    std::shared_ptr<VpadState> vpad_ = std::make_shared<VpadState>();
    void vpad_start(const std::shared_ptr<play::Server>& srv);
    Json vpad_state();
    std::shared_ptr<play::Server> play_;  // nul tant que personne n'a lancé « Jouer dans la page » ; partagé avec le fil de la session
    std::shared_ptr<std::atomic<bool>> play_live_stop_;  // lot C : arrête la session Takion en direct
    std::shared_ptr<LaunchS> launch_s_ = std::make_shared<LaunchS>();
    struct SwitchS {  // switch_center.cpp : envois en mémoire (les 30 derniers), fichiers publiés, association d'Akira
        struct File { std::string tag, version, sha256; };
        std::mutex mu;
        Json jobs = Json::array();
        bool worker = false;
        std::map<std::string, std::pair<std::int64_t, Json>> releases;  // appli → (lu à, dernière version publiée)
        std::map<std::string, File> files;                             // appli → .nro téléchargé sur la PS5
        Json setup;  // la dernière configuration « jouer à distance » (étapes)
        std::string local_version(const std::string& app, const Json& rel);
    };
    std::shared_ptr<SwitchS> switch_s_ = std::make_shared<SwitchS>();
    struct PhoneS { std::mutex mu; std::string state = "idle", pin, user, account, address, console; std::int64_t at = 0, until = 0; std::uint64_t serial = 0; };
    std::shared_ptr<PhoneS> phone_s_ = std::make_shared<PhoneS>();
    bool switch_release(const std::string& app, Json& rel, std::string& error);
    bool switch_fetch(const std::shared_ptr<SwitchS>& s, const Json& rel, const std::string& app, std::string& host, std::string& err);
    std::string switch_run(const std::shared_ptr<SwitchS>& s, const Json& job, std::string& err, std::string& code);
    void switch_update(const std::shared_ptr<SwitchS>& s, const std::string& id, const std::function<void(Json&)>& f);
    void switch_worker(std::shared_ptr<SwitchS> s);
    struct SetupPs5 { std::string instance, name, ip, arsenal_ip; std::vector<std::pair<std::string, std::string>> accounts; };  // (account_id, nom)
    void switch_step(const std::shared_ptr<SwitchS>& s, std::size_t i, const char* state, const std::string& why);
    void switch_setup_run(std::shared_ptr<SwitchS> s, store::Remote r, std::vector<SetupPs5> ps5s, std::map<std::string, std::string> pins);
    bool uptime_open_ = false;
    std::int64_t uptime_written_ = 0;
    std::shared_ptr<Small> events_s_ = std::make_shared<Small>();
    std::string ev_prev_game_;
    std::set<std::string> ev_usb_;
    std::map<std::string, std::pair<bool, std::int64_t>> ev_peers_;  // en ligne, hors ligne depuis
    std::map<std::string, std::string> ev_waiting_;                   // règle → détail, attend la fin d'une partie
    std::uint64_t ev_tasks_rev_ = 0;
    std::int64_t ev_tasks_at_ = 0;
    std::map<std::string, std::pair<std::int64_t, int>> ev_plan_fail_;  // (c) par plan : le premier échec signalé, et combien depuis
    bool ev_primed_ = false;
    std::int64_t ev_game_since_ = 0;                 // la partie en cours a commencé (vue par la boucle)
    std::map<std::string, std::int64_t> ev_fired_;  // règle (et PS5) → déclenchée pour cette partie ou cette absence
    std::int64_t ev_grave_disk_ = 0;                   // dernière alerte grave « disque » (boucle du moteur)
    std::atomic<std::int64_t> health_hot_at_{0};      // dernière alerte grave « chaleur » (fils HTTP)
    std::atomic<int> ev_refused_{0};  // règles qui n'ont pas pu agir en 24 h (/status « rules_refused », « À faire »)
    static bool notices_filter(Small& s, AsyncWriter& w, bool in_game, std::int64_t off, const std::string& title, const std::string& detail);
    void notices_start();
    bool accounts_bounded(std::vector<std::pair<std::string, std::string>>& out, std::vector<std::string>* ids = nullptr);  // {identifiant local, nom}
    std::mutex gallery_mu_, trophies_mu_;
    bool gallery_present_ = false;
    bool gallery_read_locked();
    Json gallery_items_ = Json::array(), gallery_thumbs_ = Json::object();
    std::int64_t gallery_at_ = 0, trophies_at_ = 0;
    Json trophies_ = Json::object(), trophy_sets_ = Json::object();
    std::string trophies_lang_;
    std::int64_t utc_offset() const;                       // décalage local de la console (s)
    std::vector<std::string> plan_items(const plans::Plan& p);  // éléments visés (règle + liste)
    void apply_retention(const std::string& folder_place, const std::string& item_key, int keep);
    // Index des appareils réseau gardé 2 min (la vue par compte se relit souvent).
    std::map<std::string, std::pair<std::int64_t, Json>> remote_index_;
    std::map<std::string, int> remote_fail_;  // lectures ratées de suite par appareil (sous remote_index_mu_)
    std::mutex remote_index_mu_;
    std::string instance_;
    std::atomic<std::int64_t> stopping_since_{0};
    std::set<std::string> remote_fetching_;      // appareils en cours de lecture
    std::condition_variable remote_index_cv_;
    Json remote_index(const std::string& id, bool fresh = false);
    Json remote_index_cached(const std::string& id);  // sans attendre : dernière liste connue, relue en arrière-plan
    // Résumé des sauvegardes : un seul calcul à la fois par vue, en arrière-plan ; les demandes simultanées (télé,
    // page web, autre PS5) partagent ce calcul. Tant que rien n'a changé (même révision), le dernier résultat est
    // redonné tout de suite ; sinon on attend le nouveau quelques secondes au plus, puis on rend le dernier connu
    // marqué « updating » (l'écran redemande peu après). Gardé sur disque : juste après un démarrage, pas d'écran vide.
    struct SummaryMemo { std::uint64_t rev = 0; Json value; bool busy = false; };
    void summary_memo_load();
    // Parties restaurées : « compte|jeu » → heure de la restauration. Tant que la partie de la console n'a pas changé
    // depuis, elle EST la copie restaurée : ni « à sauvegarder » ni « plus récente » (l'heure du fichier = la restauration).
    // Chaque restauration : quand, et depuis quelle copie (lieu + dossier ; vides si inconnus). Une copie faite d'une
    // partie restaurée sans la rejouer porte l'heure de la restauration : elle prend l'heure de la partie d'origine.
    struct Restored { std::int64_t at = 0; std::string place, bundle; };
    std::map<std::string, std::vector<Restored>> restored_;
    std::mutex restored_mu_;
    void restored_load();
    void restored_note(const std::string& key, const Restored& r);
    Json restores_json();  // pour l'autre PS5 : restaurations faites ici (compte PSN, jeu, heure)
    void summary_memo_save();
    std::map<std::string, SummaryMemo> summary_memo_;
    std::mutex summary_mu_;
    std::mutex trashed_mu_;
    std::mutex apps_err_mu_;
    std::map<std::string, std::string> apps_err_;  // 0.6.18 : la dernière installation ratée de chacune de nos applis (montrée dans /apps/suite)
    // 3.2.65 : une écriture à la fois dans un même dossier, même atteint par deux accès (FTP et WebDAV d'un même NAS) :
    // Corbeille, remise d'un jour, suppression. Récursif : la remise d'un jour remet ses copies une à une.
    std::mutex folder_mu_map_;
    std::map<std::string, std::unique_ptr<std::recursive_timed_mutex>> folder_mu_;
    std::recursive_timed_mutex& folder_write_mu(const std::string& place_id);
    // 3.2.66 : le repère de dossier d'un accès réseau, lu (écrit s'il manque) et noté au journal ; une fois par accès et par
    // démarrage depuis Appareils (jamais au démarrage) ; coupé par le fichier <état>/no-folder-probe.
    void folder_marker(const std::string& id, store::Store& st, const std::string& root);
    void folder_probe_once(const std::string& id);
    std::mutex probed_mu_;
    std::set<std::string> probed_;
    bool folder_write_lock(std::unique_lock<std::recursive_timed_mutex>& l, const std::string& place_id, std::string& error);
    std::set<std::string> trashed_recent_;  // 3.2.63 : « endroit|copie » mises à la Corbeille depuis le démarrage (le résumé gardé peut les montrer encore)
    // Sauvegarde Sony (sony_backup.cpp) : relevé « avant », confirmations, tailles vues (stabilité)
    std::mutex sony_mu_;
    bool sony_loaded_ = false;
    Json sony_state_ = Json::object();
    std::map<std::string, std::pair<std::uint64_t, std::int64_t>> sony_seen_;
    std::string sony_state_path() const;
    void sony_state_load_locked();
    std::condition_variable summary_cv_;
    Json backups_summary_compute(const std::string& account, bool with_peers);
    std::thread scan_thread_;
    std::atomic<bool> quit_{false};
    std::atomic<bool> scan_requested_{true};
    std::atomic<std::uint64_t> revision_{1};
    std::int64_t started_at_ = 0, last_uptime_ = 0;
};

bool copy_store_tree(store::Store& src, const std::string& from, store::Store& dst, const std::string& to, std::atomic<std::int64_t>& done,
                     const std::atomic<bool>& stop, std::string& err);

}  // namespace pbc
