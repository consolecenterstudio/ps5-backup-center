#pragma once

#include <cstdint>
#include <string>
#include "core/json.hpp"

namespace pbc::native_sync {

class Runtime {
public:
    void load(const Json& saved);
    void observe(const std::string& game_state, const std::string& title, std::int64_t now);
    bool due(std::int64_t now, bool scanned) const;
    bool settled(std::int64_t now) const;
    void inspected(std::int64_t now, bool uploads_pending);
    void checked(std::int64_t now, bool uploads_pending, bool reset_backoff = true);
    void network_failed(std::int64_t now);
    void request_check() { state_.set("startup_check", true); }
    Json save() const { return state_; }
private:
    Json state_ = Json::object();
    std::string game_ = "unknown", title_;
};

}  // namespace pbc::native_sync
