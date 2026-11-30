OpenKingdoms VERSION_HERE, an engine for Total Annihilation: Kingdoms.

Play in a browser at [openkingdoms.net](https://openkingdoms.net), or download below and play on the desktop.

This release is mostly combat parity from Danvern. Flames, guided shots, target leading,
weapon switches and unit limits now work as they do in the original, and
the main menu doors sit where the original draws them. The computer also crosses water far more often to reach a player on an island. All
players need 0.7.1: browser players just reload the page.

## Combat

- A flame's harm flies out to its target as a front at the weapon's
  speed. A unit that steps into the line takes it, a target that steps
  off is missed, and the front stops when the unit firing it dies. (#558)
- A guided shot such as the Tracking Arrow or a dragon's fire ball turns
  after its target at its weapon's own turn rate. (#560)
- Every shot with a flight leads a moving target, unless its weapon
  says not to. (#568)
- Switching to a different weapon starts that weapon's reload, so an
  attack ordered at once waits it out. (#559)
- A unit type's limit in its file caps how many one player may own, so a
  player can no longer field several dragons or gods, and a campaign
  mission's unit limit applies in that mission. (#557)

## The computer

- A computer cut off by water now lands in nearly nine of ten island
  games. Zhon raises its Beast Lord for a Roc and crosses at about nine
  minutes, every kingdom raises a transport on Cairbray Coast Landing,
  and yards and boats go up on shores clear of enemy arms. (#570)

## Power codes

- A unit's name typed as a power code makes that unit, and +AI and
  +Control work as in the original's developer mode. Online they need
  the room's power codes, and +AI is refused in a match. (#569)

## Menus and the desktop

- The main menu doors rest on the same picture their clips open from,
  so a door no longer shifts when the pointer reaches it, and the
  dragon on the K blends into the page. (#555)
- A Windows Release build links the release FFmpeg. (#556)

## Multiplayer compatibility

Everyone in a room must be on the same version. A room hosted on another
version is greyed in the list and says to reload or update. After an
update, refresh the page before you host or join, and have everyone else
in the room do the same. Desktop builds older than this one cannot join
games hosted with it, and the other way round. Replays play only on the
version that recorded them.
