#include "../src/native_sync_engine.cpp"

#include <cstdlib>
#include <iostream>

namespace {
struct Fixture {
    bool ps4 = false;
    std::uint64_t account = 0;
    std::string title;
} fixture;
pbc::Engine* engine_roots[1] = {};
pbc::store::FtpConfig connected_config;
unsigned connections = 0;
bool connection_fails = false;
unsigned image_inspections = 0;
std::function<void()> during_connection;
void check(bool ok, const char* why) { if (!ok) { std::cerr << why << '\n'; std::exit(1); } }
void write(const std::string& path, const std::string& value) {
    check(pbc::fs::write_atomic(pbc::fs::host(path), value), "inspection fixture write failed");
}
}  // namespace

namespace pbc {
// Inspection uses the real Engine without starting its threads or remote services.
Engine::Engine(std::string directory, std::string application) : dir_(std::move(directory)), app_dir_(std::move(application)) {}
namespace titles { std::string name(const std::string&) { return {}; } }
namespace store {
std::unique_ptr<Store> smb(const FtpConfig& config, std::string& error) {
    ++connections; connected_config = config;
    auto concurrent_edit = std::move(during_connection);
    if (concurrent_edit) concurrent_edit();
    if (connection_fails) { error = "fixture transport unavailable"; return nullptr; }
    return local();
}
}  // namespace store
namespace saves {
Json inspect_images(const std::vector<std::string>& paths, std::string&, const std::atomic<bool>*, const backup::ProgressFn&) {
    ++image_inspections;
    Json images = Json::array();
    for (const auto& path : paths) {
        Json image = Json::object(); image.set("name", std::string(fs::basename(path))); image.set("fingerprint", restore_file_hash(path));
        image.set("platform", fixture.ps4 ? "PS4" : "PS5"); image.set("title_id", fixture.title);
        image.set("save_format", fixture.ps4 ? "obs" : "ppr"); image.set("app_version", "01.00");
        image.set("owner_fields_known", true); image.set("owner_parameters_valid", true); image.set("owner_user_id", 1);
        char account[17]; std::snprintf(account, sizeof account, "%016llx", static_cast<unsigned long long>(fixture.account));
        image.set("owner_account_id", account); images.push(image);
    }
    return images;
}
}  // namespace saves
}  // namespace pbc

extern "C" int gc_probe_running_title(char out[16]) { out[0] = 0; return 0; }

namespace {
struct InspectAccess {
    using type = bool (pbc::Engine::*)(const pbc::Json&, pbc::Json&, const std::atomic<bool>&, std::string&);
    friend type access(InspectAccess);
};
template<class Tag, typename Tag::type Method> struct Access { friend typename Tag::type access(Tag) { return Method; } };
template struct Access<InspectAccess, &pbc::Engine::native_sync_inspect>;
struct RemotesAccess {
    using type = std::vector<pbc::store::Remote> pbc::store::Remotes::*;
    friend type access(RemotesAccess);
};
template struct Access<RemotesAccess, &pbc::store::Remotes::list_>;
struct NativeControllerAccess {
    using type = std::shared_ptr<pbc::native_sync::Controller> pbc::Engine::*;
    friend type access(NativeControllerAccess);
};
template struct Access<NativeControllerAccess, &pbc::Engine::native_sync_>;
struct NativeReadyAccess {
    using type = bool pbc::Engine::*;
    friend type access(NativeReadyAccess);
};
template struct Access<NativeReadyAccess, &pbc::Engine::native_sync_ready_>;
struct LegacyBlockedAccess {
    using type = std::atomic<bool> pbc::Engine::*;
    friend type access(LegacyBlockedAccess);
};
template struct Access<LegacyBlockedAccess, &pbc::Engine::legacy_save_handoff_blocked_>;
struct LegacyMutexAccess {
    using type = std::recursive_mutex pbc::Engine::*;
    friend type access(LegacyMutexAccess);
};
template struct Access<LegacyMutexAccess, &pbc::Engine::legacy_sync_mu_>;
struct LegacyInflightAccess {
    using type = std::size_t pbc::Engine::*;
    friend type access(LegacyInflightAccess);
};
template struct Access<LegacyInflightAccess, &pbc::Engine::legacy_sync_inflight_>;
struct LegacyReservationAccess {
    using type = std::shared_ptr<void> (pbc::Engine::*)();
    friend type access(LegacyReservationAccess);
};
template struct Access<LegacyReservationAccess, &pbc::Engine::legacy_transfer_reservation_locked>;
struct LegacySaveGateAccess {
    using type = bool (pbc::Engine::*)() const;
    friend type access(LegacySaveGateAccess);
};
template struct Access<LegacySaveGateAccess, &pbc::Engine::legacy_save_sync_allowed>;
struct NativeArchiveConfiguredAccess {
    using type = bool (pbc::Engine::*)(const std::string&) const;
    friend type access(NativeArchiveConfiguredAccess);
};
template struct Access<NativeArchiveConfiguredAccess, &pbc::Engine::native_archive_configured>;
struct LegacyTaskAdmissionAccess {
    using type = bool (pbc::Engine::*)(const pbc::tasks::Task&, std::string&) const;
    friend type access(LegacyTaskAdmissionAccess);
};
template struct Access<LegacyTaskAdmissionAccess, &pbc::Engine::legacy_task_admitted>;
struct ControllerConfigAccess {
    using type = pbc::Json pbc::native_sync::Controller::*;
    friend type access(ControllerConfigAccess);
};
template struct Access<ControllerConfigAccess, &pbc::native_sync::Controller::config_>;

using pbc::Json;
void legacy_handoff_gate_tests() {
    // Inspect the real Engine boundary without starting threads or storage services.
    auto* engine = engine_roots[0];
    check(engine != nullptr, "inspection fixture keeps a real Engine available for handoff checks");
    check(!(engine->*access(LegacySaveGateAccess{}))(), "legacy save work fails closed before native startup publishes its state");
    check((engine->*access(NativeArchiveConfiguredAccess{}))("smb-native") == false,
          "startup retention guard does not rewrite plans before native configuration is known");
    check(engine->legacy_inbound_save_restore_allowed(true) && !engine->legacy_inbound_save_restore_allowed(false),
          "local manual restore remains available while network legacy restore fails closed during startup");
    (engine->*access(NativeReadyAccess{})) = true;
    (engine->*access(LegacyBlockedAccess{})).store(false);
    check((engine->*access(LegacySaveGateAccess{}))(), "initialized native startup with no configured workflow leaves legacy save work available");
    check(engine->legacy_inbound_save_restore_allowed(true) && engine->legacy_inbound_save_restore_allowed(false),
          "initialized native startup without a workflow leaves local and network legacy restore available");
    auto controller = std::make_shared<pbc::native_sync::Controller>("/legacy-gate-state", "console-test-001", pbc::native_sync::ControllerHooks{});
    (controller.get()->*access(ControllerConfigAccess{})).set("remote_id", "smb-native");
    (controller.get()->*access(ControllerConfigAccess{})).set("enabled", false);
    (engine->*access(NativeControllerAccess{})) = std::move(controller);
    (engine->*access(LegacyBlockedAccess{})).store(true);
    check(!(engine->*access(LegacySaveGateAccess{}))(), "a paused configured native workflow still blocks legacy timestamp-based save sync");
    check((engine->*access(NativeArchiveConfiguredAccess{}))("smb-native") &&
              !(engine->*access(NativeArchiveConfiguredAccess{}))("smb-other"),
          "only a known participating archive rewrites plan retention to unlimited");
    check(engine->legacy_inbound_save_restore_allowed(true) && !engine->legacy_inbound_save_restore_allowed(false),
          "local manual restore survives native takeover while every network legacy restore is blocked");
    auto admitted = [&](pbc::tasks::Task task) {
        std::string error;
        return (engine->*access(LegacyTaskAdmissionAccess{}))(task, error);
    };
    pbc::tasks::Task restore_save; restore_save.type = pbc::tasks::Type::restore_save;
    check(!admitted(restore_save), "native takeover pauses an unreviewed queued restore-save task");
    restore_save.request.set("legacy_manual_reviewed", true);
    check(admitted(restore_save), "a locally reviewed queued restore-save task remains an explicit manual action");
    restore_save.request = Json::object(); restore_save.request.set("check_only", true);
    check(admitted(restore_save), "check-only queued inspection remains available during native takeover");
    pbc::tasks::Task generic; generic.type = pbc::tasks::Type::restore; Json parts = Json::array(); parts.push("save"); generic.request.set("parts", parts);
    check(!admitted(generic), "generic queued restore carrying saves is paused by native takeover");
    parts = Json::array(); parts.push("app"); generic.request.set("parts", parts);
    check(admitted(generic), "generic queued restore without saves remains available");
    pbc::tasks::Task full; full.type = pbc::tasks::Type::restore; Json categories = Json::array(); categories.push("saves"); full.request.set("categories", categories);
    check(!admitted(full), "save-bearing full restore stays paused during native takeover");
    categories = Json::array(); categories.push("games"); full.request.set("categories", categories);
    check(admitted(full), "full restore scoped away from saves remains available");
    parts = Json::array(); parts.push("save"); full.request.set("parts", parts);
    check(!admitted(full), "a malformed full-restore task cannot smuggle an explicit save part past its categories");
    full.request.set("parts", Json::array());
    categories = Json::array(); categories.push("saves"); full.request.set("categories", categories);
    full.request.set("verified_transaction", true);
    check(admitted(full), "native verified transaction is not mistaken for a legacy restore");
    (engine->*access(NativeControllerAccess{})).reset();
}
void legacy_handoff_archive_tests() {
    Json manifest = Json::object(), components = Json::array();
    Json game = Json::object(); game.set("part", "app"); components.push(game);
    manifest.set("components", components);
    check(!pbc::native_sync::archive_has_save_component(manifest),
          "a game-only archive does not consume the native save handoff boundary");
    Json save = Json::object(); save.set("part", "save"); components.push(save); manifest.set("components", components);
    check(pbc::native_sync::archive_has_save_component(manifest),
          "a bundled save is recognized before game installation can mutate the console");
    check(!pbc::native_sync::archive_has_save_component(Json::object()),
          "a malformed archive cannot invent a save component");
    check(!pbc::native_sync::legacy_inbound_save_restore_allowed(false, false) &&
              pbc::native_sync::legacy_inbound_save_restore_allowed(true, false) &&
              pbc::native_sync::legacy_inbound_save_restore_allowed(false, true),
          "network legacy restore fails closed while local reviewed and legacy-compatible paths remain explicit");
}
void legacy_handoff_reservation_tests() {
    auto* engine = engine_roots[0];
    std::shared_ptr<void> reservation;
    {
        std::lock_guard<std::recursive_mutex> lock(engine->*access(LegacyMutexAccess{}));
        reservation = (engine->*access(LegacyReservationAccess{}))();
        check((engine->*access(LegacyInflightAccess{})) == 1,
              "legacy transfer reservation is visible to native takeover before network work begins");
    }
    check((engine->*access(LegacyInflightAccess{})) == 1,
          "legacy transfer reservation survives after admission releases its mutex");
    reservation.reset();
    check((engine->*access(LegacyInflightAccess{})) == 0,
          "legacy transfer reservation releases only after the asynchronous transfer finishes");
}
void destination_tests() {
    pbc::store::Remotes remotes("/unused-fixture-remotes.json");
    auto& registered = remotes.*access(RemotesAccess{});
    pbc::store::Remote selected; selected.id = "remote-fixture"; selected.type = "smb";
    selected.ftp.host = "NAS.Example"; selected.ftp.port = 0; selected.ftp.root = "/Share/private";
    selected.ftp.user = "backup"; selected.ftp.password = "fixture-original";
    registered = {selected};
    Json config = Json::object(); config.set("remote_id", selected.id); config.set("destination_identity", pbc::destination_identity(selected));
    config.set("private_root", selected.folder()); config.set("depot_root", "/Share/native-save-sync");
    bool window_open = true;
    const auto window = pbc::destination_window(remotes, config, [&] { return window_open; });
    std::string error;
    check(window() && pbc::native_storage(remotes, config, error) && connected_config.account == selected.id &&
        connected_config.host == selected.ftp.host, "native storage opens the validated remote with its stable account ID");
    registered[0].ftp.user = "rotated-user"; registered[0].ftp.password = "fixture-rotated"; registered[0].ftp.domain = "rotated-domain";
    registered[0].name = "Renamed destination";
    check(window() && pbc::native_storage(remotes, config, error) && connected_config.user == "rotated-user" &&
        connected_config.password == "fixture-rotated" && connected_config.domain == "rotated-domain", "credential rotation and cosmetic changes preserve destination identity");
    registered[0] = selected; registered[0].ftp.host = "nas.example"; registered[0].ftp.port = 445;
    check(window() && pbc::native_storage(remotes, config, error), "host case and default SMB port retain the same destination");
    registered[0] = selected; registered[0].ftp.root = selected.folder();
    check(window() && pbc::native_storage(remotes, config, error), "choosing the same private archive folder does not change its identity");
    for (const std::string change : {"host", "port", "share", "private", "protocol", "anonymous", "password", "missing"}) {
        registered = {selected};
        if (change == "host") registered[0].ftp.host = "other.example";
        if (change == "port") registered[0].ftp.port = 1445;
        if (change == "share") registered[0].ftp.root = "/Other/private";
        if (change == "private") registered[0].ftp.root = "/Share/other-private";
        if (change == "protocol") registered[0].type = "ftp";
        if (change == "anonymous") registered[0].ftp.user = "anonymous";
        if (change == "password") registered[0].ftp.password.clear();
        if (change == "missing") registered.clear();
        const unsigned before = connections;
        check(!window() && !pbc::native_storage(remotes, config, error) && connections == before && !error.empty(), "changed or unreadable destinations close live authority before any transport opens");
    }
    registered = {selected}; auto unbound = config; unbound.set("destination_identity", "");
    const unsigned before = connections;
    check(!pbc::native_storage(remotes, unbound, error) && connections == before, "an unbound saved configuration cannot authorize a destination");
    window_open = false; check(!window(), "destination binding cannot reopen a closed incoming window"); window_open = true;
    during_connection = [&] { registered[0].ftp.host = "replacement.example"; registered[0].ftp.root = "/Other/private"; };
    auto storage = pbc::native_storage(remotes, config, error);
    check(storage && connected_config.host == selected.ftp.host && connected_config.root == selected.ftp.root &&
        connected_config.account == selected.id && !window(), "an edit during connect cannot redirect a captured remote and immediately revokes live authority");
    const unsigned captured = connections;
    check(!pbc::native_storage(remotes, config, error) && connections == captured, "subsequent callbacks reject the edited remote instead of reopening by ID");
    registered = {selected}; connection_fails = true;
    check(!pbc::native_storage(remotes, config, error) && error == "fixture transport unavailable", "transport errors propagate without reopening another endpoint");
    connection_fails = false;
}

Json plan(const Json& observed, bool baseline, bool remote, const Json& preferences = Json::object(), bool depot_changed = false) {
    const std::string console = "console-test-001", person = "profile-test-001", other = "console-test-002";
    auto depot = pbc::native_sync::initial_depot(), inventories = Json::object();
    auto inventory = Json::object(); inventory.set("complete", true); inventory.set("accounts", pbc::accounts::to_json(pbc::accounts::list()));
    inventories.set(console, inventory); inventories.set(other, inventory); depot.set("inventories", inventories);
    auto profiles = Json::array(), profile = Json::object(), members = Json::array();
    for (const auto& endpoint : {console, other}) {
        auto member = Json::object(); member.set("console_id", endpoint); member.set("user_id", "00000001"); members.push(member);
    }
    profile.set("id", person); profile.set("confirmed", true); profile.set("members", members); profiles.push(profile); depot.set("profiles", profiles);
    std::string error; check(pbc::native_sync::validate_profiles(profiles, inventories, error), "valid explicit fixture mapping required");
    const auto save = observed["saves"][0];
    const auto key = pbc::native_sync::save_key(person, fixture.ps4 ? "PS4" : "PS5", fixture.title);
    if (remote) {
        auto saves = Json::object(), incoming = save; incoming.set("profile_id", person); incoming.set("database_verified", true);
        if (depot_changed) incoming.set("fingerprint", std::string(64, 'b'));
        saves.set(key, incoming); depot.set("saves", saves);
    }
    if (baseline) {
        auto baselines = Json::object(), own = Json::object(), value = Json::object();
        value.set("fingerprint", save["fingerprint"]); value.set("fingerprint_version", 1); own.set(key, value); baselines.set(console, own); depot.set("baselines", baselines);
    }
    return pbc::native_sync::make_plan(console, depot, observed, preferences, Json::object(), true)["rows"][0];
}

unsigned validation_report_tests(const std::string& host_root) {
    unsigned cases = 0;
    for (const bool ps4 : {false, true}) for (const bool zero : {false, true}) {
        fixture = {ps4, zero ? 0u : 0x1234u, ps4 ? "CUSA00001" : "PPSA00001"};
        pbc::fs::set_host_root(host_root + (ps4 ? "/ps4" : "/ps5") + (zero ? "-zero" : "-nonzero"));
        const std::string path = "/state/native-sync/validation-reports.json", platform = ps4 ? "PS4" : "PS5", person = "profile-test-001";
        write("/app/pbc-engine2.elf", "synthetic engine artifact");
        write("/user/home/00000001/username.dat", "Same name");
        write("/user/home/00000001/pbc-test-account-id", zero ? "0x0000000000000000" : "0x0000000000001234");
        write("/user/home/00000002/username.dat", "Same name"); write("/user/home/00000002/pbc-test-account-id", "0x0000000000004321");
        Json capability = Json::object(); capability.set("user_id", "00000001");
        capability.set("account_status", zero ? "confirmed_zero" : "known_nonzero"); capability.set("account_id", zero ? "0000000000000000" : "0000000000001234");
        for (const char* key : {"ownership", "database", "gameplay", "recovery"}) capability.set(key, true);
        Json reports = Json::object(); reports.set("version", 1); reports.set("console_id", "console-test-001");
        reports.set("engine_version", pbc::engine_version); reports.set("official_engine_sha256", pbc::saves::restore_file_hash("/app/pbc-engine2.elf")); reports.set("release_channel", "stable");
        const auto with_capability = [&](Json value, const Json& proof, const std::string& format) {
            Json platforms = Json::object(), profiles = Json::object(); platforms.set(format, proof); profiles.set(person, platforms); value.set("profiles", profiles); return value;
        };
        reports = with_capability(reports, capability, platform);
        Json observed = Json::object(), save = Json::object(), complete = Json::array(), saves = Json::array(), slots = Json::array();
        complete.push("00000001"); slots.push("slot"); save.set("user_id", "00000001"); save.set("platform", platform); save.set("title_id", fixture.title);
        save.set("format", ps4 ? "ps4-pfs-v1" : "ps5-pfs-v1"); save.set("inspection", "ok"); save.set("fingerprint_version", 1); save.set("fingerprint", std::string(64, 'a'));
        save.set("slots", slots); save.set("ownership_verified", true); save.set("database_verified", true); saves.push(save);
        observed.set("saves", saves); observed.set("complete_users", complete); observed.set("game_state", "idle");
        const auto inspect = [&](bool allowed, const std::string& reason) {
            Json preferences = Json::object(); preferences.set("validated", pbc::native_validation_reports("/state", "/app", "console-test-001"));
            const auto row = plan(observed, true, true, preferences, true); ++cases;
            if ((row["action"].as_string() == "pull") != allowed) std::cerr << reason << ": planned " << row["action"].as_string() << ' ' << row["blocker"].as_string() << '\n';
            check(allowed ? row["action"].as_string() == "pull" : row["action"].as_string() == "blocked" && row["blocker"].as_string() == "platform_validation_required", reason.c_str());
        };
        const auto assess = [&](const Json& value, bool allowed, const std::string& reason) {
            std::string error; check(pbc::saves::restore_write_journal(path, value, error), "write private hardware-report fixture"); inspect(allowed, reason);
        };
        inspect(false, "missing report blocks incoming work");
        assess(reports, true, "matching stable report permits the intended profile and platform");
        auto prerelease = reports; prerelease.set("release_channel", "prerelease");
        assess(prerelease, false, "prerelease report cannot validate an existing profile");
        auto trial = capability; trial.set("trial_profile", true);
        for (const char* key : {"ownership", "database", "gameplay"}) trial.set(key, false);
        assess(with_capability(prerelease, trial, platform), true, "explicit fresh-profile prerelease trial uses the guarded trial path");
        trial.set("official_prerelease", true); assess(with_capability(reports, trial, platform), false, "a stable report cannot forge prerelease authority");
        trial.set("trial_profile", "true"); assess(with_capability(prerelease, trial, platform), false, "a string cannot enable trial permission");
        for (const char* key : {"ownership", "database", "gameplay"}) {
            auto proof = capability; proof.set(key, false); assess(with_capability(reports, proof, platform), false, std::string("missing ") + key + " validation blocks existing profiles");
        }
        auto other = capability; other.set("user_id", "00000002"); other.set("account_status", "known_nonzero"); other.set("account_id", "0000000000004321");
        assess(with_capability(reports, other, platform), false, "another same-named user's valid proof cannot authorize this destination");
        for (const auto& [key, value] : std::vector<std::pair<std::string, Json>>{{"user_id", "invalid"}, {"user_id", "00000003"}, {"account_status", "unknown"}, {"account_id", "0000000000009999"}}) {
            auto proof = capability; proof.set(key, value); assess(with_capability(reports, proof, platform), false, "mismatched raw-user/account proof blocks incoming work");
        }
        assess(with_capability(reports, capability, ps4 ? "PS5" : "PS4"), false, "PS4 and PS5 hardware evidence remains separate");
        for (const auto& [key, value] : std::vector<std::pair<std::string, Json>>{{"console_id", "console-test-002"}, {"engine_version", "different"}, {"official_engine_sha256", "invalid"}, {"official_engine_sha256", std::string(64, 'f')}, {"release_channel", "nightly"}, {"version", 0}, {"version", 2}, {"version", "1"}, {"version", 1.5}, {"version", 1.9}}) {
            auto report = reports; report.set(key, value); assess(report, false, "unsupported or mismatched report header " + key + "=" + value.dump());
        }
        assess(reports, true, "a refused report cannot poison later valid evidence");
        write("/app/pbc-engine2.elf", "replaced synthetic artifact"); inspect(false, "replacing the installed artifact invalidates earlier evidence"); write("/app/pbc-engine2.elf", "synthetic engine artifact");
        check(::unlink(pbc::fs::host("/app/pbc-engine2.elf").c_str()) == 0, "remove only the private engine fixture"); inspect(false, "missing installed artifacts cannot supply report authority"); write("/app/pbc-engine2.elf", "synthetic engine artifact");
        write("/user/home/00000001/pbc-test-account-id", "unreadable identity"); inspect(false, "failed identity reads cannot reuse zero or prior ownership evidence");
        write("/user/home/00000001/pbc-test-account-id", zero ? "0x0000000000000000" : "0x0000000000001234");
        write(path, "{"); inspect(false, "truncated hardware evidence blocks incoming work");
        assess(reports, true, "complete evidence can be reviewed again after a read failure");
        const auto target = pbc::fs::host("/copied-report.json"); write("/copied-report.json", reports.dump());
        check(::unlink(pbc::fs::host(path).c_str()) == 0 && ::symlink(target.c_str(), pbc::fs::host(path).c_str()) == 0, "create a private linked-report fixture");
        inspect(false, "a linked report cannot supply incoming authority");
    }
    return cases;
}

void run_case(const std::string& host_root, bool ps4, bool zero, const std::string& scenario) {
    fixture = {ps4, zero ? 0u : 0x1234u, ps4 ? "CUSA00001" : "PPSA00001"};
    pbc::fs::set_host_root(host_root);
    write("/user/home/00000001/username.dat", "Synthetic user");
    write("/user/home/00000001/pbc-test-account-id", zero ? "0x0000000000000000" : "0x0000000000001234");
    const auto family = std::string(ps4 ? "savedata" : "savedata_prospero");
    const auto directory = "/user/home/00000001/" + family + "/" + fixture.title;
    write(directory + "/sdimg_first", "first progress"); write(directory + "/sdimg_second", "second progress");
    if (ps4) { write(directory + "/first.bin", "first sealed key"); write(directory + "/second.bin", "second sealed key"); }
    const auto database = "/system_data/" + family + "/00000001/db/user/savedata.db";
    check(pbc::fs::mkdirs(pbc::fs::host(std::string(pbc::fs::dirname(database)))), "database fixture directory failed");
    sqlite3* db = nullptr; check(sqlite3_open(pbc::fs::host(database).c_str(), &db) == SQLITE_OK, "database fixture open failed");
    const char* schema =
        "CREATE TABLE savedata(id INTEGER PRIMARY KEY AUTOINCREMENT NOT NULL,title_id NOT NULL,dir_name NOT NULL,main_title NOT NULL,"
        "sub_title,detail,tmp_dir_name,is_broken,user_param,blocks,free_blocks,size_kib,mtime NOT NULL,fake_broken,account_id,user_id,"
        "faked_owner,cloud_icon_url,cloud_revision,game_title_id NOT NULL,system_blocks);"
        "CREATE INDEX savedata_index ON savedata(title_id,dir_name,user_param,size_kib,mtime,game_title_id)";
    check(sqlite3_exec(db, schema, nullptr, nullptr, nullptr) == SQLITE_OK, "canonical database fixture schema failed");
    std::vector<std::string> registered{"'first'"};
    if (scenario == "complete" || scenario == "extra") registered.push_back("'second'");
    if (scenario == "wrong" || scenario == "extra") registered.push_back("'ghost'");
    if (scenario == "duplicate") registered.push_back("'first'");
    if (scenario == "integer") registered.push_back("42");
    if (scenario == "real") registered.push_back("42.5");
    if (scenario == "blob") registered.push_back("X'7365636f6e64'");
    if (scenario == "nul") registered.push_back("CAST(X'7365636f6e6400' AS TEXT)");
    if (scenario == "empty") registered.clear();
    for (const auto& slot : registered) {
        const auto sql = "INSERT INTO savedata(title_id,dir_name,main_title,mtime,account_id,user_id,game_title_id) VALUES('" + fixture.title + "'," + slot +
            ",'Fixture','2026-12-10T12:00:00.00Z'," + std::to_string(fixture.account) + ",1,'" + fixture.title + "')";
        check(sqlite3_exec(db, sql.c_str(), nullptr, nullptr, nullptr) == SQLITE_OK, "database fixture registration failed");
    }
    check(sqlite3_close(db) == SQLITE_OK, "database fixture close failed");
    // No engine services start; keep the fixture reachable for process-lifetime leak checks.
    if (!engine_roots[0]) engine_roots[0] = new pbc::Engine("/state");
    auto* engine = engine_roots[0];
    Json observed; std::string error; const std::atomic<bool> stop{false};
    check((engine->*access(InspectAccess{}))(Json::object(), observed, stop, error), "production native inspection failed");
    check(observed["saves"].size() == 1 && observed["complete_users"].size() == 1, "incomplete registration retains a complete image observation");
    const auto save = observed["saves"][0]; const bool healthy = scenario == "complete";
    check(save["inspection"].as_string() == "ok" && save["ownership_verified"].as_bool() && save["slots"].size() == 2 &&
        pbc::native_sync::content_hash(save["fingerprint"].as_string()), "private backup content remains inspectable even when registration needs repair");
    check(save["database_verified"].as_bool() == healthy, "database verification requires exact unique text slots for all images");
    for (const bool baseline : {false, true}) {
        const auto row = plan(observed, baseline, true);
        check(healthy ? row["action"].as_string() == (baseline ? "none" : "confirm_baseline") :
            row["action"].as_string() == "blocked" && row["blocker"].as_string() == "receiving_repair_review", "equal content cannot hide missing or uncertain registration");
    }
    const auto source = plan(observed, false, false);
    check(healthy ? source["action"].as_string() == "publish" : source["blocker"].as_string() == "source_ownership_or_database_unverified",
        "unverified registration permits private backup but cannot publish as a healthy source");
    if (healthy) {
        const auto inspect = [&] {
            Json current;
            check((engine->*access(InspectAccess{}))(Json::object(), current, stop, error), "repeat production native inspection"); return current;
        };
        const auto previous_inspections = image_inspections; inspect();
        check(image_inspections == previous_inspections, "supported matching cache avoids remounting unchanged save images");
        const std::string path = "/state/native-sync/content-cache.json";
        const auto key = std::string("00000001:") + (ps4 ? "PS4:" : "PS5:") + fixture.title;
        Json cached; check(pbc::saves::restore_read_journal(path, cached, error), "read production inspection cache");
        for (const Json& version : std::vector<Json>{Json(), false, true, "2", 0, 3, 2.5, 2.9, 1e100}) {
            auto unsupported = cached, entry = cached[key]; entry.set("version", version); unsupported.set(key, entry);
            check(pbc::saves::restore_write_journal(path, unsupported, error), "write unsupported cache version fixture");
            const auto before = image_inspections; const auto refreshed = inspect();
            check(image_inspections == before + 1 && refreshed["saves"][0]["ownership_verified"].as_bool() &&
                  refreshed["saves"][0]["fingerprint"].as_string() == save["fingerprint"].as_string(), "unsupported cache versions trigger fresh inspection and retain valid save eligibility");
            Json rebuilt; check(pbc::saves::restore_read_journal(path, rebuilt, error) && rebuilt[key]["version"].as_number(-1) == 2, "fresh inspection replaces unsupported cache metadata");
        }
    }
}
}  // namespace

int main(int argc, char** argv) {
    check(argc == 2, "inspection fixture host root required"); unsigned cases = 0;
    destination_tests();
    const auto validation_cases = validation_report_tests(std::string(argv[1]) + "/validation");
    for (const bool ps4 : {false, true}) for (const bool zero : {false, true})
        for (const std::string scenario : {"complete", "missing", "wrong", "duplicate", "extra", "empty", "integer", "real", "blob", "nul"}) {
            run_case(std::string(argv[1]) + "/case-" + std::to_string(cases++), ps4, zero, scenario);
        }
    legacy_handoff_gate_tests();
    legacy_handoff_archive_tests();
    legacy_handoff_reservation_tests();
    std::cout << "production native inspection, destination and validation report tests passed (" << cases << " registration, " << validation_cases << " report cases)\n";
}
