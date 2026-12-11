#include "native_sync/depot.hpp"

#include <algorithm>
#include <cstdio>
#include <set>

#include "core/fs.hpp"
#include "core/util.hpp"
#include "native_sync/model.hpp"

namespace pbc::native_sync {
namespace {
std::string digest(const std::string& text) { Sha256 hash; hash.add(text.data(), text.size()); return hash.hex(); }
bool token_valid(const std::string& token) { return token.size() == 32 && token.find_first_not_of("0123456789abcdef") == std::string::npos; }
bool header(const Json& value) {
    return value["format"].as_string() == "pbc-native-save-sync" && value["version"].as_number(-1) == 1 &&
           value["generation"].is_number() && value["generation"].as_number(-1) >= 0 && value["generation"].as_number() < 1000000000 &&
           value["generation"].as_number() == static_cast<double>(value["generation"].as_int()) &&
           value["profiles"].is_array() && value["inventories"].is_object() && value["saves"].is_object() && value["baselines"].is_object();
}
std::string generation_file(std::int64_t generation) {
    char name[32]; std::snprintf(name, sizeof name, "generation-%010lld.json", static_cast<long long>(generation)); return name;
}
}  // namespace

bool Depot::initialize(std::string& error) {
    if (!storage_.native_coordination()) { error = "automatic multi-writer native sync currently requires SMB"; return false; }
    if (!storage_.mkdirs(fs::join(root_, "generations"))) { error = "native depot directory unavailable"; return false; }
    return read(snapshot_, error);
}

bool Depot::read(Json& value, std::string& error) {
    value = initial_depot();
    std::vector<fs::Entry> files;
    if (!storage_.list(fs::join(root_, "generations"), files)) { error = "native depot generation listing unavailable"; return false; }
    std::sort(files.begin(), files.end(), [](const auto& a, const auto& b) { return a.name < b.name; });
    std::int64_t next = 1;
    std::string previous = digest(value.dump());
    const auto failed = [&](const char* message) {
        error = message;
        // Preserve verified history even when a later generation cannot be read.
        if (observed_ && value["generation"].as_int() > 0) {
            std::string observation_error;
            if (!observed_(value, observation_error) && !observation_error.empty()) error = observation_error;
        }
        return false;
    };
    for (const auto& file : files) {
        if (file.name.starts_with(".pending-")) continue;
        if (file.dir || file.name != generation_file(next)) return failed("native depot generation gap or unknown metadata");
        std::string text; Json generation;
        if (!storage_.read_small(fs::join(fs::join(root_, "generations"), file.name), text, 16u << 20) ||
            !Json::parse(text, generation) || generation.dump() != text || !header(generation) || generation["generation"].as_int() != next ||
            generation["previous_hash"].as_string() != previous || !validate_depot(generation, error)) return failed("native depot metadata unreadable, invalid, or chain invalid");
        previous = digest(text); value = std::move(generation); ++next;
    }
    // A rejected acquisition or commit can still observe newer durable history.
    return !observed_ || observed_(value, error);
}

bool Depot::owns(std::string& error) {
    std::string text; Json owner;
    if (token_.empty() || !storage_.read_small(fs::join(root_, ".owner-lock"), text, 4096) || !Json::parse(text, owner) ||
        owner["version"].as_number(-1) != 1 || owner["token"].as_string() != token_ || owner["console_id"].as_string() != console_) {
        error = "native depot ownership uncertain; reconciliation required"; return false;
    }
    return true;
}

bool Depot::acquire(const std::string& token, const std::string& console, std::int64_t expected_generation, std::string& error) {
    if (held() || !token_valid(token) || !opaque_id(console) || !storage_.native_coordination()) { error = "invalid native depot owner"; return false; }
    Json owner = Json::object(); owner.set("version", 1); owner.set("token", token); owner.set("console_id", console);
    if (!storage_.create_exclusive(fs::join(root_, ".owner-lock"), owner.dump(), error)) return false;
    token_ = token; console_ = console;
    if (!owns(error) || !read(snapshot_, error)) return false;
    if (snapshot_["generation"].as_int() != expected_generation) {
        error = "reviewed plan is stale"; std::string release_error; release(release_error); return false;
    }
    return true;
}

bool Depot::adopt_reconciled(const std::string& token, const std::string& console, std::string& error) {
    if (held() || !token_valid(token) || !opaque_id(console)) { error = "invalid reconciliation owner"; return false; }
    token_ = token; console_ = console;
    if (!owns(error) || !read(snapshot_, error)) { token_.clear(); return false; }
    return true;
}

bool Depot::commit(Json value, std::string& error) {
    Json current;
    if (!owns(error) || !read(current, error)) return false;
    if (current.dump() != snapshot_.dump() || !header(value)) {
        if (error.empty()) error = "native depot changed or invalid commit";
        return false;
    }
    const auto generation = current["generation"].as_int() + 1;
    if (generation >= 1000000000) { error = "native depot generation limit reached"; return false; }
    value.set("generation", generation); value.set("previous_hash", digest(current.dump()));
    // History refers to the generation being published, not the caller's snapshot.
    if (!validate_depot(value, error)) return false;
    const auto text = value.dump();
    if (!storage_.publish_immutable(fs::join(fs::join(root_, "generations"), generation_file(generation)), text, token_, error)) return false;
    Json verified;
    if (!read(verified, error) || verified.dump() != value.dump()) { error = "native generation publication uncertain"; return false; }
    snapshot_ = std::move(value);
    return true;
}

bool Depot::release(std::string& error) {
    if (!owns(error) || !storage_.remove(fs::join(root_, ".owner-lock"))) { if (error.empty()) error = "native depot unlock uncertain"; return false; }
    token_.clear(); console_.clear(); return true;
}

}  // namespace pbc::native_sync
