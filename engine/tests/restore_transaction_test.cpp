#include "saves/restore_transaction.hpp"
#include "saves/source_selection.hpp"
#include "saves/restore_database.hpp"
#include "saves/restore_state.hpp"
#include "tasks/restart_policy.hpp"
#include "accounts/identity.hpp"
#include "accounts/accounts.hpp"
#include "core/fs.hpp"

#include <cstdlib>
#include <fstream>
#include <iostream>
#include <limits>
#include <sys/stat.h>
#include <unistd.h>
#include "sqlite3.h"

using pbc::Json;
using namespace pbc::saves;

namespace {
void check(bool ok, const char* why) { if (!ok) { std::cerr << why << '\n'; std::exit(1); } }
void write(const std::string& path, const std::string& data) { check(pbc::fs::write_atomic(pbc::fs::host(path), data), "fixture write failed"); }
std::string read(const std::string& path) { std::string s; check(pbc::fs::read(pbc::fs::host(path), s), "fixture read failed"); return s; }
Json manifest() {
    Json m = Json::object(), item = Json::object(), components = Json::array();
    item.set("title_id", "PPSA00001"); m.set("item", item);
    for (const char* user : {"00000001", "00000002"}) {
        Json c = Json::object(), meta = Json::object();
        c.set("part", "save"); meta.set("format", "ps5-savedata"); meta.set("user_id", user);
        c.set("meta", meta); components.push(c);
    }
    m.set("components", components); return m;
}
void selection() {
    SaveSource source; std::string err;
    check(!select_save_source(manifest(), "", "PPSA00001", source, err), "multi-user archive must not choose first user");
    check(select_save_source(manifest(), "00000002", "PPSA00001", source, err) && source.user_id == "00000002", "explicit source selects only one profile");
    check(!select_save_source(manifest(), "00000009", "PPSA00001", source, err), "destination ID is not a source fallback");
    check(!select_save_source(manifest(), "../../bad", "PPSA00001", source, err), "source traversal rejected");
    check(!select_save_source(manifest(), "00000001", "PPSA00002", source, err), "wrong title rejected");
    Json req = Json::object();
    check(pbc::tasks::restore_requires_reconciliation(req), "interrupted live restores require reconciliation");
    req.set("check_only", true);
    check(!pbc::tasks::restore_requires_reconciliation(req), "check-only tasks may resume without live writes");
    req.set("check_only", false);
    for (const char* state : {"running", "queued", "paused", "failed", "cancelled"})
        check(pbc::tasks::interrupted_restore(req, 1, state), "a started restore is not blindly replayable in any unfinished state");
    check(!pbc::tasks::interrupted_restore(req, 0, "queued"), "unstarted restore may run once");
    check(!pbc::tasks::interrupted_restore(req, 1, "done"), "completed restore remains completed");
}
void transactions() {
    std::string err;
    write("/saves/a", "old-a"); write("/saves/b", "old-b");
    write("/stage/a", "new-a"); write("/stage/b", "new-b");
    RestoreTransaction t("/transactions/one");
    check(t.prepare({{"/saves/a", "/stage/a"}, {"/saves/b", "/stage/b"}}, err), "prepare snapshots complete set");
    check(read("/saves/a") == "old-a", "preparation never writes receiving save");
    RestoreGuards guards;
    guards.idle = [] { return true; }; guards.window = [] { return false; }; guards.verify = [] { return true; };
    check(!t.commit(guards, err) && read("/saves/a") == "old-a", "closed window rejects commit");
    guards.window = [] { return true; };
    int installs = 0;
    guards.checkpoint = [&](const std::string& phase) { return phase != "installed" || ++installs != 1; };
    check(!t.commit(guards, err), "simulated interruption stops transaction");
    check(read("/saves/a") == "new-a" && read("/saves/b") == "old-b", "fixture reached partial install");
    RestoreTransaction reopened("/transactions/one");
    check(reopened.load(err), "transaction survives process restart");
    guards.checkpoint = {};
    check(reopened.recover(guards, err), "one guarded recovery restores pre-transfer files");
    check(read("/saves/a") == "old-a" && read("/saves/b") == "old-b", "all old content recovered");
    check(!reopened.recover(guards, err), "automatic recovery cannot loop");
    check(read("/transactions/one/prepared/0") == "new-a" && read("/transactions/one/before/0") == "old-a", "both versions remain preserved");

    RestoreTransaction changed("/transactions/changed");
    check(changed.prepare({{"/saves/a", "/stage/a"}}, err), "prepare change race");
    write("/saves/a", "played-later");
    check(!changed.commit(guards, err) && read("/saves/a") == "played-later", "later gameplay is never overwritten");

    RestoreTransaction conflict("/transactions/conflict");
    check(conflict.prepare({{"/saves/a", "/stage/a"}}, err), "prepare recovery conflict");
    guards.verify = [] { return false; };
    check(!conflict.commit(guards, err), "verification failure reported");
    write("/saves/a", "unknown-new-data");
    check(!conflict.recover(guards, err) && read("/saves/a") == "unknown-new-data", "uncertain post-write changes block recovery");

    RestoreTransaction first("/transactions/first");
    check(first.prepare({{"/saves/new", "/stage/a"}}, err), "prepare absent destination");
    guards.verify = [] { return false; };
    check(!first.commit(guards, err), "new save verification failure");
    guards.verify = [] { return true; };
    check(first.recover(guards, err) && !pbc::fs::exists(pbc::fs::host("/saves/new")), "new save removed from live set during recovery");
    check(read("/transactions/first/displaced/0") == "new-a", "new save is retained instead of deleted");

    RestoreTransaction failed("/transactions/failed-recovery");
    check(failed.prepare({{"/saves/b", "/stage/b"}}, err), "prepare failed recovery");
    guards.verify = [] { return false; };
    check(!failed.commit(guards, err) && !failed.recover(guards, err), "recovery verification failure reported");
    check(!failed.recover(guards, err), "failed recovery is never retried automatically");
    RestoreTransaction pending("/restart-state/restore-transactions/interrupted");
    check(pending.prepare({{"/saves/b", "/stage/b"}}, err), "prepare restart registry fixture");
    check(!restore_recovery_status("/restart-state")["reconciliation_required"].as_bool(), "prepared-only transaction has made no live writes");
    guards.verify = [] { return false; };
    check(!pending.commit(guards, err), "leave interrupted commit");
    check(restore_recovery_status("/restart-state")["reconciliation_required"].as_bool(), "restart discovers unfinished transaction without task retry");
    check(restore_pause_incoming("/engine-state", "failed-recovery", "verification failed", err), "persist console-wide pause");
    check(restore_recovery_status("/engine-state")["incoming_paused"].as_bool(), "pause survives state reload");
    check(!restore_incoming_allowed("/engine-state", err), "another profile cannot bypass console-wide pause");

    for (const char* failure : {"intent", "installed", "database_intent", "database_installed"}) {
        const std::string root = std::string("/faults/") + failure;
        write(root + "/live/a", "before"); write(root + "/stage/a", "after");
        RestoreTransaction fault(root + "/transaction");
        check(fault.prepare({{root + "/live/a", root + "/stage/a"}}, err), "prepare commit-step failure");
        bool db_installed = false;
        guards.commit_database = [&] { db_installed = true; return true; };
        guards.recover_database = [&] { db_installed = false; return true; };
        guards.verify = [] { return true; };
        guards.checkpoint = [&](const std::string& point) { return point != failure; };
        check(!fault.commit(guards, err), "fault injection stops at each durable step");
        RestoreTransaction restarted(root + "/transaction");
        check(restarted.load(err), "durable step readable after restart");
        guards.checkpoint = {};
        check(restarted.recover(guards, err) && !db_installed && read(root + "/live/a") == "before", "reconcile both sides of database commit uncertainty");
    }
    guards.commit_database = {}; guards.recover_database = {}; guards.verify = [] { return true; };
    write("/full-set/slot", "old slot"); write("/full-set/extra", "extra slot"); write("/full-stage/slot", "incoming slot");
    RestoreTransaction full("/transactions/full-set");
    check(full.prepare({{"/full-set/slot", "/full-stage/slot"}, {"/full-set/extra", "", true}}, err), "prepare reviewed complete-set replacement");
    check(full.commit(guards, err) && !pbc::fs::exists(pbc::fs::host("/full-set/extra")), "extra slot moves out of live set only after journaled intent");
    check(read("/full-set/.pbc-displaced-full-set-extra") == "extra slot", "displaced slot remains recoverable");
    check(full.verification_failed(err) && full.recover(guards, err), "late verification failure gets one guarded recovery");
    check(read("/full-set/extra") == "extra slot" && read("/full-set/slot") == "old slot", "recovery reinstates the complete receiving set");
    check(!full.verification_failed(err) && !full.recover(guards, err), "late verification recovery cannot loop");
    check(!restore_workspace("/", std::numeric_limits<std::uint64_t>::max(), err), "workspace overflow or exhaustion blocks before copying");
}
void journal_versions() {
    const std::vector<std::string> versions = {"1", "1.0", "1.5", "1.999", "2", "0", "-1", "\"1\"", "true", "null", "missing"};
    for (const bool recovering : {false, true}) for (std::size_t i = 0; i < versions.size(); ++i) {
        const auto state = "/journal-versions/" + std::string(recovering ? "recover-" : "commit-") + std::to_string(i);
        const auto directory = state + "/restore-transactions/transaction", target = state + "/live/save";
        write(target, "before"); write(state + "/stage/save", "after");
        std::string error; RestoreTransaction transaction(directory);
        check(transaction.prepare({{target, state + "/stage/save"}}, error), "prepare versioned production journal");
        RestoreGuards guards; guards.idle = guards.window = [] { return true; }; guards.verify = [] { return false; };
        if (recovering) check(!transaction.commit(guards, error) && read(target) == "after", "leave a versioned journal requiring recovery");
        guards.verify = [] { return true; };
        std::string encoded = transaction.journal().dump();
        const std::string header = "\"version\":1,";
        const auto at = encoded.find(header); check(at != std::string::npos, "locate production version header");
        encoded.replace(at, header.size(), versions[i] == "missing" ? "" : "\"version\":" + versions[i] + ",");
        write(directory + "/transaction.json", encoded);
        RestoreTransaction restarted(directory);
        const bool supported = i < 2;
        const bool loaded = restarted.load(error);
        check(loaded == supported, "only exact numeric version one journals may authorize commit or recovery");
        const Json status = restore_recovery_status(state);
        check(status["incoming_paused"].as_bool() == !supported &&
              status["reconciliation_required"].as_bool() == (!supported || recovering), "unsupported journal versions require review and pause incoming saves");
        check(restore_incoming_allowed(state, error) == (supported && !recovering), "prepared unsupported schemas cannot bypass the incoming gate");
        if (supported) {
            check(recovering ? restarted.recover(guards, error) : restarted.commit(guards, error), "supported version one journals retain commit and recovery behavior");
            check(read(target) == (recovering ? "before" : "after"), "supported journal performs the requested guarded transition");
        } else {
            check(read(target) == (recovering ? "after" : "before") && read(directory + "/transaction.json") == encoded,
                  "rejected versions preserve live bytes and the journal for review");
            check(read(directory + "/before/0") == "before" && read(directory + "/prepared/0") == "after",
                  "rejected versions preserve receiving snapshots and prepared files");
        }
    }
}
void recovery_copy_races() {
    for (const bool existed : {true, false}) for (const std::string change : {"content", "identity", "removed", "linked"}) {
        const std::string state = "/recovery-races/" + std::string(existed ? "existing-" : "new-") + change;
        const std::string target = state + "/live/save", staged = state + "/stage/save", directory = state + "/restore-transactions/transaction";
        std::string error;
        if (existed) write(target, "before");
        write(staged, "after!");
        RestoreTransaction transaction(directory);
        check(transaction.prepare({{target, staged}}, error), "prepare recovery-copy race");
        RestoreGuards guards;
        guards.idle = guards.window = [] { return true; };
        guards.verify = [] { return false; };
        check(!transaction.commit(guards, error) && read(target) == "after!", "install fixture before recovery-copy race");
        guards.verify = [] { return true; };
        unsigned injections = 0;
        guards.checkpoint = [&](const std::string& point) {
            if (point != "recovery_copied") return true;
            ++injections;
            if (change == "content") {
                std::ofstream out(pbc::fs::host(target), std::ios::binary | std::ios::trunc);
                out << "played"; out.close(); check(out.good(), "write intervening content in place");
            } else if (change == "identity") {
                struct stat before{}, after{};
                check(::lstat(pbc::fs::host(target).c_str(), &before) == 0, "record receiving inode");
                write(target, "after!");
                check(::lstat(pbc::fs::host(target).c_str(), &after) == 0 && before.st_ino != after.st_ino, "replace receiving inode with identical bytes");
            } else {
                check(::unlink(pbc::fs::host(target).c_str()) == 0, "remove receiving path after recovery copy");
                if (change == "linked") {
                    write(state + "/other", "played");
                    check(::symlink(pbc::fs::host(state + "/other").c_str(), pbc::fs::host(target).c_str()) == 0, "replace receiving file with a link");
                }
            }
            return true;
        };
        check(!transaction.recover(guards, error) && injections == 1, "post-copy receiving changes abort recovery before rename");
        if (change == "removed") check(!pbc::fs::exists(pbc::fs::host(target)), "recovery preserves intervening absence");
        else check(read(target) == (change == "identity" ? "after!" : "played"), "recovery preserves intervening content and replacement");
        if (change == "linked") {
            struct stat linked{};
            check(::lstat(pbc::fs::host(target).c_str(), &linked) == 0 && S_ISLNK(linked.st_mode), "recovery never replaces an intervening link");
        }
        check(read(directory + (existed ? "/before/0" : "/displaced/0")) == (existed ? "before" : "after!"), "pre-copy safety material remains intact");
        RestoreTransaction restarted(directory);
        check(restarted.load(error) && restarted.journal()["recovery_attempted"].as_bool(), "copy-race recovery attempt is durable");
        check(restore_recovery_status(state)["incoming_paused"].as_bool() && !restarted.recover(guards, error), "copy-race failure pauses incoming work and cannot replay");
    }
    for (const bool close_window : {true, false}) {
        const std::string state = std::string("/recovery-authority/") + (close_window ? "window" : "eligibility");
        const auto target = state + "/live/save", directory = state + "/restore-transactions/transaction";
        write(target, "before"); write(state + "/stage/save", "after");
        std::string error; RestoreTransaction transaction(directory);
        check(transaction.prepare({{target, state + "/stage/save"}}, error), "prepare recovery authority race");
        bool window = true, eligible = true; unsigned checks = 0;
        RestoreGuards guards;
        guards.idle = [] { return true; }; guards.window = [&] { return window; };
        guards.verify = [] { return false; };
        check(!transaction.commit(guards, error), "install recovery authority fixture");
        guards.verify = [] { return true; };
        guards.recovery_eligible = [&] { ++checks; return eligible; };
        guards.checkpoint = [&](const std::string& point) {
            if (point == "recovery_copied") { if (close_window) window = false; else eligible = false; }
            return true;
        };
        check(!transaction.recover(guards, error) && checks > 1 && read(target) == "after", "recovery rechecks window and eligibility after copying");
        check(restore_recovery_status(state)["incoming_paused"].as_bool(), "post-copy authority loss preserves the single-attempt pause");
    }
    write("/recovery-snapshot/live/save", "before"); write("/recovery-snapshot/stage/save", "after");
    std::string error; RestoreTransaction snapshot("/recovery-snapshot/restore-transactions/transaction");
    check(snapshot.prepare({{"/recovery-snapshot/live/save", "/recovery-snapshot/stage/save"}}, error), "prepare recovery snapshot race");
    RestoreGuards guards;
    guards.idle = guards.window = [] { return true; }; guards.verify = [] { return false; };
    check(!snapshot.commit(guards, error), "install recovery snapshot race fixture");
    bool corrupted = false;
    guards.verify = [] { return true; };
    guards.recovery_eligible = [&] {
        if (!corrupted && snapshot.journal()["state"].as_string() == "recovering") {
            corrupted = true; write("/recovery-snapshot/restore-transactions/transaction/before/0", "corrupt snapshot");
        }
        return true;
    };
    check(!snapshot.recover(guards, error) && corrupted && read("/recovery-snapshot/live/save") == "after", "copied snapshot must still match the journal hash after initial checks");
    check(restore_recovery_status("/recovery-snapshot")["incoming_paused"].as_bool(), "snapshot verification failure cannot replay automatically");
}
void metadata_conflicts() {
    for (const bool existed : {false, true}) for (const bool after_commit : {false, true}) {
        if (!existed && !after_commit) continue;
        const auto root = std::string("/attribute-conflicts/") + (existed ? "existing-" : "new-") + (after_commit ? "recover" : "commit");
        const auto target = root + "/live/save";
        if (existed) { write(target, "before"); check(::chmod(pbc::fs::host(target).c_str(), 0644) == 0, "initial receiving permission"); }
        write(root + "/stage/save", "after"); std::string error;
        RestoreTransaction transaction(root + "/transaction"); check(transaction.prepare({{target, root + "/stage/save"}}, error), "prepare permission conflict");
        RestoreGuards guards; guards.idle = guards.window = [] { return true; }; guards.verify = [] { return false; };
        if (after_commit) check(!transaction.commit(guards, error) && read(target) == "after", "leave uncertain restore before later permission change");
        check(::chmod(pbc::fs::host(target).c_str(), 0600) == 0, "simulate later permission-only receiving change");
        RestoreTransaction restarted(root + "/transaction"); check(restarted.load(error), "reload permission conflict across restart"); guards.verify = [] { return true; };
        check(!(after_commit ? restarted.recover(guards, error) : restarted.commit(guards, error)), "same file bytes cannot authorize overwriting later permissions");
        struct stat metadata{}; check(::lstat(pbc::fs::host(target).c_str(), &metadata) == 0 && (metadata.st_mode & 0777) == 0600 && read(target) == (after_commit ? "after" : "before"), "preserve later permissions and contents without a live replacement");
    }
    const std::string root = "/attribute-conflicts/displaced"; write(root + "/live/save", "before");
    check(::chmod(pbc::fs::host(root + "/live/save").c_str(), 0644) == 0, "initial displaced permission");
    std::string error; RestoreTransaction transaction(root + "/transaction");
    check(transaction.prepare({{root + "/live/save", "", true}}, error), "prepare displaced permission conflict");
    RestoreGuards guards; guards.idle = guards.window = [] { return true; }; guards.verify = [] { return false; };
    check(!transaction.commit(guards, error), "retain displaced receiving file");
    const auto displaced = root + "/live/.pbc-displaced-transaction-save";
    check(::chmod(pbc::fs::host(displaced).c_str(), 0600) == 0, "later displaced permission change"); guards.verify = [] { return true; };
    check(!transaction.recover(guards, error) && !pbc::fs::exists(pbc::fs::host(root + "/live/save")), "changed retained slot blocks recovery rather than recreating stale receiving state");
}
void recovery_entry_identity() {
    std::string error;
    write("/same-leaf/staged/a", "first image"); write("/same-leaf/staged/b", "second image");
    RestoreTransaction transaction("/same-leaf/transaction");
    check(transaction.prepare({{"/same-leaf/images/save", "/same-leaf/staged/a"}, {"/same-leaf/meta/save", "/same-leaf/staged/b"}}, error), "prepare new files with matching basenames");
    RestoreGuards guards;
    guards.idle = guards.window = [] { return true; }; guards.verify = [] { return false; };
    check(!transaction.commit(guards, error), "install both same-basename files");
    RestoreTransaction restarted("/same-leaf/transaction");
    check(restarted.load(error) && restarted.journal()["version"].as_int() == 1, "version-one journal keeps stable entry indices across restart");
    guards.verify = [] { return true; };
    check(restarted.recover(guards, error), "same-basename receiving files recover independently");
    check(!pbc::fs::exists(pbc::fs::host("/same-leaf/images/save")) && !pbc::fs::exists(pbc::fs::host("/same-leaf/meta/save")), "both newly created targets leave the live set");
    check(read("/same-leaf/transaction/displaced/0") == "first image" && read("/same-leaf/transaction/displaced/1") == "second image", "displaced copies retain each journal entry independently");

    write("/commit-identity/live/save", "before"); write("/commit-identity/stage/save", "after");
    RestoreTransaction commit("/commit-identity/transaction");
    check(commit.prepare({{"/commit-identity/live/save", "/commit-identity/stage/save"}}, error), "prepare commit identity race");
    guards.checkpoint = [&](const std::string& point) { if (point == "intent") write("/commit-identity/live/save", "before"); return true; };
    check(!commit.commit(guards, error) && read("/commit-identity/live/save") == "before", "commit detects a same-content receiving replacement after copying");
}
void copies() {
    std::string err; Json files = Json::array();
    check(restore_snapshot_tree("/missing", "/snapshot/missing", files, err), "missing directory is empty");
    write("/not-a-directory", "file");
    check(!restore_snapshot_tree("/not-a-directory", "/snapshot/bad", files, err), "unreadable directory is not empty success");
    check(restore_snapshot_tree("/saves", "/snapshot/saves", files, err) && files.size() > 0, "snapshot hashes every copied save");
    check(!restore_copy_verified("/stage/a", "/snapshot/saves/b", err), "verified copies never overwrite existing recovery content");
    check(::symlink(pbc::fs::host("/saves").c_str(), pbc::fs::host("/linked-parent").c_str()) == 0, "linked parent fixture");
    check(!restore_copy_verified("/stage/a", "/linked-parent/escaped", err), "copy refuses symlink parent");
    check(!restore_snapshot_tree("/linked-parent", "/snapshot/link", files, err), "snapshot refuses symlink directory");
    RestoreTransaction linked("/transactions/linked");
    check(!linked.prepare({{"/linked-parent/a", "/stage/a"}}, err), "transaction refuses linked parent");
    RestoreTransaction malformed("/transactions/malformed");
    check(malformed.prepare({{"/saves/b", "/stage/b"}}, err), "journal corruption fixture");
    Json journal = malformed.journal(); journal.set("state", "other");
    write("/transactions/malformed/transaction.json", journal.dump());
    check(!malformed.load(err), "unknown recovery states fail closed");
}
void database_tests() {
    const std::string path = pbc::fs::host("/database/savedata.db");
    check(pbc::fs::mkdirs(std::string(pbc::fs::dirname(path))), "database parent");
    sqlite3* db = nullptr;
    check(sqlite3_open(path.c_str(), &db) == SQLITE_OK, "open fixture database");
    check(sqlite3_exec(db, "CREATE TABLE savedata(id INTEGER PRIMARY KEY,title_id TEXT,dir_name TEXT,account_id INTEGER,metadata BLOB,detail TEXT);"
                          "INSERT INTO savedata VALUES(1,'PPSA00001','slot',9223372036854775806,X'00ff','old');"
                          "INSERT INTO savedata VALUES(2,'PPSA00002','slot',0,X'80','unrelated');", nullptr, nullptr, nullptr) == SQLITE_OK, "database fixture data");
    sqlite3_close(db);
    std::string error; Json before, unrelated, after;
    check(restore_database_snapshot("/database/savedata.db", "/database/staged.db", error), "consistent SQLite snapshot");
    check(restore_database_rows("/database/savedata.db", "PPSA00001", before, error), "read exact original rows");
    check(before[0]["account_id"]["value"].as_string() == "9223372036854775806", "64-bit ownership does not lose JSON precision");
    check(restore_database_rows("/database/savedata.db", "PPSA00002", unrelated, error), "read unrelated rows");
    check(sqlite3_open(pbc::fs::host("/database/staged.db").c_str(), &db) == SQLITE_OK, "open stage");
    check(sqlite3_exec(db, "UPDATE savedata SET detail='new' WHERE title_id='PPSA00001'", nullptr, nullptr, nullptr) == SQLITE_OK, "prepare stage rows");
    sqlite3_close(db);
    check(restore_database_rows("/database/staged.db", "PPSA00001", after, error), "read prepared rows");
    check(restore_database_apply("/database/savedata.db", "PPSA00001", before, after, error), "compare-and-replace affected rows");
    Json current;
    check(restore_database_rows("/database/savedata.db", "PPSA00002", current, error) && current.dump() == unrelated.dump(), "unrelated profile/title rows preserved");
    check(!restore_database_apply("/database/savedata.db", "PPSA00001", before, before, error), "stale database snapshot rejected");
    check(restore_database_apply("/database/savedata.db", "PPSA00001", after, before, error), "restore only affected rows from snapshot");
    check(restore_database_rows("/database/savedata.db", "PPSA00001", current, error) && current.dump() == before.dump(), "metadata blob and owner restored exactly");
    Json malformed = Json::array(); malformed.push(unrelated[0]);
    check(!restore_database_apply("/database/savedata.db", "PPSA00001", before, malformed, error), "cross-title database replacement rejected");
    Json incomplete = Json::object(); incomplete.set("title_id", before[0]["title_id"]);
    malformed = Json::array(); malformed.push(incomplete);
    check(!restore_database_apply("/database/savedata.db", "PPSA00001", before, malformed, error), "missing database fields rejected");
    check(restore_database_rows("/database/savedata.db", "PPSA00001", current, error) && current.dump() == before.dump(), "invalid replacements leave database intact");
}
void schema_tests() {
    for (const std::string shape : {"delete_trigger", "insert_trigger", "update_trigger", "mixed_trigger", "incoming_fk", "outgoing_fk", "unrelated_trigger", "unrelated_fk"}) {
        const auto path = "/schema/" + shape + ".db";
        check(pbc::fs::mkdirs(pbc::fs::host("/schema")), "schema fixture directory");
        const bool mixed = shape == "mixed_trigger" || shape == "outgoing_fk";
        const std::string table = mixed ? "SaveData" : "savedata";
        std::string sql = "CREATE TABLE unrelated(id INTEGER PRIMARY KEY,value INTEGER);INSERT INTO unrelated VALUES(1,0);";
        sql += "CREATE TABLE " + table + "(id INTEGER PRIMARY KEY,title_id TEXT,dir_name TEXT,owner INTEGER" +
            (shape == "outgoing_fk" ? ",FOREIGN KEY(owner) REFERENCES unrelated(id) ON DELETE CASCADE" : "") + ");";
        sql += "INSERT INTO " + table + " VALUES(1,'PPSA00001','slot',1);INSERT INTO " + table + " VALUES(2,'PPSA00002','slot',1);";
        if (shape.find("trigger") != std::string::npos) {
            const auto event = shape == "insert_trigger" ? "INSERT" : shape == "update_trigger" ? "UPDATE" : "DELETE";
            sql += "CREATE TRIGGER side_effect AFTER " + std::string(event) + " ON " + (shape == "unrelated_trigger" ? "unrelated" : table) + " BEGIN UPDATE unrelated SET value=value+1; END;";
        }
        if (shape == "incoming_fk" || shape == "unrelated_fk") {
            sql += "CREATE TABLE dependent(owner INTEGER REFERENCES " + std::string(shape == "incoming_fk" ? "SAVEDATA" : "unrelated") + "(id) ON DELETE CASCADE);INSERT INTO dependent VALUES(1);";
        }
        sqlite3* db = nullptr;
        check(sqlite3_open(pbc::fs::host(path).c_str(), &db) == SQLITE_OK && sqlite3_exec(db, sql.c_str(), nullptr, nullptr, nullptr) == SQLITE_OK, "schema side-effect fixture");
        sqlite3_close(db);
        std::string error; Json before, unrelated;
        check(restore_database_rows(path, "PPSA00001", before, error) && restore_database_rows(path, "PPSA00002", unrelated, error), "read schema fixture rows");
        const auto hash = restore_file_hash(path);
        const bool supported = shape == "unrelated_trigger" || shape == "unrelated_fk";
        check(restore_database_preflight(path, error) == supported, "preflight rejects savedata side effects regardless of identifier case");
        check(restore_database_apply(path, "PPSA00001", before, before, error) == supported, "row replacement cannot bypass schema side-effect rejection");
        Json current;
        check(restore_database_rows(path, "PPSA00002", current, error) && current.dump() == unrelated.dump(), "unrelated title rows survive schema preflight and commit checks");
        if (!supported) check(hash == restore_file_hash(path), "rejected schemas leave every database byte unchanged");
    }
    write("/schema/corrupt.db", "not a SQLite database"); std::string error;
    check(!restore_database_preflight("/schema/corrupt.db", error), "unreadable database integrity cannot pass preflight");
}
void identity_tests() {
    write("/user/home/00000001/username.dat", "Same name");
    write("/user/home/00000002/username.dat", "Same name");
    write("/user/home/00000001/pbc-test-account-id", "0x0000000000000000");
    const auto zero = pbc::accounts::read_identity("00000001");
    const auto unknown = pbc::accounts::read_identity("00000002");
    check(zero.status == PBC_ID_CONFIRMED_ZERO && zero.read_result == 0, "successful zero retains confirmed identity status");
    check(unknown.status == PBC_ID_UNKNOWN && unknown.read_result != 0, "failed read does not become unactivated");
    check(!pbc::accounts::ownership_capability(zero)["incoming_eligible"].as_bool(), "zero identity alone cannot enable hardware restores");
    const Json users = pbc::accounts::to_json(pbc::accounts::list());
    check(users.size() == 2 && users[0]["user_id"].as_string() != users[1]["user_id"].as_string(), "duplicate display names keep separate local identities");
    Json slot = Json::object(), slots = Json::array();
    slot.set("name", "Same name"); slot.set("account_id", "0000000000000000"); slot.set("account_read_status", "confirmed_zero");
    slot.set("user_id", "00000002"); slots.push(slot);
    check(pbc::accounts::associate_registry_slots(slots, users)[0]["user_id"].is_null(), "names and zero IDs never associate a registry slot");
    write("/user/home/00000001/pbc-test-account-id", "0x1234567890abcdef");
    const Json known_users = pbc::accounts::to_json(pbc::accounts::list());
    slot.set("account_id", "1234567890abcdef"); slot.set("account_read_status", "known_nonzero");
    slots = Json::array(); slots.push(slot);
    check(pbc::accounts::associate_registry_slots(slots, known_users)[0]["user_id"].as_string() == "00000001", "unique known identity associates independently of display name");
    slots.push(slot);
    check(pbc::accounts::associate_registry_slots(slots, known_users)[0]["user_id"].is_null(), "duplicate registry identities are ambiguous");
    write("/user/home/00000002/pbc-test-account-id", "0x1234567890abcdef");
    slots = Json::array(); slots.push(slot);
    check(pbc::accounts::associate_registry_slots(slots, pbc::accounts::to_json(pbc::accounts::list()))[0]["user_id"].is_null(), "duplicate service identities are ambiguous");
    Json rows = Json::array(), row = Json::object(), cell = Json::object();
    cell.set("type", SQLITE_INTEGER); cell.set("value", "0"); row.set("account_id", cell);
    cell.set("value", "1"); row.set("user_id", cell); rows.push(row);
    check(restore_database_owner(rows, 0, 1), "confirmed zero database ownership is explicit");
    check(!restore_database_owner(rows, 0, 2), "equal zero account IDs cannot substitute destination local user");
    check(!restore_database_owner(rows, 1, 1), "database owner must match exact account identity");
}
void receiving_state_tests() {
    const std::string database = "/system_data/savedata_prospero/00000001/db/user/savedata.db";
    std::string error;
    check(restore_database_snapshot("/database/savedata.db", database, error), "receiving-state database fixture");
    write("/user/home/00000001/savedata_prospero/PPSA00001/sdimg_slot", "encrypted fixture");
    write("/user/home/00000001/savedata_prospero_meta/user/PPSA00001/slot_icon0.png", "metadata");
    Json before, after;
    check(restore_save_state("00000001", "PPSA00001", false, before, error), "capture receiving content and exact database rows");
    sqlite3* db = nullptr;
    check(sqlite3_open(pbc::fs::host(database).c_str(), &db) == SQLITE_OK, "open receiving-state database");
    check(sqlite3_exec(db, "UPDATE savedata SET detail='changed after safety backup' WHERE title_id='PPSA00001'", nullptr, nullptr, nullptr) == SQLITE_OK, "simulate intervening receiving metadata change"); sqlite3_close(db);
    check(restore_save_state("00000001", "PPSA00001", false, after, error) && before["images"].as_string() == after["images"].as_string() && before["fingerprint"].as_string() != after["fingerprint"].as_string(), "unchanged save content cannot hide later database changes");
    check(restore_save_state("00000001", "PPSA00009", false, before, error) && before["images"].as_string() == "absent" && before["database"].size() == 0, "empty destination has explicit absence evidence");
    write("/user/home/00000001/savedata_prospero/PPSA00009/sdimg_new", "new local save");
    check(restore_save_state("00000001", "PPSA00009", false, after, error) && before["fingerprint"].as_string() != after["fingerprint"].as_string(), "new receiving data invalidates an absence safety snapshot");
}
}  // namespace
int main(int argc, char** argv) {
    check(argc == 2, "host root missing"); pbc::fs::set_host_root(argv[1]);
    selection(); transactions(); journal_versions(); recovery_copy_races(); metadata_conflicts(); recovery_entry_identity(); copies(); database_tests(); schema_tests(); receiving_state_tests(); identity_tests();
    std::cout << "restore transaction regression tests passed\n";
}
