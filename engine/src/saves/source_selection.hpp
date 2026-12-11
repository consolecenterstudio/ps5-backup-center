#pragma once

#include <string>
#include <vector>

#include "core/json.hpp"

namespace pbc::saves {

struct SaveSource {
    std::string user_id, platform, title_id, images;
};

// Exactly one source profile/format, selected before staging any image.
bool select_save_source(const Json& manifest, const std::string& user_id,
                        const std::string& title_id, SaveSource& out, std::string& error);
bool valid_save_component(const std::string& value);

}  // namespace pbc::saves
