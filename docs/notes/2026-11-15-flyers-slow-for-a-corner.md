# Flyers slow for a corner by the turn they make there (2026-11-15)

The original was recorded at 1:1 for these notes, flying Wisps and a
Gryphon round queued routes with 45 and 90 degree corners, a lone Wisp
making two reversals, a Wisp in a 69 degree turn, and a Dirigible on
moves. The recordings are not in the repository. Frame by frame
tracking of them gave these figures.

## What the original does

- A flyer slows for a corner by the turn it makes there. The Wisp's
  lowest speed over its speed before the turn was 0.67 to 0.80 at 21 to
  26 degrees, about 0.54 at 41 to 49 degrees over six turns, 0.37 to
  0.48 at 58 to 62, 0.16 at 77, 0.02 to 0.16 at 83 to 98, and 0 to 0.25
  in 136 degree reversals. About top times 1 - turn / 95 degrees.
- It stays slow while it turns, about 0.1 s at 25 degrees and 0.6 s at
  90, and is back to nine tenths of its speed 0.1 to 0.35 s after.
- The Wisp goes over each point, within 7 px of where the two legs
  cross. The Gryphon, which turns at half the Wisp's rate, cuts inside
  by 2 to 45 px, about the circle its turnrate gives at its corner speed.
- The same slowing was seen in turns made by fresh move orders.
- In a reversal the Wisp sheds 4.1 px a frame to 0.9 within 8 frames,
  faster than its brakerate of 0.25 alone, and comes round all but on
  the spot, its way of travel swinging 9 to 20 degrees a frame near the
  stop against a turnrate of 5.5. By eye it turns nearly on a dime.
- A slow turner keeps more of its speed. The Dirigible, turnrate 100,
  swings round 60 to 110 degree corners on an arc of about 145 px at
  about 0.4 of its speed, where the Wisp's rule would all but stop it.
  From 130 degrees it all but stops too, at 0 to 0.09. So the turn a
  flyer stops for is about 95 degrees at the Wisp's turnrate of 1000
  and about 130 at 100.

The trace's mover was first read as keeping the speed round a turn,
and the footage says otherwise for moves and attack runs
(2026-11-15-a-flyers-own-mover.md).

## What the engine does now

- On a move with another move queued after it, a flyer brakes to top
  times 1 - turn / the turn it stops for, and goes on at that speed. The
  turn it stops for runs straight from 130 degrees at turnrate 100 to
  95 at 1000, held there beyond. Two units are too few to say more than
  a straight line between them.
- Where its turnrate cannot bring it round over the point at that
  speed, it starts the turn short of it, on that circle, and brakes to
  its corner speed by there. It does so only while heading at the
  point, and only for a turn of up to 120 degrees. A sharper turn,
  such as a reversal, goes over the point. Until 2026-11-17 the turn
  was measured from the heading and the lead was taken at any heading,
  so a route that doubled back counted its point reached hundreds of
  px short. `a_flyer_flies_to_every_queued_point_of_its_route` covers
  an out and back, a box and a zigzag.
- A step out of a crowd is a leg of its own and has no corner, even
  with moves queued behind it.
- The circle is the one it turns on at its corner speed, its turnrate
  raised toward its turninplacerate as walk_tick raises it.
- A move with a queued corner ends at its point at once and the next
  leg is taken in the same tick, the flyer carried on along its heading
  for that tick. The move's hold of rand(10) + 5 frames (the move
  mission's, legacy:25066-25110) is not waited out there. Waiting it
  out held a fast flyer still in mid air at full speed over a short leg
  for over 20 ticks in a row, 24 for the Sky Knight's values and 23 for
  the Black Dragon's. A move that ends in a stop still waits it out.
  `a_flyer_never_hangs_at_a_queued_point` covers it.
- A unit moving in a group takes no start short, so a group's point
  keeps its own rule.
- On any move or attack run it flies no faster than the turn still to
  make allows, by the same rule. So it all but stops to come round a
  sharp turn and speeds up as it comes onto its way. It never goes
  below 0.03 of its top speed for a turn, as the Dirigible's reversals
  bottom out at 0.02 to 0.06, so it never hangs quite still.
- Over that speed it shuts its thrust, and the drag of acceleration
  over maxvelocity slows it as well as brakerate, whichever is more.
- Slowed for a turn it comes round faster, up to its turninplacerate at
  a standstill, in step with how far below its top speed it is. The
  Wisp's is 1500 against a turnrate of 1000.
- `a_flyer_sent_back_comes_round_nearly_on_the_spot` sends the Wisp's
  values back the way they came at full speed: down to 1 px a frame in
  19 ticks, round in 46, and 19 px on past where the order turned it.
- Attack runs slow for their turns the same way. A recording of a
  Dirigible bombing came down to 0.02 and 0.06 of its speed in its
  turns of about 143 degrees between bombing passes.
- Patrols slow the same way too. That rests on less: the Dirigible's
  patrol turns were judged by eye to match its queued ones, and were not
  measured. No Parrot was measured. A Parrot reversing on patrol is held
  to the rule by the Wisp's 136 degree reversals, 0 to 0.25, and by the
  line through the turn a flyer stops for. At turnrate 1200 that turn is
  95 degrees, so a reversal brings it down to the floor of 0.03. A
  patrol leg still ends 128 px short of its point (D-049), so a
  patroller brakes to its corner speed for there. While its next point
  is as near as that the leg goes on to the point itself, and it brakes
  for the point instead. Until 2026-11-17 it braked for 128 px short
  there too, so a patrol between points under 128 px apart crawled
  every leg at its corner speed.
  `a_flyer_on_a_short_patrol_flies_its_legs` covers it.
- A hover attack's flights slow the same way and brake to a stop on
  their point, until the flyer turns onto its target near its point,
  where it keeps the walk's rule (D-039). In a recording of Sky Knights
  breathing fire on walkers
  one, its target dead, looped 265 degrees onto the next at about 1
  degree a frame, from 3.6 px a frame down to 1.0 in the turn and up to
  3.1 again, and braked onto 178 px from it. A path flown by this rule
  fits within 41 px on average, and one flown through at top speed
  misses by 188. Another came down from 3.5 to 0.5 in a 91 degree turn.
  None kept its speed round a turn or overshot its point.
- A Gryphon flown by this rule was set beside the original's on queued
  turns, and the two share the same pattern.

`a_flyer_slows_for_a_queued_corner_by_its_turn` in `test_movement`
flies the Wisp's values round a 45 and a 90 degree corner: 0.53 of its
top speed over the first, 0.04 over the second, within 3 px of each.
`a_patrolling_flyer_slows_for_a_queued_point_by_its_turn` turns it 45
degrees onto a queued patrol point, 0.49 of its top speed by the first
point. `a_patrolling_flyer_slows_round_its_points` has the Parrot's
values patrol between two points: 2.46 px a tick at the most and 0.04
in the reversal, where the walk had kept 1.49.
