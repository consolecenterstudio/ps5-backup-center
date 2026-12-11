#include "saves/source_selection.hpp"

#include <set>

#include "sync_profiles.hpp"

namespace pbc::saves {

bool valid_save_component(const std::string& value) {
    return !value.empty() && value.size() <= 128 && value != "." && value != ".." &&
           value.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-. ") == std::string::npos;
}

bool select_save_source(const Json& m, const std::string& user, const std::string& title,
                        SaveSource& out, std::string& error) {
    out = {};
    error.clear();
    const std::string tid = m["item"]["title_id"].as_string();
    if (!valid_save_component(tid) || (!title.empty() && title != tid) || (!user.empty() && !sync_profiles::valid_user(user))) {
        error = "invalid save source profile or title";
        return false;
    }
    std::set<std::string> found;
    for (const auto& c : m["components"].items()) {
        if (c["part"].as_string() != "save") continue;
        const auto& meta = c["meta"];
        const std::string fmt = meta["format"].as_string(), uid = meta["user_id"].as_string();
        if (fmt != "ps4-savedata" && fmt != "ps5-savedata") continue;
        if (!sync_profiles::valid_user(uid)) { error = "invalid save source user"; return false; }
        if (!user.empty() && uid != user) continue;
        const std::string platform = fmt == "ps4-savedata" ? "ps4" : "ps5";
        if (!found.insert(platform + ":" + uid).second) { error = "duplicate save source component"; return false; }
        out = {uid, platform, tid, "data/save/" + platform + "/" + uid + "/" + tid + "/images"};
    }
    if (found.size() != 1) {
        error = found.empty() ? "save source profile not found" : "choose one source profile and save format";
        out = {};
        return false;
    }
    return true;
}

}  // namespace pbc::saves
