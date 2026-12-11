#include "saves/inspect.hpp"
#include "saves/restore_transaction.hpp"
#include "core/fs.hpp"
#include "core/util.hpp"

#include <cstdlib>
#include <iostream>

namespace {
void check(bool ok, const char* why) { if (!ok) { std::cerr << why << '\n'; std::exit(1); } }
void write(const std::string& path, const std::string& text) { check(pbc::fs::write_atomic(pbc::fs::host(path), text), "legacy source fixture write"); }
std::string contents(const std::string& path) { std::string text; check(pbc::fs::read(pbc::fs::host(path), text), "read copied fixture image"); return text; }
void legacy(bool ps4) {
    const std::string platform = ps4 ? "ps4" : "ps5", title = ps4 ? "CUSA00001" : "PPSA00001";
    const auto root = "/legacy/" + platform, staging = "/copied/" + platform;
    const auto first = root + "/data/save/" + platform + "/00000001/" + title + "/images";
    const auto second = root + "/data/save/" + platform + "/00000002/" + title + "/images";
    write(first + "/sdimg_first", "person one"); write(second + "/sdimg_second", "person two");
    if (ps4) { write(first + "/first.bin", "person one key"); write(second + "/second.bin", "person two key"); }
    auto storage = pbc::store::local(); const std::atomic<bool> stop{false}; std::string error;
    auto files = pbc::saves::fetch_images(*storage, root, staging, title, "00000001", nullptr, stop, error, ps4);
    check(files.empty() && error.find("choose one source profile") != std::string::npos, "distinct slots in separate legacy profiles cannot be silently combined");
    check(!pbc::fs::exists(pbc::fs::host(staging)), "ambiguous source rejects before staging any image or key");
    error.clear(); files = pbc::saves::fetch_images(*storage, second, staging, title, "00000001", nullptr, stop, error, ps4);
    check(error.empty() && files.size() == 1 && contents(files[0]) == "person two", "explicit source directory is independent of receiving user ID");
    if (ps4) check(contents(staging + "/second.bin") == "person two key", "explicit PS4 selection keeps its own sealed key");
    write(second + "/sdimg_third", "same person extra slot");
    if (ps4) write(second + "/third.bin", "same person extra key");
    error.clear(); files = pbc::saves::fetch_images(*storage, second, staging + "-multiple", title, "", nullptr, stop, error, ps4);
    check(error.empty() && files.size() == 2, "one unambiguous profile retains all of its distinct slots");
}
void manifested() {
    using pbc::Json;
    const std::string root = "/manifested/profiles.pbck", title = "PPSA00001";
    auto manifest = Json::object(), item = Json::object(), components = Json::array(), files = Json::array(); item.set("title_id", title); manifest.set("item", item);
    for (const auto& user : {"00000001", "00000002"}) {
        const auto image = std::string("save/ps5/") + user + "/" + title + "/images/sdimg_slot";
        write(root + "/data/" + image, user);
        auto component = Json::object(), meta = Json::object(), file = Json::object();
        component.set("part", "save"); meta.set("user_id", user); meta.set("format", "ps5-savedata"); component.set("meta", meta); components.push(component);
        file.set("path", image); file.set("sha256", pbc::saves::restore_file_hash(root + "/data/" + image)); files.push(file);
    }
    manifest.set("components", components); manifest.set("files", files); write(root + "/manifest.json", manifest.dump()); write(root + "/complete", "fixture completion marker");
    auto storage = pbc::store::local(); const std::atomic<bool> stop{false}; std::string error;
    auto copied = pbc::saves::fetch_images(*storage, root, "/copied/manifest-ambiguous", title, "00000001", nullptr, stop, error, false);
    check(copied.empty() && !error.empty(), "receiving hint cannot pick the first profile in a multi-profile manifest");
    error.clear(); copied = pbc::saves::fetch_images(*storage, root, "/copied/manifest-selected", title, "00000001", nullptr, stop, error, false, "00000002");
    check(error.empty() && copied.size() == 1 && contents(copied[0]) == "00000002", "explicit manifest source selects exactly one intended profile");
}
}  // namespace

int main(int argc, char** argv) {
    check(argc == 2, "legacy source fixture root required"); pbc::fs::set_host_root(argv[1]);
    legacy(false); legacy(true); manifested(); std::cout << "legacy and manifest save source isolation tests passed\n";
}
