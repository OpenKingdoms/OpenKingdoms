OpenKingdoms VERSION_HERE, an engine for Total Annihilation: Kingdoms.

Play in a browser at [openkingdoms.net](https://openkingdoms.net), or download below and play on the desktop.

This release settles campaign missions the way the original does, and
lets models made by players reach everyone who plays in 3D. All players
need 0.8.2: browser players just reload the page.

## Campaign

- A mission is won once the enemy has nothing left on the map, and lost
  once you have no finished unit left to command. A unit inside a
  transport, a wall or a unit still following its mission's orders no
  longer holds off a defeat. (#597)

## Models and the 3D view

- Models made by players can now ship with the game, so everyone who
  plays in 3D sees them. Your own models in a `models3d` folder still
  come first. (#598)
- The Asset Atlas shows each model's size in pixels and map cells, and
  Compare your model stands your own .glb beside the original at the
  same scale and works out the scale to export it at. (#598)

## The leaderboard

- The leaderboard explains itself in plainer words. (#596)

## Multiplayer compatibility

Everyone in a room must be on the same version. A room hosted on another
version is greyed in the list and says to reload or update. After an
update, refresh the page before you host or join, and have everyone else
in the room do the same. Desktop builds older than this one cannot join
games hosted with it, and the other way round. Replays play only on the
version that recorded them.
