#include "saves/restore_state.hpp"

#include <cerrno>
#include <sys/stat.h>

#include "core/fs.hpp"
#include "saves/restore_transaction.hpp"
#include "saves/source_selection.hpp"

namespace pbc::saves {

Json restore_recovery_status(const std::string& state_dir) {
    Json status = Json::object(), pending = Json::array(), pause;
    const std::string root = fs::join(state_dir, "restore-transactions");
    std::string error;
    bool blocked = false, paused = false;
    struct stat st{};
    const std::string pause_path = fs::join(state_dir, "incoming-paused.json");
    if (::lstat(fs::host(pause_path).c_str(), &st) == 0) {
        paused = true;
        if (restore_read_journal(pause_path, pause, error)) status.set("pause", pause);
    } else if (errno != ENOENT) paused = true;
    if (::lstat(fs::host(root).c_str(), &st) == 0) {
        std::vector<fs::Entry> entries;
        if (!S_ISDIR(st.st_mode) || !fs::list(fs::host(root), entries)) paused = true;
        else for (const auto& entry : entries) {
            if (!entry.dir || !valid_save_component(entry.name)) { paused = true; continue; }
            RestoreTransaction transaction(fs::join(root, entry.name));
            Json row = Json::object(); row.set("transaction_id", entry.name);
            if (!transaction.load(error)) {
                paused = true; row.set("state", "unreadable"); row.set("error", error); pending.push(row);
                continue;
            }
            const Json& journal = transaction.journal();
            const std::string state = journal["state"].as_string();
            if (state == "verified" || state == "archived" || state == "recovered" || state == "prepared") continue;
            blocked = true;
            if (state == "recovering" || journal["recovery_attempted"].as_bool()) paused = true;
            row.set("state", state); row.set("identity", journal["identity"]); pending.push(row);
        }
    } else if (errno != ENOENT) paused = true;
    status.set("incoming_paused", paused);
    status.set("reconciliation_required", blocked || pending.size() != 0);
    status.set("transactions", pending);
    return status;
}

bool restore_incoming_allowed(const std::string& state_dir, std::string& error) {
    const Json status = restore_recovery_status(state_dir);
    if (status["incoming_paused"].as_bool() || status["reconciliation_required"].as_bool()) {
        error = "incoming saves are paused until interrupted restore state is reviewed"; return false;
    }
    return true;
}

bool restore_pause_incoming(const std::string& state_dir, const std::string& transaction,
                            const std::string& reason, std::string& error) {
    Json pause = Json::object(); pause.set("version", 1); pause.set("transaction_id", transaction); pause.set("reason", reason);
    return restore_write_journal(fs::join(state_dir, "incoming-paused.json"), pause, error);
}

}  // namespace pbc::saves
