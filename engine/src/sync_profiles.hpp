#pragma once

#include <string>

#include "core/json.hpp"

namespace pbc::sync_profiles {

bool valid_user(const std::string& user);
std::string normalized_account(std::string id);

// Pure inventory matching; empty destination saves still retain their user.
Json peer_rows(const Json& here, const Json& there, const Json& prefs, std::string& error);
Json account_choices(const Json& overview);
Json with_local_accounts(Json overview, const Json& accounts);
Json nas_rows(const Json& here, const Json& summary, const Json& installed, const std::string& nas, std::string& error);

// Task API account filters accept local user IDs, never overview account keys.
Json backup_request(const Json& row, bool there, const std::string& place = "");
Json send_request(const Json& row, const std::string& place, bool from_here);
bool transfer_users_valid(const Json& row, bool peer);

}  // namespace pbc::sync_profiles
