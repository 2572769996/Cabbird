# Damage Replay: per-player and monster damage controls

Date: 2026-12-06
Status: approved by user on 2026-12-06; implementation in progress

## Goal

Extend Cabbird's existing DamageReplay plugin so the user can set separate outgoing damage execution counts for the local player and each of the two teammates. Add one monster damage execution count and independent recipient toggles for the local player and each teammate. A count of 0 suppresses a fully identified event, 1 preserves the normal single execution, and N replays the native event N times.

The UI and help text must describe this as damage-event execution/replay count. It is not a post-formula numeric multiplier: a replay repeats the game event and its associated side effects.

## Chosen approach

Use the existing AliveElementSystem.OnExecuteDamageElement(DamageElementBase) detour and DamageReplay's validated game-owned rent/copy/execute/remote-dispatch path. Do not write a calculated damage value into OutputDamageData.

The two JP dumps agree on the method identities and expose relevant source, receiver, and entity metadata. They do not contain function bodies. The alternate formula-hook design therefore lacks evidence about the correct scaling point and multiplayer authority. The two exports also differ by 0x10 in OutputDamageData value-type field offset notation, so those offsets are not safe write locations.

## Behavior

- Keep a separate count for local-player outgoing damage and each rostered teammate's outgoing damage. Existing player enable checkboxes remain independent.
- Add a monster count plus independent recipient checkboxes for self and each teammate.
- Treat Monster, KiBoBoss, and KiBoMonster as candidate hostile entity kinds. Classify from runtime-validated entity metadata; do not classify from an ID guess or label alone.
- Resolve player-originated hits by the damage source identity and monster-originated hits by the damage receiver identity. Bind teammate choices to roster/player IDs, and recheck roster generation and element lifetime before every replay.
- Distinguish an absent/legacy setting from an explicit zero. Missing per-player values inherit the prior default during migration; saved 0 stays 0.
- If profile metadata, source/target identity, entity type, or lifecycle validation is incomplete, execute the original event once. Only a fully identified, enabled event with count 0 is suppressed.
- Use remote dispatch only through the existing validated game path and only when the event's ownership/verification requirements are satisfied. Do not claim that a remote teammate's monster damage is controlled until gameplay evidence confirms the game accepts that route.

## Compatibility

Add the required entity metadata offsets and field identities to the Japan compatibility profile, and validate them through the existing runtime metadata service before enabling monster routing. Other regional profiles must keep existing player replay behavior; monster controls remain unavailable where matching metadata has not been verified.

Preserve old settings, current plugin defaults, and the Kibo hotkey change. Keep the unrelated untracked damage_replay_runtime_contract.obj out of Git.

## Validation before delivery

- Contract checks: zero versus missing setting, 0/1/N behavior, independent self/peer values, peer reorder/rejoin, and monster recipient selection.
- Profile and metadata checks: JP entity data/type offsets, symbol identity, and safe fallback when a field is absent or mismatched.
- Run the Cabbird DamageReplay target build, existing plugin i18n/profile/package checks, and git diff --check.
- Do not publish a Release until the user verifies player outgoing, monster incoming, all three recipient toggles, and zero suppression in the JP game. Remote teammate behavior must be reported from observed evidence.

## Open evidence limits

The dumps prove declarations, field metadata, and candidate RVAs, not execution bodies or server acceptance. Real gameplay testing remains necessary for zero suppression, repeated side effects, and remote recipient behavior.
