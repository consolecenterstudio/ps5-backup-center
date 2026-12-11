#include "native_sync/model.hpp"
#include "native_sync/depot.hpp"
#include "native_sync/transfer.hpp"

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
    platforms.set("PS5", parse(R"({"ownership":true,"database":true,"gameplay":true})")); validated.set(person, platforms); value.set("validated", validated); return value;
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
}

void bound_decisions() {
    auto depot = metadata(); remote(depot, a);
    Json decision = Json::object(), decisions = Json::object(); decision.set("source", "depot"); decisions.set(key, decision);
    check(row(depot, local(b), true, decisions)["blocker"].as_string() == "initial_difference_review", "a bare source preference cannot authorize an initial transfer");
    decision.set("generation", 0); decision.set("local_fingerprint", b); decision.set("depot_fingerprint", a);
    for (const char* source : {"local", "depot"}) {
        decision.set("source", source); decisions.set(key, decision);
        check(row(depot, local(b), true, decisions)["action"].as_string() == (std::string(source) == "local" ? "publish" : "pull"), "initial source choice binds current generation and both fingerprints");
        common(depot, c);
        check(row(depot, local(b), true, decisions)["action"].as_string() == (std::string(source) == "local" ? "publish" : "pull"), "current reviewed source resolves dual changes");
        depot.set("baselines", Json::object());
        for (const char* field : {"generation", "local_fingerprint", "depot_fingerprint"}) {
            auto stale = decision;
            if (std::string(field) == "generation") stale.set(field, 1);
            else stale.set(field, c);
            auto previous = Json::object(); previous.set(key, stale);
            check(row(depot, local(b), true, previous)["blocker"].as_string() == "initial_difference_review", "stale initial decisions cannot select a source");
            common(depot, c);
            check(row(depot, local(b), true, previous)["blocker"].as_string() == "both_changed", "stale dual-change decisions cannot select a source");
            depot.set("baselines", Json::object());
        }
    }
    common(depot, b);
    auto observed = local(b), extra = save(b); extra.set("slots", parse(R"(["slot","extra"])"));
    Json saves = Json::array(); saves.push(extra); observed.set("saves", saves);
    decision.set("source", "depot"); decision.set("reviewed_replacement", true); decisions.set(key, decision);
    check(row(depot, observed, true, decisions)["action"].as_string() == "pull", "reviewed replacement binds the same source decision");
    depot.set("generation", 1);
    check(row(depot, observed, true, decisions)["blocker"].as_string() == "extra_slots_review", "stale replacement consent cannot authorize slot removal during an otherwise eligible pull");
    auto invalid = save(b); invalid.set("ownership_verified", false); saves = Json::array(); saves.push(invalid); observed = local(b); observed.set("saves", saves);
    check(row(metadata(), observed)["blocker"].as_string() == "source_ownership_or_database_unverified", "unverified source cannot advance a baseline by publishing");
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
    for (const bool repair : {false, true}) for (const std::string failure : {"", "archive", "preflight", "restore", "inspection", "ownership", "database", "journal", "bad_source_user", "bad_source_console", "source_version", "safety_version", "installed_version", "safety_corrupt", "window_closed", "game_launched"}) {
        MemoryStore storage; Depot setup(storage, "/transfer"); std::string error;
        check(setup.initialize(error) && setup.acquire(token1, c1, 0, error), "transfer fixture owner");
        auto value = metadata(); remote(value, repair ? a : b); common(value, a);
        if (failure == "bad_source_user" || failure == "bad_source_console") {
            auto saves = value["saves"], incoming = saves[key], ref = incoming["archive"];
            ref.set(failure == "bad_source_user" ? "source_user_id" : "console_id", failure == "bad_source_user" ? "00000009" : "wrong-console-01");
            incoming.set("archive", ref); saves.set(key, incoming); value.set("saves", saves);
        }
        if (failure == "source_version") {
            auto saves = value["saves"], incoming = saves[key], ref = incoming["archive"];
            ref.set("fingerprint_version", 1.5); incoming.set("archive", ref); saves.set(key, incoming); value.set("saves", saves);
        }
        check(setup.commit(value, error) && setup.release(error), "transfer fixture generation");
        Json snapshot; check(setup.read(snapshot, error), "transfer metadata read");
        Json observed = local(), decisions = Json::object();
        if (repair) {
            auto invalid = save(a); invalid.set("ownership_verified", false); invalid.set("database_verified", false);
            Json saves = Json::array(); saves.push(invalid); observed.set("saves", saves);
            Json decision = Json::object(); decision.set("generation", snapshot["generation"]); decision.set("source", "depot"); decision.set("repair", true);
            decision.set("local_fingerprint", a); decision.set("depot_fingerprint", a); decisions.set(key, decision);
        }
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
        if (failure != "" && failure != "restore" && failure != "inspection" && failure != "ownership" && failure != "database" && failure != "installed_version") check(!restored, "failed prerequisite performs no live restore");
    }
}
}  // namespace
int main() { planning(); fingerprint_versions(); ownership_repair_planning(); bound_decisions(); schema_versions(); coordination(); transfer(); std::cout << "native SMB sync regression tests passed\n"; }
