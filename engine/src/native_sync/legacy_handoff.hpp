#pragma once

#include "core/json.hpp"

namespace pbc::native_sync {

// Local requests are explicitly reviewed by the person at the console. A
// network request is legacy-only once native sync has claimed its boundary.
inline bool legacy_inbound_save_restore_allowed(bool local, bool legacy_allowed) {
    return local || legacy_allowed;
}

// Treat a bundled save as a save transfer even when the archive also contains
// a game image. This prevents the install path from becoming a bypass.
inline bool archive_has_save_component(const Json& manifest) {
    for (const auto& component : manifest["components"].items())
        if (component["part"].as_string() == "save") return true;
    return false;
}

}  // namespace pbc::native_sync
