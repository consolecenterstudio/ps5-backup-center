#include "accounts/accounts.hpp"
#include "core/fs.hpp"
#include "saves/garlic_core.h"
#include "saves/restore.hpp"

#include <cstdlib>
#include <cstring>
#include <iostream>

namespace {
struct Fixture {
    std::string mode, title, receiving;
    unsigned imports = 0, finishes = 0, mounts = 0;
} fixture;
void check(bool ok, const char* why) { if (!ok) { std::cerr << why << '\n'; std::exit(1); } }
void write(const std::string& path, const std::string& value) { check(pbc::fs::write_atomic(pbc::fs::host(path), value), "write legacy owner fixture"); }
void run_case(const std::string& root, bool ps4, const std::string& mode) {
    pbc::fs::set_host_root(root);
    fixture = {mode, ps4 ? "CUSA00001" : "PPSA00001", "", 0, 0, 0};
    fixture.receiving = "/user/home/00000001/" + std::string(ps4 ? "savedata/" : "savedata_prospero/") + fixture.title + "/sdimg_slot";
    write("/source/sdimg_slot", "incoming"); if (ps4) write("/source/slot.bin", "sealed key"); write(fixture.receiving, "receiving");
    pbc::saves::RestoreSaveRequest request; request.images_dir = "/source"; request.title_id = fixture.title;
    request.user_id = "00000001"; request.state_dir = "/state"; request.allow_resign = true;
    request.check_only = mode == "check_unmount";
    const std::atomic<bool> stop{false}; const auto result = pbc::saves::restore_save(request, nullptr, stop);
    check(result.ok == mode.empty(), "only a complete result for the exact selected owner may report success");
    if (mode == "zero" || mode == "unknown" || mode == "preflight_owner") {
        check(!fixture.finishes, "uncertain selected account fails before platform installation");
        std::string content; check(pbc::fs::read(pbc::fs::host(fixture.receiving), content) && content == "receiving", "preflight refusal preserves the receiving save");
    }
    if (mode.starts_with("finish_")) check(result.code == "finish", "incomplete ownership or database result is a finish failure");
    if (mode == "check_unmount") check(result.code == "unmount" && fixture.finishes == 0, "check-only cannot succeed before releasing its working mount");
    if (mode.starts_with("mount_")) check(result.code == "verify", "installed ownership must match the selected nonzero account");
}
}  // namespace

namespace pbc::accounts {
std::vector<Account> list() {
    Account account; account.user_id = "00000001";
    account.account_id = fixture.mode == "unknown" ? "" : fixture.mode == "zero" ? "0x0000000000000000" : "0x0000000000001234";
    return {account};
}
}  // namespace pbc::accounts
#if __has_include("saves/verified_restore.hpp")
namespace pbc::saves {
bool restore_incoming_allowed(const std::string&, std::string&) { return true; }
RestoreSaveResult verified_restore_save(const RestoreSaveRequest&, const backup::ProgressFn&, const std::atomic<bool>&) { std::abort(); }
}  // namespace pbc::saves
#endif
extern "C" {
void gc_set_log(void (*)(const char*)) {}
int gc_running_title(char out[16]) { out[0] = 0; return 0; }
int gc_probe_running_title(char out[16]) { out[0] = 0; return 0; }
int gc_unmount(void) { return fixture.mode == "check_unmount" || (fixture.mode == "mount_unmount" && fixture.mounts != 0) ? -1 : 0; }
int gc_import_encrypted(const char*, const char*, int ps4, const char*, gc_import_info* out, char*, size_t) {
    ++fixture.imports; *out = {};
    std::snprintf(out->title_id, sizeof out->title_id, "%s", fixture.title.c_str()); std::snprintf(out->dir_name, sizeof out->dir_name, "slot");
    out->ps4 = ps4; out->match = out->user_account_known = 1;
    out->save_account_id = 0x1234; out->user_account_id = fixture.mode == "preflight_owner" ? 0x2222 : 0x1234; return 0;
}
int gc_import_finish(const char*, const gc_finish_options* options, gc_finish_info* out, char*, size_t) {
    check(options == nullptr, "exercise strict default legacy finish options"); ++fixture.finishes; *out = {};
    out->account_id = fixture.mode == "finish_account" ? 0x2222 : 0x1234;
    out->owner_result = fixture.mode == "finish_owner" ? 2 : 0; out->db_ok = fixture.mode != "finish_database";
    if (fixture.mode == "finish_warning") std::snprintf(out->warning, sizeof out->warning, "ownership incomplete");
    write(fixture.receiving, "installed"); return 0;
}
int gc_mount_save(const char*, gc_mount_info* out, char*, size_t) {
    ++fixture.mounts; *out = {}; out->sfo_ok = out->files = 1;
    out->user_id = fixture.mode == "mount_local_user" ? 2 : 1; out->owner_fields_known = fixture.mode != "mount_unknown_owner";
    out->owner_parameters_valid = fixture.mode != "mount_parameters";
    out->ps4 = (fixture.title.starts_with("CUSA") ? 1 : 0) ^ (fixture.mode == "mount_platform" ? 1 : 0);
    out->account_id = fixture.mode == "mount_owner" ? 0x2222 : fixture.mode == "mount_zero" ? 0 : 0x1234; return 0;
}
}

int main(int argc, char** argv) {
    check(argc == 2, "legacy owner fixture host root required"); unsigned cases = 0;
    for (const bool ps4 : {false, true}) for (const std::string mode : {"", "zero", "unknown", "preflight_owner", "finish_owner", "finish_account", "finish_database", "finish_warning", "mount_owner", "mount_zero", "mount_local_user", "mount_unknown_owner", "mount_unmount", "check_unmount", "mount_parameters", "mount_platform"})
        run_case(std::string(argv[1]) + "/case-" + std::to_string(cases++), ps4, mode);
    std::cout << "production legacy exact-owner and database-result tests passed (" << cases << " cases)\n";
}
