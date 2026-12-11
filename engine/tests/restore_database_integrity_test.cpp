#include "saves/restore_database.hpp"
#include "saves/restore_transaction.hpp"
#include "core/fs.hpp"
#include "sqlite3.h"

#include <bit>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <vector>

namespace {
void check(bool ok, const char* why) { if (!ok) { std::cerr << why << '\n'; std::exit(1); } }
sqlite3* open(const std::string& path) {
    check(pbc::fs::mkdirs(pbc::fs::host(std::string(pbc::fs::dirname(path)))), "database fixture directory");
    sqlite3* db = nullptr; check(sqlite3_open(pbc::fs::host(path).c_str(), &db) == SQLITE_OK, "open database fixture"); return db;
}
void sql(sqlite3* db, const std::string& text) { check(sqlite3_exec(db, text.c_str(), nullptr, nullptr, nullptr) == SQLITE_OK, "database fixture statement"); }
void conflict(const std::string& policy) {
    const auto path = "/conflicts/" + policy + "/savedata.db", stage = "/conflicts/" + policy + "/stage.db";
    sqlite3* db = open(path);
    const auto primary = policy == "ABORT" ? "INTEGER PRIMARY KEY AUTOINCREMENT NOT NULL" : "INTEGER PRIMARY KEY ON CONFLICT " + policy;
    sql(db, "CREATE TABLE savedata(id " + primary + ",title_id TEXT,dir_name TEXT);INSERT INTO savedata VALUES(1,'PPSA00001','existing')"); sqlite3_close(db);
    std::string error; pbc::Json before, prepared, unrelated, current;
    check(pbc::saves::restore_database_rows(path, "PPSA00001", before, error) && pbc::saves::restore_database_snapshot(path, stage, error), "consistent staged receiver");
    db = open(stage); sql(db, "INSERT INTO savedata(title_id,dir_name) VALUES('PPSA00001','incoming')"); sqlite3_close(db);
    check(pbc::saves::restore_database_rows(stage, "PPSA00001", prepared, error), "read privately prepared new slot");
    db = open(path); sql(db, "INSERT INTO savedata VALUES(2,'PPSA00002','later-unrelated-game')"); sqlite3_close(db);
    check(pbc::saves::restore_database_rows(path, "PPSA00002", unrelated, error) && pbc::saves::restore_database_preflight(path, error), "accepted table with intervening unrelated allocation");
    const auto hash = pbc::saves::restore_file_hash(path);
    check(!pbc::saves::restore_database_apply(path, "PPSA00001", before, prepared, error), "every conflict policy aborts instead of replacing or ignoring unrelated rows");
    check(pbc::saves::restore_database_rows(path, "PPSA00002", current, error) && current.dump() == unrelated.dump(), "unrelated title allocation survives conflict");
    check(pbc::saves::restore_database_rows(path, "PPSA00001", current, error) && current.dump() == before.dump() && pbc::saves::restore_file_hash(path) == hash, "failed row commit rolls back all changes");
}
std::vector<std::uint64_t> bits(sqlite3* db) {
    sqlite3_stmt* statement = nullptr; check(sqlite3_prepare_v2(db, "SELECT amount FROM savedata ORDER BY id", -1, &statement, nullptr) == SQLITE_OK, "read exact floating values");
    std::vector<std::uint64_t> result; int step;
    while ((step = sqlite3_step(statement)) == SQLITE_ROW) result.push_back(std::bit_cast<std::uint64_t>(sqlite3_column_double(statement, 0)));
    check(step == SQLITE_DONE, "complete floating read"); sqlite3_finalize(statement); return result;
}
void floating_values() {
    const std::string path = "/floating/savedata.db"; sqlite3* db = open(path);
    sql(db, "CREATE TABLE savedata(id INTEGER PRIMARY KEY,title_id TEXT,dir_name TEXT,amount REAL)");
    std::vector<double> values = {1.2345678901234567, std::nextafter(1.0, 2.0), -1.2345678901234567,
        std::numeric_limits<double>::max(), std::numeric_limits<double>::min(), std::numeric_limits<double>::denorm_min(),
        -std::numeric_limits<double>::denorm_min(), 0.0, -0.0};
    std::uint64_t random = 0x612bc231af17d590ULL;
    for (unsigned n = 0; n < 64; ++n) { random ^= random << 13; random ^= random >> 7; random ^= random << 17; const auto value = std::bit_cast<double>(random); if (std::isfinite(value)) values.push_back(value); }
    sqlite3_stmt* insert = nullptr; check(sqlite3_prepare_v2(db, "INSERT INTO savedata VALUES(?1,'PPSA00001',?2,?3)", -1, &insert, nullptr) == SQLITE_OK, "prepare floating fixtures");
    for (std::size_t n = 0; n < values.size(); ++n) {
        const auto slot = "slot" + std::to_string(n);
        check(sqlite3_bind_int64(insert, 1, static_cast<sqlite3_int64>(n + 1)) == SQLITE_OK && sqlite3_bind_text(insert, 2, slot.c_str(), -1, SQLITE_TRANSIENT) == SQLITE_OK &&
              sqlite3_bind_double(insert, 3, values[n]) == SQLITE_OK && sqlite3_step(insert) == SQLITE_DONE, "insert exact floating value"); sqlite3_reset(insert); sqlite3_clear_bindings(insert);
    }
    sqlite3_finalize(insert); const auto before_bits = bits(db); sqlite3_close(db);
    std::string error; pbc::Json rows, after;
    check(pbc::saves::restore_database_rows(path, "PPSA00001", rows, error), "read lossless float snapshot");
    for (const auto& row : rows.items()) check(row["amount"]["value"].as_string().starts_with("ieee754:"), "float snapshot preserves binary64 independently of SQLite formatting");
    check(pbc::saves::restore_database_apply(path, "PPSA00001", rows, rows, error), "unchanged float snapshot is a valid exact replacement");
    db = open(path); check(bits(db) == before_bits, "snapshot and restore preserve every finite binary64 bit"); sqlite3_close(db);
    check(pbc::saves::restore_database_rows(path, "PPSA00001", after, error) && after.dump() == rows.dump(), "lossless verification is stable after restore");
    auto old_rows = pbc::Json::array();
    for (auto row : rows.items()) { auto cell = row["amount"]; cell.set("value", "1.5"); row.set("amount", cell); old_rows.push(row); }
    check(!pbc::saves::restore_database_apply(path, "PPSA00001", old_rows, old_rows, error) && error.find("reviewed recovery") != std::string::npos,
          "lossy legacy decimal REAL journals require review rather than guessing the original binary value");
    db = open(path); check(bits(db) == before_bits, "legacy REAL journal rejection preserves current values"); sqlite3_close(db);
    auto malformed = rows, bad = malformed[0], cell = bad["amount"]; cell.set("value", "ieee754:7ff0000000000000"); bad.set("amount", cell);
    pbc::Json invalid = pbc::Json::array(); invalid.push(bad); for (std::size_t n = 1; n < malformed.size(); ++n) invalid.push(malformed[n]);
    check(!pbc::saves::restore_database_apply(path, "PPSA00001", rows, invalid, error), "nonfinite or malformed float encodings cannot commit");
    db = open(path); check(bits(db) == before_bits, "failed float replacement leaves original values intact"); sqlite3_close(db);
}
}  // namespace

int main(int argc, char** argv) {
    check(argc == 2, "host fixture root required"); pbc::fs::set_host_root(argv[1]);
    for (const auto& policy : {"ABORT", "REPLACE", "IGNORE"}) conflict(policy);
    floating_values(); std::cout << "restore database conflict and binary64 integrity tests passed\n";
}
