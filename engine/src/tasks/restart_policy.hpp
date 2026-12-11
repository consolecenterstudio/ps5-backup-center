#pragma once

#include "core/json.hpp"

namespace pbc::tasks {

inline bool restore_requires_reconciliation(const Json& request) {
    return !request["check_only"].as_bool();
}

inline bool restore_no_live_write(const Json& request, const Json& report, const std::string& state,
                                  const std::string& code) {
    if (request["check_only"].as_bool()) return true;
    if (state == "running" || report["requires_recovery"].as_bool()) return false;
    if (report["no_live_write"].as_bool()) return true;
    // Older terminal failures have no proof field. Only errors before every import are safe.
    return state == "failed" && (code == "bad_bundle" || code == "source_profile" || code == "no_user" ||
        code == "no_account_id" || code == "game_running" || code == "game_unknown" || code == "safety");
}

inline bool interrupted_restore(const Json& request, std::int64_t started, const std::string& state,
                                const Json& report = Json(), const std::string& code = {}) {
    return restore_requires_reconciliation(request) && started != 0 && state != "done" &&
           !restore_no_live_write(request, report, state, code);
}

}  // namespace pbc::tasks
