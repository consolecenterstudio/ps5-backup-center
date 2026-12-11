#pragma once

#include <functional>
#include <string>
#include <vector>

#include "core/json.hpp"

namespace pbc::saves {

struct RestoreFile {
    std::string target, prepared;
    bool displace = false;
};

// One serialized transaction per console. Callbacks also apply to recovery.
struct RestoreGuards {
    std::function<bool()> idle;
    std::function<bool()> window;
    std::function<bool()> verify;
    std::function<bool(const std::string&)> checkpoint;
    std::function<bool()> commit_database;
    std::function<bool()> recover_database;
    std::function<bool()> recovery_eligible;
};

bool restore_copy_verified(const std::string& from, const std::string& to, std::string& error,
                           const std::string& expected_hash = {});
std::string restore_file_hash(const std::string& path);
bool restore_snapshot_tree(const std::string& from, const std::string& to, Json& files, std::string& error);
bool restore_tree_bytes(const std::string& from, std::uint64_t& bytes, std::string& error);
bool restore_workspace(const std::string& state_dir, std::uint64_t bytes, std::string& error);
std::string restore_tree_signature(const std::string& from, std::string& error);
bool restore_write_journal(const std::string& path, const Json& value, std::string& error);
bool restore_read_journal(const std::string& path, Json& value, std::string& error);
bool restore_rename_preserved(const std::string& from, const std::string& to, std::string& error);

class RestoreTransaction {
public:
    explicit RestoreTransaction(std::string directory) : dir_(std::move(directory)) {}
    bool prepare(const std::vector<RestoreFile>& files, std::string& error);
    bool commit(const RestoreGuards& guards, std::string& error);
    bool recover(const RestoreGuards& guards, std::string& error);
    bool load(std::string& error);
    bool annotate(const std::string& key, const Json& value, std::string& error);
    bool verification_failed(std::string& error);
    bool archive_receipts(const Json& receipts, std::string& error);
    const Json& journal() const { return journal_; }
    const std::string& directory() const { return dir_; }
private:
    bool persist(std::string& error);
    std::string dir_;
    Json journal_;
};

}  // namespace pbc::saves
