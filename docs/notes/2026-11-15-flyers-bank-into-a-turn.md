# Flyers bank into a turn (2026-11-15)

## What the original does

- Seen by the owner of the KingdomsReforged fork: a flyer's model
  rolls toward the inside of its
  turn, and the roll follows the size of the turn. After the turn ends,
  short or long, the unit flies on straight while it comes back level
  in ever smaller steps. In a sharp corner it banks once.
- A close recording of a Wisp making five 180 degree reversals, tracked
  frame by frame from the model's shift off its selection circle and
  its shadow's, gave these, good to about 6 degrees:
  - The roll starts in the first frame of the turn and grows about 8
    degrees a frame, reaching its plateau in 4 to 9 frames.
  - It holds about 40 degrees, 34 to 46 by how the model's height is
    taken, through the middle of the turn. It is down to 10 to 16 as
    the new heading settles, as the turn itself slows.
  - After the turn each frame keeps 0.948 to 0.958 of what is left, a
    half life of 13 to 16 frames, level within 2 degrees 35 to 45
    frames on.
  - Build, plateau and return match across the five turns although
    their length varied by 6 frames and their speed by a quarter. The
    roll goes with the rate of turn, not with speed or length.
  - The owner had judged the Wisp's most extreme roll at about 60 by
    eye. The recording reads lower.
- The owner judged a Parrot, bankscale 2 and turnrate 1200, at about 68
  at most in the engine beside the original.
- Seen by the owner on a Parrot: how far it banks goes with its speed.
  From as near rest as it flies it banks only slightly. At speed even a
  small turn banks it hard for a split second, as long as the turn
  takes. The peak is always in the middle of the turn.
- The Dirigible, bankscale 0.2, showed no lean of 10 degrees or more in
  92 to 97 degree turns in a recording.
- The FBI key `bankscale` sets how far each unit banks. 53 units carry
  it. Among flyers it runs from 0.2 on the Dirigible, 0.4 on the five
  dragons and 1 on most flyers, the Wisp among them, to 2 on the Parrot
  and the Spyhawk. Ships, wagons and siege engines carry it too, 1.25
  to 4.
- Neither the Wisp's nor the Sky Knight's script rolls the body, so the
  roll is the unit's own and not the script's.

## What the engine does now

As a flyer in the air starts a turn, the turn's roll is set at 40
degrees times its bankscale times its speed over its top speed. Through
the turn the roll aims for that times 2 sin(pi times the part of the
turn made, the turn made and the turn left to make), held to 1, so it
swells over the first part, is full through the middle half and eases
off over the last part. A turn under 5 degrees in all banks it not at
all. It rolls in by at most 0.07 radians a tick, 8 degrees a frame,
eases off by 7% of the gap a tick in the turn's last part, and after
the turn comes back level by 2.3% a tick, 0.954 kept a frame. No flyer
rolls past 68 degrees.

So a Wisp sent back from full speed holds about 38 degrees from the
fourth frame to near the end of the turn, is at about 21 as it comes
round and levels out over the next second and more. A Parrot at full
speed would aim for 80 and is held to 68. It is drawn only, neither
saved nor hashed. Ships and wagons are not banked.

Earlier rules took the roll from how far the heading ran ahead of a
trailing one, or from the rate of turn. Both changed the roll with the
speed and length of each turn, and the first levelled out five times
too fast.

The owner sees a small turn at speed bank hard for a split second,
which this gives. Open: the absolute angle to better than 6 degrees.
The engine draws the Parrot's model flatter than the original does, so
side by side comparisons of the Parrot's roll read a little off. A
recording of the engine's Wisp at a known roll would calibrate the
last.

`a_flyer_sent_back_comes_round_nearly_on_the_spot` in `test_movement`
pins a Wisp's reversal at about 37 degrees and still banked 0.4 s on.
`a_flyer_slows_for_a_queued_corner_by_its_turn` pins the side it rolls
to, which the owner confirmed in game.
