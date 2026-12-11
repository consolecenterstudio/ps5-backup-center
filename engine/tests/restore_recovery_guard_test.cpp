// Dead-strip unused platform entry points to exercise the production recovery guard on a host.
#include "../src/saves/verified_restore.cpp"

#include <cstdlib>
#include <iostream>

namespace {
void check(bool ok, const char* why) { if (!ok) { std::cerr << why << '\n'; std::exit(1); } }
void write(const std::string& path, const std::string& data) {
    check(pbc::fs::write_atomic(pbc::fs::host(path), data), "recovery guard fixture write");
}
void recovery_guard(const std::string& failure, bool existed) {
    using namespace pbc::saves;
    const std::string root = "/guard/" + std::string(existed ? "existing-" : "new-") + (failure.empty() ? "ok" : failure);
    const auto images = root + "/images", metadata = root + "/meta", target = images + "/save";
    if (existed) write(target, "before");
    write(metadata + "/other", "protected metadata"); write(root + "/stage/save", "after");
    pbc::Json protected_files = pbc::Json::array(); std::string error;
    check(restore_snapshot_tree(images, root + "/snapshot/images", protected_files, error) &&
          restore_snapshot_tree(metadata, root + "/snapshot/meta", protected_files, error), "snapshot production guard receiving set");
    RestoreTransaction transaction(root + "/transaction");
    check(transaction.prepare({{target, root + "/stage/save"}}, error), "prepare production guard restore");
    pbc::Json content = pbc::Json::object(); content.set("protected_files", protected_files);
    content.set("images_directory", images); content.set("metadata_directory", metadata);
    check(transaction.annotate("content", content, error), "record production guard protected state");
    RestoreGuards guards;
    guards.idle = guards.window = [] { return true; }; guards.verify = [] { return false; };
    check(!transaction.commit(guards, error), "leave production guard fixture committing");
    guards.verify = [] { return true; };
    unsigned checks = 0;
    guards.recovery_eligible = [&] { ++checks; return protected_unchanged(transaction, true); };
    guards.checkpoint = [&](const std::string& phase) {
        if (phase != "recovery_copied") return true;
        if (failure == "temporary") write(images + "/.pbc-recover-transaction-save", "unexpected temporary content");
        if (failure == "metadata") write(metadata + "/other", "later protected metadata");
        if (failure == "displaced") write(images + "/.pbc-displaced-transaction-save", "unexpected displaced content");
        if (failure == "displaced-identical") write(images + "/.pbc-displaced-transaction-save", "after");
        return true;
    };
    check(transaction.recover(guards, error) == failure.empty(), "production guard accepts only recorded recovery auxiliary contents");
    check(checks > 1, "production recovery eligibility repeats across copying");
    std::string receiving;
    if (!failure.empty()) {
        check(pbc::fs::read(pbc::fs::host(target), receiving) && receiving == "after", "failed eligibility leaves receiving file unchanged");
        check(transaction.journal()["recovery_attempted"].as_bool(), "failed production guard recovery remains a single attempt");
    } else if (existed) {
        check(pbc::fs::read(pbc::fs::host(target), receiving) && receiving == "before", "recorded recovery temporary restores prior contents");
    } else {
        check(!pbc::fs::exists(pbc::fs::host(target)), "recorded displacement returns an originally absent target to absence");
        check(pbc::fs::read(pbc::fs::host(images + "/.pbc-displaced-transaction-save"), receiving) && receiving == "after", "recorded displaced new file remains preserved");
    }
}
}  // namespace
int main(int argc, char** argv) {
    check(argc == 2, "production recovery guard host root missing"); pbc::fs::set_host_root(argv[1]);
    recovery_guard("", true); recovery_guard("", false);
    recovery_guard("temporary", true); recovery_guard("metadata", true); recovery_guard("displaced", false);
    recovery_guard("displaced-identical", false);
    std::cout << "production restore recovery eligibility tests passed\n";
}
