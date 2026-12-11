#include "store/smb.hpp"
#include "native_sync/depot.hpp"
#include "native_sync/model.hpp"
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
    const std::string immutable = root + "/immutable.json", data(1024 * 1024, 'x');
    check(first->publish_immutable(immutable, data, ta, error), "SMB immutable file publication failed");
    check(!second->publish_immutable(immutable, "must-not-replace", tb, error), "SMB overwrote immutable history");
    std::string read;
    check(first->read_small(immutable, read) && read == data, "SMB immutable content changed after rejected overwrite");
    check(a.acquire(ta, "test-console-0001", 1, error), "SMB interruption fixture acquisition failed");
    pbc::native_sync::Depot restarted(*second, root);
    check(!restarted.acquire(tb, "test-console-0002", 1, error), "SMB stole interrupted ownership");
    check(restarted.adopt_reconciled(ta, "test-console-0001", error) && restarted.release(error), "SMB original owner could not reconcile");
    check(first->remove(root), "SMB integration fixture cleanup failed");
    std::cout << "authenticated SMB exclusive-create, immutable-publication, contention and ownership-reconciliation tests passed\n";
}
