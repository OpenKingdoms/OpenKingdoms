OpenKingdoms VERSION_HERE, an engine for Total Annihilation: Kingdoms.

Play in a browser at [openkingdoms.net](https://openkingdoms.net), or download below and play on the desktop.

This release makes your saves and settings portable and tidies the
Enhancements menu that came with 0.8.0. Battles play exactly as in
0.8.0, so the two share rooms and replays. Browser players just reload
the page.

## Your saves and settings

- Put a file named `portable.ini` beside the game and it keeps your
  saves, settings, key binds, replays and campaign progress with it.
  Its line `data=<folder>` picks another folder, relative to the game or
  a full path, and an empty file means the game's own folder. Copy the
  whole folder to another PC and carry on where you left off. (#591)
- `--data-dir <folder>` does the same for one run. (#591)
- The Interface page in Options shows the folder in use. If a folder
  cannot be written, the game says so and uses the usual one, so nothing
  is lost. (#591)
- In the browser, the Interface page can export your whole profile to
  one file and import it in another browser or on another PC. An import
  says what it will replace before it does, and saves are only ever
  added. (#591)

## The Enhancements menu

- Each enhancement's description shows in full under the list, and no
  text runs past the edge of its box or its help line. (#593)

## Multiplayer compatibility

0.8.1 and 0.8.0 play together, since a battle runs the same on both.
A room hosted on another version is greyed in the list and says to
reload or update. Replays recorded on 0.8.0 play on 0.8.1.
