OpenKingdoms VERSION_HERE, an engine for Total Annihilation: Kingdoms.

Play in a browser at [openkingdoms.net](https://openkingdoms.net), or download below and play on the desktop.

This release brings the original's sight and map border to the engine,
and adds an Enhancements menu. Kingdoms plays like the original by
default, quirks included, and a host can opt into named enhancements one
by one or all at once. It also carries flyer, combat and effects parity
from Danvern, and a stronger computer player. All players need 0.8.0:
browser players just reload the page.

## Enhancements

- Skirmish setup and the online room have an Enhancements row. It opens
  a dialog with three presets, Classic, Enhanced and Custom, and a box
  for each enhancement with what it does. Classic is the default and is
  the original. Online, the host chooses and everyone plays it. (#584)
- Remastered Battlefield is now an enhancement in that dialog. (#584)
- True 3D sight reaches the same distance in every direction from a
  unit's eye, without the original's camera skew. (#588)
- Whole map lets units walk and build on the whole map, without the
  original's border. (#587)
- A game built on the engine can choose its rules in one call. The
  options and how to add one are in docs/ENHANCEMENTS.md. (#584)

## Sight and the map

- Sight follows the original. A unit sees further south than north on
  high ground, and an enemy shows only when a corner of its body is in
  sight, so a large building can stand unseen next to a short-sighted
  unit. (#588)
- Every map keeps the original's border on its east and south edges.
  The camera and the radar stop there, units cannot walk or build in it,
  and the black band at full scroll is gone. Flyers can still carry past
  the edge and come back. (#586)

## Flyers, combat and effects

- A flyer hooks round onto its point with its speed, banks into the turn
  and climbs at the original's rate, faster for fast flyers. (#572, #586)
- A guided shot turns its whole line toward its target, climb included.
  (#574)
- A veteran pays less mana for each shot, as in the original. (#577)
- A swept tree or rock whites out where it stood, and sweeping takes
  longer for features that hold more energy. A self destruct always
  whites out. (#576, #578)
- Weapon flashes and build sparkles look as they do in the original.
  (#575, #579)
- A Giant Barracuda bites a Man of War, and a group of swordsmen or
  Crusaders goes round a friend already fighting instead of standing
  behind it. (#581)

## The computer

- The computer builds lodestones on every free site again, and uses a
  builder it has captured. (#585)
- When its home is safe and growing, the computer upgrades a basic
  lodestone near home to a divine lodestone. (#585)
- The computer picks its army the way the original does, so towers and
  more kinds of troops appear. (#585)

## Campaign

- Scenery, walls and mana sites keep their pictures however many
  missions a session plays, and Kirenna's Water Ball flies unseen. (#582)
- On a campaign map the computer trains from its keeps, a long order list
  runs to its end, and walls no longer have to be razed to win. (#583)

## Multiplayer compatibility

Everyone in a room must be on the same version. A room hosted on another
version is greyed in the list and says to reload or update. After an
update, refresh the page before you host or join, and have everyone else
in the room do the same. Desktop builds older than this one cannot join
games hosted with it, and the other way round. Replays play only on the
version that recorded them.
