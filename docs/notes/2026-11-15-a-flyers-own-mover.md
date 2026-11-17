# A flyer's own mover (2026-11-15)

#506 named it as left undone and its note has the evidence: the
engine's walk slowed a flyer whose heading was far off its way. A
Dirigible on attack runs slowed almost to a stop at a quarter turn.
Parrots losing momentum in their turns, in the playtest report #503,
is the same complaint.

## What the original does

A flyer has a mover of its own, a velocity seek (legacy:183869-184070),
and not the ground steer with its rule that brakes for any turn that
does not fit in the distance left (legacy:183475-183753). Each frame it
turns at turnrate, turns all but brakerate of its speed onto its
heading, and thrusts by acceleration against a drag of acceleration
over maxvelocity (legacy:183961-184004, legacy:184045-184057).

Recordings of the original made for these notes show that it still
slows for its turns, on moves, attack runs and a hover attack's flights
alike, by how sharp the turn is. Patrol turns were judged by eye to
match.
2026-11-15-flyers-slow-for-a-corner.md has the figures. The Dirigible
between two bombing passes came down to 0.02 and 0.06 of its speed in
turns of about 143 degrees, and kept about 0.4 of it through 60 to 110
degree corners. So the complaint is half right. The walker's rule
slowed it too much in a quarter turn, but it does slow.

## What the engine does now

A flyer in the air takes its speed from that thrust and drag. Whatever
it flies, it slows for its turns by the rule in
2026-11-15-flyers-slow-for-a-corner.md. It brakes at brakerate to stop
on its point, or for a point inside the circle it is turning on, which
it could never reach.

The circle is ours. The trace does not say how the original's seek
treats a point inside its turning circle, and a flyer that never
slowed would ring such a point for good.

A Dirigible from units/verball.fbi on attack runs reaches 0.75 px a
tick, its top, on its passes and comes down to 0.03 between them.
`a_flyer_on_an_attack_run_slows_to_come_round` in `test_movement` pins
it. Those are its reversals, about 143 degrees, where the original's
came down to 0.02 and 0.06 too. In a quarter turn it keeps about a
third of its top speed, where the walker's rule brought it down to
about a sixth. `a_slow_flyer_keeps_its_way_through_a_quarter_turn`
pins that.

A hover attacker turned onto its target near its point, which the walk
holds on that heading (D-039), keeps the walk's rule. How it moves
there is left to the hover attack (2026-10-10-hover-attack.md).
