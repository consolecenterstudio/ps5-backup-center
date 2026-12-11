#include "saves/restore_database.hpp"

#include <algorithm>
#include <bit>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <vector>

#include "core/fs.hpp"
#include "core/util.hpp"
#include "saves/restore_transaction.hpp"
#include "saves/source_selection.hpp"
#include "sync_profiles.hpp"
#include "sqlite3.h"

namespace pbc::saves {
namespace {
std::string hex(const unsigned char* data, int size) {
    constexpr char digits[] = "0123456789abcdef";
    std::string out;
    for (int n = 0; n < size; ++n) { out += digits[data[n] >> 4]; out += digits[data[n] & 15]; }
    return out;
}
bool unhex(const std::string& text, std::string& out) {
    if (text.size() % 2 || text.find_first_not_of("0123456789abcdef") != std::string::npos) return false;
    auto nibble = [](char c) { return c <= '9' ? c - '0' : c - 'a' + 10; };
    for (std::size_t n = 0; n < text.size(); n += 2) out += static_cast<char>((nibble(text[n]) << 4) | nibble(text[n + 1]));
    return true;
}
bool rows(sqlite3* db, const std::string& title, Json& out) {
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db, "SELECT * FROM savedata WHERE title_id=?1", -1, &st, nullptr) != SQLITE_OK) return false;
    sqlite3_bind_text(st, 1, title.c_str(), -1, SQLITE_TRANSIENT);
    std::vector<std::pair<std::string, Json>> sorted;
    int result;
    while ((result = sqlite3_step(st)) == SQLITE_ROW) {
        Json row = Json::object();
        for (int i = 0; i < sqlite3_column_count(st); ++i) {
            Json cell = Json::object();
            const int type = sqlite3_column_type(st, i);
            cell.set("type", type);
            if (type == SQLITE_INTEGER) cell.set("value", std::to_string(sqlite3_column_int64(st, i)));
            else if (type == SQLITE_FLOAT) {
                const double value = sqlite3_column_double(st, i);
                if (!std::isfinite(value)) { sqlite3_finalize(st); return false; }
                char bits[17];
                std::snprintf(bits, sizeof bits, "%016llx", static_cast<unsigned long long>(std::bit_cast<std::uint64_t>(value)));
                cell.set("value", std::string("ieee754:") + bits);
            }
            else if (type == SQLITE_TEXT || type == SQLITE_BLOB) cell.set("value", hex(static_cast<const unsigned char*>(sqlite3_column_blob(st, i)), sqlite3_column_bytes(st, i)));
            row.set(sqlite3_column_name(st, i), cell);
        }
        sorted.emplace_back(row.dump(), std::move(row));
    }
    sqlite3_finalize(st);
    if (result != SQLITE_DONE) return false;
    std::sort(sorted.begin(), sorted.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    out = Json::array();
    for (auto& row : sorted) out.push(std::move(row.second));
    return true;
}
bool safe_column(const std::string& name) {
    return !name.empty() && name.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_") == std::string::npos;
}
bool bind(sqlite3_stmt* st, int index, const Json& cell) {
    const std::string value = cell["value"].as_string();
    const int type = static_cast<int>(cell["type"].as_int());
    if (type == SQLITE_NULL) return sqlite3_bind_null(st, index) == SQLITE_OK;
    if (type == SQLITE_INTEGER) {
        errno = 0;
        char* end = nullptr;
        const auto number = std::strtoll(value.c_str(), &end, 10);
        return errno != ERANGE && end != value.c_str() && !*end && sqlite3_bind_int64(st, index, number) == SQLITE_OK;
    }
    if (type == SQLITE_FLOAT) {
        if (!value.starts_with("ieee754:") || value.size() != 24 || value.find_first_not_of("0123456789abcdef", 8) != std::string::npos) return false;
        errno = 0;
        char* end = nullptr;
        const auto bits = static_cast<std::uint64_t>(std::strtoull(value.c_str() + 8, &end, 16));
        const double number = std::bit_cast<double>(bits);
        return errno != ERANGE && std::isfinite(number) && end && !*end && sqlite3_bind_double(st, index, number) == SQLITE_OK;
    }
    std::string bytes;
    if (!unhex(value, bytes)) return false;
    if (type == SQLITE_TEXT) return sqlite3_bind_text(st, index, bytes.data(), static_cast<int>(bytes.size()), SQLITE_TRANSIENT) == SQLITE_OK;
    return type == SQLITE_BLOB && sqlite3_bind_blob(st, index, bytes.data(), static_cast<int>(bytes.size()), SQLITE_TRANSIENT) == SQLITE_OK;
}

bool replacement_valid(sqlite3* db, const std::string& title, const Json& replacement) {
    sqlite3_stmt* statement = nullptr;
    if (sqlite3_prepare_v2(db, "SELECT * FROM savedata LIMIT 0", -1, &statement, nullptr) != SQLITE_OK) return false;
    std::vector<std::string> columns;
    for (int n = 0; n < sqlite3_column_count(statement); ++n) columns.emplace_back(sqlite3_column_name(statement, n));
    sqlite3_finalize(statement);
    for (const auto& row : replacement.items()) {
        if (!row.is_object() || row.size() != columns.size()) return false;
        for (const auto& column : columns) if (!row.has(column)) return false;
        std::string decoded;
        if (row["title_id"]["type"].as_int() != SQLITE_TEXT || !unhex(row["title_id"]["value"].as_string(), decoded) || decoded != title) return false;
    }
    return true;
}
bool supported_schema(sqlite3* db) {
    sqlite3_stmt* statement = nullptr;
    if (sqlite3_prepare_v2(db, "SELECT name FROM sqlite_master WHERE type='trigger' AND tbl_name='savedata' COLLATE NOCASE", -1, &statement, nullptr) != SQLITE_OK) return false;
    const int triggers = sqlite3_step(statement); sqlite3_finalize(statement);
    if (triggers != SQLITE_DONE) return false;
    if (sqlite3_prepare_v2(db, "SELECT name FROM sqlite_master WHERE type='table'", -1, &statement, nullptr) != SQLITE_OK) return false;
    bool ok = true; int result;
    while ((result = sqlite3_step(statement)) == SQLITE_ROW) {
        const auto* table_text = reinterpret_cast<const char*>(sqlite3_column_text(statement, 0));
        if (!table_text) { ok = false; break; }
        const std::string table(table_text);
        if (!safe_column(table)) { ok = false; break; }
        const auto query = "PRAGMA foreign_key_list(" + table + ")"; sqlite3_stmt* keys = nullptr;
        if (sqlite3_prepare_v2(db, query.c_str(), -1, &keys, nullptr) != SQLITE_OK) { ok = false; break; }
        int key;
        while ((key = sqlite3_step(keys)) == SQLITE_ROW) {
            const auto* reference = reinterpret_cast<const char*>(sqlite3_column_text(keys, 2));
            if (!reference || sqlite3_stricmp(table.c_str(), "savedata") == 0 || sqlite3_stricmp(reference, "savedata") == 0) { ok = false; break; }
        }
        if (key != SQLITE_DONE) ok = false;
        sqlite3_finalize(keys); if (!ok) break;
    }
    if (result != SQLITE_DONE) ok = false;
    sqlite3_finalize(statement); return ok;
}
}  // namespace

bool restore_database_snapshot(const std::string& source, const std::string& destination, std::string& error) {
    if (fs::exists(fs::host(destination)) || !fs::mkdirs(fs::host(std::string(fs::dirname(destination))))) { error = "invalid database snapshot destination"; return false; }
    sqlite3 *src = nullptr, *dst = nullptr;
    bool ok = sqlite3_open_v2(fs::host(source).c_str(), &src, SQLITE_OPEN_READONLY, nullptr) == SQLITE_OK &&
              sqlite3_open_v2(fs::host(destination).c_str(), &dst, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr) == SQLITE_OK;
    if (ok) {
        sqlite3_backup* backup = sqlite3_backup_init(dst, "main", src, "main");
        if (!backup) ok = false;
        else { const int copied = sqlite3_backup_step(backup, -1), finished = sqlite3_backup_finish(backup); ok = copied == SQLITE_DONE && finished == SQLITE_OK; }
    }
    if (src && sqlite3_close(src) != SQLITE_OK) ok = false;
    if (dst && sqlite3_close(dst) != SQLITE_OK) ok = false;
    if (!ok) error = "consistent save database snapshot failed";
    return ok;
}

bool restore_database_rows(const std::string& database, const std::string& title, Json& result, std::string& error) {
    sqlite3* db = nullptr;
    bool ok = sqlite3_open_v2(fs::host(database).c_str(), &db, SQLITE_OPEN_READONLY, nullptr) == SQLITE_OK;
    if (ok) ok = rows(db, title, result);
    if (db && sqlite3_close(db) != SQLITE_OK) ok = false;
    if (!ok) error = "save database rows unreadable";
    return ok;
}
bool restore_database_preflight(const std::string& database, std::string& error) {
    sqlite3* db = nullptr;
    bool ok = sqlite3_open_v2(fs::host(database).c_str(), &db, SQLITE_OPEN_READONLY, nullptr) == SQLITE_OK;
    if (ok) ok = supported_schema(db);
    sqlite3_stmt* check = nullptr;
    if (ok) ok = sqlite3_prepare_v2(db, "PRAGMA quick_check", -1, &check, nullptr) == SQLITE_OK;
    if (ok) {
        ok = sqlite3_step(check) == SQLITE_ROW;
        const auto* result = ok ? reinterpret_cast<const char*>(sqlite3_column_text(check, 0)) : nullptr;
        ok = result && std::string(result) == "ok" && sqlite3_step(check) == SQLITE_DONE;
    }
    if (check) sqlite3_finalize(check);
    if (db && sqlite3_close(db) != SQLITE_OK) ok = false;
    if (!ok) error = "save database schema/integrity needs reviewed platform support";
    return ok;
}

bool restore_database_owner(const Json& value, std::uint64_t account, std::uint32_t user) {
    if (!value.is_array() || !value.size()) return false;
    for (const auto& row : value.items()) {
        if (row["account_id"]["type"].as_int() != SQLITE_INTEGER || row["user_id"]["type"].as_int() != SQLITE_INTEGER ||
            row["account_id"]["value"].as_string() != std::to_string(std::bit_cast<std::int64_t>(account)) ||
            row["user_id"]["value"].as_string() != std::to_string(user)) return false;
    }
    return true;
}

bool restore_save_state(const std::string& user, const std::string& title, bool ps4, Json& state, std::string& error) {
    if (!sync_profiles::valid_user(user) || !valid_save_component(title)) { error = "invalid save state identity"; return false; }
    const auto database = std::string("/system_data/") + (ps4 ? "savedata/" : "savedata_prospero/") + user + "/db/user/savedata.db";
    const auto images = "/user/home/" + user + (ps4 ? "/savedata/" : "/savedata_prospero/") + title;
    const auto meta = "/user/home/" + user + (ps4 ? "/savedata_meta/user/" : "/savedata_prospero_meta/user/") + title;
    Json before, after;
    if (!restore_database_rows(database, title, before, error)) return false;
    const auto image_signature = restore_tree_signature(images, error), meta_signature = restore_tree_signature(meta, error);
    if (image_signature.empty() || meta_signature.empty() || !restore_database_rows(database, title, after, error) || before.dump() != after.dump()) {
        if (error.empty()) error = "save database changed while capturing state";
        return false;
    }
    state = Json::object(); state.set("version", 1); state.set("images", image_signature); state.set("metadata", meta_signature); state.set("database", before);
    const auto text = state.dump(); Sha256 hash; hash.add(text.data(), text.size()); state.set("fingerprint", hash.hex()); return true;
}

bool restore_database_apply(const std::string& database, const std::string& title,
                           const Json& expected, const Json& replacement, std::string& error) {
    for (const auto* rows : {&expected, &replacement}) for (const auto& row : rows->items()) for (const auto& [column, cell] : row.members()) {
        (void)column;
        if (cell["type"].as_int() == SQLITE_FLOAT && !cell["value"].as_string().starts_with("ieee754:")) {
            error = "legacy decimal REAL snapshots require reviewed recovery"; return false;
        }
    }
    sqlite3* db = nullptr;
    if (!expected.is_array() || !replacement.is_array() || sqlite3_open_v2(fs::host(database).c_str(), &db, SQLITE_OPEN_READWRITE, nullptr) != SQLITE_OK) {
        if (db) sqlite3_close(db);
        error = "save database unavailable for commit"; return false;
    }
    sqlite3_busy_timeout(db, 1000);
    bool ok = sqlite3_exec(db, "PRAGMA foreign_keys=ON; PRAGMA synchronous=FULL; BEGIN IMMEDIATE", nullptr, nullptr, nullptr) == SQLITE_OK &&
              supported_schema(db) && replacement_valid(db, title, replacement);
    Json current;
    if (ok) ok = rows(db, title, current) && current.dump() == expected.dump();
    sqlite3_stmt* st = nullptr;
    if (ok) ok = sqlite3_prepare_v2(db, "DELETE FROM savedata WHERE title_id=?1", -1, &st, nullptr) == SQLITE_OK;
    if (ok) { sqlite3_bind_text(st, 1, title.c_str(), -1, SQLITE_TRANSIENT); ok = sqlite3_step(st) == SQLITE_DONE; }
    if (st) sqlite3_finalize(st);
    for (const auto& row : replacement.items()) {
        if (!ok || !row.is_object() || row.members().empty()) { ok = false; break; }
        std::string columns, placeholders;
        for (const auto& [column, cell] : row.members()) {
            (void)cell;
            if (!safe_column(column)) { ok = false; break; }
            columns += (columns.empty() ? "" : ",") + column;
            placeholders += (placeholders.empty() ? "" : ",") + std::string("?");
        }
        const std::string sql = "INSERT OR ABORT INTO savedata(" + columns + ") VALUES(" + placeholders + ")";
        st = nullptr;
        if (ok) ok = sqlite3_prepare_v2(db, sql.c_str(), -1, &st, nullptr) == SQLITE_OK;
        int index = 1;
        for (const auto& [column, cell] : row.members()) { (void)column; if (ok) ok = bind(st, index++, cell); }
        if (ok) ok = sqlite3_step(st) == SQLITE_DONE;
        if (st) sqlite3_finalize(st);
    }
    if (ok) ok = rows(db, title, current) && current.dump() == replacement.dump();
    if (ok) ok = sqlite3_exec(db, "COMMIT", nullptr, nullptr, nullptr) == SQLITE_OK;
    if (!ok) sqlite3_exec(db, "ROLLBACK", nullptr, nullptr, nullptr);
    if (sqlite3_close(db) != SQLITE_OK) ok = false;
    if (!ok) error = "save database changed or commit verification failed";
    return ok;
}

}  // namespace pbc::saves
