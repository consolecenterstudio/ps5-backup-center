#pragma once

#include "saves/restore.hpp"

namespace pbc::saves {
RestoreSaveResult verified_restore_save(const RestoreSaveRequest& request,
                                      const backup::ProgressFn& progress, const std::atomic<bool>& stop);
RestoreSaveResult recover_verified_restore(const RestoreSaveRequest& request);
}  // namespace pbc::saves
