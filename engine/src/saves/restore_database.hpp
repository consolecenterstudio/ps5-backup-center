#pragma once
#include <string>

#include "core/json.hpp"

namespace pbc::saves {

bool restore_database_snapshot(const std::string& source, const std::string& destination, std::string& error);
bool restore_database_rows(const std::string& database, const std::string& title, Json& rows, std::string& error);
bool restore_database_apply(const std::string& database, const std::string& title,
                           const Json& expected, const Json& replacement, std::string& error);
bool restore_database_owner(const Json& rows, std::uint64_t account, std::uint32_t user);
bool restore_save_state(const std::string& user, const std::string& title, bool ps4, Json& state, std::string& error);
bool restore_database_preflight(const std::string& database, std::string& error);

}  // namespace pbc::saves
