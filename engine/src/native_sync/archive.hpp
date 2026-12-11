#pragma once

#include <atomic>
#include "core/json.hpp"
#include "store/store.hpp"

namespace pbc::native_sync {

bool archive_path(const std::string& path, const std::string& root);
bool archive_bytes(store::Store& storage, const Json& reference, std::uint64_t& bytes, std::string& error);
// Optional root inspection/protection metadata never changes manifest-bound payload verification.
bool verify_archive(store::Store& storage, const Json& reference, const std::atomic<bool>& stop, std::string& error);
bool copy_archive(store::Store& storage, const Json& source, const std::string& destination,
                  const std::atomic<bool>& stop, Json& result, std::string& error);

}  // namespace pbc::native_sync
