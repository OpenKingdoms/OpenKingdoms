# Enhancements

OpenKingdoms plays the original game's rules by default, quirks included.
An enhancement is a named place where a game may play differently, chosen
by name or through a preset. A player opts in from the lobby. A game built
on the engine, such as Stars of Darien, opts in with one call.

The registry is `include/tak_rules.h` and `src/core/rules.c`. Nothing else
in the engine lists enhancements.

## Presets

| Preset | What it turns on |
| --- | --- |
| Classic | Nothing. The original's rules. The default for TA: Kingdoms. |
| Enhanced | Every enhancement this build has. |
| Custom | Any other set, chosen one by one. |

A preset is data. Each row of the registry lists the presets it belongs to,
and a preset's set is every row that lists it. Naming a set works the other
way: the first preset with exactly that set, or Custom.

## Scope

An enhancement that changes what the simulation computes has sim scope.
Every machine in a match has to play it the same way, so it travels with the
battle:

- in the room's options word, the high 16 bits, one bit for each id, except
  Remastered Battlefield, which keeps the bit it had as a room option
  before the registry (`TAK_ROOMOPT_REMASTERED`), so older builds, the
  relay's pages and the ledger read it as they always did
- in START_GAME, so a rejoin, a drop in and a watcher build the same world
- in a saved game's CFGB section, and so in the snapshots a match resyncs from
- in the replay header
- in the state hash, folded in only when any is on, so a battle on the
  original's rules, or on the remastered ones alone, hashes exactly as it
  did before enhancements existed

Local scope, for view, sound or interface changes on one machine, is
reserved. The first local enhancement will make `TAK_Rules_On` read its bit
from the player's own choice and never from the battle. Until then every
row is sim scope, and the protocol test fails on a local row.

## The enhancements

| Key | Name | What a player reads | Scope | Deviation |
| --- | --- | --- | --- | --- |
| `battlefield.remastered` | Remastered Battlefield | More scenery breaks, sweeping spells reach it, fire hurts and rubble blocks until swept | sim | D-036 |
| `battlefield.friends_spared` | Relaxed Friendly Fire | Instead of AoE attacks being able to hurt your or an ally's units all the time, they will only hurt allied forces when ground fired. Projectiles intercepted by allies also deal no damage to them. | sim | D-024 |
| `map.whole_area` | Whole map | The whole map is playable: units, the camera and the radar reach every edge, where the original closes a border | sim | D-062 |
| `sight.true_3d` | True 3D sight | Sight reaches the same way in every direction, and a unit shows when any part of it is in sight | sim | D-061 |

Remastered Battlefield was a room option of its own before the registry. A
save, a snapshot or a replay that recorded it that way loads with the
enhancement on. Its five rules are read where scenery, blasts, the walk grid
and the computer's sweep and fire steps live, the one exception to a single
owner path.

## Considered and left always on

These deviations were weighed as enhancements and left as they are, on in
every game, by the owner's call.

- D-021: clearing a tree or a rock pays its mana.
- D-015: the sweep clears a building you own.
- D-040: a unit at its leash still fights what it reaches.
- D-048: a ranged unit turns on a flyer hitting a friend.
- D-025: a unit lets go of a target its shots cannot reach.
- M-012: ships keep apart by their hulls.
- M-013: several builders take one building together.
- M-009: a frame is held while a helper walks to it.
- D-034: a lost skirmish plays on between the computers.
- D-022: a building can be placed turned.
- D-023: a formation move from a front end.
- D-027: a factory still being built can take a queue.
- D-037, D-041 and D-047: the minimap's left button, the Ctrl+D question and
  the larger battle chat, which would need local scope.

## In code

Code asks one question, of the battle's rules:

```c
if (TAK_Rules_On(&world->cfg, TAK_ENH_TRUE_3D_SIGHT)) ...
```

NULL reads as the original's rules. No flag is read through a global or an
`#ifdef`, and nothing else in the engine tests the bits.

## In a match

The host picks the rules and everyone plays them. Only the host can change
them in the room, and a change clears everyone's ready like any other rule.
The room list names a room's preset when it is not Classic, and the room's
Enhancements row shows it for everyone, as All for Enhanced.

Rooms hold one engine build, so every machine in a match has the same
registry. A mask with a bit this build does not have is refused, from a
room, a save, a snapshot or a replay, with a reason a player reads. A save
on enhancements is written as CFGB version 2, so an older build refuses it
rather than playing it on the original's rules. A save or replay from before
enhancements plays the original's rules.

A save or a replay keeps the rules it was made with, whatever the lobby or
the host game says. A save from before build 111 has no bit for Relaxed
Friendly Fire. Every game then spared friends from a blast aimed at an
enemy, but such a save loads with the original's friendly fire.

## A game built on the engine

A host game sets its rules once, before its first battle:

```c
int TAK_Rules_SetHost(const char *spec, int lock, char *why, size_t cap);
```

`spec` is a preset's name or a list of keys separated by commas or spaces,
in any case. "Enhanced" means every enhancement the build has, so a game
that asks for Enhanced takes in each new one as it lands. A game that wants
a fixed set names the keys.

With `lock` 0 the spec is where a fresh lobby starts, and the player may
change it. With `lock` 1 every skirmish, mission and hosted room plays it,
the lobby shows the rules read only, and a room on other rules is refused
with the reason: the room list and the join say why, the client will not
ready up for them, and a host that inherits such a room puts its own rules
on it. Watching any room is still allowed. A mission has no lobby, so it
always plays the host game's rules.

A desktop TA: Kingdoms never calls it, so it starts on Classic with the
lobby open. The lobby keeps the player's choice as a spec in the settings
file, under `Skirmish_GameOptions.Enhancements` and
`Netgame_GameOptions.Enhancements`.

The embedding API on the `unity-embed` branch is to wrap the call as
`okx_set_enhancements(spec, lock)` when that branch next takes in main. A
host uses it from then on: Stars of Darien calls it with "Enhanced" and
lock 1, which takes in Remastered Battlefield. `okx_set_remastered` stays
for an older binding and only turns that one enhancement on or off in the
host's rules, so it and an Enhanced spec can never disagree.

## Adding an enhancement

Read the rules first. A flag exists only where the original has a deliberate
or player visible quirk that a modern game would reasonably want different.

- Bug fixes, engine internals, platform work and our own small deviations
  are never flags. If the original is simply wrong, fix it for everyone.
- The computer player's own additions are not enhancements.
- Two enhancements never depend on each other. If one only makes sense with
  another, they are one.

Then:

1. Write its entry in `docs/MANUAL_DEVIATIONS.md`, what the original does
   and what the enhancement does instead, and add it to the list there.
2. Give it the next id from `TAK_ENH_ID_END` in `tak_rules.h` and move that
   on. An id is never reused. A room carries ids 0 to 15, and the 17th
   needs a field of its own on the wire.
3. Add one row to `src/core/rules.c`: key, name, one line a player reads,
   group, scope, deviation, the one file that reads it, and its presets.
   The dialog shows the line in full under its list, three lines at most
   at 640x480, and the lobby test checks that it fits.
4. Read it in one function in that file, with `TAK_Rules_On`, and pass the
   decision down as a value. No checks scattered across files.
5. Keep its simulation integer only. Add a pass of the sim probe with it on,
   pinned, so native builds and the browser are checked to agree.
6. Classic stays the tested state. The enhanced state gets a test only
   where it touches a golden area.
7. Add its row to the table above. The engine build id moves, since the
   rules a room may ask for changed.

To retire one, keep its row and its id, and take it out of every preset.
