# Hover attack (2026-10-10)

Issue #401. After #396 a flock of Harpies sent onto one target no longer
ended as one stack, but it still bunched at the edge of its reach, so one
Water Ball on the bunch took several of them. The original's flyers with
`hoverattack = 1` do not attack like that. This note records the
original's hover attack and what the engine now does.

## The keys

A unit reads `hoverattack` into a flag, `hoverattackdistance` and
`hoverattackaltitude`, the last defaulting to `cruisealt`
(legacy:163005-163011). A weapon reads its own `hoverattackdistance` and
`hoverattackaltitude`, both 0 when unset (legacy:250022-250024). The
attack takes the weapon in hand's value and falls back to the unit's when
it is 0 (legacy:30150-30163). No shipped weapon sets either key. In the
base game's units the keys are on aradrag, tardrag, verdrag, zondrag,
zondrake, zonharp (200), zonhunt, zonflies, tarbeak, tarknigh, tarpries,
tarprie2 and tarship.

The attack goes another way when the weapon in hand has the `dropped`
key (legacy:250054-250055, tested at legacy:30051). That is a key of its
own, not `subtype = Dropped`, and no shipped weapon sets it.

## The mission

The attack is a mission with six stages, run once a frame. The mission
runner wakes a stage when its delay is up or when one of the events it
waits on comes in (legacy:182119-182192).

- Stage 0 runs BeginFlight, counts no step outs yet and takes the
  target's position (legacy:30164-30184).
- Stage 1 turns the weapons off. Within the hover distance plus 160 px
  of the target it goes straight on to stage 2. Otherwise it flies at
  the target, to within the hover distance plus 144, and looks again in
  15 frames or when that move ends (legacy:30185-30222). The end of
  that move does not stop the flyer. It keeps its speed until stage 3
  gives it a point. Seen in the original, a Sky Knight flying in brakes
  from about 224 px and stops 175 px out. The engine had stopped it dead
  at the hover distance plus 144 and set off again.
- Stage 2 sets the weapon in hand on the target, or on the ground point
  (legacy:30223-30253). From here the weapons fire on their own as the
  flyer moves.
- Stage 3 picks the flyer's point. The bearing is the one from the
  target to the flyer, one time in a hundred turned by rand(2048) of a
  65536 turn either way. The distance is the flyer's own while that is
  within 16 px of the hover distance, one time in a hundred redrawn all
  the same, else the hover distance plus rand(8) - 3. The flyer flies
  to that point off the target, at its hover height, and stage 4 waits
  15 + rand(15) frames (legacy:30254-30378).
- Stage 4 wakes when the delay is up, when the flyer fires, when a shot
  of its lands without hurting the other side, or when it reaches its
  point. With a crowd score under 5 it goes back to stage 3 a frame
  later, except that after such a shot, one time in two, with a unit
  target that stands still, it goes to stage 5 (legacy:30616-30635).
- Stage 5 draws a bearing at random and flies to the hover distance
  plus rand(8) - 3 along it, and stage 3 runs again once it gets there
  (legacy:30381-30449).

A flyer holding its point reaches it again each frame it is picked, so it
picks again every other frame, and the one in a hundred turns walk it
slowly round the target. A flyer whose shot misses a target that
stands still, is stopped short or does it no harm flies round it to a
bearing drawn at random one time in two.

## Crowded

At stage 4 a flyer whose crowd score is 5 or more counts a step out. One
that took its own target may, one time in two, turn on another enemy and
start over. Otherwise it steps out (rand(10) + rand(10) + rand(10) +
footprint) * 16 px, 32 to 464 px for a Harpy against 32 to 256 for the
other missions' step out. The attack then ends if rand(5) + 1 + rand(5)
is under the count, else it goes back to stage 1 a frame later
(legacy:30636-30705). The first step out never ends it, and the chance
grows to 15 in 25 by the sixth.

Since 2026-11-15 a flyer on a hover attack counts toward its crowd
score only flyers sharing its cells that are all but still, under 1 px
a frame. Recordings of the original made for these notes show a Wisp
flown straight through a holder, its footprint over the holder's for 16
frames, leave it be, and by eye a fly through does not set a holder off
reliably. One that settled on the holder's spot, or stopped on its line
47 px off, set it stepping out 39 and about 210 px. The passer then took
the spot it left on its own pick, which is how Wisps seem to swap
places.
`a_hover_attacker_steps_out_for_one_settled_on_it_not_one_flying_through`
in `test_movement` pins it. Other flyers still count every sharer, a
flyer on an attack run among them, though the run shares the hover
attack's state field. `flyers_on_one_attack_run_crowd_each_other` in
`test_movement` covers that.

A hover attacker backing out has a speed under 0. Stage 4's test that
its target stands still takes a speed of exactly 0, so a backing hover
attacker that is itself the target counts as moving.

## Events

Shots fired raise 0x10000, 0x20000 or 0x40000 on the shooter by weapon
kind (legacy:249395-249414). A shot that lands adds up the harm it did
to other players' units and to its own player's, and raises 0x1000000
when the first is more than twice the second, else one of 0x200000,
0x400000 or 0x800000 (legacy:15038-15060, called from legacy:245317 and
legacy:245370). A mind control hit on a unit it may take counts as harm
whether the roll takes it or not (legacy:247761-247798). A
move ending raises 0x100 on the mission (legacy:191274). Stage 3
waits on 0xe70768 and stage 5 and stage 1 on 0x768, which takes in the
move's end and leaves out shots. So a shot that hurts the enemy never
wakes stage 4, and one that hits the ground, is stopped by the
shooter's own side or does no harm does.

## What the engine does

`hover_attack_tick` in `src/render/units.c` runs the stages for a flyer
with `hoverattack` that has a target or an attack on the ground, once it
is in the air. A flyer with the flight pair that took its own target and
can already reach it still stays down and fires from there, as before.
Since 2026-10-16 it takes off for it instead and never fires from the
ground, as the original's standby turns a flyer's weapons off
(legacy:24543) and every flyer attack takes off first (legacy:25786).
The units with `canfly` and no BeginFlight hovered from the start and
attacked this way at once. Since 2026-10-16 they take off like the rest.

- Stage 1 drives the flyer at the target and, once it is within the hover
  distance plus 160 px, sets its weapons on and picks a point.
- The point stays on the map where it was picked. The original's move
  to it keeps the point where it was set (legacy:190495-190496). It
  was read to name the target unit for the flyer to face
  (legacy:190458-190478), which the engine no longer follows, below.
  It is reached within 8 px, where the walk
  stops for it, not the original's 4 (D-039). Between points the flyer
  is moving, and at its point it holds and attacks.
- The flyer faces the way it flies and turns onto its target at its
  turnrate once it holds its point. Stage 3 never picks a point further
  out than the flyer stands, so a walker that comes at it passes
  beneath it rather than pushing it back. Both go against the trace
  and follow what was seen in the original, since 2026-11-15, below.
- The weapon in hand fires whenever it is ready, its aim is done, the
  target is in reach and the flyer faces it within the weapon's
  AimTolerance, never more than 0x200 off (legacy:249365-249377), on
  the move as well as at the point.
- Firing, a shot landing without hurting the other side more than
  twice its own and reaching the point are kept as bits in
  `hover_events`, which stage 4 and stage 5 read and clear. Each shot's
  harm is added up by side as it lands, beams included.
- Stage 4's step out uses the hover attack's own distance and its give
  up. While the flyer is still beyond the hover distance plus 160 px the
  other missions' step out applies as before.
- The flyer climbs to its `hoverattackaltitude` while it holds points.
  D-026 holds its fire only for its first 8 px of height (2026-11-15,
  below).

The stage, the frames to the next look, the step outs, the events and the
point are in the state hash and the unit record (version 12).

## Measured

Twelve real Harpies on Two Castles sent to attack one spot of open
ground, counted every half second from 20 s to 60 s
(`test_ui_screens harpies_attacking_one_spot_spread_round_it`):

| | before | after |
|---|---|---|
| others within 50 px of a Harpy, on average | 7.46 | 0.49 |
| attacking Harpies' distance from the spot, on average | 50 px | 194 px |
| most Harpies one Water Ball takes (50 px) | 10 | 3 |
| most Harpies one Water Blast takes (250 px) | 12 | 12 |
| still attacking at 60 s | 12 | 12 |

Before, ten of the twelve ended within a pixel of the spot, flying step
out legs they never finished. After, all twelve still attacked at 60 s. A Water
Blast reaches 250 px, so one cast on the spot still takes a ring 200 px
out, as it would in the original.

The data free cases in `test_movement` give twelve Harpies on a still
enemy 0.30 others within 50 px on average, 90% of the samples 170 to 240
px from it, over five of the eight octants round it. A Harpy on a ground
point from 600 px east holds 202 to 205 px east of it, and one following
a walker fires 15 of its 19 shots on the move. A Harpy whose shots do a
still post no harm flies round it 4 times in a minute of 28 shots, and
one whose shots hurt it never does. A Sky Knight whose target walks at
it and on under it backs off at no more than 0.21 px a tick and lets
the walker come within 41 px. These are the numbers since the point
stays put and the flyer creeps off its heading (2026-10-21). Before,
the walker pushed the knight back at up to 1.37 px a tick and never came
within 155 px, and the others were 0.39, 93%, five octants, 202 to 205
px, 11 of 20 and 14 times in 24 shots. Before the flyer had to face
what it shoots (2026-10-16) they were 0.11, 98%, six octants, 194 to 203
px, 16 of 20 and 11 times in 29 shots.

## Left out

- The far approach. The original hands a target that fails a reach test
  on the unit's path to a formation move, which steps out of crowds by
  the common rule (legacy:30139, legacy:30467-30502,
  legacy:235678-235762). The engine
  takes the hover distance plus 160 px as that line (D-039).
- A flyer near the map's edge is sent 800 px back in by every VTOL
  mission (legacy:30054-30117). The engine keeps flyers on the map by
  clamping their points, as it does for the other air legs.

## A flyer fires low in its climb (2026-11-15)

Seen in the original: a landed Iron Beak ordered to attack fires as soon
as it has a little height, and its shots hit. It does not wait for its
cruise height or its `hoverattackaltitude`. Timed by eye on an Iron Beak,
in the original and in the engine, the first shot of a take off comes at
the same time. At the original's frame rate 8 px of height cannot be told
from a few px either way.

The engine held a flyer's fire until it reached the height it was making
for (D-026). It now holds it for the first 8 px, or up to that height
when it is less. The bar matters only for a flyer whose shot leaves at the
draw. Over level ground 8 px keeps a shot from a piece 5 px under the
flyer, as the Zhon hunter's lightning is, out of the ground. The hunter's
own script waits before it lets the shot go, so hers leaves well up.

- `a_flyer_ordered_to_attack_fires_low_in_its_climb` in
  `test_line_of_fire` sends a synthetic flyer that climbs 1 px a tick at
  a target, plain and as a hover attacker. Its first shot came at the
  100 px it was making for, 100 ticks up. It now comes at 8 px and 9 px.
- `a_hunters_shot_from_her_climb_leaves_over_the_ground` in
  `test_ui_screens` starts two hunters facing their targets. They draw
  10 px up, and the shot leaves when her attack script lets it go, by
  then 85 px up and 80 px over the floor of its cell. It ends by her
  target.
- The Harpy duel in `test_ui_screens` fires its first shot at 183.8 px,
  16 px short of its 200 px cruise height, at tick 103 where it fired at
  tick 115. A still swordsman is now taken by the first shot in three
  runs of four and by the second in the fourth, so the still shots
  counted go from 9 to 6.

## It neither backs out nor slides (2026-11-15)

Seen in the original, on Iron Beaks: a hover attacker does not move
back to a best range, and it never moves in a direction it has not
turned to. Set beside the original's on 2026-11-15, the engine's Iron
Beaks with the change below square with them.

Seen in the original the same day, on Harpies and Sky Knights: they
must face their target to fire. In reach, they turn in place to face
it. Out of reach, they fly forward along the way they face to close.
To move a way they do not face, they turn and fly as on any move.

The engine did both. Stage 3 gave a flyer nearer than its hover
distance a point at that distance, on its own bearing, which is a move
straight back. And within 320 px of its point the flyer was held turned
onto a target unit while it flew. It made for its point at full speed
along its heading and at its creep any other way, (2 brakerate +
acceleration) / (2 - acceleration / maxvelocity) px a frame, read from
the original's flight (legacy:183961-184057, legacy:183992-184004). So
it slid sideways and backwards. On a point on the ground it was held
turned onto the point while in range and flew at its own point at full
speed, sideways or backwards as the point fell.

Now stage 3 takes the smaller of its pick and the flyer's own distance,
and the walk turns the flyer onto the way it flies. Stage 5's flight
round the target still goes out to the hover distance plus rand(8) - 3,
however near the flyer stands.

Both halves go against what the trace read. It read stage 3 as picking
the standoff whenever the flyer is more than 16 px off it, nearer as
well as further (legacy:30254-30315). It read the flight as turning a
flyer onto a target unit within 320 px of its point
(legacy:241346-241351), and the move as naming that unit for the flyer
to face (legacy:190458-190478). The original is the specification and
these readings were never set against it in play, so what was seen in
it wins. The cap rests on that firmly: a flyer sent back out is plain
to see. On a point on the ground the facing fits the trace too, as the
original's move there has nothing to face (legacy:30328-30338). On a
target unit the Harpies and Sky Knights settle it. By their unit files
their creep under the old rule was 0.19 and 0.21 px a tick, about four
times the Iron Beak's 0.05 and among the largest of the hover
attackers', and in the original neither moves a way it has not turned
to.

The data free numbers move. Twelve Harpies on a still enemy: 0.31
others within 50 px on average, where it was 0.30, over seven of the
eight octants, where it was five. Every attacking sample is within 240
px of the target, but half now sit 170 to 240 px out, where 90% did,
and the nearest is 83 px, where it was 97. A flyer that overshoots its
point, or steps out of a crowd and closes again, ends nearer than its
distance, and the cap never sends it back out. The Harpy on a ground
point holds 194 to 203 px east of it, where it held 202 to 205.

The Harpy fires a little less, as the original's rule that it must
face to fire implies. On a still post its shots hurt it fires
28 shots a minute, where it fired 29, and following a walker 18, where
it fired 19, 15 of them on the move as before. On a still post its shots
do no harm it flies round it 7 times in 13 shots, where it was 4 in 28:
turned its way as it flies round, it faces the post less. The loss is
wholly the facing on a target unit. With the cap alone that Harpy fires
28 shots, and with the facing alone 14. In the Harpy duels of
`test_ui_screens` a real Harpy turns onto a walking swordsman later, so
its first shot leaves at tick 235, where it left at 224. Three of the
four walkers are still taken by that first shot and one by its third,
so the walkers take 6 shots where they took 4. The still swordsmen's
shots do not change with this.

`a_hover_attacker_nearer_than_its_distance_does_not_back_out` in
`test_movement` starts a Harpy 100 px off a post: it went out to 195 px
before and stays within 100 now. `a_hover_attacker_faces_the_way_it_flies`
measures the most it moves in a tick off its heading, on a unit and on
the ground: 0.195 and 1.124 px before, none now.
`a_walker_does_not_push_a_hover_attacker_back` measures the ground a Sky
Knight gives a walker that comes at it, along the walker's way, until
the walker is under it: 58.4 px before, 20.3 with the facing alone and
none now. The walker comes within 23 px of it, where it came within 41.
`a_hover_attacker_in_reach_turns_where_it_is_before_it_fires` brings a
Harpy up 150 px from a post a quarter turn off its heading. Before, it
slid 21.96 px back from the post at 0.194 px a tick off its heading as
it turned. Now it turns where it is, never further from the post, and
fires facing it. A stage 3 bearing turn moves its point a few px as it
turns, and it flies there forward, 3.34 px in all.
`a_hover_flock_spreads_round_a_still_target` asks that no attacking
sample come within 64 px of the target and that a third sit 170 to 240
px out, so a flock that closed onto its target would fail it.

## It glides in and out along the line (2026-11-15)

Seen in the original, on Wisps and Sky Knights: a hover attacker glides back and forth along the
line from its target, with momentum, and that is the only time a flyer
moves backwards. No flyer moves across its heading, and on a move order
none flies backwards, at most turning slowly in place. The engine's
held still at their points.

So the rule of the section above is read again. The engine's flyers
had slid across their heading, which the original's never do. A flyer
backing out along its heading is another matter. Stage 3 again picks
the standoff whenever the flyer is more than 16 px off it, nearer as
well as further (legacy:30254-30315). Holding its point, a flyer turns
in place onto its target and then moves only along its heading. It
thrusts at its point against drag, brakes for it at brakerate, and
backs at no more than the trace's rate off the heading, (2 brakerate +
acceleration) / (2 - acceleration / maxvelocity) a frame
(legacy:183961-184004). That is 0.05 px a tick for the Iron Beak, which
all but holds as was seen of it, 0.19 for the Harpy, 0.21 for the Sky
Knight and 0.27 for the Wisp. A point off the line, a step out or a
flight round the target, it turns and flies to.

On a target that walks to and fro along that line a Wisp glides in 25
times and out 25 times in a minute, 91 to 192 px from it. A Sky Knight
gives a walker that walks at it 40 px, at up to 0.21 px a tick, where
it gave none, and the walker still comes under it. A Harpy that takes
off 100 px from a post backs out to 196.

Tests: `a_hover_attacker_glides_in_and_out_along_the_line_to_its_target`,
`a_hover_attacker_nearer_than_its_distance_backs_out_slowly` and
`a_walker_pushes_a_hover_attacker_back_no_faster_than_it_backs` in
`test_movement`. `a_hover_attacker_faces_the_way_it_flies` now measures
movement across the heading only.
