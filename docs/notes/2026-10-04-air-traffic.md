# Air traffic (2026-10-04)

The owner found that Harpies sent anywhere ended in one pile, so one
Water Ball or Water Blast on the pile hit all of them. The engine treated
a flyer as holding nothing and steered it to the exact point it was sent
to, inside 8 px, and it landed wherever it went idle. This note records
how the original keeps its flyers apart and what the engine now does.

## Nothing in the mover keeps flyers apart

The original's flyer mover seeks its target point and nothing else
(legacy:183869-184070, dispatched for `canfly` at legacy:185232-185240).
The step test passes any move by a unit that is not in ground mode
(legacy:219101-219103). Two flyers can share a point. What parts them is
an air traffic score their missions read, and a landing rule.

## The air layer and the crowd score

Once a frame, after every unit has moved, each airborne flyer lifts its
old stamp from the second word of the map cell records and stamps its
footprint there again (legacy:236045-236080, legacy:218519,
legacy:218336-218512). When the cell already holds another airborne
flyer, the two go on each other's list, a count and up to seven ids
(legacy:233431-233490). More than seven marks the flyer as saturated.

Then each flyer's crowd score is capped at 10 and moves once
(legacy:236083-236120). It gains 14 when the flyer is saturated, loses 2
when nothing shares its cells, and otherwise gains the number of flyers
that do. It never goes below 0.

## The step out

Most VTOL missions, standby, land if can, move, patrol, guard and the
air attack among them, push a step out when the score is over 4
(legacy:24223, 24502, 24710, 24959, 26180, 26426, 26722, 27714, 28375,
29510). Some build and guard missions wait for 7 or 8 (legacy:31271,
31765, 32590). The mission draws the distance first, d =
(rand(15) + footprintx) * 16 px, 32 to 256 for a Harpy.

The step out (legacy:32733-32880) scores eight bearings round the
flyer's heading. Each costs rand(80) plus 100 straight ahead, 0 at 45
degrees, 100 abeam, 200 at 135 degrees and 300 behind. Each flyer on the
list adds 100 to every bearing within 90 degrees of the way to it, a
half plane test (legacy:29973-30000). The cheapest bearing wins, the
first on a tie. The flyer turns it by rand(0x2000) - 0x1000, up to 22.5
degrees either way, and flies d plus rand(d/4) less rand(d/4) px that
way, until it is within (rand(5) + 5) * 16 px, 80 to 144, of the point.
The parent mission then goes on with its own goal, so a flock under way
sidesteps and carries on.

## Landing

A move ends once the flyer is within (rand(5) + 5) * 16 px of its point,
and no sooner than rand(10) + 5 frames after the move set out, the delay
the mission waits before it checks (legacy:25066-25110). The flyer then
stands by, and the standby runs VTOL_LANDIFCAN a frame or two later
(legacy:24427-24633). That steps out
first when the flyer is crowded. Otherwise it lands where it hovers only
when every cell of its footprint passes the test at
legacy:220068-220178:

- no unit but itself in the ground word,
- no airborne flyer but itself in the air word,
- no blocking feature and no building,
- no corner under its water floor, which is sea level for every
  shipped flyer, and no slope past its maxslope
  (2026-10-04-flyers-land-on-dry-ground.md has the whole test).

When its own spot fails it tries 12 spots on the cell lattice, the k-th
rand(129 + 32k) - (64 + 16k) px off on each axis, out to 240 px, and
flies to the first that passes. When none does it flies to 160 px from
where the search began, a third of a turn round from the last try, and
tries again there (legacy:24297-24399). Only then does it run
BeginLanding.

A landed flyer is in ground mode, and ground mode stamps the ground word
(legacy:218217-218250). So two landed flyers never share a cell and
walkers go round one. A flyer in the air stamps only the air word, and
the test for where a building or a summons may go up reads only the
ground word (legacy:219134-219147). So the next of a summons without
end goes up under the flyer that has just taken off from the spot, and
that flyer, its short step ended inside its ring, lands somewhere else.

## What the engine does

`air_traffic_pass` in `src/render/units.c` runs on every even tick,
after the combat tick has moved everyone. It counts, for each airborne
flyer, the airborne flyers whose footprints share a cell with its own,
and moves every finished flyer's crowd score by the original's rule. It
counts pairs rather than keeping one holder per cell (M-014). The pass
runs for every seat. The original runs it only for the seats a machine
simulates, which under lockstep is every seat.

`flyer_air_tick` holds the missions' decisions, taken once a frame. An
airborne flyer whose score is over 4 on a move, a patrol, a guard, an
attack or no order, or over 7 at builder work, steps out by the
original's costs and draws. An idle one runs the landing rule above.
Each of these is an air leg, flown in place of the order's goal until
the flyer is within its reach, and a new order ends it. The leg, the
score and the circle are in the state hash and the unit record (version
11).

A flyer's move draws its ring of (rand(5) + 5) * 16 px and its
rand(10) + 5 frames as it sets out. The flyer flies to the point itself,
brakes onto it and hovers there until the frames are up. One that the
crowd score steps out within its ring of the point gives the point up,
and its move ends on the ring instead (M-017). Each new order gives it
one try at its point again, but not a computer player's move to the
point it was last sent to while it is idle, which makes for the ring
and ends there as before. Either way it then stands by two frames
before it looks for ground. A formation move keeps its exact points. Until 2026-11-14 every flyer made for the nearest point
of the ring and stopped there (see below).

A landed flyer with the flight pair is a mobile occupant, stamped when
it lands and lifted when it takes off.

## Left out

- Hover attack. A Harpy has `hoverattack = 1` and
  `hoverattackdistance = 200`. Such a flyer holds its own bearing from
  its target at that distance plus rand(8) - 3, picked again every 15 to
  29 frames, with a 1 percent chance of a nudge of up to rand(2048)
  (legacy:30139-30370, keys parsed at legacy:163005-163017). It was left
  for #401 and is now built (2026-10-10-hover-attack.md). Before it, of
  twelve Harpies on one attack ground order on Two Castles, each had on
  average six others within 50 px, against all eleven before the air
  traffic rules.
- A saturated air cell, 0xffff, passes the landing test in the original.
  The engine has no air cells, so it never comes up.
- The original snaps a move's point to its footprint's cell lattice
  before the ring is drawn. The engine keeps the point as clicked, up to
  8 px off on each axis (M-014).
- The five units with `canfly` and no BeginFlight in their scripts kept
  out of the air traffic. Since 2026-10-16 they fly, step out and land
  like the rest, as the original's missions follow the canfly bit alone
  (legacy:162986-162987, legacy:24120-24131).

## Seen in the original on 2026-11-14

A flyer was sent to a point in the original and in the engine, and a
picture was taken of each.

- The original's flyer flies directly over the point it was sent to and
  then comes down. A little braking carries it onto the point, and it
  stops quickly. The engine's flyer stopped more than 96 px short.
- The original's flyer does not look for ground until it has flown one
  whole turn of its flight animation, rising all the while. So a short
  hop takes longer there than it does here.

The move's ring of (rand(5) + 5) * 16 px, above, is where the mission
ends, and the engine had taken it for where the flight ends: it flew to
the nearest point of the ring and stopped there. It now flies to the
point itself unless a crowd turns it back to the ring (2026-11-15,
below). The ring and the frames the mission waits are still drawn, and
the frames are still waited. The wait of one turn of the flight
animation is not done yet.

Also seen that day: flyers sent to one point in the original take no
ground of their own beforehand, so they contend for the same landing
spot. The ring had hidden that in the
engine, since each flyer stopped on its own part of it.

## Seen in the original on 2026-11-15

- The original's contention is slow. Four Gryphons sent to one point
  took over 30 seconds to all land at the default game speed.
- A flyer given queued waypoints slows down and turns at each point,
  and does not cut across to the next leg as the engine's ring did.
  Recordings made later that day show the Wisp going over each point,
  and the Gryphon, a slower turner, cutting inside by about the circle
  its turnrate gives at its corner speed
  (2026-11-15-flyers-slow-for-a-corner.md).

The engine now goes over each queued point too. In
`a_flyer_on_queued_points_slows_at_each` a flyer passes within 4, 4 and
8 px of three points. On the ring it had passed 72 to 101 px wide of
every one. Since 2026-11-15 it slows for a point by the turn it makes
there and goes on at that speed, the more the sharper the turn, as
recordings of the original show. A Wisp all but stops for a quarter
turn (2026-11-15-flyers-slow-for-a-corner.md).

The slow contention is not copied. The engine proposes a departure for
it (M-017): a flyer tries the point once, and once the crowd score
steps it out within its ring it ends its move on the ring as before. A
lone flyer still lands on its point, and a flock settles nearly as fast
as it did on the ring. Harpies sent to one point were all down by these
ticks:

| Harpies | On the ring | At the point alone | Now |
|---|---|---|---|
| 10 | 1312 | 2134 | 1490 |
| 20 | 1532 | 4218 | 1778 |
| 30 | 1712 | 6042 | 1924 |

Since the flyer's own mover (2026-11-15-a-flyers-own-mover.md) ten,
twenty and thirty are down by ticks 1282, 1612 and 1826.

A flyer counts as down here once it has landed and its height is 0.
