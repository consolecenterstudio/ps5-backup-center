#include "native_sync/runtime.hpp"

#include <algorithm>

namespace pbc::native_sync {

void Runtime::load(const Json& saved) {
    state_ = saved.is_object() ? saved : Json::object();
    state_.set("version", 1); state_.set("pending_uploads", true); state_.set("startup_check", true);
    state_.set("awaiting_idle", true);
    // Persist pending work, but never reuse timers from a previous boot.
    state_.set("last_check", 0); state_.set("retry_at", 0); state_.set("settle_until", 0);
    game_ = "unknown"; title_.clear();
}
void Runtime::observe(const std::string& game_state, const std::string& title, std::int64_t now) {
    if (game_state != "idle") state_.set("awaiting_idle", true);
    if (game_state == "running" && (game_ != "running" || title_ != title)) {
        state_.set("play_epoch", state_["play_epoch"].as_int() + 1); state_.set("pending_uploads", true);
        state_.set("awaiting_idle", true);
    }
    if (game_ == "running" && (game_state != "running" || title_ != title)) {
        state_.set("closed_title", title_); state_.set("pending_uploads", true);
        state_.set("check_after_close", true);
    }
    if (game_state == "idle" && state_["awaiting_idle"].as_bool()) { state_.set("settle_until", now + 60); state_.set("awaiting_idle", false); }
    game_ = game_state; title_ = game_state == "running" ? title : "";
}
bool Runtime::settled(std::int64_t now) const {
    return game_ == "idle" && now >= state_["settle_until"].as_int();
}
bool Runtime::due(std::int64_t now, bool scanned) const {
    if (!scanned || !settled(now) || now < state_["retry_at"].as_int()) return false;
    return state_["startup_check"].as_bool() || state_["check_after_close"].as_bool() || now >= state_["last_check"].as_int() + 300;
}
void Runtime::inspected(std::int64_t now, bool uploads_pending) {
    state_.set("last_check", now); state_.set("pending_uploads", uploads_pending);
}
void Runtime::checked(std::int64_t now, bool uploads_pending, bool reset_backoff) {
    inspected(now, uploads_pending); state_.set("startup_check", false); state_.set("check_after_close", false);
    if (reset_backoff) { state_.set("retry_at", 0); state_.set("network_failures", 0); }
}
void Runtime::network_failed(std::int64_t now) {
    const auto attempts = std::clamp<std::int64_t>(state_["network_failures"].as_int() + 1, 1, 5);
    const int delays[] = {30, 60, 120, 300, 300};
    state_.set("network_failures", attempts); state_.set("retry_at", now + delays[attempts - 1]);
    state_.set("startup_check", true); state_.set("pending_uploads", true);
}

}  // namespace pbc::native_sync
