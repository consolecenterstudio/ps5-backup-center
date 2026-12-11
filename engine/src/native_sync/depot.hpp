#pragma once

#include <string>
#include "core/json.hpp"
#include "store/store.hpp"

namespace pbc::native_sync {

class Depot {
public:
    Depot(store::Store& storage, std::string root) : storage_(storage), root_(std::move(root)) {}
    bool initialize(std::string& error);
    bool read(Json& value, std::string& error);
    bool acquire(const std::string& token, const std::string& console, std::int64_t expected_generation, std::string& error);
    bool adopt_reconciled(const std::string& token, const std::string& console, std::string& error);
    bool commit(Json value, std::string& error);
    bool release(std::string& error);
    const Json& snapshot() const { return snapshot_; }
    bool held() const { return !token_.empty(); }
    // Destruction deliberately leaves uncertain ownership in place. No expiry-based stealing.
private:
    bool owns(std::string& error);
    store::Store& storage_;
    std::string root_, token_, console_;
    Json snapshot_;
};

}  // namespace pbc::native_sync
