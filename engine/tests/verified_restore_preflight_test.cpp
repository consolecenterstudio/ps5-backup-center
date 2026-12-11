#include "saves/verified_restore.hpp"
#include "saves/garlic_core.h"
#include "saves/inspect.hpp"
#include "saves/restore_database.hpp"
#include "saves/restore_transaction.hpp"
#include "core/fs.hpp"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include "sqlite3.h"

using pbc::Json;
namespace {
constexpr std::uint64_t account_id = 0x1234567890abcdef;
struct Fixture {
    std::string failure, title, mounted, live, metadata, database, user;
    std::uint64_t account = account_id;
    unsigned imports = 0, finishes = 0, mounts = 0, sources = 1;
    int game_state = 0;
    bool window = true, source_ps4 = false, live_operation = false;
} fixture;
std::atomic<bool> stopped{false};
void check(bool ok, const char* why) { if (!ok) { std::cerr << why << '\n'; std::exit(1); } }
void write(const std::string& path, const std::string& text) { check(pbc::fs::write_atomic(pbc::fs::host(path), text), "preflight fixture write"); }
std::string read_host(const std::string& path) { std::string text; check(pbc::fs::read(path, text), "preflight fixture read"); return text; }
void sql(const std::string& path, const std::string& query) {
    sqlite3* db = nullptr;
    check(sqlite3_open(path.c_str(), &db) == SQLITE_OK, "open preflight SQLite fixture");
    check(sqlite3_exec(db, query.c_str(), nullptr, nullptr, nullptr) == SQLITE_OK, "execute preflight SQLite fixture statement");
    check(sqlite3_close(db) == SQLITE_OK, "close preflight SQLite fixture");
}
void run_case(const std::string& failure, bool ps4, unsigned number, bool live = false) {
    fixture = {}; fixture.failure = failure; fixture.title = ps4 ? "CUSA00001" : "PPSA00001";
    fixture.source_ps4 = ps4; fixture.live_operation = live;
    if (failure == "title_family") fixture.title = ps4 ? "PPSA00001" : "CUSA00001";
    if (failure == "malformed_title") fixture.title = ps4 ? "CUSA00X01" : "PPSA00X01";
    if (failure == "other_supported_title") fixture.title = "LAPY00001";
    if (failure == "confirmed_zero" || failure == "zero_not_allowed" || failure == "zero_database_user") fixture.account = 0;
    if (failure == "database_slot_alias") fixture.sources = 2;
    char user[9]; std::snprintf(user, sizeof user, "%08x", number); fixture.user = user; stopped = false;
    const auto root = std::string("/preflight/") + user;
    const auto images = "/user/home/" + fixture.user + (ps4 ? "/savedata/" : "/savedata_prospero/") + fixture.title;
    const auto metadata = "/user/home/" + fixture.user + (ps4 ? "/savedata_meta/user/" : "/savedata_prospero_meta/user/") + fixture.title;
    const auto database = std::string("/system_data/") + (ps4 ? "savedata/" : "savedata_prospero/") + user + "/db/user/savedata.db";
    fixture.live = images + "/sdimg_slot";
    fixture.metadata = metadata; fixture.database = database;
    write("/user/home/" + fixture.user + "/username.dat", "Preflight test profile");
    if (failure != "identity_unreadable") write("/user/home/" + fixture.user + "/pbc-test-account-id", fixture.account ? "0x1234567890abcdef" : "0x0000000000000000");
    write(fixture.live, "receiving save"); write(metadata + "/slot_icon0.png", "receiving icon");
    write(root + "/source/sdimg_slot", "incoming save");
    if (fixture.sources == 2) write(root + "/source/sdimg_other", "another incoming slot");
    if (ps4) { write(images + "/slot.bin", "receiving key"); if (failure != "format_mismatch") write(root + "/source/slot.bin", "incoming key"); }
    if (ps4 && fixture.sources == 2) write(root + "/source/other.bin", "another incoming key");
    if (failure == "format_mismatch" && !ps4) {
        write(root + "/source/slot.bin", "unexpected PS5 companion key");
        const auto other_database = std::string("/system_data/savedata/") + user + "/db/user/savedata.db";
        check(pbc::fs::mkdirs(pbc::fs::host(std::string(pbc::fs::dirname(other_database)))), "alternate database directory");
        sql(pbc::fs::host(other_database), "CREATE TABLE savedata(id INTEGER PRIMARY KEY,title_id TEXT,dir_name TEXT,account_id INTEGER,user_id INTEGER);INSERT INTO savedata VALUES(1,'UNRELATED','other',9,9)");
    }
    check(pbc::fs::mkdirs(pbc::fs::host(std::string(pbc::fs::dirname(database)))) && pbc::fs::mkdirs(pbc::fs::host(root + "/state")), "create preflight fixture directories");
    const auto owner = std::to_string(fixture.account), raw_user = std::to_string(number);
    sql(pbc::fs::host(database), "CREATE TABLE savedata(id INTEGER PRIMARY KEY,title_id TEXT,dir_name TEXT,account_id INTEGER,user_id INTEGER);"
        "INSERT INTO savedata VALUES(1,'" + fixture.title + "','slot'," + owner + "," + raw_user + ");"
        "INSERT INTO savedata VALUES(2,'UNRELATED','other',9,9);");
    if (failure == "extra_images" || failure == "replace_extra") write(images + "/sdimg_extra", "receiving extra image");
    if (failure == "extra_database" || failure == "replace_extra") sql(pbc::fs::host(database), "INSERT INTO savedata VALUES(3,'" + fixture.title + "','extra'," + owner + "," + raw_user + ")");
    if (failure == "schema_trigger") sql(pbc::fs::host(database), "CREATE TRIGGER side_effect AFTER INSERT ON savedata BEGIN DELETE FROM savedata WHERE title_id='UNRELATED'; END");
    if (failure == "schema_foreign_key") sql(pbc::fs::host(database), "CREATE TABLE dependent(id INTEGER REFERENCES SAVEDATA(id) ON DELETE CASCADE); INSERT INTO dependent VALUES(1)");
    std::string error;
    const auto old_images = pbc::saves::restore_tree_signature(images, error), old_metadata = pbc::saves::restore_tree_signature(metadata, error);
    const auto old_database = pbc::saves::restore_file_hash(database);
    check(!old_images.empty() && !old_metadata.empty() && !old_database.empty(), "record untouched receiving save state");
    pbc::saves::RestoreSaveRequest request;
    request.images_dir = root + "/source"; request.user_id = user; request.title_id = fixture.title;
    request.state_dir = root + "/state"; request.transaction_id = "check"; request.check_only = !live;
    request.window_valid = [] { return fixture.window; };
    request.allow_confirmed_zero = failure == "confirmed_zero" || failure == "zero_database_user" || failure == "identity_unreadable";
    request.replace_complete_set = failure == "replace_extra";
    if (failure == "stale_snapshot") request.expected_receiving_state = std::string(64, 'f');
    Json before_state;
    if (live) {
        check(pbc::saves::restore_save_state(user, fixture.title, ps4, before_state, error), "live verification fixture state");
        request.expected_receiving_state = before_state["fingerprint"].as_string();
    }
    const auto result = pbc::saves::verified_restore_save(request, nullptr, stopped);
    if (live) {
        check(fixture.finishes == 1 && fixture.mounts == 1, "live restore verifies installed platform and title after private preparation");
        if (failure.empty()) check(result.ok && read_host(pbc::fs::host(fixture.live)) == "incoming save", "matching final platform and title permit an otherwise valid restore");
        else {
            check(!result.ok && result.code == "restore_verification" && result.report["recovered"].as_bool(), "final platform or title disagreement triggers verified recovery");
            Json after_state;
            check(pbc::saves::restore_save_state(user, fixture.title, ps4, after_state, error) && after_state.dump() == before_state.dump(), "failed final format verification restores the exact receiving state");
        }
        pbc::saves::RestoreTransaction transaction(root + "/state/restore-transactions/check");
        check(transaction.load(error) && transaction.journal()["state"].as_string() == (failure.empty() ? "verified" : "recovered"), "live verification retains its terminal recovery journal");
        return;
    }
    if (failure.empty() || failure == "confirmed_zero" || failure == "replace_extra" || failure == "other_supported_title") {
        if (!result.ok) std::cerr << "unexpected preflight failure: " << failure << " " << result.code << " " << result.error << '\n';
        check(result.ok && fixture.finishes == fixture.sources && result.report["checked"].as_int() == fixture.sources, "check-only executes complete private preparation before success");
    } else {
        if (result.ok) std::cerr << "unexpected preflight success: " << failure << '\n';
        check(!result.ok, "check-only rejects incompatible prepared content, ownership, database or receiving state");
        if (failure == "missing_template") check(result.code == "destination_game_setup_required", "missing PS4 template is reported during check-only");
        if (failure == "extra_images" || failure == "extra_database") check(result.code == "extra_slots", "receiving-only images and database slots both block check-only");
        if (failure == "database_slot_alias") check(result.code == "database" && fixture.finishes == 2, "equal image and row counts cannot hide a duplicated slot and an omitted slot");
        if (failure == "zero_not_allowed" || failure == "identity_unreadable") check(result.code == "ownership_unavailable", "unknown identity or zero without explicit permission cannot prepare an import");
        const bool first_format = failure == "format_mismatch" || failure == "title_family" || failure == "malformed_title";
        const bool second_format = failure == "second_format" || failure == "second_title" || failure == "second_slot";
        if (first_format) check(result.code == "preflight", "source format and exact native title family must agree before destination preparation");
        if (second_format) check(result.code == "prepare", "the second import must preserve the reviewed source format, title and slot");
        if (first_format || second_format || failure == "schema_trigger" || failure == "schema_foreign_key" || failure == "stale_snapshot" || failure == "zero_not_allowed" || failure == "identity_unreadable") check(fixture.finishes == 0, "unsupported source, schema, identity or stale receiving snapshot fails before private finish");
        else check(fixture.finishes == fixture.sources, "check-only reaches private preparation to validate platform and database failures");
    }
    const auto current_images = pbc::saves::restore_tree_signature(images, error);
    if (failure == "receiving_change") check(read_host(pbc::fs::host(fixture.live)) == "played later", "preflight preserves intervening receiving work");
    else check(current_images == old_images, "check-only never installs or displaces receiving images and keys");
    if (failure == "receiving_metadata_change") check(read_host(pbc::fs::host(metadata + "/slot_icon0.png")) == "newer icon", "preflight preserves intervening receiving metadata");
    else check(pbc::saves::restore_tree_signature(metadata, error) == old_metadata, "check-only leaves receiving metadata unchanged");
    if (failure == "receiving_database_change") {
        Json rows; check(pbc::saves::restore_database_rows(database, fixture.title, rows, error) && pbc::saves::restore_database_owner(rows, fixture.account + 1, number), "preflight preserves intervening receiving database registration");
    } else check(pbc::saves::restore_file_hash(database) == old_database, "check-only leaves receiving SQLite bytes unchanged");
    check(!pbc::fs::exists(pbc::fs::host(root + "/state/restore-prepared/check")) &&
          !pbc::fs::exists(pbc::fs::host(root + "/state/restore-transactions/check")), "all check-only exits clean private preparation and avoid live-write journals");
}
}  // namespace

extern "C" int gc_probe_running_title(char out[16]) {
    std::snprintf(out, 16, "%s", fixture.game_state > 0 ? "PPSA12345" : ""); return fixture.game_state;
}
extern "C" int gc_unmount() { fixture.mounted.clear(); return 0; }
extern "C" int gc_mount_save(const char*, gc_mount_info* out, char*, size_t) {
    check(fixture.live_operation, "check-only must not mount installed receiving files"); ++fixture.mounts; *out = {};
    out->sfo_ok = out->owner_fields_known = out->owner_parameters_valid = 1;
    out->account_id = fixture.account; out->user_id = static_cast<std::uint32_t>(std::strtoul(fixture.user.c_str(), nullptr, 16));
    out->ps4 = fixture.failure == "final_platform" ? !fixture.source_ps4 : fixture.source_ps4;
    const auto title = fixture.failure == "final_title" ? fixture.source_ps4 ? "CUSA00002" : "PPSA00002" : fixture.title.c_str();
    std::snprintf(out->title_id, sizeof out->title_id, "%s", title); return 0;
}
extern "C" int gc_import_encrypted(const char* image, const char*, int ps4, const char*, gc_import_info* out, char*, size_t) {
    fixture.mounted = image; ++fixture.imports; *out = {};
    std::snprintf(out->title_id, sizeof out->title_id, "%s", fixture.title.c_str());
    const auto name = std::string(pbc::fs::basename(image)); std::snprintf(out->dir_name, sizeof out->dir_name, "%s", name.substr(6).c_str());
    out->user_account_known = out->match = 1; out->user_account_id = fixture.account; out->ps4 = fixture.source_ps4;
    if (fixture.imports > fixture.sources) {
        if (fixture.failure == "second_format") out->ps4 = !fixture.source_ps4;
        if (fixture.failure == "second_title") std::snprintf(out->title_id, sizeof out->title_id, "%s", fixture.source_ps4 ? "CUSA00002" : "PPSA00002");
        if (fixture.failure == "second_slot") std::snprintf(out->dir_name, sizeof out->dir_name, "changed_slot");
    }
    (void)ps4;
    return 0;
}
extern "C" int gc_import_finish(const char* user, const gc_finish_options* options, gc_finish_info* out, char*, size_t) {
    ++fixture.finishes; *out = {};
    check(options && options->stage_root && options->strict_owner && std::string(options->stage_root).find("/restore-prepared/check/install") != std::string::npos, "platform finish is confined to a strict private staging root");
    check(options->allow_confirmed_zero == (fixture.account == 0), "only explicitly allowed confirmed-zero preparation sets the platform zero option");
    out->account_id = fixture.account; out->db_ok = 1;
    if (fixture.failure == "missing_template" || fixture.failure == "finish_owner") { out->owner_result = 1; return 0; }
    if (fixture.failure == "finish_account") out->account_id = fixture.account + 1;
    if (fixture.failure == "finish_database") out->db_ok = 0;
    const std::string stage = options->stage_root;
    const auto name = std::string(pbc::fs::basename(fixture.mounted)), directory = name.substr(6);
    check(pbc::fs::write_atomic(stage + "/images/" + name, fixture.failure == "prepared_content" ? "altered content" : read_host(fixture.mounted)), "prepare private encrypted image fixture");
    check(pbc::fs::write_atomic(stage + "/meta/" + directory + "_icon0.png", "prepared icon"), "prepare private icon fixture");
    if (fixture.source_ps4) check(pbc::fs::write_atomic(stage + "/images/" + directory + ".bin", "incoming key"), "prepare private sealed key fixture");
    const auto raw_user = std::to_string(std::strtoul(user, nullptr, 16) + (fixture.failure == "database_user" || fixture.failure == "zero_database_user" ? 1 : 0));
    const auto owner = std::to_string(fixture.account + (fixture.failure == "database_owner" ? 1 : 0));
    if (fixture.failure == "database_slot_alias") {
        if (fixture.finishes == 1) sql(stage + "/db/savedata.db", "DELETE FROM savedata WHERE title_id='" + fixture.title + "'");
    } else sql(stage + "/db/savedata.db", "DELETE FROM savedata WHERE title_id='" + fixture.title + "' AND dir_name='" + directory + "'");
    const std::string insert = "INSERT INTO savedata(title_id,dir_name,account_id,user_id) VALUES('" + fixture.title + "','" + (fixture.failure == "database_slot_alias" ? "slot" : directory) + "'," + owner + "," + raw_user + ")";
    if (fixture.failure != "database_missing") sql(stage + "/db/savedata.db", insert);
    if (fixture.failure == "database_duplicate") sql(stage + "/db/savedata.db", insert);
    if (fixture.failure == "receiving_change") write(fixture.live, "played later");
    if (fixture.failure == "receiving_metadata_change") write(fixture.metadata + "/slot_icon0.png", "newer icon");
    if (fixture.failure == "receiving_database_change") sql(pbc::fs::host(fixture.database), "UPDATE savedata SET account_id=" + std::to_string(fixture.account + 1) + " WHERE title_id='" + fixture.title + "'");
    if (fixture.failure == "window_closed") fixture.window = false;
    if (fixture.failure == "game_running") fixture.game_state = 1;
    if (fixture.failure == "game_unknown") fixture.game_state = -1;
    if (fixture.failure == "stopped") stopped = true;
    return 0;
}

namespace pbc::saves {
Json inspect_images(const std::vector<std::string>& paths, std::string&, const std::atomic<bool>*, const backup::ProgressFn&) {
    Json images = Json::array();
    for (const auto& path : paths) {
        Json image = Json::object(); image.set("name", std::string(fs::basename(path))); image.set("fingerprint", restore_file_hash(path));
        image.set("platform", fixture.source_ps4 ? "PS4" : "PS5"); image.set("title_id", fixture.title);
        image.set("save_format", fixture.source_ps4 ? "obs" : "ppr"); image.set("app_version", "01.00"); images.push(image);
    }
    return images;
}
Json aggregate_version(const Json& images) { Json version = Json::object(); version.set("fingerprint", images[0]["fingerprint"]); return version; }
std::vector<std::string> fetch_images(store::Store&, const std::string&, const std::string&, const std::string&, const std::string&,
                                     const backup::ProgressFn&, const std::atomic<bool>&, std::string& error, bool, const std::string&) {
    error = "fixture supplies images directly"; return {};
}
}  // namespace pbc::saves

int main(int argc, char** argv) {
    check(argc == 2, "preflight host fixture root missing"); pbc::fs::set_host_root(argv[1]);
    unsigned number = 1;
    run_case("", false, number++); run_case("", true, number++); run_case("missing_template", true, number++);
    for (const std::string failure : {"finish_owner", "finish_account", "finish_database", "database_owner", "database_user", "database_missing", "database_duplicate", "database_slot_alias", "prepared_content", "extra_images", "extra_database", "replace_extra", "schema_trigger", "schema_foreign_key", "stale_snapshot", "receiving_change", "receiving_metadata_change", "receiving_database_change", "window_closed", "game_running", "game_unknown", "stopped", "confirmed_zero", "zero_not_allowed", "zero_database_user", "identity_unreadable"}) run_case(failure, false, number++);
    run_case("database_slot_alias", true, number++);
    for (const bool ps4 : {false, true}) {
        for (const std::string failure : {"format_mismatch", "title_family", "malformed_title", "second_format", "second_title", "second_slot", "other_supported_title"}) run_case(failure, ps4, number++);
        run_case("", ps4, number++, true); run_case("final_platform", ps4, number++, true); run_case("final_title", ps4, number++, true);
    }
    std::cout << "verified restore complete check-only preparation tests passed\n";
}
