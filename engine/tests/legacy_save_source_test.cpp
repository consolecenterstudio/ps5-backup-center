#include "saves/inspect.hpp"
#include "saves/restore.hpp"
#include "saves/garlic_core.h"
#include "core/fs.hpp"

#include <cstdlib>
#include <cstring>
#include <iostream>

namespace {
using pbc::Json;
unsigned imports = 0, finishes = 0;
std::string expected_title;
void check(bool ok, const char* why) { if (!ok) { std::cerr << why << '\n'; std::exit(1); } }
void write(const std::string& path, const std::string& value) {
    check(pbc::fs::write_atomic(pbc::fs::host(path), value), "source fixture write failed");
}
std::string read(const std::string& path) {
    std::string value; check(pbc::fs::read(pbc::fs::host(path), value), "source fixture read failed"); return value;
}
void run_case(bool ps4, bool same_slot) {
    expected_title = ps4 ? "CUSA00001" : "PPSA00001";
    const auto family = std::string(ps4 ? "ps4" : "ps5");
    const auto root = "/nas/" + family + (same_slot ? "-same.pbck" : "-different.pbck");
    const auto first = root + "/data/save/" + family + "/00000001/" + expected_title + "/images";
    const auto second = root + "/data/save/" + family + "/00000002/" + expected_title + "/images";
    const auto second_slot = std::string(same_slot ? "slot" : "other");
    write(first + "/sdimg_slot", "intended source user one");
    write(second + "/sdimg_" + second_slot, "other person source user two");
    if (ps4) { write(first + "/slot.bin", "first sealed key"); write(second + "/" + second_slot + ".bin", "second sealed key"); }
    auto storage = pbc::store::local(); const std::atomic<bool> stop{false}; std::string error;
    const auto staging = root + "-staging";
    auto paths = pbc::saves::fetch_images(*storage, root, staging, expected_title, "00000002", nullptr, stop, error, true);
    check(paths.empty() && error.find("choose one source profile") != std::string::npos, "equal receiving IDs and distinct slots cannot choose or combine source profiles");
    check(!pbc::fs::exists(pbc::fs::host(staging)), "ambiguous sources reject before staging images or keys");
    paths = pbc::saves::fetch_images(*storage, first, staging + "-exact", expected_title, "00000002", nullptr, stop, error, true);
    check(error.empty() && paths.size() == 1 && read(paths[0]) == "intended source user one", "an explicit source directory does not depend on the receiving user ID");
    if (ps4) check(read(staging + "-exact/slot.bin") == "first sealed key", "PS4 source keeps its own sealed key");
    write(first + "/sdimg_extra", "same profile extra slot");
    if (ps4) write(first + "/extra.bin", "same profile extra key");
    paths = pbc::saves::fetch_images(*storage, first, staging + "-multiple", expected_title, "00000002", nullptr, stop, error, true);
    check(error.empty() && paths.size() == 2, "all slots from one source profile remain available");

    auto manifest = Json::object(), item = Json::object(), components = Json::array();
    item.set("title_id", expected_title); manifest.set("item", item); manifest.set("format", "pbck"); manifest.set("version", 2);
    for (const auto* user : {"00000001", "00000002"}) {
        auto component = Json::object(), meta = Json::object();
        component.set("part", "save"); meta.set("format", ps4 ? "ps4-savedata" : "ps5-savedata"); meta.set("user_id", user);
        component.set("meta", meta); components.push(component);
    }
    manifest.set("components", components); write(root + "/manifest.json", manifest.dump()); write(root + "/complete", "complete fixture");
    pbc::saves::RestoreSaveRequest request; request.bundle = root; request.user_id = "00000002";
    request.title_id = expected_title; request.state_dir = "/state"; request.check_only = true; request.allow_resign = true;
    const unsigned before = imports;
    auto restored = pbc::saves::restore_save(request, nullptr, stop);
    check(!restored.ok && restored.code == "source_profile" && imports == before, "local manifests reject ambiguous profiles before any platform import");
    check(!pbc::fs::exists(pbc::fs::host("/state/restore-safety")), "ambiguous local sources do not create receiving safety state");
    auto selected = Json::array(); selected.push(components[0]); manifest.set("components", selected); write(root + "/manifest.json", manifest.dump());
    restored = pbc::saves::restore_save(request, nullptr, stop);
    check(restored.ok && imports == before + 2 && finishes == 0, "one unambiguous local manifest checks all slots without installing");
    write("/user/home/00000002/pbc-test-account-id", "0x0000000000000000");
    const auto zero = pbc::saves::restore_save(request, nullptr, stop);
    check(!zero.ok && zero.code == "no_account_id" && imports == before + 2, "unactivated destination restriction remains in force");
    write("/user/home/00000002/pbc-test-account-id", "0x0000000000001111");
}
}  // namespace

extern "C" {
void gc_set_log(void (*)(const char*)) {}
int gc_import_encrypted(const char* path, const char*, int ps4, const char*, gc_import_info* out, char*, size_t) {
    ++imports; std::memset(out, 0, sizeof *out);
    std::snprintf(out->title_id, sizeof out->title_id, "%s", expected_title.c_str());
    const std::string slot = std::string(pbc::fs::basename(path)).substr(6);
    std::snprintf(out->dir_name, sizeof out->dir_name, "%s", slot.c_str());
    out->user_account_id = 0x1111; out->save_account_id = 0x1111; out->user_account_known = 1; out->match = 1; out->ps4 = ps4;
    return 0;
}
int gc_import_finish(const char*, const gc_finish_options*, gc_finish_info*, char*, size_t) { ++finishes; return -1; }
int gc_mount_save(const char*, gc_mount_info*, char*, size_t) { return -1; }
int gc_unmount(void) { return 0; }
int gc_running_title(char out[16]) { out[0] = 0; return 0; }
}

int main(int argc, char** argv) {
    check(argc == 2, "source fixture host root required"); pbc::fs::set_host_root(argv[1]);
    write("/user/home/00000002/username.dat", "Same Name"); write("/user/home/00000002/pbc-test-account-id", "0x0000000000001111");
    for (const bool ps4 : {false, true}) for (const bool same_slot : {false, true}) run_case(ps4, same_slot);
    auto storage = pbc::store::local(); std::string error; const std::atomic<bool> stop{false};
    check(pbc::saves::fetch_images(*storage, "/missing", "/unreadable-staging", "PPSA00001", "00000002", nullptr, stop, error, true).empty() &&
        error.find("unreadable") != std::string::npos && !pbc::fs::exists(pbc::fs::host("/unreadable-staging")), "unreadable source enumeration rejects before staging");
    std::cout << "production legacy source isolation and restore preflight tests passed\n";
}
