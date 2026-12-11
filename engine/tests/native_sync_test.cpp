#include "native_sync/model.hpp"
#include "native_sync/depot.hpp"
#include "native_sync/transfer.hpp"
#include "native_sync/controller.hpp"

#include <atomic>
#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <map>
#include <mutex>
#include <set>
#include <thread>

using pbc::Json;
using namespace pbc::native_sync;
namespace {
const std::string c1 = "console-00000001", c2 = "console-00000002", person = "profile-00000001";
const std::string a(64, 'a'), b(64, 'b'), c(64, 'c');
const std::string token1(32, '1'), token2(32, '2');
void check(bool ok, const char* why) { if (!ok) { std::cerr << why << '\n'; std::exit(1); } }
Json parse(const char* text) { Json value; check(Json::parse(text, value), "fixture JSON"); return value; }
Json profiles() {
    Json result = Json::array(), mapping = Json::object(), members = Json::array();
    for (const auto& console : {c1, c2}) { Json member = Json::object(); member.set("console_id", console); member.set("user_id", "00000001"); members.push(member); }
    mapping.set("id", person); mapping.set("members", members); mapping.set("confirmed", true); result.push(mapping); return result;
}
Json metadata() {
    auto value = initial_depot(); value.set("profiles", profiles());
    Json inventories = Json::object();
    for (const auto& console : {c1, c2}) inventories.set(console, parse(R"({"complete":true,"accounts":[{"user_id":"00000001","name":"same","account_id":"0000000000000000","account_status":"confirmed_zero"}]})"));
    value.set("inventories", inventories); return value;
}
Json save(const std::string& hash) {
    auto value = parse(R"({"user_id":"00000001","platform":"PS5","title_id":"PPSA00001","format":"ps5-pfs-v1","inspection":"ok","fingerprint_version":1,"slots":["slot"],"ownership_verified":true,"database_verified":true})");
    value.set("fingerprint", hash); return value;
}
Json local(const std::string& hash = a) {
    auto value = parse(R"({"complete_users":["00000001"],"saves":[],"game_state":"idle"})");
    Json saves = Json::array(); if (!hash.empty()) saves.push(save(hash)); value.set("saves", saves); return value;
}
Json preferences() {
    auto value = Json::object(), validated = Json::object(), platforms = Json::object();
    platforms.set("PS5", parse(R"({"ownership":true,"database":true,"gameplay":true,"recovery":true})")); validated.set(person, platforms); value.set("validated", validated); return value;
}
const std::string key = save_key(person, "PS5", "PPSA00001");
Json archive(const std::string& hash) {
    Json value = save(hash); value.set("console_id", c1); value.set("source_user_id", "00000001"); value.set("archive_sha256", c); value.set("path", "/private/version.pbck"); value.set("verified", true); return value;
}
void remote(Json& depot, const std::string& hash) {
    Json saves = Json::object(), value = save(hash), reference = archive(hash); reference.set("console_id", c2); value.set("profile_id", person); value.set("archive", reference); saves.set(key, value); depot.set("saves", saves);
}
void common(Json& depot, const std::string& hash) {
    Json baselines = Json::object(), own = Json::object(), value = Json::object(); value.set("fingerprint", hash); value.set("fingerprint_version", 1);
    own.set(key, value); baselines.set(c1, own); depot.set("baselines", baselines);
}
Json row(const Json& depot, const Json& here, bool window = true, const Json& decisions = Json::object()) {
    const auto result = make_plan(c1, depot, here, preferences(), decisions, window);
    check(result["rows"].size() == 1, "exactly one fixture row"); return result["rows"][0];
}
void planning() {
    auto depot = metadata(); std::string error;
    check(validate_profiles(depot["profiles"], depot["inventories"], error), "equal raw local IDs on distinct consoles are valid endpoints");
    check(propose_profiles(depot["inventories"]).size() == 0, "zero IDs and equal names never propose a person match");
    check(row(depot, local())["action"].as_string() == "publish", "source-only save publishes without a baseline");
    remote(depot, a);
    check(row(depot, local())["action"].as_string() == "confirm_baseline", "identical copies establish common baseline");
    check(row(depot, local(""))["action"].as_string() == "pull", "missing first receiving save remains an explicit eligible import");
    check(row(depot, local(b))["blocker"].as_string() == "initial_difference_review", "timestamps cannot choose an initial winner");
    common(depot, a);
    check(row(depot, local())["action"].as_string() == "none", "unchanged idle checks do no work");
    check(row(depot, local(b))["action"].as_string() == "publish", "only local change publishes");
    remote(depot, b);
    check(row(depot, local())["action"].as_string() == "pull", "only depot change pulls");
    check(row(depot, local(c))["blocker"].as_string() == "both_changed", "dual changes stop");
    check(row(depot, local(""))["blocker"].as_string() == "unexpected_disappearance", "missing established receiving save stops");
    check(row(depot, local(), false)["blocker"].as_string() == "sync_window_required", "background check queues incoming save");
    auto paused = preferences(), recovery = Json::object(); recovery.set("incoming_paused", true); paused.set("recovery", recovery);
    check(make_plan(c1, depot, local(), paused, Json::object(), true)["rows"][0]["blocker"].as_string() == "incoming_recovery_paused", "console recovery pause blocks incoming rows in the preview");
    auto publish_only = metadata(); common(publish_only, a); remote(publish_only, a);
    check(make_plan(c1, publish_only, local(b), paused, Json::object(), false)["rows"][0]["action"].as_string() == "publish", "console incoming pause still permits safe publishing");
    auto busy = local(); busy.set("game_state", "running");
    check(row(depot, busy)["blocker"].as_string() == "game_not_confirmed_idle", "running title blocks incoming writes");
    busy.set("game_state", "unknown");
    check(row(depot, busy)["blocker"].as_string() == "game_not_confirmed_idle", "unknown game state is never idle");
    auto uncertain = local(); uncertain.set("complete_users", Json::array());
    check(row(depot, uncertain)["blocker"].as_string() == "inspection_uncertain", "scan failures never mean absent save");
    auto extra = local(); Json slots = Json::array(); slots.push("slot"); slots.push("extra"); auto observed = save(a); observed.set("slots", slots); Json saves = Json::array(); saves.push(observed); extra.set("saves", saves);
    check(row(depot, extra)["blocker"].as_string() == "extra_slots_review", "receiving-only slots require individual review");
    auto changed = save(b); changed.set("format", "other-format"); saves = Json::array(); saves.push(changed); uncertain = local(); uncertain.set("saves", saves);
    check(row(depot, uncertain)["blocker"].as_string() == "incompatible_format", "different formats never merge");
    check(save_key(person, "PS4", "PPSA00001").empty(), "PS4 and PS5 IDs remain separate");
    auto preview = make_plan(c1, depot, local(), preferences(), Json::object(), true);
    common(depot, b);
    check(!plan_matches(preview, make_plan(c1, depot, local(), preferences(), Json::object(), true)), "stale content decisions rejected even at same generation");
    auto multi = metadata(); Json inventory = multi["inventories"];
    for (const auto& console : {c1, c2}) {
        auto own = inventory[console]; auto accounts = own["accounts"];
        auto account = accounts[0]; account.set("user_id", "00000002"); accounts.push(account); own.set("accounts", accounts); inventory.set(console, own);
    }
    multi.set("inventories", inventory); auto mappings = multi["profiles"], other = mappings[0];
    other.set("id", "profile-00000002"); Json members = Json::array();
    for (auto member : other["members"].items()) { member.set("user_id", "00000002"); members.push(member); }
    other.set("members", members); mappings.push(other); multi.set("profiles", mappings);
    check(validate_profiles(mappings, inventory, error), "multiple confirmed local profile pairs are supported");
    auto both = local(); auto complete = both["complete_users"]; complete.push("00000002"); both.set("complete_users", complete);
    auto entries = both["saves"], second = save(b); second.set("user_id", "00000002"); second.set("platform", "PS4"); second.set("title_id", "CUSA00001"); second.set("format", "ps4-pfs-v1"); entries.push(second); both.set("saves", entries);
    const auto multiple = make_plan(c1, multi, both, preferences(), Json::object(), true);
    check(multiple["rows"].size() == 2 && multiple["rows"][0]["key"].as_string() != multiple["rows"][1]["key"].as_string(), "multi-profile PS4/PS5 saves never collide by title or raw ID");
    mappings.push(other);
    check(!validate_profiles(mappings, inventory, error), "ambiguous duplicate profile mappings rejected");
    auto initial = metadata(); remote(initial, a);
    Json decision = Json::object(), decisions = Json::object(); decision.set("source", "depot"); decision.set("generation", 0);
    decision.set("local_fingerprint", b); decision.set("depot_fingerprint", a); decisions.set(key, decision);
    check(row(initial, local(b), true, decisions)["action"].as_string() == "pull", "reviewed title choice binds both observed fingerprints");
    initial.set("generation", 1);
    check(row(initial, local(b), true, decisions)["blocker"].as_string() == "initial_difference_review", "source choice cannot outlive its reviewed generation");
    auto malformed = local(); auto bad = save(a); bad.set("fingerprint_version", 1e100); Json bad_saves = Json::array(); bad_saves.push(bad); malformed.set("saves", bad_saves);
    check(row(initial, malformed)["blocker"].as_string() == "inspection_uncertain", "corrupt unbounded numbers never become a valid fingerprint version");
}
void fingerprint_versions() {
    auto depot = metadata(); remote(depot, b); common(depot, a);
    for (const Json& version : std::vector<Json>{Json(), false, true, "1", 0, 2, 1.5, 1.9, 1e100}) {
        auto observed = local(), invalid_save = save(a), entries = Json::array();
        invalid_save.set("fingerprint_version", version); entries.push(invalid_save); observed.set("saves", entries);
        check(row(depot, observed)["blocker"].as_string() == "inspection_uncertain", "unsupported local fingerprint versions cannot authorize sync");
        auto invalid_depot = depot, saves = depot["saves"], incoming = saves[key];
        incoming.set("fingerprint_version", version); saves.set(key, incoming); invalid_depot.set("saves", saves);
        check(row(invalid_depot, local())["blocker"].as_string() == "inspection_uncertain", "unsupported depot fingerprint versions cannot authorize sync");
        invalid_depot = depot;
        auto baselines = depot["baselines"], own = baselines[c1], common_save = own[key];
        common_save.set("fingerprint_version", version); own.set(key, common_save); baselines.set(c1, own); invalid_depot.set("baselines", baselines);
        check(row(invalid_depot, local())["blocker"].as_string() == "baseline_incompatible", "unsupported baseline versions cannot choose a changed save");
    }
    check(row(depot, local())["action"].as_string() == "pull", "supported fingerprint versions retain the reviewed incoming path");
}
void ownership_repair_planning() {
    for (const char* failed : {"ownership_verified", "database_verified"}) for (const bool established : {false, true}) {
        auto depot = metadata(); remote(depot, a); if (established) common(depot, a);
        auto observed = local(), invalid = save(a); invalid.set(failed, false);
        Json saves = Json::array(); saves.push(invalid); observed.set("saves", saves);
        const auto blocked = row(depot, observed);
        check(blocked["action"].as_string() == "blocked" && blocked["blocker"].as_string() == "receiving_repair_review" && blocked["repair_required"].as_bool(),
              "equal content with either bad owner or bad database cannot establish or retain a ready baseline");
        Json decision = Json::object(), decisions = Json::object();
        decision.set("generation", depot["generation"]); decision.set("source", "depot");
        decision.set("local_fingerprint", a); decision.set("depot_fingerprint", a);
        decisions.set(key, decision);
        check(row(depot, observed, true, decisions)["blocker"].as_string() == "receiving_repair_review", "a previous source choice does not authorize ownership repair");
        decision.set("repair", true); decisions.set(key, decision);
        const auto repair = row(depot, observed, true, decisions);
        check(repair["action"].as_string() == "pull" && repair["repair_required"].as_bool(), "explicit depot repair with validated capability uses the ordinary incoming path");
        check(row(depot, observed, false, decisions)["blocker"].as_string() == "sync_window_required", "reviewed repair still requires an incoming window");
        check(make_plan(c1, depot, observed, Json::object(), decisions, true)["rows"][0]["blocker"].as_string() == "platform_validation_required", "reviewed repair cannot bypass platform validation");
        auto paused = preferences(); paused.set("recovery", parse(R"({"incoming_paused":true})"));
        check(make_plan(c1, depot, observed, paused, decisions, true)["rows"][0]["blocker"].as_string() == "incoming_recovery_paused", "reviewed repair respects a console recovery pause");
        auto busy = observed; busy.set("game_state", "running");
        check(row(depot, busy, true, decisions)["blocker"].as_string() == "game_not_confirmed_idle", "reviewed repair waits for a confirmed idle console");
        for (const char* stale : {"generation", "local_fingerprint", "depot_fingerprint"}) {
            auto previous = decision;
            if (std::string(stale) == "generation") previous.set(stale, depot["generation"].as_int() + 1);
            else previous.set(stale, b);
            auto stale_decisions = Json::object(); stale_decisions.set(key, previous);
            check(row(depot, observed, true, stale_decisions)["blocker"].as_string() == "receiving_repair_review", "repair authority binds the current generation and both fingerprints");
        }
        auto local_choice = decision; local_choice.set("source", "local"); decisions.set(key, local_choice);
        check(row(depot, observed, true, decisions)["blocker"].as_string() == "receiving_repair_review", "unverified local content cannot authorize its own repair");
        decisions.set(key, decision);
        auto inventories = depot["inventories"], own = inventories[c1], accounts = own["accounts"], account = accounts[0];
        account.set("account_status", "unknown"); account.set("account_id", ""); accounts = Json::array(); accounts.push(account); own.set("accounts", accounts); inventories.set(c1, own);
        auto unreadable = depot; unreadable.set("inventories", inventories);
        check(row(unreadable, observed, true, decisions)["blocker"].as_string() == "receiving_identity_unreadable", "unknown identity cannot be treated as a confirmed zero repair target");
        account.set("account_status", "known_nonzero"); account.set("account_id", "0x1234"); accounts = Json::array(); accounts.push(account); own.set("accounts", accounts); inventories.set(c1, own);
        auto activated = depot; activated.set("inventories", inventories);
        check(row(activated, observed, true, decisions)["action"].as_string() == "pull", "both known nonzero and confirmed zero identities permit explicitly validated repair");
        check(row(depot, local())["action"].as_string() == (established ? "none" : "confirm_baseline"), "valid identical content retains normal initial and established equality behavior");
    }
}
void semantic_content() {
    auto image = parse(R"({"name":"sdimg_slot","platform":"PS5","title_id":"PPSA00001","subtitle":"Chapter 1","detail":"progress","user_param":1,"save_format":"ppr","app_version":"01.00"})");
    image.set("fingerprint", a); Json images = Json::array(); images.push(image);
    const auto first = semantic_fingerprint(images); check(content_hash(first), "native semantic fingerprint is versioned content data");
    image.set("owner_account_id", "different owner"); image.set("owner_user_id", 99); image.set("save_time", 999); image.set("newest_inner_mtime", 1234);
    images = Json::array(); images.push(image);
    check(semantic_fingerprint(images) == first, "ownership and timestamps do not change save equivalence");
    image.set("user_param", 2); images = Json::array(); images.push(image);
    check(semantic_fingerprint(images) != first, "SFO game progress fields are not mistaken for identical content");
    images.push(image); check(semantic_fingerprint(images).empty(), "duplicate logical slots reject semantic equivalence");
}

class MemoryStore : public pbc::store::Store {
public:
    std::map<std::string, std::string> files;
    std::mutex mutex;
    bool fail_publish = false, offline = false;
    std::string label() const override { return "synthetic SMB"; }
    bool native_coordination() const override { return true; }
    bool mkdirs(const std::string&) override { return !offline; }
    std::unique_ptr<pbc::store::Writer> create(const std::string&, std::string&) override { return nullptr; }
    std::unique_ptr<pbc::store::Reader> open(const std::string&, std::string&) override { return nullptr; }
    bool read_small(const std::string& path, std::string& out, std::uint64_t) override { std::lock_guard<std::mutex> guard(mutex); if (offline || !files.count(path)) return false; out = files.at(path); return true; }
    bool write_small(const std::string&, std::string_view) override { return false; }
    bool stat(const std::string&, pbc::fs::Entry&) override { return false; }
    bool list(const std::string& dir, std::vector<pbc::fs::Entry>& out) override {
        std::lock_guard<std::mutex> guard(mutex); out.clear(); if (offline) return false;
        for (const auto& [path, text] : files) { (void)text; if (path.starts_with(dir + "/")) { pbc::fs::Entry e; e.name = path.substr(dir.size() + 1); out.push_back(e); } } return true;
    }
    bool space(const std::string&, pbc::fs::Space&) override { return false; }
    bool remove(const std::string& path) override { std::lock_guard<std::mutex> guard(mutex); return !offline && files.erase(path); }
    bool create_exclusive(const std::string& path, std::string_view data, std::string& error) override {
        std::lock_guard<std::mutex> guard(mutex); if (offline || !files.emplace(path, data).second) { error = "exclusive create denied"; return false; } return true;
    }
    bool publish_immutable(const std::string& path, std::string_view data, const std::string&, std::string& error) override {
        std::lock_guard<std::mutex> guard(mutex); if (offline || fail_publish || !files.emplace(path, data).second) { error = "publication interrupted"; return false; } return true;
    }
};
class SharedStore final : public pbc::store::Store {
public:
    explicit SharedStore(std::shared_ptr<MemoryStore> backend) : backend_(std::move(backend)) {}
    std::string label() const override { return backend_->label(); }
    bool native_coordination() const override { return true; }
    bool mkdirs(const std::string& p) override { return backend_->mkdirs(p); }
    std::unique_ptr<pbc::store::Writer> create(const std::string& p, std::string& e) override { return backend_->create(p, e); }
    std::unique_ptr<pbc::store::Reader> open(const std::string& p, std::string& e) override { return backend_->open(p, e); }
    bool read_small(const std::string& p, std::string& out, std::uint64_t limit) override { return backend_->read_small(p, out, limit); }
    bool write_small(const std::string& p, std::string_view data) override { return backend_->write_small(p, data); }
    bool stat(const std::string& p, pbc::fs::Entry& out) override { return backend_->stat(p, out); }
    bool list(const std::string& p, std::vector<pbc::fs::Entry>& out) override { return backend_->list(p, out); }
    bool space(const std::string& p, pbc::fs::Space& out) override { return backend_->space(p, out); }
    bool remove(const std::string& p) override { return backend_->remove(p); }
    bool create_exclusive(const std::string& p, std::string_view data, std::string& e) override { return backend_->create_exclusive(p, data, e); }
    bool publish_immutable(const std::string& p, std::string_view data, const std::string& token, std::string& e) override { return backend_->publish_immutable(p, data, token, e); }
private:
    std::shared_ptr<MemoryStore> backend_;
};
template<class F> void eventually(F predicate) {
    for (int attempt = 0; attempt < 600; ++attempt) {
        if (predicate()) return;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    check(false, "native controller flow timed out");
}
void controller_flow() {
    auto backend = std::make_shared<MemoryStore>(); std::string error;
    Depot seed(*backend, "/flow"); check(seed.initialize(error) && seed.acquire(token1, c1, 0, error), "seed native controller depot");
    auto seeded = metadata(); remote(seeded, a); common(seeded, a);
    auto inventories = seeded["inventories"], peer_inventory = inventories[c2], peer_accounts = peer_inventory["accounts"], peer_user = peer_accounts[0];
    peer_user.set("user_id", "00000009"); peer_accounts = Json::array(); peer_accounts.push(peer_user); peer_inventory.set("accounts", peer_accounts); inventories.set(c2, peer_inventory); seeded.set("inventories", inventories);
    auto mappings = seeded["profiles"], mapping = mappings[0], members = mapping["members"], peer_member = members[1];
    peer_member.set("user_id", "00000009"); members = Json::array(); members.push(mapping["members"][0]); members.push(peer_member); mapping.set("members", members); mappings = Json::array(); mappings.push(mapping); seeded.set("profiles", mappings);
    auto saves = seeded["saves"], remote_save = saves[key], source_ref = remote_save["archive"]; remote_save.set("user_id", "00000009"); source_ref.set("source_user_id", "00000009"); remote_save.set("archive", source_ref); saves.set(key, remote_save); seeded.set("saves", saves);
    check(seed.commit(seeded, error) && seed.release(error), "seed confirmed native mappings and baseline");
    std::atomic<std::int64_t> clock{100}, wall{50000}; std::atomic<int> content{1}, restores{0}, raw_user_errors{0}, probes{0};
    ControllerHooks hooks;
    hooks.now = [&] { return wall.load(); }; hooks.monotonic = [&] { return std::chrono::steady_clock::time_point(std::chrono::seconds(clock.load())); };
    hooks.game = [&] { ++probes; Json game = Json::object(); game.set("state", "idle"); return game; }; hooks.scanned = [] { return true; };
    hooks.inventory = [&] { return seeded["inventories"][c1]; }; hooks.validations = [] { return preferences()["validated"]; }; hooks.recovery_status = [] { return Json::object(); };
    hooks.configure = [](Json& config, std::string&) { config.set("depot_root", "/flow"); config.set("private_root", "/private"); return true; };
    hooks.storage = [backend](const Json&, std::string&) -> std::unique_ptr<pbc::store::Store> { return std::make_unique<SharedStore>(backend); };
    hooks.inspect = [&](const Json&, Json& out, const std::atomic<bool>&, std::string&) { out = local(content == 1 ? b : c); return true; };
    hooks.operations = [&](const Json&, const std::function<bool()>& window, const std::atomic<bool>&) {
        TransferOps ops; ops.idle = [] { return true; }; ops.window = window;
        ops.inspect = [&](Json& out, std::string&) { out = local(content == 1 ? b : c); return true; };
        ops.archive = [&](const Json& row, const std::string&, const std::string&, Json& out, std::string&) {
            if (row["user_id"].as_string() != "00000001") ++raw_user_errors;
            out = archive(content == 1 ? b : c); out.set("recovery_complete", true); return true;
        };
        ops.verify_archive = [](const Json& ref, std::string&) { return ref["verified"].as_bool(); };
        ops.publish_archive = [](const Json& input, const std::string&, Json& out, std::string&) { out = input; out.set("path", "/flow/archives/verified.pbck"); return true; };
        ops.preflight = [](const Json&, const Json&, std::string&) { return true; };
        ops.restore = [&](const Json& row, const Json& source, const Json&, const std::string&, std::string&) {
            if (row["user_id"].as_string() != "00000001" || source["source_user_id"].as_string() != "00000009") ++raw_user_errors;
            ++restores; content = 2; return true;
        };
        ops.recover_verification_failure = [](const Json&, const std::string&, std::string&) { return false; };
        return ops;
    };
    hooks.reconcile = [](const Json&, const Json&, const std::function<bool()>&, const Depot::Observation&, std::string&) { return false; };
    Controller controller("/controller-flow", c1, hooks); check(controller.start(error), "controller flow starts");
    Json config = Json::object(); config.set("enabled", true); config.set("remote_id", "synthetic-smb"); config.set("follow_all", true); config.set("publish_enabled", true);
    controller.request("POST", "prefs", config, error); check(error.empty(), "controller accepts explicit configured destination");
    auto status = [&] { std::string e; return controller.request("GET", "status", Json(), e); };
    eventually([&] { return controller.enabled() && status()["runtime"]["settle_until"].as_int() > 0; });
    wall = 900000; const int seen = probes.load();
    Json early = Json::object(); early.set("refresh", true); controller.request("GET", "plan", early, error);
    eventually([&] { return probes > seen; });
    Json unchanged; check(seed.read(unchanged, error) && unchanged["saves"][key]["fingerprint"].as_string() == a, "wall-clock jumps cannot bypass the 60-second settling period");
    clock = status()["runtime"]["settle_until"].as_int() + 1;
    Json refresh = Json::object(); refresh.set("refresh", true); controller.request("GET", "plan", refresh, error);
    eventually([&] { std::string e; Json metadata; return seed.read(metadata, e) && metadata["saves"][key]["fingerprint"].as_string() == b && status()["active_transaction"].is_null(); });
    check(restores == 0, "startup catch-up publishes local changes without incoming writes");
    Json window = Json::object(); window.set("action", "enter"); window.set("acknowledge_offline_uncertainty", true);
    eventually([&] { return !status()["command_running"].as_bool(); });
    const auto entered = controller.request("POST", "window", window, error); const auto authority = entered["window_id"].as_string();
    check(!authority.empty() && error.empty(), "explicit pre-play flow opens authority");
    eventually([&] { return status()["sync_ready"].as_bool(); });
    Json latest; check(seed.read(latest, error), "read published generation");
    Depot other(*backend, "/flow"); check(other.initialize(error) && other.acquire(token2, c2, latest["generation"].as_int(), error), "offline peer publishes through NAS independently");
    auto incoming = other.snapshot(); remote(incoming, c);
    saves = incoming["saves"]; remote_save = saves[key]; source_ref = remote_save["archive"]; remote_save.set("user_id", "00000009"); source_ref.set("source_user_id", "00000009"); remote_save.set("archive", source_ref); saves.set(key, remote_save); incoming.set("saves", saves);
    check(other.commit(incoming, error) && other.release(error), "commit peer incoming content");
    controller.request("GET", "plan", refresh, error);
    eventually([&] { std::string e; return controller.request("GET", "plan", Json(), e)["rows"][0]["action"].as_string() == "pull"; });
    check(restores == 0, "background NAS refresh never silently restores inside an already-open window");
    auto reviewed = controller.request("GET", "plan", Json(), error); Json body = Json::object(), keys = Json::array(); keys.push(key);
    body.set("revision", reviewed["revision"]); body.set("generation", reviewed["generation"]); body.set("keys", keys); body.set("window_id", authority);
    controller.request("POST", "start", body, error); check(error.empty(), "reviewed incoming selection accepted in its own window");
    eventually([&] { return restores == 1 && status()["active_transaction"].is_null() && status()["sync_ready"].as_bool(); });
    check(raw_user_errors == 0, "publishing, source selection, receiving safety backup and restore preserve exact raw users");
    window.set("action", "close"); window.set("window_id", authority); controller.request("POST", "window", window, error);
    check(!controller.window_valid(authority), "closing visible flow removes incoming eligibility"); controller.stop();
}
void depot_metadata_validation() {
    std::string error;
    auto valid = metadata(); remote(valid, a); common(valid, a);
    check(validate_depot(valid, error), "complete native depot fixture is semantically valid");
    auto malformed = valid;
    auto saves = malformed["saves"], incoming = saves[key], reference = incoming["archive"];
    reference.set("console_id", "console-00000003"); incoming.set("archive", reference); saves.set(key, incoming); malformed.set("saves", saves);
    check(!validate_depot(malformed, error), "archive source outside the logical profile is rejected before planning");
    malformed = valid;
    auto baselines = malformed["baselines"], own = baselines[c1], baseline = own[key]; baseline.set("fingerprint_version", 1.5); own.set(key, baseline); baselines.set(c1, own); malformed.set("baselines", baselines);
    check(!validate_depot(malformed, error), "unsupported baseline fingerprints are rejected before planning");
    malformed = valid;
    auto inventories = malformed["inventories"], inventory = inventories[c1], accounts = inventory["accounts"], account = accounts[0];
    account.set("account_status", "known_nonzero"); accounts = Json::array(); accounts.push(account); inventory.set("accounts", accounts); inventories.set(c1, inventory); malformed.set("inventories", inventories);
    check(!validate_depot(malformed, error), "account status cannot contradict an archived account identity");
    malformed = valid;
    Json history = Json::array(), record = Json::object(); record.set("version", 1); record.set("owner_token", "not-a-token"); history.push(record); malformed.set("history", history);
    check(!validate_depot(malformed, error), "malformed transfer history cannot authorize reconciliation");
    malformed = valid; malformed.set("saves", Json::object());
    check(!validate_depot(malformed, error), "a baseline cannot outlive its depot save binding");
    auto reconciled = valid; reconciled.set("generation", 1); reconciled.set("previous_hash", std::string(64, 'a'));
    Json row = Json::object(); row.set("key", key); row.set("profile_id", person); row.set("user_id", "00000001");
    row.set("platform", "PS5"); row.set("title_id", "PPSA00001"); row.set("action", "pull");
    record = Json::object(); record.set("version", 1); record.set("owner_token", token1); record.set("console_id", c1);
    record.set("expected_generation", 0); record.set("selected_key", key); record.set("action", "pull"); record.set("state", "reconciled_verified"); record.set("row", row);
    history = Json::array(); history.push(record); reconciled.set("history", history);
    check(validate_depot(reconciled, error), "reconciled history binds a completed pull to its depot save and baseline");
    record.set("action", "publish"); history = Json::array(); history.push(record); reconciled.set("history", history);
    check(!validate_depot(reconciled, error), "history action cannot differ from its reviewed row");
    record.set("action", "pull"); row.set("user_id", "00000002"); record.set("row", row); history = Json::array(); history.push(record); reconciled.set("history", history);
    check(!validate_depot(reconciled, error), "history must name the mapped user for its recorded console");
    row.set("user_id", "00000001"); record.set("row", row); record.set("console_id", c2); history = Json::array(); history.push(record); reconciled.set("history", history);
    check(!validate_depot(reconciled, error), "history requires the matching console baseline");
    record.set("console_id", c1);
    const auto missing_key = save_key(person, "PS5", "PPSA00002"); row.set("key", missing_key); row.set("title_id", "PPSA00002"); record.set("row", row); record.set("selected_key", missing_key);
    history = Json::array(); history.push(record); reconciled.set("history", history);
    check(!validate_depot(reconciled, error), "history cannot authorize a missing depot save");
    row.set("key", key); row.set("title_id", "PPSA00001"); record.set("row", row); record.set("selected_key", key);

    MemoryStore store; Depot writer(store, "/semantic");
    check(writer.initialize(error) && writer.acquire(token1, c1, 0, error), "acquire semantic depot fixture");
    const auto before = store.files;
    check(!writer.commit(malformed, error) && store.files == before, "semantic commit failure writes no generation");
    check(writer.commit(valid, error) && writer.release(error), "valid semantic depot generation publishes");
    check(writer.acquire(token1, c1, 1, error), "reconciliation fixture reacquires its expected generation");
    auto reconciliation = writer.snapshot(); record.set("action", "pull"); record.set("expected_generation", 1);
    history = Json::array(); history.push(record); reconciliation.set("history", history);
    check(writer.commit(reconciliation, error) && writer.release(error),
          "reconciled history commits against the generation it creates");
    Json round_trip;
    check(writer.read(round_trip, error) && round_trip["generation"].as_int() == 2 &&
              round_trip["history"][0]["state"].as_string() == "reconciled_verified",
          "persisted reconciliation history remains valid on a fresh read");
    auto persisted = parse(store.files.at("/semantic/generations/generation-0000000001.json").c_str());
    saves = persisted["saves"]; incoming = saves[key]; reference = incoming["archive"]; reference.set("path", "/archives/../unexpected.pbck"); incoming.set("archive", reference); saves.set(key, incoming); persisted.set("saves", saves);
    store.files["/semantic/generations/generation-0000000001.json"] = persisted.dump();
    Depot reader(store, "/semantic"); Json observed;
    check(!reader.read(observed, error), "semantic corruption on disk cannot become a sync plan");
}
void schema_versions() {
    for (const Json& version : std::vector<Json>{Json(), false, true, "1", 0, 2, 1.5, 1.9, 1e100}) {
        MemoryStore store; Depot owner(store, "/versions"), contender(store, "/versions"); std::string error;
        check(owner.initialize(error) && owner.acquire(token1, c1, 0, error), "acquire version fixture ownership");
        auto unsupported = metadata(); unsupported.set("version", version);
        const auto initial_files = store.files;
        check(!owner.commit(unsupported, error) && store.files == initial_files, "unsupported depot schema cannot publish metadata");
        auto record = parse(store.files.at("/versions/.owner-lock").c_str()); record.set("version", version);
        store.files["/versions/.owner-lock"] = record.dump(); const auto invalid_owner_files = store.files;
        check(!owner.commit(metadata(), error) && store.files == invalid_owner_files, "unsupported ownership schema cannot authorize publication");
        check(!owner.release(error) && store.files == invalid_owner_files, "unsupported ownership schema cannot remove the owner lock");
        check(!contender.adopt_reconciled(token1, c1, error) && !contender.acquire(token2, c2, 0, error) && store.files == invalid_owner_files,
              "unsupported ownership cannot be adopted or stolen by another writer");
        store.files = initial_files;
        check(owner.commit(metadata(), error) && owner.release(error), "supported ownership and depot schema still publish and release");
        auto generation = parse(store.files.at("/versions/generations/generation-0000000001.json").c_str()); generation.set("version", version);
        store.files["/versions/generations/generation-0000000001.json"] = generation.dump(); const auto invalid_depot_files = store.files;
        Json read;
        check(!owner.read(read, error) && store.files == invalid_depot_files, "unsupported persisted depot schema fails without rewriting history");
    }
}
void coordination() {
    MemoryStore store; Depot first(store, "/depot"), second(store, "/depot"); std::string error;
    check(first.initialize(error) && second.initialize(error), "initialize metadata store");
    std::atomic<int> acquired{0};
    std::thread athread([&] { std::string e; if (first.acquire(token1, c1, 0, e)) ++acquired; });
    std::thread bthread([&] { std::string e; if (second.acquire(token2, c2, 0, e)) ++acquired; });
    athread.join(); bthread.join(); check(acquired == 1, "two concurrent consoles acquire exactly one owner token");
    auto& owner = first.held() ? first : second;
    check(owner.commit(metadata(), error) && owner.release(error), "publish immutable generation and release token");
    Json read;
    check(first.read(read, error) && read["generation"].as_int() == 1, "generation readback checks hash chain");
    check(!first.acquire(token1, c1, 0, error), "outdated reviewed generation cannot acquire for commit");
    check(first.acquire(token1, c1, 1, error), "current generation acquires");
    store.fail_publish = true;
    check(!first.commit(first.snapshot(), error), "interrupted metadata publication unsuccessful");
    Depot restarted(store, "/depot");
    check(!restarted.acquire(token2, c2, 1, error), "interrupted ownership has no timeout-based stealing");
    check(!restarted.adopt_reconciled(token2, c2, error), "wrong recovery token cannot adopt ownership");
    check(restarted.adopt_reconciled(token1, c1, error), "only recorded owner can reconcile");
    store.fail_publish = false;
    check(restarted.commit(restarted.snapshot(), error) && restarted.release(error), "reconciled owner commits next immutable generation");
    check(store.files.count("/depot/generations/generation-0000000001.json") && store.files.count("/depot/generations/generation-0000000002.json"), "history has no pruning");
    store.offline = true;
    check(!first.read(read, error), "offline NAS is a read failure, never an empty depot");
    store.offline = false;
    store.files["/depot/generations/generation-0000000001.json"] = "corrupt";
    check(!first.read(read, error), "corrupt generation cannot become an empty valid depot");
}
void transfer() {
    for (const bool repair : {false, true}) for (const std::string failure : {"", "archive", "preflight", "restore", "inspection", "ownership", "database", "journal", "safety_version", "installed_version", "safety_corrupt", "window_closed", "game_launched"}) {
        MemoryStore storage; Depot setup(storage, "/transfer"); std::string error;
        check(setup.initialize(error) && setup.acquire(token1, c1, 0, error), "transfer fixture owner");
        auto value = metadata(); remote(value, repair ? a : b); common(value, a);
        check(setup.commit(value, error) && setup.release(error), "transfer fixture generation");
        Json snapshot; check(setup.read(snapshot, error), "transfer metadata read");
        Json observed = local(), decisions = Json::object();
        if (repair) {
            auto invalid = save(a); invalid.set("ownership_verified", false); invalid.set("database_verified", false);
            Json saves = Json::array(); saves.push(invalid); observed.set("saves", saves);
            Json decision = Json::object(); decision.set("generation", snapshot["generation"]); decision.set("source", "depot"); decision.set("repair", true);
            decision.set("local_fingerprint", a); decision.set("depot_fingerprint", a); decisions.set(key, decision);
        }
        const Json before = observed;
        const auto preview = make_plan(c1, snapshot, observed, preferences(), decisions, true);
        std::vector<std::string> calls; bool restored = false, in_window = true, idle = true;
        TransferOps ops; ops.idle = [&] { return idle; }; ops.window = [&] { return in_window; };
        ops.inspect = [&](Json& out, std::string&) { calls.push_back("inspect"); out = observed; return !(failure == "inspection" && restored); };
        ops.archive = [&](const Json&, const std::string& role, const std::string&, Json& out, std::string&) {
            calls.push_back(role); out = archive(a);
            if (failure == "safety_version") out.set("fingerprint_version", 1.5);
            if (failure == "window_closed") in_window = false;
            if (failure == "game_launched") { idle = false; observed.set("game_state", "running"); }
            return failure != "archive";
        };
        ops.verify_archive = [&](const Json& ref, std::string&) { calls.push_back("verify_archive"); return !(failure == "safety_corrupt" && ref["console_id"].as_string() == c1); };
        ops.publish_archive = [](const Json& input, const std::string&, Json& out, std::string&) { out = input; return true; };
        ops.preflight = [&](const Json&, const Json&, std::string&) { calls.push_back("preflight"); return failure != "preflight"; };
        ops.restore = [&](const Json&, const Json&, const Json&, const std::string&, std::string&) {
            calls.push_back("restore"); restored = true; observed = local(repair ? a : b);
            if (failure == "ownership" || failure == "database") {
                auto invalid = save(repair ? a : b); invalid.set(failure == "ownership" ? "ownership_verified" : "database_verified", false);
                Json saves = Json::array(); saves.push(invalid); observed.set("saves", saves);
            }
            if (failure == "installed_version") {
                auto invalid = save(repair ? a : b); invalid.set("fingerprint_version", 1.5);
                Json saves = Json::array(); saves.push(invalid); observed.set("saves", saves);
            }
            return failure != "restore";
        };
        ops.recover_verification_failure = [&](const Json&, const std::string&, std::string&) { calls.push_back("recover"); observed = before; return true; };
        ops.journal = [&](const Json&, std::string&) { calls.push_back("journal"); return failure != "journal"; };
        Depot transfer(storage, "/transfer"); Json result;
        const bool ok = execute_row(transfer, c1, token2, preview, key, preferences(), decisions, ops, result, error);
        check(ok == failure.empty(), "every transfer failure prevents success and baseline advancement");
        Json final; check(setup.read(final, error), "read final transfer state");
        if (ok) {
            check(final["baselines"][c1][key]["fingerprint"].as_string() == (repair ? a : b), "baseline advances after all verification");
            check(final["history"][0]["receiving_safety"]["fingerprint"].as_string() == a, "destination safety archive retained in history");
            const auto safety_at = std::find(calls.begin(), calls.end(), "receiving-safety"), preflight_at = std::find(calls.begin(), calls.end(), "preflight"), restore_at = std::find(calls.begin(), calls.end(), "restore");
            check(safety_at < preflight_at && preflight_at < restore_at, "receiving backup and preflight precede every live restore and repair");
        } else check(final["generation"].as_int() == snapshot["generation"].as_int(), "failed transfer does not commit generation");
        if (failure == "ownership" || failure == "database" || failure == "installed_version") check(std::find(calls.begin(), calls.end(), "recover") != calls.end(), "failed final ownership, database or fingerprint verification requests recovery");
        else if (failure != "" && failure != "restore" && failure != "inspection") check(!restored, "failed prerequisite performs no live restore");
    }
}
}  // namespace
int main(int argc, char** argv) {
    check(argc == 2, "native flow fixture root required"); pbc::fs::set_host_root(argv[1]); check(pbc::fs::mkdirs(pbc::fs::host("/")), "native flow fixture root");
    planning(); fingerprint_versions(); ownership_repair_planning(); semantic_content(); depot_metadata_validation(); schema_versions(); coordination(); transfer(); controller_flow(); std::cout << "native SMB sync regression tests passed\n";
    return 0;
}
