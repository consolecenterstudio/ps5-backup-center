#include "accounts/identity.hpp"

#include <cstring>
#include <cstdlib>
#include <mutex>

#include "core/fs.hpp"
#include "sync_profiles.hpp"

#if defined(PBCK_PS5)
extern "C" {
int sceUserServiceInitialize(const void*);
int sceUserServiceGetNpAccountId(int, std::uint64_t*);
}
#endif

namespace pbc::accounts {

const char* identity_status(int status) {
    if (status == PBC_ID_CONFIRMED_ZERO) return "confirmed_zero";
    if (status == PBC_ID_NONZERO) return "known_nonzero";
    return "unknown";
}

pbc_account_identity read_identity(const std::string& user_id) {
    pbc_account_identity result{}; result.read_result = -1;
    if (!sync_profiles::valid_user(user_id)) return result;
#if defined(PBCK_PS5)
    static std::once_flag initialized;
    std::call_once(initialized, [] { (void)sceUserServiceInitialize(nullptr); });
    alignas(8) unsigned char buffer[512] = {};
    result.read_result = sceUserServiceGetNpAccountId(static_cast<int>(std::strtoul(user_id.c_str(), nullptr, 16)), reinterpret_cast<std::uint64_t*>(buffer));
    if (result.read_result != 0) return result;
    std::memcpy(&result.account_id, buffer, sizeof result.account_id);
#else
    std::string text;
    if (!fs::read(fs::host("/user/home/" + user_id + "/pbc-test-account-id"), text, 64)) return result;
    const auto last = text.find_last_not_of(" \t\r\n");
    if (last == std::string::npos) return result;
    text.resize(last + 1);
    if (text.size() != 18 || text.substr(0, 2) != "0x" || text.find_first_not_of("0123456789abcdefABCDEF", 2) != std::string::npos) return result;
    result.account_id = std::strtoull(text.c_str() + 2, nullptr, 16);
    result.read_result = 0;
#endif
    result.status = result.account_id ? PBC_ID_NONZERO : PBC_ID_CONFIRMED_ZERO;
    return result;
}

Json ownership_capability(const pbc_account_identity& identity) {
    Json capability = Json::object();
    capability.set("identity_status", identity_status(identity.status));
    capability.set("identity_read_result", identity.read_result);
    capability.set("preparation_possible", identity.status != PBC_ID_UNKNOWN);
    capability.set("ps4_destination_template_required", true);
    capability.set("hardware_validated", false);
    capability.set("incoming_eligible", false);
    capability.set("blocker", identity.status == PBC_ID_UNKNOWN ? "identity_unreadable" : "platform_validation_required");
    return capability;
}

Json associate_registry_slots(Json slots, const Json& users) {
    Json out = Json::array();
    for (const auto& input : slots.items()) {
        Json slot = Json::object();
        for (const auto& [key, value] : input.members()) if (key != "user_id") slot.set(key, value);
        const auto id = sync_profiles::normalized_account(slot["account_id"].as_string());
        unsigned same_slots = 0, same_users = 0; std::string selected;
        if (!id.empty() && slot["account_read_status"].as_string() == "known_nonzero") {
            for (const auto& other : slots.items()) if (other["account_read_status"].as_string() == "known_nonzero" && sync_profiles::normalized_account(other["account_id"].as_string()) == id) ++same_slots;
            for (const auto& user : users.items()) if (user["account_status"].as_string() == "known_nonzero" && sync_profiles::normalized_account(user["account_id"].as_string()) == id) {
                ++same_users; selected = user["user_id"].as_string();
            }
        }
        const bool unique = same_slots == 1 && same_users == 1 && sync_profiles::valid_user(selected);
        slot.set("user_association", unique ? "unique_account_id" : "unavailable");
        if (unique) slot.set("user_id", selected);
        out.push(slot);
    }
    return out;
}

}  // namespace pbc::accounts

extern "C" pbc_account_identity pbc_read_account_identity(const char* user_id) {
    return pbc::accounts::read_identity(user_id ? user_id : "");
}
