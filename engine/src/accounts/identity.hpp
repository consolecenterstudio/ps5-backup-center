#pragma once

#include <string>
#include "accounts/identity.h"
#include "core/json.hpp"

namespace pbc::accounts {

pbc_account_identity read_identity(const std::string& user_id);
const char* identity_status(int status);
Json associate_registry_slots(Json slots, const Json& users);
Json ownership_capability(const pbc_account_identity& identity);

}  // namespace pbc::accounts
