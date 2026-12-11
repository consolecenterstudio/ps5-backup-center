# Confirmed unactivated ownership (experimental)

Account lookup now reads by the raw local user ID. It preserves three states:
known nonzero account, successful zero account, and unknown/failed read. Zero
is not evidence of cross-console identity, and a read failure is not evidence
that a profile is unactivated.

Import no longer chooses an owner by the first display-name match in the
registry. Registry diagnostics associate a slot only when a unique nonzero
account ID matches a unique local user. Zero, failed and duplicate identities
remain unassociated. Import does not need to select or write a registry slot.

The internal prepared-restore path can explicitly permit a successful zero
identity. It still requires complete ownership reconstruction, exact local
user and account fields, database registration, and final verification. PS4
ownership parameters require a validated same-game/same-slot destination
template; otherwise the operation reports `destination_game_setup_required`.
PS4 sealed-key acceptance and PS5 metadata must be validated separately on
hardware. Existing clients retain the previous unactivated-restore restriction.

Identity capability responses deliberately report `hardware_validated: false`
and `incoming_eligible: false`. Knowing a zero ID or matching save content
cannot enable incoming writes. The native workflow must hold explicit
profile/platform validation evidence before using this path.

No profile is activated, no account ID is invented, and no account registry is
written. Failed feasibility or game-acceptance trials leave incoming work
blocked while private backups continue.
