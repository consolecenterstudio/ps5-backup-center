# Verified save restore (experimental)

This internal restore path is preparation for native NAS sync. It is opt-in,
not enabled by the existing restore API, and has not been tested on hardware.
It does not make a filesystem-wide atomic transaction or guarantee that a
console will not crash. Host mount stubs cannot validate encrypted ownership.

The receiving console must have an explicit incoming-sync window and a known
idle game state. Every source image is selected by source user and platform,
hashed, inspected, and prepared privately before a live write. A multi-profile
archive cannot silently select its first profile. A PS4 source also needs its
matching sealed key. Unknown ownership and incomplete reconstruction fail.

Legacy activated-account restores also require strict ownership preparation
before installation, the selected destination account at preflight and final
mount, and successful database registration. Confirmed-zero ownership remains
exclusive to the validated internal workflow.

Preparation snapshots receiving images, keys, metadata and the SQLite database.
Each file replacement has a durable intent and completion record, verified
before/after copies, and an adjacent temporary file. Affected database rows use
a compare-and-replace transaction; unrelated title rows are not replaced.
Conflicting inserts abort even when a table declares a replace/ignore default.
Finite SQLite REAL values are journaled as exact IEEE-754 bits, including
subnormals; decimal formatting is not verification. Existing integer/text/blob
records are unchanged. Older decimal REAL journals remain readable but require
reviewed recovery because their original bits cannot be proven from rounded
values alone. Nonfinite or malformed values fail closed.
Inspection, backups, imports and recovery share an operation lock across their
complete sequences, in addition to the core's individual mount-call lock.

Check-only runs the same private ownership reconstruction, database preparation,
content and complete-slot checks before reporting success. It rechecks the idle
window and receiving state, removes its disposable prepared work, and never
installs a live file. Savedata triggers and incoming/outgoing foreign keys need
reviewed platform support and are rejected during both preflight and row commit,
including schemas that spell the table name with different letter case.

Interrupted live restores are not requeued by the generic worker. Journals are
reconciled separately. Recovery requires an idle sync window and recorded
before/after content with no unexpected receiving changes. It is attempted at
most once. File modes and owners participate in receiving-change checks; new
targets record their installed owner before rename. Older journals still load,
but uncertain legacy metadata never authorizes an automatic replacement. A
failed or interrupted recovery durably pauses incoming restores
on the entire console. Safety material, both versions and recovery journals
are retained. Backup work can continue.

The native controller must supply verified NAS safety copies, explicit
window authority, profile mappings, reviewed plan revisions and platform
validation capabilities. Existing title-only clients cannot opt into these
capabilities. Receiving-only slots block this path unless a reviewed choice or
an individually validated profile/title permission authorizes complete-set
replacement. Displaced slots stay recoverable and both archives are retained.

Before rollout, official prerelease trials on fresh profiles must validate
mount/unmount behavior, permissions, PS4 ownership parameters and sealed keys,
PS5 ownership metadata, database registration, power-loss recovery and actual
game acceptance. Existing profiles require an official stable release.
