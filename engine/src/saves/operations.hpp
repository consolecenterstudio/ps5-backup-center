#pragma once

#include <mutex>

namespace pbc::saves {

// Mount/import is a sequence of calls; the C core's per-call lock is insufficient.
inline std::recursive_mutex& operation_mutex() {
    static std::recursive_mutex mutex;
    return mutex;
}

}  // namespace pbc::saves
