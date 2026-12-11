#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <thread>

#include "native_sync/runtime.hpp"
#include "native_sync/transfer.hpp"

namespace pbc::native_sync {

struct ControllerHooks {
    std::function<std::int64_t()> now;
    std::function<std::chrono::steady_clock::time_point()> monotonic;
    std::function<Json()> game, inventory, validations, recovery_status;
    std::function<bool()> scanned;
    std::function<std::string(const Json&)> destination_identity;
    std::function<bool(Json&, std::string&)> configure;
    std::function<std::unique_ptr<store::Store>(const Json&, std::string&)> storage;
    std::function<bool(const Json&, Json&, const std::atomic<bool>&, std::string&)> inspect;
    std::function<TransferOps(const Json&, const std::function<bool()>&, const std::atomic<bool>&)> operations;
    std::function<bool(const Json&, const Json&, const std::function<bool()>&, const Depot::Observation&, std::string&)> reconcile;
    std::function<bool(const Json&, const Json&, std::string&)> cleanup;
    std::function<void(const std::string&, const std::string&)> notify;
    // Published after an asynchronous settings command finishes so the engine
    // can reopen legacy admission only when ownership was truly released.
    std::function<void(bool)> ownership_changed;
};

class Controller {
public:
    Controller(std::string state_dir, std::string console, ControllerHooks hooks);
    ~Controller() { stop(); }
    bool start(std::string& error);
    void stop();
    Json request(const std::string& method, const std::string& operation, const Json& body, std::string& error);
    bool window_valid(const std::string& id = "") const;
    bool enabled() const;
    // A configured workflow owns native-save automation even while publishing is paused.
    bool owns_automation() const;
    bool protects_archive(const std::string& remote) const;
    // This is deliberately narrower than protects_archive(): a refused startup
    // pauses destructive retention but must not rewrite an ordinary plan.
    bool configured_archive(const std::string& remote) const;
private:
    bool persist(std::string& error);
    bool accept_depot(const Json& config, const Json& snapshot, std::string& error);
    bool finish_check(std::uint64_t epoch, std::string& error);
    bool reconcile(const Json& config, const Json& active, std::uint64_t epoch, std::string& error);
    bool refresh(const Json& config, std::uint64_t epoch, std::string& error);
    bool archive_pending(const Json& config, const Json& plan, std::uint64_t epoch, std::string& error);
    bool run_rows(const Json& config, const Json& plan, const Json& keys, const Json& decisions, const std::string& window, std::uint64_t epoch, std::string& error);
    void observe_games();
    bool settled_locked() const;
    bool window_locked(const std::string& id = "") const;
    bool operation_allowed(std::uint64_t epoch) const;
    void configure_destination(Json updated);
    void loop();
    void failure(const std::string& error, bool network, bool interrupted = false);
    std::int64_t now() const;
    std::int64_t scheduler_time() const;
    std::chrono::steady_clock::time_point monotonic() const;
    std::string dir_, console_, startup_error_;
    ControllerHooks hooks_;
    // A controller is single-use. Serialize start/stop so a shutdown cannot
    // miss a worker that is being created concurrently.
    std::mutex lifecycle_mu_;
    bool stopped_ = false;
    mutable std::mutex mutex_;
    std::condition_variable cv_;
    Json state_ = Json::object(), config_ = Json::object(), depot_ = Json::object(), plan_ = Json::object();
    Json command_;
    Json game_;
    Runtime runtime_;
    std::chrono::steady_clock::time_point game_seen_{};
    std::uint64_t game_epoch_ = 0, window_epoch_ = 0;
    std::string window_id_;
    std::chrono::steady_clock::time_point window_end_{};
    std::chrono::steady_clock::time_point window_seen_{};
    std::chrono::steady_clock::time_point reconcile_after_{};
    bool refresh_requested_ = false;
    std::uint64_t config_epoch_ = 0;
    std::atomic<bool> stop_{false};
    std::thread worker_, observer_;
};

}  // namespace pbc::native_sync
