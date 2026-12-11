#pragma once

#include <functional>
#include <string>
#include "native_sync/depot.hpp"

namespace pbc::native_sync {

struct TransferOps {
    std::function<bool()> idle, window;
    std::function<bool(Json&, std::string&)> inspect;
    std::function<bool(const Json&, const std::string&, const std::string&, Json&, std::string&)> archive;
    std::function<bool(const Json&, std::string&)> verify_archive;
    std::function<bool(const Json&, const std::string&, Json&, std::string&)> publish_archive;
    std::function<bool(const Json&, const Json&, std::string&)> preflight;
    std::function<bool(const Json&, const Json&, const Json&, const std::string&, std::string&)> restore;
    std::function<bool(const Json&, const std::string&, std::string&)> recover_verification_failure;
    std::function<bool(const Json&, std::string&)> journal;
};

// A failure after acquisition intentionally leaves the owner token for reconciliation.
bool execute_row(Depot& depot, const std::string& console, const std::string& token,
                 const Json& reviewed, const std::string& selected_key, const Json& preferences,
                 const Json& decisions, const TransferOps& operations, Json& result, std::string& error);

}  // namespace pbc::native_sync
