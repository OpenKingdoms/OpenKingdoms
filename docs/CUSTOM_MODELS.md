# Custom models for the 3D view

The 3D view draws the shipped 3DO models. Put a glTF 2.0 binary in
`models3d` named after a unit's object name and it draws that instead.
Nothing else changes: the classic view keeps the shipped model, and so
does every player without the file, unless a player's model for it
ships with the game (see Models that ship with the game).

## Where the file goes

Make a `models3d` folder inside your Total Annihilation Kingdoms
folder, beside the .hpi archives, and put the model in it named after
the unit's object name.

    Total Annihilation Kingdoms/
      data.hpi
      terrain.hpi
      models3d/
        aralode.glb

The object name is the `objectname` line in the unit's FBI. The Aramon
lodestone is `ARALODE`, so its model is `aralode.glb`. Case does not
matter. One file replaces that name wherever it is drawn, which for a
few names means units, map features and projectiles alike.

These are the lodestones:

    aralode.glb   Aramon Lodestone, two by two
    tarlode.glb   Taros Lodestone, two by two
    verlode.glb   Veruna Lodestone, two by two
    zonlode.glb   Zhon Lodestone, two by two
    aramana.glb   Aramon Divine Lodestone, three by three

## Standing stones and other flat scenery

The stones around a mana site, and most trees, rocks and ruins, are
not models in the original. They are flat pictures, and in the 3D view
a picture can only lie on the ground. Each one is a feature with a
sequence name in the `features` data, `VerHenge01` for the first
Veruna standing stone, and a model named after that sequence stands
where the picture would have lain:

    models3d/
      verhenge01.glb

The sequence names for the standing stones are `AraHenge01` to
`AraHenge11`, `TarHenge01` to `TarHenge14`, `VerHenge01` to
`VerHenge11` with `01b` and `05b`, and `ZonHenge01` to `ZonHenge11`.
Each feature has a footprint in build squares of sixteen pixels and a
height in pixels in its definition, and a model should be built to
those rather than to the picture, which the camera foreshortens. The
classic view keeps drawing the picture.

A game built from source with a data directory reads `models3d` from
there too, which is where a developer's loose files live.

If the file is missing, or will not read, or asks for more than a model
can hold, the shipped model is drawn and a line on standard error says
why. A bad model can lose you the new art. It cannot take the game down.

## In a browser

The same folder works. Pick your game folder on the page and anything
in its `models3d` comes along with the archives, so you play with your
models the way you would on the desktop.

A model can also be added on its own at any time, running or not:
drag the .glb onto the page, or use Add 3D models on the screen that
asks for your game files. If you asked the page to remember your game
files, models are remembered with them.

The 3D view asks for a model the first time it draws a unit and again
after a world changes, so a model added during a battle is drawn from
the next battle.

## What the file should hold

One `.glb` with the textures embedded. Blender exports this natively
through File, Export, glTF 2.0, with Format set to glTF Binary.

Pieces stay separate named objects rather than being joined. The names
are how piece animation will address them once that lands, and they
come through into the model the engine holds.

Triangles only. Turn on Triangulate on export, or the exporter's
n-gons are dropped.

The origin sits at the centre of the base, on the ground plane, since
the engine plants a model at the terrain height under it.

Textures are PNG or JPEG, embedded. A power of two size in both
dimensions gets mipmaps and stays smooth at a distance. Any other size
draws, but without them, so it shimmers when the camera is far off.
1024 or 2048 square is a good place to sit.

## Scale

One glTF unit is one world pixel here, and a map cell is 16 pixels.
Stars of Darien reads one unit as one cell, so the same model is 16
times smaller in its file there. A model made for Stars of Darien is
drawn the right size here with a `tak_scale` of 16, and a model made
for here goes to Stars of Darien scaled by one sixteenth, 0.0625.

`tak_scale` is a custom property on any object, set in Blender's
Object Properties panel and exported with Custom Properties ticked
under Include. The factor is applied on load, so a model built five
units across with a `tak_scale` of 13 arrives 65 pixels across. A file
that carries it in its root `extras` instead is read the same way.

One file can serve both games. Build it at Stars of Darien's scale,
one unit a cell, and give it a `tak_scale` of 16. Stars of Darien does
not read `tak_scale`, and here it turns the cells into pixels.

## Matching the original's size

The scale a model needs is a length of the original divided by the same
length of the model.

1. Find the original's size. The Asset Atlas at
   https://openkingdoms.net/atlas.html reads your own game files and
   shows any model's size in pixels and cells, its footprint, and how
   much of the screen the classic camera covers with it. Search for the
   object name, such as aralode.
2. Measure your model in Blender. Select it, press N, and read
   Dimensions under Item. X is across, Y is depth and Z is height.
   Dimensions is one object's, so measure a model of several parts as
   a whole, or let the Atlas do it in step 4.
3. Divide. The width is the length to match, since every view draws it
   the same. Take the width the Atlas gives as drawn, which leaves out
   the clear edges of the original's pictures, rather than the size of
   its model. The Aramon lodestone is drawn 50.5 pixels across, so a
   model 2.75 units across needs 50.5 / 2.75 = 18.4. That number is the
   `tak_scale` for here. Divided by 16 it is the scale for Stars of
   Darien, 1.15, which you set on the object in Blender and apply with
   Ctrl+A, Scale.
4. Check it. Open the original in the Atlas and drop your .glb on the
   page. It stands beside the original at the same scale, from any side
   or from the game's own camera, and the Atlas works out both scales
   for you. Nothing is uploaded. Then put the file in `models3d` and
   look at it in the 3D view.

The classic camera looks north and down and draws a point half its
height up the screen. A lodestone in the original is a painted card
leaning back to face that camera, which is why its model is only 29
pixels tall. That is the card's height, not the stone's, so match the
width and judge the height in the game's camera, where the Atlas draws
yours and the original as the game would. Stars of Darien's own
lodestones stand about 4 cells, 64 pixels, for Aramon and 6 cells, 96
pixels, for Taros.

These are the lodestones, measured from the shipped models through the
engine's own reader. Size is the model's box across, deep and tall.
Drawn is how much of the screen the classic camera covers with it,
across and up, leaving out the clear parts of its pictures. A cell is
16 pixels.

| Object | Lodestone | Footprint | Size | Drawn |
| --- | --- | --- | --- | --- |
| `ARALODE` | Aramon | 2 × 2 cells, 32 × 32 px | 53.8 × 48.4 × 29.0 px, 3.37 × 3.03 × 1.81 cells | 50.5 × 58.4 px, 3.16 × 3.65 cells |
| `TARLODE` | Taros | 2 × 2 cells, 32 × 32 px | 62.0 × 67.6 × 141.5 px, 3.88 × 4.23 × 8.85 cells | 62.0 × 87.7 px, 3.88 × 5.48 cells |
| `VERLODE` | Veruna | 2 × 2 cells, 32 × 32 px | 62.0 × 68.4 × 140.9 px, 3.88 × 4.27 × 8.81 cells | 51.4 × 106.4 px, 3.21 × 6.65 cells |
| `ZONLODE` | Zhon | 2 × 2 cells, 32 × 32 px | 69.9 × 49.1 × 45.5 px, 4.37 × 3.07 × 2.84 cells | 67.7 × 60.6 px, 4.23 × 3.79 cells |
| `ARAMANA` | Aramon Divine | 3 × 3 cells, 48 × 48 px | 62.0 × 68.0 × 140.9 px, 3.88 × 4.25 × 8.81 cells | 57.6 × 110.7 px, 3.60 × 6.92 cells |

The Zhon lodestone's size takes in the skulls lying round its foot.

## What a material may say

The shader reads the material as Blender's Principled BSDF writes it.

Base colour, as a factor, a texture, or both multiplied together.

A normal map, with its strength. A tangent is made for every vertex
from the way the picture lies across the surface when the file brings
none, which is what Blender exports.

Metallic and roughness, as factors and as the packed texture with
roughness in green and metal in blue. A rough surface takes a broad
soft highlight, a smooth one a tight bright one, and metal colours the
highlight with the base colour.

Emission, as a colour or a texture, added on top of the lighting. A
crystal that should glow gets its light this way. A material whose name
has `glow` or `pulse` in it breathes, its emission rising and falling
over about two seconds, which is the living light in a lodestone.

Light glances off a smooth surface at its edges, so glass and polished
metal at low roughness catch the sky along their silhouette. Rough stone
does not.

Blend mode. Opaque draws as it is. Alpha Clip drops fragments fainter
than the clip threshold. Alpha Blend draws the part over what is behind
it, after the solid parts of the model, so a glass crystal shows what
it stands on.

Backface culling. A material with it off draws both faces.

Each material's pictures are laid by one UV map. If the material's
pictures name the second map, that is the one used for all of them; a
picture laid by a different map from the rest of its material is left
out and said so in the log.

A material named `teamcolor` takes the owning player's colour instead
of its own. Use it for the parts that should say whose lodestone this
is.

A model's pictures are decoded and sent to the card once, then shared
by every team colour of it. A model with nine 2048 square textures
costs that once, not once for each player who builds one.

## What a model may not exceed

A model holds at most 128 pieces, 65535 vertices, 32 distinct
materials and 32 pictures. A few thousand triangles is nothing to the
renderer. A model past any of those limits is refused and the shipped
one is drawn.

## Pieces that move

The unit's own script animates a custom model, the same script that
rows the oars and swings the legs in the original. It addresses pieces
by name. An object in the model named like a piece of the shipped model
takes that piece's turns, moves, hides and shows; an object with a name
of its own stands still. The lodestone's glow is not scripted: its
plain card's texture has 10 pictures that play by the game clock, and
the logo card behind it carries the team colour.

A texture of one picture per player colour is taken as team colour
only when its GAF's name contains `logo`. In a GAF named otherwise its
10 pictures play in turn as an animation.

For this to look right the object's origin sits where the shipped
piece's pivot sits, an oar's at its oarlock, and the object rests in
the same orientation, since the script sets absolute angles. The
shipped piece tree, with each piece's offset from its parent, can be
read from the 3DO; ask for a listing of any unit. A model may have
more objects than the script knows, and they simply stay put.

## Models that ship with the game

A model a player makes can ship with OpenKingdoms, so that everyone
playing in 3D sees it, in the browser and on the desktop, without
adding a file. These models are in the `models3d` folder at the top of
the source tree, named as in a game folder. The site loads them with
the page, and the desktop packages carry them in a `models3d` folder
beside the game. A build from source finds them once that folder is
copied beside the binary. A player's own `models3d` always wins.

To send one in, open a pull request that adds the .glb to `models3d`
and a row for it to the table below, or send the file to a maintainer,
who does the same. A check on every pull request reads each shipped
model the way the engine does, and `node scripts/check-models.js` runs
it on your own copy. It fails a model the engine would refuse, one past
100,000 triangles or with a picture larger than 4096 pixels on a side,
one bigger than 150 cells or smaller than one cell, which is where a
model made a unit a cell lands without its `tak_scale`, one that floats or
reaches deeper into the ground than a quarter of its height, one with a
name the engine would not ask for, and one the table does not credit.

A model sent in is shared under the project's licence, the GNU General
Public License version 3 or later, with the additional permission in
LICENSE.unity-exception. Send only your own work, or work you have the
right to share such as a CC0 picture, and say where each picture came
from. The licence covers the form a model is worked on in, so link the
working file, such as the .blend, in the Source column. Nothing may come
from the original game. Look at it as much as you like for size and
shape, and make your own.

| Model | Replaces | By | Licence | Source |
| --- | --- | --- | --- | --- |

## Axes

glTF is right handed with Y up. The engine's model frame is not, so
the reader turns one axis around and winds every triangle the other
way to match. An artist has nothing to do about this. It is written
down here because it is the first thing to suspect if a model ever
arrives inside out.
