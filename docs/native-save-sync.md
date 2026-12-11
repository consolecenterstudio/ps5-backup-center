# Native save sync (experimental, disabled by default)

This workflow uses an authenticated SMB depot so each console can publish and
receive while the other is offline. It is separate from legacy timestamp-based
active-save sync. It has host coverage, but has not passed official-release
hardware trials. It must not be deployed to existing profiles before those
trials, representative gameplay checks and an official stable release.

## Before playing

After startup scanning, the TV reminds you to open Backup Center or the paired
web page and select **Sync before playing**. Acknowledge that the other PS5 may
have unpublished changes, review the profile/title rows, select eligible saves
and apply the reviewed plan. Wait for completion before launching a game.

Incoming writes require the window's ID and a current reviewed plan revision.
A visible client sends heartbeats. Closing the flow, losing heartbeats for 15
seconds, starting a game, reaching the 15-minute deadline, or restarting the
engine revokes write eligibility. A heartbeat cannot reopen an expired window.
Background checks only queue pulls, even while a window exists. The window
cannot prevent a home-screen launch; every write also needs a known idle probe.
An independent observer keeps checking game state while inspection, SMB or
restore callbacks block the worker. A detected session, unknown state or stale
observer revokes the old window. Work then waits for another 60 seconds of
confirmed idle time; incoming work also needs a newly entered window. This
polling does not provide a game-launch interlock.

**Sync ready** means the checked NAS state has no unresolved rows. It never
means an offline console has no unpublished session. Network failures show an
offline warning and pending work. Local play remains possible after accepting
that warning. No code attempts to block game launches.

## Background work

- Wait for completed scanning and 60 seconds of confirmed idle time after
  startup, game close or an uncertain game probe.
- Archive changed followed saves privately, then publish eligible changes.
  An incoming recovery pause still allows safe backup/publishing work.
- Check pending work every five minutes while idle. Network retries wait
  30, 60, 120, then at most 300 seconds.
  Inspection alone does not reset retries; the entire archive/publish cycle
  must finish successfully.
- Persist pending work and catch up after shutdown. Timers use a monotonic
  clock and restart without reusing a previous boot's timers or sync window.
- Notify on readiness, completed archives/uploads, conflicts and failures.
  Unchanged checks stay silent. The TV and web retain status and blockers.

Setup requires an existing authenticated SMB destination with a private archive
folder. Its shared `native-save-sync` sibling remains separate. Enabling the
workflow sets participating archive plans to unlimited retention and disables
legacy automatic active-save sync. The controller loads before the task worker,
so old queued retention requests cannot prune protected history on restart.
All completed archives, receiving safety copies and old depot generations are
retained indefinitely.
Once a native destination has been selected, the legacy timestamp-based active
save scheduler and its legacy save-transfer endpoints remain blocked, even while
native publishing is paused. Setup reserves that boundary before its asynchronous
configuration completes. Existing legacy work must finish before setup succeeds;
use the reviewed native **Sync before playing** flow for later save handoff.
If native state cannot be loaded or saved at startup, native operations stay
blocked and automatic retention pauses for every destination, since the
controller cannot establish which history it owns. Ordinary backups can still
finish. Status reports `native_sync_startup_failed` and `retention_paused`, and
the TV shows a failure notification. Preserve the rejected state and history
for reviewed repair; fixing the file does not clear the current instance's
startup failure. Restart the engine after repair to attempt loading it again.

Generation floors belong to their physical SMB endpoint and shared depot root,
independently of the private archive folder. Cached private archives, reviewed
source decisions and per-save settings belong to their destination/root scope.
Switching destinations invalidates the preview and window. Returning to a
previous destination restores its own state, including rollback detection;
password changes do not create a new destination identity.
Every successfully read generation advances the durable floor, including reads
during rejected lock acquisition, failed publication and restart reconciliation.
Every native storage callback opens one validated destination snapshot. An
endpoint, folder or authentication removal during work revokes incoming
authority rather than redirecting a later lookup by remote ID.

TV and web settings can pause/resume work, change automatic publishing, follow
individual saves, and permit validated slot replacement for an individual
profile/title. Pausing revokes the incoming window and cancels queued setup;
an in-flight setup cannot silently re-enable sync. Resuming an interrupted
transaction permits reconciliation, without opening another incoming window.

## Profiles, source review and platform validation

Confirm each logical profile's two explicit console/user endpoints. Unique
nonzero account-ID matches are proposals; local profiles always require a
confirmed pairing. Names and zero IDs are not identity evidence. Unmapped or
uncertain rows remain visible and blocked.

Different initial copies and dual changes require a per-title source choice.
The choice binds the depot generation and both content fingerprints. The TV
confirmation captures the same revision shown in its preview; refreshing behind
the confirmation cannot authorize a newer plan. A stale selection fails closed.
Extra receiving slots require reviewed replacement, or a separately validated
profile/title permission. Both versions remain archived.
Multi-row selections carry their reviewed choices across their own serialized
commits only; another writer or changed row still invalidates the selection.
Missing, duplicate or unrelated database slot registrations never count as a
healthy identical save; the preview requires reviewed repair.

Ownership/database/gameplay evidence is not a preference. The controller reads
`native-sync/validation-reports.json` produced by reviewed official-release
trials. It binds the console ID, raw user, account-read status/ID, platform,
engine version, installed official-engine SHA-256 and release channel. Existing
profiles require `stable`; an official prerelease may trial a fresh profile.
PS4 and PS5 evidence is separate. Missing evidence blocks incoming work while
eligible private backups continue. A missing destination PS4 ownership template
reports `destination_game_setup_required`; launch that game once and create a
save before reviewing its transfer again.

Protocol, validation-report, fingerprint and restore-journal versions must match
an explicitly supported numeric version exactly. A fractional or unknown version
does not inherit support from its integer part. Unsupported inspection-cache
versions require fresh inspection rather than reusing cached evidence.

## Restore and recovery

Before downloading, validate the archive's manifest-bound size and reserve
console workspace. Before installing, verify the source archive and a complete
receiving safety archive, run non-installing preflight and revalidate the plan.
Images, sealed keys, metadata and affected database rows use the prepared
restore journal. Final ownership, database and semantic-content checks must
pass before advancing a common baseline.

Interrupted ownership is reconciled before new mutations; uncertain writes
are never blindly replayed. Recovery requires another idle sync window if the
original window ended, verifies no subsequent local changes, and attempts the
receiving snapshot once. A failed/interrupted attempt pauses incoming restores
on the entire console. Recovery uses the retained, verified local receiving
snapshot; matching private NAS material remains available for reviewed recovery.
This is a recovery protocol, not a filesystem-wide atomic transaction or a
guarantee against console crashes.

## Separate API

All routes require ordinary paired API access. Legacy title-only requests
cannot invoke native multi-profile operations.

| Route under `/api/v2/sync/native/` | Methods | Purpose |
| --- | --- | --- |
| `profiles` | GET, POST | Inventories, proposals, confirmed explicit endpoint pairs |
| `plan` | GET | Fingerprints, generation, revision, planned operations and blockers; `refresh=1` queues a check |
| `window` | POST | `enter`, `heartbeat`, `close`; entering requires `acknowledge_offline_uncertainty` |
| `start` | POST | Selected `keys`, reviewed `revision` and `generation`, and incoming `window_id` |
| `prefs` | GET, POST | Existing SMB destination, followed saves, publishing, reviewed choices and validated title permissions |
| `status` | GET | Persistent pending work, transactions, recovery state, readiness and last NAS check |

Configuration commands are queued and return `accepted`; inspect persistent
status for completion (`last_command_result` and `last_command_error`). Accepted
commands remain durable and visible while an earlier transaction reconciles.
`prefs_revision` binds a settings snapshot to its update. Both interfaces refresh
preferences on command completion even if the content plan is unchanged, and
reject stale settings confirmations rather than replacing newer decisions.
The TV waits for settings to load before offering choices that modify them;
confirmation never substitutes settings received after the dialog opened.
Non-live configuration commands resume after restart; an interrupted live
selection is cancelled and requires another reviewed plan and window.
Window IDs do not survive a restart. Readiness is false
when its window expires, including while the worker is busy.

## Verification limits

`sh engine/tests/run-host-tests.sh` exercises production profile selection,
planning, coordination, archive integrity, scheduling, controller transfers,
restore journals and TV confirmation handling. Lifecycle regressions include
blocked-worker game sessions, reconciliation timing, queued settings, stalled
game probes, destination switching and durable rollback protection. Set
`SANITIZE=1` for ASan/UBSan.
The runner builds the bundled SQLite with production defines and includes
actual target-core cleanup paths behind SDK mocks, production queue/legacy
restore safety, database binary64/conflict policies and native inspection.
Direct report-loader and startup/queue fixtures exercise version refusal,
failed-start retention protection and old queued retention settings. Their
backup backend and retention deletion are spies, not hardware or deletion trials.
`run-smb-integration.sh` tests production SMB coordination in an isolated
generated-data folder. It requires the fixture's isolation marker, container,
loopback address and synthetic share before compiling or connecting.
CI runs this against an authenticated Samba server with mandatory signing,
normally and with ASan/UBSan. The server and generated archives live inside a
disposable container with no external network or host share mounted. To repeat:

```sh
docker build -t pbc-smb-fixture -f engine/tests/smb-fixture/Dockerfile .
docker run --rm --init --network none pbc-smb-fixture
```

With Node 22+ and Chrome installed, run `node engine/tests/native_web_test.mjs`
for desktop/mobile fixtures against the production web flow and confirmation
helper. `PBC_CHROME` selects the executable; `PBC_CHROME_DEBUG_PORT` may reuse an
isolated debug browser through a separate test tab. Set `PBC_UI_SCREENSHOTS` to
an output directory for screenshots. CI uploads these generated-data fixtures.

Host mocks cannot prove firmware behavior, valid encrypted ownership, crash
recovery on hardware or in-game acceptance. Official prerelease test-profile
trials, stable-release existing-profile trials, individual initial choices,
PS4 setup exceptions and representative gameplay checks remain rollout gates.
