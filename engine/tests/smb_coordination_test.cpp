#include "store/smb.hpp"
#include "native_sync/depot.hpp"
#include "native_sync/model.hpp"
#include "native_sync/archive.hpp"
#include "core/fs.hpp"
#include "core/util.hpp"

#include <atomic>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <thread>

namespace {
void check(bool ok, const char* what) { if (!ok) { std::cerr << what << '\n'; std::exit(1); } }
std::string environment(const char* key) { const char* value = std::getenv(key); check(value && *value, "SMB integration environment missing"); return value; }
}
int main() {
    pbc::store::FtpConfig config; config.host = environment("PBC_SMB_TEST_HOST"); config.root = "/" + environment("PBC_SMB_TEST_SHARE"); config.port = 445;
    check(environment("PBC_SMB_TEST_ISOLATED") == "1" && config.host == "127.0.0.1" &&
          config.root == "/synthetic" && std::ifstream("/.dockerenv").good(), "disposable loopback SMB fixture required");
    std::ifstream credentials(environment("PBC_SMB_TEST_CREDENTIALS"));
    for (std::string line; std::getline(credentials, line);) {
        if (line.starts_with("username=")) config.user = line.substr(9);
        if (line.starts_with("password=")) config.password = line.substr(9);
    }
    check(!config.user.empty() && config.user != "anonymous" && !config.password.empty(), "authenticated test credentials required");
    const std::string root = config.root + "/.native-sync-test-" + pbc::random_id(24);
    std::string error;
    auto first = pbc::store::smb(config, error), second = pbc::store::smb(config, error);
    check(first && second, "authenticated SMB connections failed");
    pbc::native_sync::Depot a(*first, root), b(*second, root);
    check(a.initialize(error) && b.initialize(error), "SMB depot initialization failed");
    const std::string ta(32, 'a'), tb(32, 'b');
    std::atomic<int> owners{0};
    std::thread t1([&] { std::string e; if (a.acquire(ta, "test-console-0001", 0, e)) ++owners; });
    std::thread t2([&] { std::string e; if (b.acquire(tb, "test-console-0002", 0, e)) ++owners; });
    t1.join(); t2.join(); check(owners == 1, "SMB allowed multiple exclusive owners");
    auto& owner = a.held() ? a : b;
    check(owner.commit(pbc::native_sync::initial_depot(), error), "SMB generation publication failed");
    check(owner.release(error), "SMB owner release failed");
    pbc::Json metadata;
    check(a.read(metadata, error) && metadata["generation"].as_int() == 1, "SMB generation integrity readback failed");
    check(!b.acquire(tb, "test-console-0002", 0, error) && !b.held(), "SMB accepted a stale reviewed generation");
    const std::string interrupted = root + "/generations/.pending-" + ta + "-interrupted";
    check(first->create_exclusive(interrupted, "incomplete metadata", error) &&
          b.read(metadata, error) && metadata["generation"].as_int() == 1,
          "SMB exposed interrupted temporary metadata as a committed generation");
    const std::string raced = root + "/concurrent.json";
    std::atomic<int> publications{0};
    std::thread p1([&] { std::string e; if (first->publish_immutable(raced, "first publisher", ta, e)) ++publications; });
    std::thread p2([&] { std::string e; if (second->publish_immutable(raced, "second publisher", tb, e)) ++publications; });
    p1.join(); p2.join();
    std::string published;
    check(publications == 1 && first->read_small(raced, published) &&
          (published == "first publisher" || published == "second publisher"),
          "SMB concurrent immutable publication did not preserve exactly one complete winner");
    const std::string immutable = root + "/immutable.json", data(1024 * 1024, 'x');
    check(first->publish_immutable(immutable, data, ta, error), "SMB immutable file publication failed");
    check(!second->publish_immutable(immutable, "must-not-replace", tb, error), "SMB overwrote immutable history");
    std::string read;
    check(first->read_small(immutable, read) && read == data, "SMB immutable content changed after rejected overwrite");
    check(a.acquire(ta, "test-console-0001", 1, error), "SMB interruption fixture acquisition failed");
    pbc::native_sync::Depot restarted(*second, root);
    check(!restarted.acquire(tb, "test-console-0002", 1, error), "SMB stole interrupted ownership");
    check(restarted.adopt_reconciled(ta, "test-console-0001", error) && restarted.release(error), "SMB original owner could not reconcile");
    const auto digest = [](const std::string& text) { pbc::Sha256 hash; hash.add(text.data(), text.size()); return hash.hex(); };
    const std::string archive = root + "/source.pbck", image = "save/ps5/00000001/PPSA00001/images/sdimg_slot";
    check(first->mkdirs(archive + "/data/" + std::string(pbc::fs::dirname(image))) && first->write_small(archive + "/data/" + image, data), "SMB synthetic save fixture write failed");
    pbc::Json manifest, reference;
    check(pbc::Json::parse(R"({"format":"pbck","version":2,"item":{"title_id":"PPSA00001"},"components":[{"part":"save","meta":{"user_id":"00000001","format":"ps5-savedata"}}]})", manifest), "SMB manifest fixture invalid");
    pbc::Json file = pbc::Json::object(), files = pbc::Json::array(); file.set("path", image); file.set("stored", "data/" + image);
    file.set("sha256", digest(data)); file.set("size", static_cast<std::uint64_t>(data.size())); files.push(file); manifest.set("files", files);
    const auto text = manifest.dump();
    check(first->write_small(archive + "/manifest.json", text) && first->write_small(archive + "/complete", digest(text) + "\n"), "SMB archive completion publication failed");
    reference = pbc::Json::object(); reference.set("path", archive); reference.set("console_id", "test-console-0001"); reference.set("source_user_id", "00000001");
    reference.set("title_id", "PPSA00001"); reference.set("platform", "PS5"); reference.set("fingerprint_version", 1); reference.set("fingerprint", digest("synthetic content")); reference.set("archive_sha256", digest(text));
    std::atomic<bool> stop{false}; std::uint64_t bytes = 0; pbc::Json copied;
    check(pbc::native_sync::archive_bytes(*first, reference, bytes, error) && bytes == data.size(), "SMB archive size preflight failed");
    check(pbc::native_sync::copy_archive(*first, reference, root + "/copied.pbck", stop, copied, error) &&
          pbc::native_sync::verify_archive(*second, copied, stop, error), "SMB archive copy and independent readback failed");
    check(!pbc::native_sync::copy_archive(*second, reference, root + "/copied.pbck", stop, copied, error), "SMB replaced completed archive history");
    check(first->read_regular_small(archive + "/manifest.json", read, text.size(), stop) && read == text &&
          !first->read_regular_small(archive, read, text.size(), stop) && read.empty(), "SMB bounded regular-file reads did not distinguish directories");
    pbc::Json lecture = pbc::Json::object(), inspected = pbc::Json::array(), inspected_image = pbc::Json::object();
    inspected_image.set("name", "sdimg_slot"); inspected_image.set("fingerprint", digest(data)); inspected.push(inspected_image);
    lecture.set("format", "pbck-lecture"); lecture.set("version", 1); lecture.set("raw_signature", digest(data)); lecture.set("images", inspected);
    const auto lecture_text = lecture.dump() + "\n";
    const std::string protection = "protected by user\n";
    for (unsigned markers = 1; markers <= 3; ++markers) {
        if (markers == 2) check(first->remove(archive + "/lecture.json"), "SMB sidecar fixture reset failed");
        if (markers & 1) check(first->write_small(archive + "/lecture.json", lecture_text), "SMB lecture fixture write failed");
        if (markers & 2) check(first->write_small(archive + "/protected", protection), "SMB protection fixture write failed");
        check(pbc::native_sync::verify_archive(*second, reference, stop, error) &&
              pbc::native_sync::copy_archive(*first, reference, root + "/sidecars-" + std::to_string(markers) + ".pbck", stop, copied, error) &&
              pbc::native_sync::verify_archive(*second, copied, stop, error), "SMB sidecar verification and copy failed");
        if (markers & 1) check(second->read_small(copied["path"].as_string() + "/lecture.json", read) && read == lecture_text, "SMB copy changed inspection metadata");
        if (markers & 2) check(second->read_small(copied["path"].as_string() + "/protected", read) && read == protection, "SMB copy changed protection metadata");
    }
    check(first->write_small(archive + "/lecture.json", "invalid") && !pbc::native_sync::verify_archive(*second, reference, stop, error), "SMB malformed inspection metadata was accepted");
    check(first->remove(archive + "/lecture.json") && first->mkdirs(archive + "/lecture.json") &&
          !pbc::native_sync::verify_archive(*second, reference, stop, error), "SMB directory-shaped inspection metadata was accepted");
    check(first->remove(archive + "/lecture.json") && first->write_small(archive + "/lecture.json", lecture_text), "SMB inspection metadata fixture restoration failed");
    check(first->write_small(archive + "/data/" + image, "corrupt") && !pbc::native_sync::verify_archive(*second, reference, stop, error), "SMB corrupt archive was accepted");
    check(first->remove(root), "SMB integration fixture cleanup failed");
    std::cout << "authenticated SMB coordination, immutable history and verified archive-transfer tests passed\n";
}
