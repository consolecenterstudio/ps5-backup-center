# Native SMB save depot (experimental)

The depot uses opaque logical profile IDs mapped to explicit console IDs and
raw local user IDs. Unique nonzero account IDs may propose a mapping; every
mapping needs confirmation. Names, equal local IDs and zero account IDs never
identify a person. Newly discovered or ambiguous users remain blocked.

Save keys contain logical profile, PS4/PS5 platform and exact title ID. Content
fingerprints have a semantic version; archive hashes separately protect stored
bytes. Baselines are confirmed per receiving console. Legacy timestamp journals
are not imported. Initial differences and dual changes require review; missing
established data and uncertain inspection stop the row. Timestamps and play time
do not select a winner. Incoming-only saves still need valid ownership capability.

Source and replacement choices must name the current generation and both observed
fingerprints. A previous choice cannot authorize a changed save. Equal semantic
content cannot confirm a baseline or a ready state when local ownership or
database registration fails verification. A known destination identity may use
an explicit `source: "depot", repair: true` choice with the same generation and
fingerprint bindings. Repair uses the ordinary incoming capability, idle/window,
safety-copy, preflight and verification checks. Unknown identities remain blocked.

`native_sync::TransferOps` is the platform boundary. The production transfer
sequence verifies source/private and depot archives, verifies a receiving safety
archive, runs a non-installing compatibility check, revalidates the reviewed
plan, restores, and verifies exact user ownership, database registration and
semantic content. Only then does it advance a baseline. Every step also checks
idle/window authority. Engine scheduling and matching TV/web controls are the
next integration layer; the existing title-only API cannot submit these rows.

SMB coordination uses exclusive `SMB2_FILE_CREATE`, flushed and read back before
use. One owner token serializes generation commits. An interrupted lock remains
until its recorded owner reconciles durable local state; elapsed time cannot
steal it. Reconciliation is not permission to replay a restore.

Metadata is published to unique temporary names, flushed, read back, and renamed
to a previously absent immutable generation. Vendored libsmb2 disables replacement
for this rename. A hash chain and contiguous generation numbers detect incomplete
or changed metadata; stale plan generations cannot commit. There is no shared
`.part` metadata file or unlink-before-head-publication gap. Other storage
protocols cannot opt into automatic multi-writer operation yet.

Private archive roots and the shared depot are separate. All completed archives,
safety copies, displaced data and metadata generations remain retained. Each new
generation carries its own transfer record; older records remain in their older
generations. This avoids copying an unbounded history array into every document.
Participating legacy archive plans must use unlimited retention before rollout.

Host tests cover production planning, profile isolation, transfer ordering,
stale decisions, failures and concurrent ownership. The authenticated SMB
integration test uses an isolated generated-data directory and the production
client. Neither proves PS5 encrypted ownership or gameplay acceptance. Official
test-profile trials and release gates still apply.
