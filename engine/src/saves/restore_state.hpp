#pragma once

#include <string>
#include "core/json.hpp"

namespace pbc::saves {

Json restore_recovery_status(const std::string& state_dir);
bool restore_incoming_allowed(const std::string& state_dir, std::string& error);
bool restore_pause_incoming(const std::string& state_dir, const std::string& transaction,
                            const std::string& reason, std::string& error);

}  // namespace pbc::saves
