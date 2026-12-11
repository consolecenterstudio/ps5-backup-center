#pragma once

#include <string>
#include "core/json.hpp"

namespace pbc::native_sync {

constexpr int fingerprint_version = 1;
bool opaque_id(const std::string& id);
bool content_hash(const std::string& hash);
std::string save_key(const std::string& profile, const std::string& platform, const std::string& title);
Json initial_depot();
Json propose_profiles(const Json& inventories);
bool validate_profiles(const Json& profiles, const Json& inventories, std::string& error);
Json make_plan(const std::string& console, const Json& depot, const Json& local,
               const Json& preferences, const Json& decisions, bool window);
bool plan_matches(const Json& reviewed, const Json& current);

}  // namespace pbc::native_sync
