#include "saves/restore_transaction.hpp"

#include <cerrno>
#include <dirent.h>
#include <fcntl.h>
#include <limits>
#include <map>
#include <set>
#include <sys/stat.h>
#include <unistd.h>

#include "core/fs.hpp"
#include "core/util.hpp"

namespace pbc::saves {
namespace {
bool absolute_path(const std::string& path) {
    if (path.size() < 2 || path.front() != '/' || path.back() == '/' || path.find('\0') != std::string::npos) return false;
    for (std::size_t at = 1; at < path.size();) {
        const auto end = path.find('/', at);
        const auto part = path.substr(at, end == std::string::npos ? end : end - at);
        if (part.empty() || part == "." || part == "..") return false;
        if (end == std::string::npos) break;
        at = end + 1;
    }
    return true;
}
// Pin each parent directory. O_NOFOLLOW on only the final file misses linked parents.
struct Parent {
    int fd = -1;
    std::string leaf;
    Parent(const std::string& path, bool create = false, bool inherit = false) {
        if (!absolute_path(path)) { errno = EINVAL; return; }
        fd = ::open(fs::host("/").c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
        if (fd < 0) return;
        std::size_t at = 1;
        for (;;) {
            const auto end = path.find('/', at);
            const auto part = path.substr(at, end == std::string::npos ? end : end - at);
            if (end == std::string::npos) { leaf = part; return; }
            int next = ::openat(fd, part.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
            if (next < 0 && errno == ENOENT && create) {
                struct stat owner{};
                if (inherit && ::fstat(fd, &owner) != 0) { ::close(fd); fd = -1; return; }
                if (::mkdirat(fd, part.c_str(), 0700) != 0 || ::fsync(fd) != 0) { ::close(fd); fd = -1; return; }
                next = ::openat(fd, part.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
                if (next >= 0 && inherit && (::fchown(next, owner.st_uid, owner.st_gid) != 0 ||
                    ::fchmod(next, owner.st_mode & 0777) != 0 || ::fsync(next) != 0)) { ::close(next); next = -1; }
            }
            const int saved = errno;
            ::close(fd); fd = next; errno = saved;
            if (fd < 0) return;
            at = end + 1;
        }
    }
    ~Parent() { if (fd >= 0) ::close(fd); }
    Parent(const Parent&) = delete;
    Parent& operator=(const Parent&) = delete;
};
bool regular_or_missing(const std::string& p, bool& exists) {
    Parent parent(p);
    if (parent.fd < 0) { exists = false; return errno == ENOENT; }
    struct stat st{};
    if (::fstatat(parent.fd, parent.leaf.c_str(), &st, AT_SYMLINK_NOFOLLOW) == 0) { exists = true; return S_ISREG(st.st_mode); }
    exists = false;
    return errno == ENOENT;
}
bool same_file(const struct stat& a, const struct stat& b) {
#if defined(__APPLE__)
    const auto am = a.st_mtimespec, bm = b.st_mtimespec, ac = a.st_ctimespec, bc = b.st_ctimespec;
#else
    const auto am = a.st_mtim, bm = b.st_mtim, ac = a.st_ctim, bc = b.st_ctim;
#endif
    return a.st_dev == b.st_dev && a.st_ino == b.st_ino && a.st_size == b.st_size &&
           a.st_mode == b.st_mode && a.st_uid == b.st_uid && a.st_gid == b.st_gid &&
           am.tv_sec == bm.tv_sec && am.tv_nsec == bm.tv_nsec && ac.tv_sec == bc.tv_sec && ac.tv_nsec == bc.tv_nsec;
}
struct FileState {
    bool exists = false;
    struct stat metadata{};
    std::string hash;
};
bool file_state(const std::string& path, FileState& state) {
    state = {};
    Parent parent(path);
    if (parent.fd < 0) return errno == ENOENT;
    const int fd = ::openat(parent.fd, parent.leaf.c_str(), O_RDONLY | O_NOFOLLOW);
    if (fd < 0) return errno == ENOENT;
    state.exists = true;
    bool ok = ::fstat(fd, &state.metadata) == 0 && S_ISREG(state.metadata.st_mode);
    Sha256 h;
    char buffer[65536];
    while (ok) {
        const ssize_t n = ::read(fd, buffer, sizeof buffer);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) ok = false;
        if (n <= 0) break;
        h.add(buffer, static_cast<std::size_t>(n));
    }
    struct stat after{}, named{};
    if (ok) ok = ::fstat(fd, &after) == 0 && same_file(state.metadata, after) &&
                 ::fstatat(parent.fd, parent.leaf.c_str(), &named, AT_SYMLINK_NOFOLLOW) == 0 && same_file(after, named);
    if (::close(fd) != 0) ok = false;
    if (ok) state.hash = h.hex();
    return ok;
}
bool unchanged(const std::string& path, const FileState& expected) {
    FileState current;
    return file_state(path, current) && current.exists == expected.exists &&
           (!current.exists || (same_file(current.metadata, expected.metadata) && current.hash == expected.hash));
}
bool recorded_attributes(const FileState& state, const Json& entry) {
    const auto uid = !entry["existed"].as_bool() && entry.has("after_uid") ? entry["after_uid"] : entry["uid"];
    const auto gid = !entry["existed"].as_bool() && entry.has("after_gid") ? entry["after_gid"] : entry["gid"];
    return !state.exists || ((state.metadata.st_mode & 0777) == static_cast<mode_t>(entry["mode"].as_int()) &&
           state.metadata.st_uid == static_cast<uid_t>(uid.as_int()) && state.metadata.st_gid == static_cast<gid_t>(gid.as_int()));
}
bool durable_parent(const std::string& path) {
    Parent parent(path);
    return parent.fd >= 0 && ::fsync(parent.fd) == 0;
}
bool guarded(const RestoreGuards& g) { return g.idle && g.window && g.idle() && g.window(); }
bool checkpoint(const RestoreGuards& g, const std::string& name) { return !g.checkpoint || g.checkpoint(name); }
bool hash_valid(const std::string& hash) {
    return hash.size() == 64 && hash.find_first_not_of("0123456789abcdef") == std::string::npos;
}
bool permissions(const std::string& file, const Json& entry) {
    Parent parent(file);
    const int fd = parent.fd < 0 ? -1 : ::openat(parent.fd, parent.leaf.c_str(), O_RDONLY | O_NOFOLLOW);
    if (fd < 0) return false;
    struct stat st{};
    bool ok = ::fstat(fd, &st) == 0;
    if (ok && entry["existed"].as_bool() &&
        (st.st_uid != static_cast<uid_t>(entry["uid"].as_int()) || st.st_gid != static_cast<gid_t>(entry["gid"].as_int())))
        ok = ::fchown(fd, static_cast<uid_t>(entry["uid"].as_int()), static_cast<gid_t>(entry["gid"].as_int())) == 0;
    if (ok) ok = ::fchmod(fd, static_cast<mode_t>(entry["mode"].as_int(0644))) == 0 && ::fsync(fd) == 0;
    if (::close(fd) != 0) ok = false;
    return ok;
}
}  // namespace

std::string restore_file_hash(const std::string& path) {
    FileState state;
    return file_state(path, state) ? state.hash : std::string();
}

bool restore_copy_verified(const std::string& from, const std::string& to, std::string& error,
                           const std::string& expected_hash) {
    if (from == to) { error = "invalid recovery copy path"; return false; }
    Parent source(from), destination(to, true);
    const int in = source.fd < 0 ? -1 : ::openat(source.fd, source.leaf.c_str(), O_RDONLY | O_NOFOLLOW);
    if (in < 0) { error = "recovery source unreadable"; return false; }
    struct stat st{};
    if (::fstat(in, &st) != 0 || !S_ISREG(st.st_mode)) { ::close(in); error = "recovery source is not a regular file"; return false; }
    const int out = destination.fd < 0 ? -1 : ::openat(destination.fd, destination.leaf.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0600);
    if (out < 0) { ::close(in); error = "recovery copy already exists or cannot be created"; return false; }
    Sha256 h;
    bool ok = true;
    char buffer[65536];
    for (;;) {
        const ssize_t n = ::read(in, buffer, sizeof buffer);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) ok = false;
        if (n <= 0) break;
        h.add(buffer, static_cast<std::size_t>(n));
        ssize_t at = 0;
        while (at < n) {
            const ssize_t w = ::write(out, buffer + at, static_cast<std::size_t>(n - at));
            if (w < 0 && errno == EINTR) continue;
            if (w <= 0) { ok = false; break; }
            at += w;
        }
        if (!ok) break;
    }
    if (::fsync(out) != 0) ok = false;
    if (::close(in) != 0) ok = false;
    if (::close(out) != 0) ok = false;
    const std::string expected = h.hex();
    if (ok) ok = (expected_hash.empty() || expected == expected_hash) && durable_parent(to) &&
                 expected == restore_file_hash(to) && expected == restore_file_hash(from);
    if (!ok) error = "recovery copy verification failed";
    return ok;
}

namespace {
bool walk_tree(const std::string& from, const std::string& relative, unsigned depth,
               const std::function<bool(const std::string&, const std::string&, const struct stat&)>& file,
               std::string& error) {
    if (depth > 32) { error = "save directory nesting limit exceeded"; return false; }
    Parent parent(from);
    const int fd = parent.fd < 0 ? -1 : ::openat(parent.fd, parent.leaf.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
    DIR* dir = fd < 0 ? nullptr : ::fdopendir(fd);
    if (!dir && fd >= 0) ::close(fd);
    if (!dir) {
        if (depth == 0 && errno == ENOENT) return true;
        error = "save directory unreadable or changed"; return false;
    }
    bool ok = true;
    for (;;) {
        errno = 0;
        const dirent* ent = ::readdir(dir);
        if (!ent) { if (errno) ok = false; break; }
        const std::string name = ent->d_name;
        if (name == "." || name == "..") continue;
        const std::string source = fs::join(from, name), rel = relative.empty() ? name : fs::join(relative, name);
        struct stat st{};
        if (::fstatat(fd, name.c_str(), &st, AT_SYMLINK_NOFOLLOW) != 0) { ok = false; break; }
        if (S_ISDIR(st.st_mode)) ok = walk_tree(source, rel, depth + 1, file, error);
        else if (S_ISREG(st.st_mode)) ok = file(source, rel, st);
        else { error = "unsupported save file type"; ok = false; }
        if (!ok) break;
    }
    if (::closedir(dir) != 0) ok = false;
    if (!ok && error.empty()) error = "save directory changed during snapshot";
    return ok;
}
}  // namespace

bool restore_snapshot_tree(const std::string& from, const std::string& to, Json& files, std::string& error) {
    return walk_tree(from, "", 0, [&](const std::string& source, const std::string& relative, const struct stat& metadata) {
        const auto destination = fs::join(to, relative);
        if (!restore_copy_verified(source, destination, error)) return false;
        Json file = Json::object(); file.set("target", source); file.set("snapshot", destination);
        file.set("sha256", restore_file_hash(destination)); file.set("mode", static_cast<std::int64_t>(metadata.st_mode & 07777));
        file.set("uid", static_cast<std::int64_t>(metadata.st_uid)); file.set("gid", static_cast<std::int64_t>(metadata.st_gid)); files.push(file); return true;
    }, error);
}

bool restore_tree_bytes(const std::string& from, std::uint64_t& bytes, std::string& error) {
    return walk_tree(from, "", 0, [&](const std::string&, const std::string&, const struct stat& metadata) {
        if (metadata.st_size < 0 || bytes > std::numeric_limits<std::uint64_t>::max() - static_cast<std::uint64_t>(metadata.st_size)) {
            error = "save snapshot size overflow"; return false;
        }
        bytes += static_cast<std::uint64_t>(metadata.st_size); return true;
    }, error);
}

bool restore_workspace(const std::string& state_dir, std::uint64_t bytes, std::string& error) {
    fs::Space space;
    if (bytes > (std::numeric_limits<std::uint64_t>::max() - (1ull << 30)) / 4 ||
        !fs::space(fs::host(state_dir), space) || space.free < bytes * 4 + (1ull << 30)) {
        error = "insufficient console workspace for prepared restore and recovery"; return false;
    }
    return true;
}

std::string restore_tree_signature(const std::string& from, std::string& error) {
    Parent parent(from); struct stat directory{};
    if (parent.fd < 0 || ::fstatat(parent.fd, parent.leaf.c_str(), &directory, AT_SYMLINK_NOFOLLOW) != 0) {
        if (errno == ENOENT) return "absent";
        error = "save state directory unreadable"; return {};
    }
    if (!S_ISDIR(directory.st_mode)) { error = "save state directory is linked or invalid"; return {}; }
    std::map<std::string, Json> records;
    if (!walk_tree(from, "", 0, [&](const std::string& source, const std::string& relative, const struct stat& metadata) {
        const auto hash = restore_file_hash(source); if (hash.empty()) { error = "save state file unreadable"; return false; }
        Json file = Json::object(); file.set("sha256", hash); file.set("mode", static_cast<std::int64_t>(metadata.st_mode & 07777));
        file.set("uid", static_cast<std::int64_t>(metadata.st_uid)); file.set("gid", static_cast<std::int64_t>(metadata.st_gid)); records.emplace(relative, file); return true;
    }, error)) return {};
    struct stat after{};
    if (::fstatat(parent.fd, parent.leaf.c_str(), &after, AT_SYMLINK_NOFOLLOW) != 0 || after.st_ino != directory.st_ino || after.st_dev != directory.st_dev) { error = "save state directory changed"; return {}; }
    Json entries = Json::object(); for (const auto& [name, value] : records) entries.set(name, value);
    const auto text = entries.dump(); Sha256 hash; hash.add(text.data(), text.size()); return hash.hex();
}

bool restore_write_journal(const std::string& path, const Json& value, std::string& error) {
    Parent parent(path, true);
    if (parent.fd < 0) { error = "cannot open journal directory"; return false; }
    const std::string temporary = ".pbc-journal-" + random_id(16);
    const int fd = ::openat(parent.fd, temporary.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0600);
    if (fd < 0) { error = "cannot create restore journal"; return false; }
    const auto text = value.dump(true);
    std::size_t at = 0; bool ok = true;
    while (at < text.size()) {
        const ssize_t n = ::write(fd, text.data() + at, text.size() - at);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { ok = false; break; }
        at += static_cast<std::size_t>(n);
    }
    if (::fsync(fd) != 0) ok = false;
    if (::close(fd) != 0) ok = false;
    if (ok) ok = ::renameat(parent.fd, temporary.c_str(), parent.fd, parent.leaf.c_str()) == 0 && ::fsync(parent.fd) == 0;
    if (!ok) error = "cannot durably persist restore journal";
    return ok;
}

bool restore_read_journal(const std::string& path, Json& value, std::string& error) {
    Parent parent(path);
    const int fd = parent.fd < 0 ? -1 : ::openat(parent.fd, parent.leaf.c_str(), O_RDONLY | O_NOFOLLOW);
    if (fd < 0) { error = "restore journal unreadable"; return false; }
    struct stat st{}; std::string text; char data[16384];
    bool ok = ::fstat(fd, &st) == 0 && S_ISREG(st.st_mode);
    while (ok) {
        const ssize_t n = ::read(fd, data, sizeof data);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) { ok = false; break; }
        if (!n) break;
        text.append(data, static_cast<std::size_t>(n));
        if (text.size() > 16 * 1024 * 1024) ok = false;
    }
    if (::close(fd) != 0) ok = false;
    if (!ok || !Json::parse(text, value)) { error = "invalid restore journal"; return false; }
    return true;
}

bool restore_rename_preserved(const std::string& from, const std::string& to, std::string& error) {
    Parent source(from), destination(to, true);
    if (source.fd < 0 || destination.fd < 0 ||
        ::renameat(source.fd, source.leaf.c_str(), destination.fd, destination.leaf.c_str()) != 0 ||
        ::fsync(source.fd) != 0 || ::fsync(destination.fd) != 0) {
        error = "save rename or directory sync failed"; return false;
    }
    return true;
}

bool RestoreTransaction::persist(std::string& error) {
    return restore_write_journal(fs::join(dir_, "transaction.json"), journal_, error);
}

bool RestoreTransaction::load(std::string& error) {
    if (!absolute_path(dir_) || !restore_read_journal(fs::join(dir_, "transaction.json"), journal_, error) ||
        journal_["format"].as_string() != "pbc-save-restore" || journal_["version"].as_number(-1) != 1 || !journal_["files"].is_array()) {
        error = "invalid restore transaction journal"; return false;
    }
    const std::set<std::string> states = {"prepared", "committing", "verified", "archived", "recovering", "recovered"};
    if (!states.count(journal_["state"].as_string()) || journal_["recovery_attempted"].type() != Json::Type::boolean || journal_["files"].size() == 0) {
        error = "invalid restore journal state"; return false;
    }
    std::set<std::string> targets;
    for (std::size_t i = 0; i < journal_["files"].size(); ++i) {
        const Json& e = journal_["files"][i];
        for (const char* key : {"after_uid", "after_gid"}) if (e.has(key) && (!e[key].is_number() || e[key].as_number(-1) < 0 ||
            e[key].as_number() > 4294967295.0 || e[key].as_number() != static_cast<double>(e[key].as_int()))) {
            error = "invalid installed ownership in restore journal"; return false;
        }
        if (e.has("after_uid") != e.has("after_gid")) { error = "incomplete installed ownership in restore journal"; return false; }
        if (!absolute_path(e["target"].as_string()) || !targets.insert(e["target"].as_string()).second ||
            e["prepared"].as_string() != fs::join(dir_, "prepared/" + std::to_string(i)) ||
            e["before"].as_string() != fs::join(dir_, "before/" + std::to_string(i)) ||
            e["existed"].type() != Json::Type::boolean ||
            !e["mode"].is_number() || e["mode"].as_number(-1) < 0 || e["mode"].as_number() > 0777 ||
            !e["uid"].is_number() || e["uid"].as_number(-1) < 0 || e["uid"].as_number() > 4294967295.0 ||
            !e["gid"].is_number() || e["gid"].as_number(-1) < 0 || e["gid"].as_number() > 4294967295.0 ||
            (e["displace"].as_bool() ? !e["existed"].as_bool() || !e["after_hash"].as_string().empty() : !hash_valid(e["after_hash"].as_string())) ||
            (e["phase"].as_string() != "prepared" && e["phase"].as_string() != "intent" && e["phase"].as_string() != "installed") ||
            (e["existed"].as_bool() && !hash_valid(e["before_hash"].as_string()))) {
            error = "invalid restore journal file entry"; return false;
        }
    }
    return true;
}

bool RestoreTransaction::annotate(const std::string& key, const Json& value, std::string& error) {
    if (key != "database" && key != "identity" && key != "content") { error = "invalid restore annotation"; return false; }
    journal_.set(key, value);
    return persist(error);
}

bool RestoreTransaction::verification_failed(std::string& error) {
    if (journal_["state"].as_string() != "verified" || journal_["recovery_attempted"].as_bool()) { error = "verified restore cannot enter another recovery attempt"; return false; }
    journal_.set("state", "committing"); journal_.set("final_verification_failed", true); return persist(error);
}
bool RestoreTransaction::archive_receipts(const Json& receipts, std::string& error) {
    if (journal_["state"].as_string() != "verified" || !hash_valid(receipts["source"]["archive_sha256"].as_string()) ||
        !hash_valid(receipts["receiving_safety"]["archive_sha256"].as_string())) { error = "restore archive receipts are incomplete"; return false; }
    journal_.set("archive_receipts", receipts); journal_.set("state", "archived"); return persist(error);
}

bool RestoreTransaction::prepare(const std::vector<RestoreFile>& files, std::string& error) {
    if (!absolute_path(dir_) || files.empty() || fs::exists(fs::host(dir_))) { error = "empty or existing restore transaction"; return false; }
    journal_ = Json::object(); journal_.set("format", "pbc-save-restore"); journal_.set("version", 1);
    journal_.set("state", "preparing"); journal_.set("recovery_attempted", false);
    Json entries = Json::array(); std::set<std::string> targets;
    for (const auto& f : files) {
        if (!absolute_path(f.target) || (!f.displace && !absolute_path(f.prepared)) || (f.displace && !f.prepared.empty()) || !targets.insert(f.target).second || f.target == f.prepared) {
            error = "invalid or duplicate restore target"; return false;
        }
        bool exists = false;
        if (!regular_or_missing(f.target, exists) || (f.displace && !exists)) { error = "restore target is not a regular file"; return false; }
        const std::string index = std::to_string(entries.size());
        const std::string staged = fs::join(dir_, "prepared/" + index), saved = fs::join(dir_, "before/" + index);
        if (!f.displace && !restore_copy_verified(f.prepared, staged, error)) return false;
        if (exists && !restore_copy_verified(f.target, saved, error)) return false;
        Json e = Json::object(); e.set("target", f.target); e.set("prepared", staged); e.set("before", saved);
        e.set("existed", exists); e.set("before_hash", exists ? restore_file_hash(saved) : "");
        e.set("after_hash", f.displace ? "" : restore_file_hash(staged)); e.set("phase", "prepared"); e.set("displace", f.displace);
        struct stat metadata{};
        if (exists && ::lstat(fs::host(f.target).c_str(), &metadata) != 0) { error = "target metadata unreadable"; return false; }
        e.set("mode", exists ? static_cast<int>(metadata.st_mode & 0777) : 0644);
        e.set("uid", static_cast<std::int64_t>(metadata.st_uid)); e.set("gid", static_cast<std::int64_t>(metadata.st_gid));
        entries.push(std::move(e));
    }
    journal_.set("files", entries); journal_.set("state", "prepared");
    journal_.set("database_phase", "prepared");
    return persist(error);
}

bool RestoreTransaction::commit(const RestoreGuards& guards, std::string& error) {
    if (journal_["state"].as_string() != "prepared" || !guarded(guards)) { error = "restore window closed or console not idle"; return false; }
    Json entries = journal_["files"];
    // Check the entire receiving set before the first live write.
    for (const auto& e : entries.items()) {
        FileState receiving;
        if (!file_state(e["target"].as_string(), receiving) || !recorded_attributes(receiving, e) || receiving.exists != e["existed"].as_bool() ||
            (receiving.exists && receiving.hash != e["before_hash"].as_string()) ||
            (!e["displace"].as_bool() && restore_file_hash(e["prepared"].as_string()) != e["after_hash"].as_string())) {
            error = "save changed after restore preparation"; return false;
        }
    }
    journal_.set("state", "committing"); if (!persist(error)) return false;
    for (std::size_t i = 0; i < entries.size(); ++i) {
        Json e = entries[i];
        if (!guarded(guards)) { error = "restore interrupted by game or window change"; return false; }
        const std::string target = e["target"].as_string(), temporary = fs::join(std::string(fs::dirname(target)), ".pbc-" + std::string(fs::basename(dir_)) + "-" + std::string(fs::basename(target)));
        Parent install_parent(target, true, true);
        if (install_parent.fd < 0) { error = "cannot prepare receiving directory"; return false; }
        FileState receiving;
        if (!file_state(target, receiving) || !recorded_attributes(receiving, e) || receiving.exists != e["existed"].as_bool() ||
            (receiving.exists && receiving.hash != e["before_hash"].as_string())) { error = "receiving save changed before commit"; return false; }
        if (!e["displace"].as_bool() && (!restore_copy_verified(e["prepared"].as_string(), temporary, error, e["after_hash"].as_string()) || !permissions(temporary, e))) return false;
        if (!e["existed"].as_bool()) {
            struct stat installed{};
            if (::lstat(fs::host(temporary).c_str(), &installed) != 0 || !S_ISREG(installed.st_mode)) { error = "new receiving metadata unreadable"; return false; }
            e.set("after_uid", static_cast<std::int64_t>(installed.st_uid)); e.set("after_gid", static_cast<std::int64_t>(installed.st_gid));
        }
        e.set("phase", "intent");
        Json updated = Json::array();
        for (std::size_t n = 0; n < entries.size(); ++n) updated.push(n == i ? e : entries[n]);
        entries = std::move(updated); journal_.set("files", entries);
        if (!persist(error) || !checkpoint(guards, "intent")) { if (error.empty()) error = "restore interrupted"; return false; }
        if (!unchanged(target, receiving)) { error = "receiving save changed before commit"; return false; }
        const std::string displaced = fs::join(std::string(fs::dirname(target)), ".pbc-displaced-" + std::string(fs::basename(dir_)) + "-" + std::string(fs::basename(target)));
        bool displaced_exists = false;
        if (e["displace"].as_bool() && (!regular_or_missing(displaced, displaced_exists) || displaced_exists)) { error = "displaced slot path already exists"; return false; }
        if (!guarded(guards) || !(e["displace"].as_bool() ? restore_rename_preserved(target, displaced, error) : restore_rename_preserved(temporary, target, error))) {
            error = "restore commit failed"; return false;
        }
        e.set("phase", "installed"); updated = Json::array();
        for (std::size_t n = 0; n < entries.size(); ++n) updated.push(n == i ? e : entries[n]);
        entries = std::move(updated); journal_.set("files", entries);
        if (!persist(error) || !checkpoint(guards, "installed")) { if (error.empty()) error = "restore interrupted"; return false; }
    }
    if (guards.commit_database) {
        journal_.set("database_phase", "intent"); if (!persist(error)) return false;
        if (!checkpoint(guards, "database_intent")) { error = "restore interrupted before database commit"; return false; }
        if (!guarded(guards) || !guards.commit_database()) { error = "restore database commit failed"; return false; }
        journal_.set("database_phase", "installed"); if (!persist(error)) return false;
        if (!checkpoint(guards, "database_installed")) { error = "restore interrupted after database commit"; return false; }
    }
    for (const auto& entry : entries.items()) {
        bool exists = false;
        if (!regular_or_missing(entry["target"].as_string(), exists) || (entry["displace"].as_bool() ? exists :
            restore_file_hash(entry["target"].as_string()) != entry["after_hash"].as_string())) { error = "installed file verification failed"; return false; }
    }
    if (!guarded(guards) || !guards.verify || !guards.verify()) { error = "restore final verification failed"; return false; }
    journal_.set("state", "verified"); return persist(error);
}

bool RestoreTransaction::recover(const RestoreGuards& guards, std::string& error) {
    if (journal_["recovery_attempted"].as_bool() || journal_["state"].as_string() != "committing" || !guarded(guards)) {
        error = "restore recovery requires review or an idle sync window"; return false;
    }
    const auto eligible = [&] {
        if (!guarded(guards)) { error = "recovery window closed"; return false; }
        if (guards.recovery_eligible && !guards.recovery_eligible()) { error = "receiving state changed: automatic recovery blocked"; return false; }
        return true;
    };
    if (!eligible()) return false;
    // A state other than the recorded before/after image indicates intervening work.
    for (const auto& e : journal_["files"].items()) {
        FileState receiving;
        if (!file_state(e["target"].as_string(), receiving) || !recorded_attributes(receiving, e) ||
            (receiving.exists && receiving.hash != e["after_hash"].as_string() && receiving.hash != e["before_hash"].as_string()) ||
            (!receiving.exists && e["existed"].as_bool() && !e["displace"].as_bool()) ||
            (e["existed"].as_bool() && restore_file_hash(e["before"].as_string()) != e["before_hash"].as_string())) {
            error = "receiving save changed: automatic recovery blocked"; return false;
        }
        if (e["displace"].as_bool() && !receiving.exists) {
            const auto target = e["target"].as_string();
            const auto displaced = fs::join(std::string(fs::dirname(target)), ".pbc-displaced-" + std::string(fs::basename(dir_)) + "-" + std::string(fs::basename(target)));
            FileState saved;
            if (!file_state(displaced, saved) || !saved.exists || !recorded_attributes(saved, e) || saved.hash != e["before_hash"].as_string()) { error = "displaced slot changed: automatic recovery blocked"; return false; }
        }
    }
    if (!eligible()) return false;
    journal_.set("recovery_attempted", true); journal_.set("state", "recovering");
    if (!persist(error)) return false;
    for (std::size_t i = 0; i < journal_["files"].size(); ++i) {
        const auto& e = journal_["files"][i];
        if (!eligible()) return false;
        const std::string target = e["target"].as_string();
        FileState receiving;
        if (!file_state(target, receiving) || !recorded_attributes(receiving, e)) { error = "receiving file changed during recovery"; return false; }
        if (receiving.exists == e["existed"].as_bool() && receiving.hash == e["before_hash"].as_string()) continue;
        if (receiving.hash != e["after_hash"].as_string()) { error = "receiving file changed during recovery"; return false; }
        std::string from, to;
        if (e["existed"].as_bool()) {
            const std::string temporary = fs::join(std::string(fs::dirname(target)), ".pbc-recover-" + std::string(fs::basename(dir_)) + "-" + std::string(fs::basename(target)));
            if (!restore_copy_verified(e["before"].as_string(), temporary, error, e["before_hash"].as_string()) || !permissions(temporary, e)) return false;
            from = temporary; to = target;
        } else {
            // Preserve the new image as well; recovery never deletes save data.
            const std::string displaced = fs::join(dir_, "displaced/" + std::to_string(i));
            if (fs::exists(fs::host(displaced))) { error = "displaced recovery copy already exists"; return false; }
            if (!restore_copy_verified(target, displaced, error, e["after_hash"].as_string())) return false;
            // Rename only within the live filesystem; the verified archive may be on another mount.
            const std::string adjacent = fs::join(std::string(fs::dirname(target)), ".pbc-displaced-" + std::string(fs::basename(dir_)) + "-" + std::string(fs::basename(target)));
            bool exists = false;
            if (!regular_or_missing(adjacent, exists) || exists) { error = "displaced recovery path already exists"; return false; }
            from = target; to = adjacent;
        }
        if (!checkpoint(guards, "recovery_copied")) { error = "recovery interrupted after copy"; return false; }
        if (!eligible()) return false;
        // Copying and eligibility checks can take minutes; recheck the live path last.
        if (!unchanged(target, receiving)) { error = "receiving file changed during recovery"; return false; }
        if (!e["existed"].as_bool()) {
            bool exists = false;
            if (!regular_or_missing(to, exists) || exists) { error = "displaced recovery path already exists"; return false; }
        }
        if (!guarded(guards)) { error = "recovery window closed"; return false; }
        if (!restore_rename_preserved(from, to, error)) return false;
    }
    if (!eligible()) return false;
    if (guards.recover_database && !guards.recover_database()) { error = "database recovery failed"; return false; }
    for (const auto& e : journal_["files"].items()) {
        bool exists = false;
        if (!regular_or_missing(e["target"].as_string(), exists) || exists != e["existed"].as_bool() ||
            (exists && restore_file_hash(e["target"].as_string()) != e["before_hash"].as_string())) {
            error = "recovered save file verification failed"; return false;
        }
    }
    if (!guards.verify || !guards.verify()) { error = "recovery verification failed"; return false; }
    if (!eligible()) return false;
    journal_.set("state", "recovered"); return persist(error);
}

}  // namespace pbc::saves
