#include "tak_sim_hash.h"

#include "tak_cob.h"
#include "tak_cob_vm.h"
#include "tak_economy.h"
#include "tak_mission_script.h"
#include "tak_map_scenario.h"
#include "tak_rules.h"
#include "tak_sim_rand.h"
#include "tak_unit.h"
#include "tak_world.h"

/* See tak_sim_hash.h for what is covered and what is deliberately
 * left out. The rules this file has to keep:
 *
 *   - Every value goes in at an explicit width. Never sizeof a struct,
 *     never a pointer, never a native memcpy of a record, because the
 *     same struct is a different size on the 32 bit and 64 bit builds.
 *   - Array lengths go in before their contents, so a shorter array
 *     and a longer one that starts the same cannot collide.
 *   - Only the live prefix of a variable length array is hashed. The
 *     dead tail of a path is whatever the last longer path left there.
 */

static uint32_t hash_weapon(uint32_t h, const UnitWeaponState *ws) {
    h = TAK_HashI32(h, ws->cooldown_ticks);
    h = TAK_HashI32(h, ws->burst_ticks);
    h = TAK_HashI32(h, ws->burst_remaining);
    h = TAK_HashI32(h, ws->burst_target);
    h = TAK_HashI32(h, ws->aim_thread_slot);
    h = TAK_HashI32(h, ws->aim_ticks);
    h = TAK_HashI32(h, ws->aim_target);
    h = TAK_HashI32(h, ws->aim_heading);
    h = TAK_HashI32(h, ws->aim_ready);
    h = TAK_HashI32(h, ws->draw);
    h = TAK_HashI32(h, ws->draw_target);
    return h;
}

static uint32_t hash_cob_piece(uint32_t h, const CobPiece *p) {
    for (int a = 0; a < 3; a++) {
        h = TAK_HashI32(h, p->rot[a]);
        h = TAK_HashI32(h, p->rot_target[a]);
        h = TAK_HashI32(h, p->rot_speed[a]);
        h = TAK_HashI32(h, p->spin_speed[a]);
        h = TAK_HashI32(h, p->spin_accel[a]);
        h = TAK_HashI32(h, p->pos[a]);
        h = TAK_HashI32(h, p->pos_target[a]);
        h = TAK_HashI32(h, p->pos_speed[a]);
    }
    h = TAK_HashI32(h, p->hidden);
    h = TAK_HashI32(h, p->exploded);
    h = TAK_HashI32(h, p->shadow_off);
    h = TAK_HashI32(h, p->shade_off);
    return h;
}

/* All sixteen slots, dead ones included. src/render/units.c reads a
 * weapon's aim result off a slot that Cob_IsThreadAlive has already
 * reported dead, and the expression treats a missing return value as
 * permission to fire, so a zeroed dead slot makes a unit whose script
 * said hold fire shoot instead. */
static uint32_t hash_cob_thread(uint32_t h, const CobThread *t) {
    h = TAK_HashU32(h, t->pc);
    h = TAK_HashI32(h, t->sleep_remaining);
    h = TAK_HashI32(h, t->wait_piece);
    h = TAK_HashU32(h, t->signal_mask);
    h = TAK_HashI32(h, t->wait_child);
    h = TAK_HashI32(h, t->wait_axis);
    h = TAK_HashI32(h, t->wait_kind);
    h = TAK_HashI32(h, t->sp);
    h = TAK_HashI32(h, t->alive);
    h = TAK_HashI32(h, t->has_return_value);
    h = TAK_HashI32(h, t->return_value);
    /* The whole stack, not the live prefix. A COB local is a stack
     * slot that POP-VAR writes by index with no relation to the stack
     * pointer, and Cob_GetThreadArg reads a finished thread's slots
     * with no bound at all: that is how Killed hands back the corpse
     * it asked for. There is no dead tail here to skip. */
    for (int i = 0; i < COB_THREAD_STACK_DEPTH; i++) {
        h = TAK_HashI32(h, t->stack[i]);
    }
    return h;
}

static uint32_t hash_cob(uint32_t h, const CobEngine *e) {
    if (!e) return TAK_HashU32(h, 0xffffffffu);   /* no engine is a state */
    int pieces = e->piece_count;
    if (pieces < 0) pieces = 0;
    h = TAK_HashI32(h, pieces);
    if (e->pieces) {
        for (int i = 0; i < pieces; i++) h = hash_cob_piece(h, &e->pieces[i]);
    }
    /* Per instance script state, derivable from nothing. */
    uint32_t statics = e->script ? e->script->num_static_vars : 0u;
    h = TAK_HashU32(h, statics);
    if (e->static_vars) {
        for (uint32_t i = 0; i < statics; i++) h = TAK_HashI32(h, e->static_vars[i]);
    }
    for (int i = 0; i < COB_THREADS_PER_UNIT; i++) h = hash_cob_thread(h, &e->threads[i]);
    return h;
}

static uint32_t hash_unit(uint32_t h, const Unit *u) {
    /* A dead slot is a tombstone of four fields and the rest of its
     * record is whatever it held when the unit died. Its position is
     * one of the four because a slot is reused, and unit_forget_slot
     * reads where the dead unit fell to send a shot that was still
     * chasing it somewhere sensible. */
    h = TAK_HashI32(h, u->alive);
    h = TAK_HashU32(h, u->stable_id);
    h = TAK_HashI32(h, u->world_x);
    h = TAK_HashI32(h, u->world_y);
    if (u->alive == UNIT_ALIVE_DEAD) return h;

    h = TAK_HashF32(h, u->heading);
    h = TAK_HashF32(h, u->pitch);
    h = TAK_HashF32(h, u->roll);
    h = TAK_HashI32(h, u->velocity);
    h = TAK_HashI32(h, u->health);
    h = TAK_HashI32(h, u->max_health);
    h = TAK_HashI32(h, u->cmd_x);
    h = TAK_HashI32(h, u->cmd_y);
    h = TAK_HashI32(h, u->patrol_x);
    h = TAK_HashI32(h, u->patrol_y);
    h = TAK_HashI32(h, u->target);
    h = TAK_HashI32(h, u->cmd_kind);
    h = TAK_HashI32(h, u->attack_cooldown);
    /* The definition index, not its name. Within one match and between
     * two peers running the same data it is the same number. A save
     * carries the name and resolves it, so a different install changes
     * this and the loader is what has to notice, not the hash. */
    h = TAK_HashU32(h, u->def_idx);
    h = TAK_HashI32(h, u->player_id);
    h = TAK_HashI32(h, u->team_color_idx);
    h = TAK_HashI32(h, u->aggro_mode);
    h = TAK_HashI32(h, u->weapon_slot);
    h = TAK_HashI32(h, u->experience_pts);
    h = TAK_HashI32(h, u->kills);
    h = TAK_HashI32(h, u->build_target);
    h = TAK_HashI32(h, u->reclaim_tile_x);
    h = TAK_HashI32(h, u->reclaim_tile_y);
    h = TAK_HashF32(h, u->reclaim_accum);
    h = TAK_HashI32(h, u->corpse_type);
    h = TAK_HashI32(h, u->raise_mode);
    h = TAK_HashI32(h, u->raise_left);
    h = TAK_HashI32(h, u->carried_by);
    h = TAK_HashI32(h, u->cargo_count);
    h = TAK_HashI32(h, u->cargo_size_used);
    /* The pickup queue, live prefix only, and the drop in progress.
     * carry_seq orders the drop so the last aboard leaves first, and
     * carry_next is the counter that hands it out. */
    int loads = u->load_queue_len;
    if (loads > UNIT_LOAD_QUEUE_MAX) loads = UNIT_LOAD_QUEUE_MAX;
    h = TAK_HashI32(h, loads);
    for (int i = 0; i < loads; i++) h = TAK_HashI32(h, u->load_queue[i]);
    h = TAK_HashI32(h, u->xfer_ticks);
    h = TAK_HashI32(h, u->xfer_cargo);
    h = TAK_HashI32(h, u->xfer_wait);
    h = TAK_HashI32(h, u->unload_stage);
    h = TAK_HashI32(h, u->unload_delay);
    h = TAK_HashI32(h, u->unload_hold);
    h = TAK_HashI32(h, u->unload_tries);
    h = TAK_HashI32(h, u->unload_rests);
    h = TAK_HashI32(h, u->unload_approach);
    h = TAK_HashI32(h, u->carry_seq);
    h = TAK_HashI32(h, u->carry_next);
    h = TAK_HashI32(h, u->unload_gx);
    h = TAK_HashI32(h, u->unload_gy);
    h = TAK_HashI32(h, u->under_construction);
    /* Only a turned building adds to the hash, so a match without one
     * hashes as it did before facings. */
    if (u->facing) h = TAK_HashI32(h, 0x100 | u->facing);
    /* Likewise only a rolled building. */
    if (u->build_roll) h = TAK_HashI32(h, 0x10000 + u->build_roll);
    h = TAK_HashI32(h, u->cob_activation);
    h = TAK_HashI32(h, u->cob_build_stance);
    h = TAK_HashI32(h, u->cob_yard_open);
    h = TAK_HashI32(h, u->cob_bugger_off);
    h = TAK_HashI32(h, u->magic_death);
    h = TAK_HashI32(h, u->death_finished);
    h = TAK_HashI32(h, u->magic_death_fade);
    /* Only a death that owes a blast adds to the hash. */
    if (u->death_blast) h = TAK_HashI32(h, 0x200 | u->death_blast);
    h = TAK_HashF32(h, u->flight_alt);
    h = TAK_HashI32(h, u->flying);
    h = TAK_HashI32(h, u->sfx_occupy);
    /* Only a flyer the air traffic has touched adds to the hash. */
    if (u->air_crowd || u->air_mode || u->air_circles || u->air_band ||
        u->air_hold) {
        h = TAK_HashI32(h, 0x400 | u->air_mode);
        h = TAK_HashI32(h, u->air_crowd);
        h = TAK_HashI32(h, u->air_band);
        h = TAK_HashI32(h, u->air_hold);
        h = TAK_HashI32(h, u->air_reach);
        h = TAK_HashI32(h, u->air_circles);
        h = TAK_HashI32(h, u->air_bearing);
        h = TAK_HashI32(h, u->air_x);
        h = TAK_HashI32(h, u->air_y);
        h = TAK_HashI32(h, u->air_ox);
        h = TAK_HashI32(h, u->air_oy);
    }
    /* Only a hover attacker at work adds to the hash. */
    if (u->hover_state) {
        h = TAK_HashI32(h, 0x800 | u->hover_state);
        h = TAK_HashI32(h, u->hover_wait);
        h = TAK_HashI32(h, u->hover_steps);
        h = TAK_HashI32(h, u->hover_events);
        h = TAK_HashI32(h, u->hover_x);
        h = TAK_HashI32(h, u->hover_y);
    }
    /* Only a flyer in the air adds its course, and the floor it flew
     * over. */
    if (u->flying) {
        h = TAK_HashI32(h, 0xd00);
        h = TAK_HashU32(h, u->course);
    }
    if (u->air_floor) h = TAK_HashI32(h, 0xe00 | u->air_floor);
    /* Only a unit that wanders adds its wander. */
    if (u->wander.phase) {
        h = TAK_HashI32(h, 0xf00 | u->wander.phase);
        h = TAK_HashI32(h, u->wander.anchor_x);
        h = TAK_HashI32(h, u->wander.anchor_y);
        h = TAK_HashI32(h, u->wander.point_x);
        h = TAK_HashI32(h, u->wander.point_y);
        h = TAK_HashU32(h, (uint32_t)u->wander.next | (uint32_t)u->wander.out << 16 |
                               (uint32_t)u->wander.wait << 20 |
                               (uint32_t)u->wander.walking << 28);
    }
    /* Only a unit counting down to its self destruct adds to the hash. */
    if (u->selfd_ticks) h = TAK_HashI32(h, 0x1000 | u->selfd_ticks);
    if (u->cloak_want || u->cloaked || u->cloak_wait)
        h = TAK_HashI32(h, 0x2000000 | u->cloak_want | (u->cloaked << 1) |
                           ((uint32_t)u->cloak_wait << 2));
    /* Only a unit a paralyzer holds adds what is left of it. */
    if (u->paralyzed_ticks) h = TAK_HashI32(h, 0x4000000 | u->paralyzed_ticks);
    /* Only a unit an enemy has hit adds what hit it and when. */
    if (u->hit_by) {
        h = TAK_HashU32(h, u->hit_by);
        h = TAK_HashU32(h, u->hit_tick);
    }
    h = TAK_HashI32(h, u->attack_explicit);
    /* The target its shots were found not to reach, and where it and
     * that target stood then. */
    h = TAK_HashI32(h, u->blocked_shots);
    h = TAK_HashU32(h, u->blocked_id);
    h = TAK_HashU32(h, u->skip_id);
    h = TAK_HashU32(h, u->skip_until);
    h = TAK_HashI32(h, u->skip_x);
    h = TAK_HashI32(h, u->skip_y);
    h = TAK_HashI32(h, u->skip_tx);
    h = TAK_HashI32(h, u->skip_ty);
    h = TAK_HashI32(h, u->build_gx);
    h = TAK_HashI32(h, u->build_gy);
    /* Only a summons without end or one held adds to the hash. */
    if (u->build_endless || u->build_held) {
        h = TAK_HashI32(h, 0x300 | u->build_endless | (u->build_held << 1) |
                           (u->build_held
                                ? (u->build_facing & 3) << 3 : 0));
        h = TAK_HashI32(h, u->build_def);
        h = TAK_HashI32(h, u->build_tries);
        h = TAK_HashI32(h, u->build_wait);
    }
    h = TAK_HashI32(h, u->research_wait);
    /* Only a unit whose weapons took something on a move order adds it. */
    if (u->pass_id) {
        h = TAK_HashI32(h, 0xa00);
        h = TAK_HashU32(h, u->pass_id);
    }
    /* Only a unit whose other weapons took something adds them. */
    if (u->slot_id[0] | u->slot_id[1] | u->slot_id[2]) {
        h = TAK_HashI32(h, 0xb00);
        for (int s = 0; s < 3; s++) h = TAK_HashU32(h, u->slot_id[s]);
    }
    /* Only a unit with a post to walk back to, or a patrol to go on
     * with, adds to the hash. */
    if (u->post_set) {
        h = TAK_HashI32(h, 0x900 | u->post_set);
        h = TAK_HashI32(h, u->post_leash);
        h = TAK_HashI32(h, u->post_x);
        h = TAK_HashI32(h, u->post_y);
    }
    /* The caster's own pool, separate from the player economy. */
    h = TAK_HashF32(h, u->mana);
    h = TAK_HashF32(h, u->mana_max);
    h = TAK_HashI32(h, u->occ_on);
    h = TAK_HashI32(h, u->occ_pending);
    h = TAK_HashI32(h, u->gate_scan_cd);
    h = TAK_HashI32(h, u->gate_hold);
    h = TAK_HashI32(h, u->occ_tx);
    h = TAK_HashI32(h, u->occ_ty);
    h = TAK_HashI32(h, u->occ_fx);
    h = TAK_HashI32(h, u->occ_fz);
    h = TAK_HashF32(h, u->build_hp_accum);
    h = TAK_HashI32(h, u->heal_frac_256);
    h = TAK_HashI32(h, u->attack_pct);
    h = TAK_HashI32(h, u->armor_pct);
    h = TAK_HashI32(h, u->nano_idle_ticks);
    h = TAK_HashI32(h, u->build_near_best);
    h = TAK_HashF32(h, u->subpixel_x);
    h = TAK_HashF32(h, u->subpixel_y);
    h = TAK_HashF32(h, u->cur_speed_ppt);
    h = TAK_HashI32(h, u->path_goal_x);
    h = TAK_HashI32(h, u->path_goal_y);
    h = TAK_HashI32(h, u->path_index);
    h = TAK_HashI32(h, u->path_failed);
    h = TAK_HashI32(h, u->path_pending);
    h = TAK_HashI32(h, u->path_wait);
    h = TAK_HashI32(h, u->blocked_ticks);
    h = TAK_HashI32(h, u->wp_stall);
    h = TAK_HashI32(h, u->wp_best_d2);
    h = TAK_HashI32(h, u->path_replan_cd);
    h = TAK_HashI32(h, u->route_seg_x);
    h = TAK_HashI32(h, u->route_seg_y);
    h = TAK_HashI32(h, u->route_check_cd);
    h = TAK_HashI32(h, u->route_flags);
    h = TAK_HashI32(h, u->occ_parked);
    h = TAK_HashI32(h, u->still_ticks);
    /* The stall recovery ladder. Rungs already taken are not a
     * function of anything else the unit carries, so a peer or a load
     * that lost them puts a wedged unit back at the bottom. */
    h = TAK_HashU32(h, u->route_serial);
    h = TAK_HashI32(h, u->stall_px);
    h = TAK_HashI32(h, u->stall_py);
    h = TAK_HashI32(h, u->stall_route_left);
    h = TAK_HashI32(h, u->stall_route_best);
    h = TAK_HashI32(h, u->stall_route_mark);
    h = TAK_HashI32(h, u->stall_line_best);
    h = TAK_HashI32(h, u->stall_line_mark);
    h = TAK_HashI32(h, u->stall_tail);
    h = TAK_HashU32(h, u->stall_tail_serial);
    h = TAK_HashI32(h, u->stall_tail_index);
    h = TAK_HashI32(h, u->stall_order_x);
    h = TAK_HashI32(h, u->stall_order_y);
    h = TAK_HashI32(h, u->stall_ticks);
    h = TAK_HashI32(h, u->stall_esc);
    /* Only a ship held on a hull, so a battle with none hashes as before. */
    if (u->hull_pin) {
        h = TAK_HashI32(h, 0x20000 + u->hull_pin);
        h = TAK_HashI32(h, u->hull_pin_x);
        h = TAK_HashI32(h, u->hull_pin_y);
    }

    /* The live prefix only. The tail holds whatever the last longer
     * path left behind and no save writes it. */
    int path_len = u->path_len;
    if (path_len > UNIT_PATH_MAX_WAYPOINTS) path_len = UNIT_PATH_MAX_WAYPOINTS;
    h = TAK_HashI32(h, path_len);
    for (int i = 0; i < path_len; i++) {
        h = TAK_HashI32(h, u->path_x[i]);
        h = TAK_HashI32(h, u->path_y[i]);
    }

    /* The ground this unit lights up follows its fog anchor, not its
     * exact position, so the anchor is state and not a cache. */
    h = TAK_HashI32(h, u->fog_x);
    h = TAK_HashI32(h, u->fog_y);
    h = TAK_HashI32(h, u->fog_sight);
    h = TAK_HashI32(h, u->fog_lit);
    h = TAK_HashI32(h, u->anim_state);
    h = TAK_HashI32(h, u->walk_thread_slot);
    h = TAK_HashI32(h, u->killed_thread_slot);
    h = TAK_HashI32(h, u->build_thread_slot);
    h = TAK_HashI32(h, u->move_rate_tier);
    h = TAK_HashI32(h, u->turn_dir_sign);
    /* Losing these re-runs Activate on every lodestone after a load,
     * because the latch tests the counter against zero. */
    for (int i = 0; i < UNIT_SCRIPT_EV_COUNT; i++) h = TAK_HashI32(h, u->script_ev[i]);

    for (int i = 0; i < 3; i++) h = hash_weapon(h, &u->weapon_state[i]);

    int queued = u->prod_queue_len;
    if (queued > UNIT_PROD_QUEUE_MAX) queued = UNIT_PROD_QUEUE_MAX;
    h = TAK_HashI32(h, queued);
    for (int i = 0; i < queued; i++) {
        h = TAK_HashI32(h, u->prod_queue[i]);
        h = TAK_HashI32(h, u->prod_more[i]);
    }
    h = TAK_HashI32(h, u->prod_wait);
    h = TAK_HashI32(h, u->rally_set);
    h = TAK_HashI32(h, u->rally_x);
    h = TAK_HashI32(h, u->rally_y);

    h = TAK_HashU32(h, u->move_group);
    h = TAK_HashI32(h, u->move_paced);
    h = TAK_HashI32(h, u->face_heading);
    h = TAK_HashI32(h, u->face_mode);
    int legs = u->leg_count;
    if (legs > UNIT_MOVE_LEGS_MAX) legs = UNIT_MOVE_LEGS_MAX;
    h = TAK_HashI32(h, legs);
    for (int i = 0; i < legs; i++) {
        h = TAK_HashI32(h, u->legs[i].x);
        h = TAK_HashI32(h, u->legs[i].y);
        h = TAK_HashU32(h, u->legs[i].group);
        h = TAK_HashI32(h, u->legs[i].paced);
        h = TAK_HashI32(h, u->legs[i].heading);
        h = TAK_HashI32(h, u->legs[i].face);
        h = TAK_HashI32(h, u->legs[i].kind);
        h = TAK_HashI32(h, u->legs[i].facing);
        h = TAK_HashI32(h, u->legs[i].def);
        h = TAK_HashU32(h, u->legs[i].target);
        if (u->legs[i].endless) h = TAK_HashI32(h, 0x301);
    }

    h = hash_cob(h, u->cob);
    return h;
}

static uint32_t hash_units(uint32_t h) {
    int count = 0;
    const Unit *units = Units_GetActive(&count);
    if (count < 0) count = 0;
    h = TAK_HashU32(h, Units_SimTick());
    h = TAK_HashI32(h, count);
    if (!units) return h;
    for (int i = 0; i < count; i++) h = hash_unit(h, &units[i]);
    return h;
}

/* Projectile slots are recycled, so the live ones are hashed in slot
 * order and the dead ones contribute nothing but their flag. The art
 * and explosion indices are left out: they come from lazily appended
 * caches in first fire order and a load re-derives both. */
static uint32_t hash_projectiles(uint32_t h) {
    int count = 0;
    const Projectile *p = Units_GetProjectiles(&count);
    if (count < 0) count = 0;
    h = TAK_HashI32(h, count);
    if (!p) return h;
    for (int i = 0; i < count; i++) {
        h = TAK_HashI32(h, p[i].alive);
        if (!p[i].alive) continue;
        h = TAK_HashI32(h, p[i].world_x);
        h = TAK_HashI32(h, p[i].world_y);
        h = TAK_HashF32(h, p[i].sub_x);
        h = TAK_HashF32(h, p[i].sub_y);
        h = TAK_HashF32(h, p[i].dir_x);
        h = TAK_HashF32(h, p[i].dir_y);
        h = TAK_HashF32(h, p[i].speed_ppt);
        h = TAK_HashI32(h, p[i].damage);
        h = TAK_HashI32(h, p[i].area_of_effect);
        h = TAK_HashF32(h, p[i].edge_effectiveness);
        h = TAK_HashI32(h, p[i].target);
        h = TAK_HashI32(h, p[i].shooter);
        h = TAK_HashI32(h, p[i].ttl_ticks);
        h = TAK_HashI32(h, p[i].player_id);
        h = TAK_HashI32(h, p[i].visual_kind);
        h = TAK_HashI32(h, p[i].friendly_fire);
        /* Decides whether the hit wounds or takes the unit over. */
        h = TAK_HashI32(h, p[i].mind_control);
        /* What the shot may pass through on its way. */
        h = TAK_HashI32(h, p[i].path_flags);
        /* What its blast does. */
        if (p[i].blast_flags) h = TAK_HashI32(h, 0x200 | p[i].blast_flags);
        /* An earthquake's spacing and length, kept in a wander field. */
        if (p[i].blast_flags & (UNIT_BLAST_QUAKE | UNIT_BLAST_QUAKE_SHOT)) {
            h = TAK_HashI32(h, p[i].wander_every);
            h = TAK_HashI32(h, p[i].wander_left);
        }
        /* How fast a guided shot turns onto its target. */
        if (p[i].turn_rate) {
            h = TAK_HashI32(h, 0x400);
            h = TAK_HashI32(h, p[i].turn_rate);
        }
        /* Whether a kill by it leaves a body. */
        if (p[i].death_cause) h = TAK_HashI32(h, 0x300 | p[i].death_cause);
        h = TAK_HashI32(h, p[i].dest_x);
        h = TAK_HashI32(h, p[i].dest_y);
        h = TAK_HashI32(h, p[i].is_beam);
        h = TAK_HashI32(h, p[i].src_x);
        h = TAK_HashI32(h, p[i].src_y);
        h = TAK_HashF32(h, p[i].height);
        h = TAK_HashF32(h, p[i].vel_up_ppt);
        h = TAK_HashF32(h, p[i].gravity_ppt2);
        h = TAK_HashF32(h, p[i].heading);
        h = TAK_HashF32(h, p[i].pitch);
        h = TAK_HashF32(h, p[i].roll);
        h = TAK_HashF32(h, p[i].spin_pitch);
        h = TAK_HashF32(h, p[i].spin_heading);
        h = TAK_HashF32(h, p[i].spin_roll);
        h = TAK_HashI32(h, p[i].src_height);
        h = TAK_HashI32(h, p[i].age_ticks);
        h = TAK_HashI32(h, p[i].color_idx);
        /* The shot's own copy of the firing weapon's per category
         * multipliers. Two peers cannot disagree about it, because it
         * came from a weapon they both hold, but it decides how much
         * damage lands and a save has to carry it, so it is in here
         * to make the hash the whole oracle a save is checked by. */
        int scales = p[i].damage_scale_count;
        if (scales < 0) scales = 0;
        if (scales > TAK_DAMAGE_CATEGORY_MAX) scales = TAK_DAMAGE_CATEGORY_MAX;
        h = TAK_HashI32(h, scales);
        for (int k = 0; k < scales; k++) {
            h = TAK_HashStr(h, p[i].damage_scales[k].category);
            h = TAK_HashF32(h, p[i].damage_scales[k].scale);
        }
        /* The sounds a hit makes. Drawing and not simulation, but they
         * come off the firing weapon the same way and a save that lost
         * them would leave a silent impact. */
        h = TAK_HashStr(h, p[i].hit_sound_class);
        h = TAK_HashStr(h, p[i].hit_sound);
        h = TAK_HashStr(h, p[i].water_sound);
        /* A wandering shot's run. Its art slots are a cache in first
         * use order, so only the picture and hold it is at go in. */
        if (p[i].wander) {
            h = TAK_HashI32(h, 0x300 | p[i].wander);
            h = TAK_HashI32(h, p[i].wander_steps);
            h = TAK_HashI32(h, p[i].wander_hold);
            h = TAK_HashI32(h, p[i].wander_pic);
            h = TAK_HashI32(h, p[i].wander_x_fp);
            h = TAK_HashI32(h, p[i].wander_y_fp);
            h = TAK_HashI32(h, p[i].wander_vx_fp);
            h = TAK_HashI32(h, p[i].wander_vy_fp);
            h = TAK_HashI32(h, p[i].wander_base_vx);
            h = TAK_HashI32(h, p[i].wander_base_vy);
            h = TAK_HashF32(h, p[i].wander_amp_x);
            h = TAK_HashF32(h, p[i].wander_amp_y);
            h = TAK_HashU32(h, p[i].wander_seed);
            h = TAK_HashI32(h, p[i].wander_left);
            h = TAK_HashI32(h, p[i].wander_turn);
            h = TAK_HashI32(h, p[i].wander_every);
        }
    }
    return h;
}

/* Corpses count down in seconds rather than minutes, so a save has to
 * catch those counters mid flight and the hash has to see them. */
static uint32_t hash_features(uint32_t h, const GameWorld *w) {
    h = TAK_HashI32(h, w->feature_count);
    int count = w->features ? w->feature_count : 0;
    for (int i = 0; i < count; i++) {
        const struct MapFeature *f = &w->features[i];
        h = TAK_HashI32(h, f->feat_id);
        h = TAK_HashI32(h, f->tile_x);
        h = TAK_HashI32(h, f->tile_z);
        h = TAK_HashI32(h, f->global_idx);
        h = TAK_HashI32(h, f->world_x);
        h = TAK_HashI32(h, f->world_y);
        h = TAK_HashI32(h, f->heading);
        h = TAK_HashI32(h, f->pitch);
        h = TAK_HashI32(h, f->roll);
        h = TAK_HashI32(h, f->color_idx);
        h = TAK_HashI32(h, f->decompose_ticks);
        h = TAK_HashI32(h, f->sink_ticks);
        if (f->facing) h = TAK_HashI32(h, 0x100 | f->facing);
        /* Blast damage, a death or a burn, once one has begun. */
        if (f->damage_taken || f->fx || f->fx_serial) {
            h = TAK_HashI32(h, f->damage_taken);
            h = TAK_HashI32(h, f->fx);
            h = TAK_HashI32(h, f->spark);
            h = TAK_HashI32(h, f->anim_on | (f->front_on << 1) | (f->back_on << 2));
            h = TAK_HashI32(h, f->anim_frame);
            h = TAK_HashI32(h, f->anim_wait);
            h = TAK_HashI32(h, f->front_frame);
            h = TAK_HashI32(h, f->front_wait);
            h = TAK_HashI32(h, f->back_frame);
            h = TAK_HashI32(h, f->back_wait);
            h = TAK_HashU32(h, f->fx_serial);
        }
        if (f->rubble) h = TAK_HashI32(h, 0x400);
        if (f->sparks) h = TAK_HashI32(h, 0x800 | f->sparks);
        if (f->swept) h = TAK_HashI32(h, 0x1000 | f->swept);
        if (f->sea) {
            h = TAK_HashI32(h, 0x2000);
            h = TAK_HashI32(h, f->sea_lift);
            h = TAK_HashI32(h, f->sea_fade);
        }
    }
    /* The wind and the frames the scenery keeps, where a map blows or
     * a feature has been set to work. */
    if (w->wind_min || w->wind_max || w->feat_fx_serial) {
        h = TAK_HashU32(h, w->feat_frame);
        h = TAK_HashU32(h, w->feat_fx_serial);
        h = TAK_HashI32(h, w->wind_min);
        h = TAK_HashI32(h, w->wind_max);
        h = TAK_HashI32(h, w->wind_speed);
        h = TAK_HashI32(h, w->wind_heading);
        h = TAK_HashI32(h, w->wind_x);
        h = TAK_HashI32(h, w->wind_z);
        h = TAK_HashU32(h, w->wind_next_frame);
        h = TAK_HashI32(h, w->wind_changed);
        h = TAK_HashU32(h, w->wind_rand);
    }
    return h;
}

/* Every player's layer, not just the local one. Fog is history, not a
 * function of the present, and the AI, the minimap and line of sight
 * gating all read layers the human never sees. */
static uint32_t hash_fog(uint32_t h, const GameWorld *w) {
    h = TAK_HashI32(h, w->fog_w);
    h = TAK_HashI32(h, w->fog_h);
    h = TAK_HashI32(h, w->fog_cell_px);
    size_t cells = (size_t)(w->fog_w > 0 ? w->fog_w : 0) *
                   (size_t)(w->fog_h > 0 ? w->fog_h : 0);
    for (int p = 1; p <= TAK_MAX_PLAYERS; p++) {
        const uint8_t *layer = w->fog_layers[p];
        h = TAK_HashI32(h, layer ? 1 : 0);
        if (layer && cells) h = TAK_HashBytes(h, layer, cells);
    }
    return h;
}

static uint32_t hash_economy(uint32_t h, const GameWorld *w) {
    const EconomyState *eco = &w->economy;
    h = TAK_HashI32(h, eco->active_count);
    for (int i = 0; i < TAK_MAX_PLAYERS; i++) {
        const PlayerEconomy *e = &eco->players[i];
        h = TAK_HashF32(h, e->mana);
        h = TAK_HashI32(h, e->max_mana);
        h = TAK_HashF32(h, e->regen_per_sec);
        h = TAK_HashI32(h, e->spent_last_sec);
        h = TAK_HashI32(h, e->earned_last_sec);
        h = TAK_HashF32(h, e->earned_accum);
        h = TAK_HashF32(h, e->spent_accum);
        h = TAK_HashI32(h, e->ticks_since_window_reset);
        h = TAK_HashF32(h, e->share);
        h = TAK_HashF32(h, e->demand_accum);
    }
    return h;
}

/* World scalars and the per player tallies. The camera is not here:
 * two lockstep peers are entitled to be looking at different parts of
 * the map, and world->occ_version is not here either because a load
 * bumps it on purpose to invalidate the clearance cache.
 *
 * skirmish_local_result and skirmish_end_reason are not here either.
 * They are this machine's own verdict, read off the seat it plays, so
 * the seat that was beaten holds a defeat while the seats still
 * fighting hold nothing. Two peers are entitled to differ there, and
 * the outcome they must agree on, game over, the winning team and the
 * tick it ended, is hashed above. */
static uint32_t hash_world(uint32_t h, const GameWorld *w) {
    h = TAK_HashI32(h, w->skirmish_elapsed_ticks);
    h = TAK_HashI32(h, w->skirmish_game_over);
    h = TAK_HashI32(h, w->skirmish_winner_team);
    h = TAK_HashI32(h, w->skirmish_end_tick);
    h = TAK_HashI32(h, w->skirmish_stats_open);
    h = TAK_HashI32(h, w->mission_elapsed_ticks);
    h = TAK_HashI32(h, w->mission_objectives_satisfied);
    h = TAK_HashI32(h, w->mission_victory);
    h = TAK_HashI32(h, w->mission_defeat);
    for (int i = 0; i < TAK_MISSION_MAX_CONDITIONS; i++) {
        h = TAK_HashI32(h, w->mission_cond_met[i]);
        h = TAK_HashI32(h, w->mission_cond_celebrated[i]);
    }
    for (int i = 0; i < w->mission.objective_count; i++)
        h = TAK_HashI32(h, w->mission.objectives[i].kills);
    h = TAK_HashI32(h, w->water_height);
    /* Diplomacy and resignation. They arrive as commands every machine
     * applies, so two peers agree about them, and they decide who
     * shoots whom, who sees what and who is counted out. */
    for (int a = 0; a <= TAK_MAX_PLAYERS; a++) {
        h = TAK_HashI32(h, w->resigned[a]);
        for (int b = 0; b <= TAK_MAX_PLAYERS; b++) {
            h = TAK_HashI32(h, w->allied[a][b]);
            h = TAK_HashI32(h, w->share_vision[a][b]);
            h = TAK_HashI32(h, w->share_units[a][b]);
            h = TAK_HashI32(h, w->share_mana[a][b]);
        }
    }
    /* Who plays each seat, a person or the computer. A seat changes
     * hands mid match through a command every machine applies. */
    for (int p = 0; p < TAK_MAX_PLAYERS; p++)
        h = TAK_HashI32(h, (int32_t)w->cfg.players[p].kind);
    /* What the console's commands changed, and the two room options
     * they can turn mid battle. */
    h = TAK_HashI32(h, w->cfg.line_of_sight);
    h = TAK_HashI32(h, w->cfg.map_revealed);
    /* The remastered rules decide what breaks, blocks and burns. */
    if (TAK_Rules_On(&w->cfg, TAK_ENH_REMASTERED)) h = TAK_HashI32(h, 0x52454d53);
    /* The other enhancements, only when there are any, so a battle on the
     * original's rules, or the remastered ones alone, hashes as before. */
    uint32_t enh = TAK_Rules_SimMask(w->cfg.enhancements) & ~(1u << TAK_ENH_REMASTERED);
    if (enh) h = TAK_HashU32(TAK_HashI32(h, 0x454e4843), enh);
    h = TAK_HashI32(h, w->console.double_shot);
    h = TAK_HashI32(h, w->console.half_shot);
    for (int p = 0; p <= TAK_MAX_PLAYERS; p++) {
        h = TAK_HashI32(h, w->console.radar[p]);
        h = TAK_HashI32(h, w->console.view[p]);
        h = TAK_HashF32(h, w->console.share_limit[p]);
        h = TAK_HashF32(h, w->console.share_pct[p]);
        h = TAK_HashI32(h, w->console.called[p]);
    }
    for (int p = 0; p <= TAK_MAX_PLAYERS; p++) {
        const PlayerBattleStats *s = &w->stats[p];
        h = TAK_HashI32(h, s->units_built);
        h = TAK_HashI32(h, s->kills);
        h = TAK_HashI32(h, s->losses);
        h = TAK_HashI32(h, s->score);
        h = TAK_HashI32(h, s->eliminated);
        h = TAK_HashI32(h, s->last_alive_tick);
    }
    return h;
}

static uint32_t g_hash_calls;
uint32_t TAK_SimHashDebugCalls(void) { return g_hash_calls; }

uint32_t TAK_SimHash(void) {
    g_hash_calls++;
    const GameWorld *w = World_Get();
    if (!w) return 0;
    uint32_t h = TAK_SIM_HASH_SEED;
    h = hash_world(h, w);
    /* The simulation generator. Every unit script's RAND draws from it. */
    h = TAK_HashU32(h, World_RandState());
    h = hash_units(h);
    h = hash_projectiles(h);
    h = hash_features(h, w);
    h = hash_fog(h, w);
    h = hash_economy(h, w);
    h = TAK_SimHash_AI(h);
    h = TAK_SimHash_Mission(h);
    h = TAK_SimHash_Scenario(h);
    return h;
}
