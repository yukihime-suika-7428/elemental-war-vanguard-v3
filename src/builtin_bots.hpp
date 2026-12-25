#pragma once
#include "common.hpp"
#include <cmath>
#include <unordered_map>

namespace elemwar {

// Helper: find best push direction from `from` that knocks nearby enemies into CLIFF (or disrupts most enemies)
inline bool find_best_push_dir(const MapData& map, const UnitObs& me, Vec2& out_dir, int& out_score) {
    out_score = 0;
    if (me.push_cd > 0 || me.visible_enemies.empty()) return false;
    // Check 16 candidate directions
    float cos_half = std::cos(75.f * PI_F / 180.f);
    for (int k = 0; k < 16; ++k) {
        float ang = k * (2.f * PI_F / 16.f);
        Vec2 pdir{std::cos(ang), std::sin(ang)};
        int sc = 0;
        for (const auto& e : me.visible_enemies) {
            Vec2 rel = e.pos - me.pos;
            float r = rel.len();
            if (r > 3.7f) continue;
            if (r > 1.5f && dot(rel.norm(), pdir) < cos_half) continue;
            if (!has_los(map, me.pos, e.pos)) continue;
            sc += 10;
            if (e.charge_ticks > 0) sc += 15; // interrupt fire charge!
            if (e.cls == UnitClass::FIRE || e.cls == UnitClass::ICE) sc += 6;
            // Trace the push path: massive bonus if cliff kill or wall slam!
            for (int st = 1; st * 0.5f <= elemwar::PUSH_DISTANCE; ++st) {
                Vec2 q = e.pos + pdir * (st * 0.5f);
                Tile t = map.at_pos(q);
                if (t == Tile::CLIFF) { sc += 100; break; }
                if (t == Tile::WALL)  { sc += 14;  break; }
            }
        }
        if (sc > out_score) {
            out_score = sc;
            out_dir = pdir;
        }
    }
    return out_score >= 16; // Push if cliff kill, charge interrupt, or >=2 enemies hit!
}

// Helper: simple obstacle-aware steering toward target (tries direct + +/-30/60/90 deg)
inline Vec2 steer_toward(const MapData& map, Vec2 pos, Vec2 goal) {
    Vec2 base = (goal - pos);
    if (base.len2() < 1e-4f) return {0.f, 0.f};
    base = base.norm();
    const float angles[9] = {0.f, 0.45f, -0.45f, 0.9f, -0.9f, 1.35f, -1.35f, 1.9f, -1.9f};
    for (float a : angles) {
        float ca = std::cos(a), sa = std::sin(a);
        Vec2 d{base.x * ca - base.y * sa, base.x * sa + base.y * ca};
        Vec2 p1 = pos + d * 1.4f;
        Vec2 p2 = pos + d * 2.6f;
        if (map.at_pos(p1) == Tile::OPEN && map.at_pos(p2) == Tile::OPEN) return d;
    }
    return base;
}

class ArchetypeBot : public IBot {
    std::string bot_name;
    Roster roster;
    float melee_aggro = 1.0f;
    bool build_relay = true;

    // Track enemy velocity from 0.3s-delayed sightings for lead prediction!
    struct Track { Vec2 pos{}; Vec2 vel{}; int tick = -999; };
    std::unordered_map<int, Track> enemy_tracks;

    Vec2 predict_pos(const Sighting& e, float extra_lead_sec) const {
        auto it = enemy_tracks.find(e.unit_id);
        if (it == enemy_tracks.end()) return e.pos;
        // Compensate for 0.3s observation delay + projectile/fuse lead time!
        float lead = (OBS_DELAY_TICKS * DT) + extra_lead_sec;
        Vec2 p = e.pos + it->second.vel * lead;
        p.x = std::clamp(p.x, 1.5f, MAP_W - 1.5f);
        p.y = std::clamp(p.y, 1.5f, MAP_H - 1.5f);
        return p;
    }

public:
    ArchetypeBot(std::string nm, Roster r, float aggro = 1.0f, bool relay = true)
        : bot_name(std::move(nm)), roster(r), melee_aggro(aggro), build_relay(relay) {
        roster.normalize();
    }

    std::string name() const override { return bot_name; }
    Roster choose_roster(const MapData&, int) override { return roster; }

    std::vector<UnitCmd> decide(const MapData& map, const TeamObs& obs) override {
        if (obs.tick <= 1) enemy_tracks.clear();
        // Update enemy velocity estimates from delayed sightings
        for (const auto& u : obs.my_units) {
            for (const auto& e : u.visible_enemies) {
                auto it = enemy_tracks.find(e.unit_id);
                if (it == enemy_tracks.end()) {
                    enemy_tracks[e.unit_id] = {e.pos, {0.f, 0.f}, e.tick};
                } else if (e.tick > it->second.tick) {
                    float dt_s = (float)(e.tick - it->second.tick) * DT;
                    Vec2 raw_v = (e.pos - it->second.pos) * (1.f / std::max(0.1f, dt_s));
                    float spd = raw_v.len();
                    if (spd > 7.5f) raw_v = raw_v * (7.5f / spd); // cap dash outliers
                    it->second.vel = it->second.vel * 0.35f + raw_v * 0.65f;
                    it->second.pos = e.pos;
                    it->second.tick = e.tick;
                }
            }
        }

        std::vector<UnitCmd> cmds;
        cmds.reserve(obs.my_units.size());
        Vec2 enemy_spawn = (obs.team == 0) ? map.spawn_red : map.spawn_blue;
        Vec2 my_spawn    = (obs.team == 0) ? map.spawn_blue : map.spawn_red;

        // Collect watchtowers we don't own yet
        std::vector<Vec2> contest_towers;
        for (const auto& tw : obs.towers) {
            if (tw.is_watchtower && tw.owner != obs.team) contest_towers.push_back(tw.pos);
        }
        if (contest_towers.empty()) contest_towers.push_back(obs.zone_center);

        // Count existing own temp towers to space out Scout building
        std::vector<Vec2> own_towers;
        for (const auto& tw : obs.towers)
            if (tw.owner == obs.team) own_towers.push_back(tw.pos);

        for (size_t idx = 0; idx < obs.my_units.size(); ++idx) {
            const UnitObs& u = obs.my_units[idx];
            UnitCmd cmd;
            cmd.unit_id = u.id;

            if (u.freeze_timer > 0) {
                cmds.push_back(cmd);
                continue;
            }

            // Storm safety pull!
            float zdist = dist(u.pos, obs.zone_center);
            if (zdist > obs.zone_radius - 3.5f) {
                Vec2 dir = steer_toward(map, u.pos, obs.zone_center);
                cmd.type = (u.cls == UnitClass::MELEE && (u.dash_cd == 0 || u.dash_recast_timer > 0) && zdist > obs.zone_radius + 1.f)
                               ? CmdType::DASH : CmdType::MOVE;
                cmd.dx = dir.x; cmd.dy = dir.y;
                cmds.push_back(cmd);
                continue;
            }

            // Find best enemy sighting for this unit
            const Sighting* nearest = nullptr;
            float best_d = 1e9f;
            const Sighting* best_fire_tgt = nullptr;
            float best_fire_score = -1e9f;
            const Sighting* best_ice_tgt = nullptr;
            float best_ice_score = -1e9f;
            const Sighting* best_melee_dive = nullptr;
            float best_dive_score = -1e9f;

            for (const auto& e : u.visible_enemies) {
                float d = dist(u.pos, e.pos);
                if (d < best_d) { best_d = d; nearest = &e; }
                bool los = has_los(map, u.pos, e.pos);

                if (u.cls == UnitClass::FIRE && d <= 18.f && los) {
                    float sc = 30.f - d * 0.8f;
                    if (e.aura == Element::ICE || e.freeze_timer > 0) sc += 55.f; // 2.0x MELT priority!
                    else if (e.aura == Element::WATER) sc += 28.f;                // 1.5x VAPORIZE!
                    if (e.hp <= 46.f) sc += 20.f;
                    if (sc > best_fire_score) { best_fire_score = sc; best_fire_tgt = &e; }
                }
                if (u.cls == UnitClass::ICE && d >= 3.6f && d <= 16.f) {
                    float sc = 25.f - d * 0.5f;
                    if (e.aura == Element::WATER) sc += 50.f; // FREEZE!
                    else if (e.aura == Element::FIRE) sc += 24.f;
                    // Bonus for clustered enemies
                    for (const auto& e2 : u.visible_enemies)
                        if (e2.unit_id != e.unit_id && dist(e.pos, e2.pos) <= 3.1f) sc += 16.f;
                    if (sc > best_ice_score) { best_ice_score = sc; best_ice_tgt = &e; }
                }
                if (u.cls == UnitClass::MELEE && d <= 20.f) {
                    float sc = 30.f - d * 1.1f;
                    if (e.cls == UnitClass::FIRE) sc += 18.f;
                    if (e.cls == UnitClass::ICE)  sc += 14.f;
                    if (e.cls == UnitClass::SCOUT) sc += 10.f;
                    if (e.charge_ticks > 0) sc += 16.f;
                    if (e.hp < 80.f) sc += 12.f;
                    if (sc > best_dive_score) { best_dive_score = sc; best_melee_dive = &e; }
                }
            }

            // Default rally objective: watchtower -> zone center -> enemy spawn
            Vec2 rally = contest_towers[u.id % contest_towers.size()];
            if (obs.tick > 450 && dist(rally, obs.zone_center) > obs.zone_radius - 5.f) rally = obs.zone_center;

            if (u.cls == UnitClass::SCOUT) {
                // Build relay tower at strategic mid-distance if none nearby
                if (build_relay && !u.built_tower && obs.tick >= 35) {
                    float min_tw = 1e9f;
                    for (Vec2 tp : own_towers) min_tw = std::min(min_tw, dist(u.pos, tp));
                    float d_sp = dist(u.pos, my_spawn);
                    if (u.build_ticks > 0 || (d_sp >= 16.f && min_tw >= 20.f && best_d > 9.f)) {
                        cmd.type = CmdType::BUILD_TOWER;
                        cmds.push_back(cmd);
                        continue;
                    }
                }
                // Attack enemy temp tower or weak enemy if safe, otherwise scout watchtower/flank
                if (nearest && best_d <= 12.0f && has_los(map, u.pos, nearest->pos) && u.atk_cd <= 0.f) {
                    Vec2 pred = predict_pos(*nearest, best_d / 28.f);
                    cmd.type = CmdType::ATTACK;
                    cmd.tx = pred.x; cmd.ty = pred.y;
                } else if (nearest && best_d < 7.5f) {
                    Vec2 away = steer_toward(map, u.pos, u.pos + (u.pos - nearest->pos).norm() * 8.f);
                    cmd.type = CmdType::MOVE; cmd.dx = away.x; cmd.dy = away.y;
                } else {
                    Vec2 tgt = (obs.tick < 220) ? rally : (nearest ? nearest->pos : enemy_spawn);
                    Vec2 d = steer_toward(map, u.pos, tgt);
                    cmd.type = CmdType::MOVE; cmd.dx = d.x; cmd.dy = d.y;
                }
            } else if (u.cls == UnitClass::MELEE) {
                // 1) Check high-value directional PUSH (cliff kill / charge interrupt / multi-hit!)
                Vec2 pdir{};
                int pscore = 0;
                if (find_best_push_dir(map, u, pdir, pscore)) {
                    cmd.type = CmdType::PUSH;
                    cmd.dx = pdir.x; cmd.dy = pdir.y;
                    cmds.push_back(cmd);
                    continue;
                }
                // 2) Hit-and-run: if low HP (<38%) and FREE 2nd dash ready, dash back out toward safety!
                if (u.hp < u.max_hp * 0.38f && u.dash_recast_timer > 0 && nearest && best_d < 8.f) {
                    Vec2 esc = steer_toward(map, u.pos, my_spawn);
                    cmd.type = CmdType::DASH; cmd.dx = esc.x; cmd.dy = esc.y;
                    cmds.push_back(cmd);
                    continue;
                }
                // 3) Close melee slash!
                if (nearest && best_d <= 3.05f && u.atk_cd <= 0.f && has_los(map, u.pos, nearest->pos)) {
                    cmd.type = CmdType::ATTACK;
                    cmd.target_id = nearest->unit_id;
                    cmds.push_back(cmd);
                    continue;
                }
                // 4) 2-stage DASH engage onto ranged backline / gap-close!
                const Sighting* dive = best_melee_dive ? best_melee_dive : nearest;
                if (dive) {
                    float dd = dist(u.pos, dive->pos);
                    bool can_dash = (u.dash_cd == 0 || u.dash_recast_timer > 0);
                    float engage_max = (u.dash_recast_timer > 0) ? DASH_DISTANCE+2.f : ((2.f*DASH_DISTANCE-.2f) * melee_aggro);
                    if (can_dash && dd >= 4.8f && dd <= engage_max) {
                        Vec2 d = steer_toward(map, u.pos, dive->pos);
                        cmd.type = CmdType::DASH; cmd.dx = d.x; cmd.dy = d.y;
                    } else {
                        Vec2 d = steer_toward(map, u.pos, dive->pos);
                        cmd.type = CmdType::MOVE; cmd.dx = d.x; cmd.dy = d.y;
                    }
                } else {
                    Vec2 d = steer_toward(map, u.pos, rally);
                    cmd.type = CmdType::MOVE; cmd.dx = d.x; cmd.dy = d.y;
                }
            } else if (u.cls == UnitClass::FIRE) {
                if (best_fire_tgt && u.atk_cd <= 0.f) {
                    Vec2 pred = predict_pos(*best_fire_tgt, dist(u.pos, best_fire_tgt->pos) / 32.f);
                    float d = dist(u.pos, pred);
                    int need_charge = (d <= 10.f) ? 0 : (int)std::ceil((d - 10.f) / 8.f * 15.f);
                    int want_charge = std::max(need_charge, (best_fire_tgt->aura == Element::ICE || best_fire_tgt->freeze_timer > 0) ? 12 : (d > 12.f ? 14 : 6));
                    if (u.charge_ticks >= want_charge || (d < 5.5f && u.charge_ticks >= need_charge)) {
                        cmd.type = CmdType::RELEASE;
                        cmd.tx = pred.x; cmd.ty = pred.y;
                    } else {
                        cmd.type = CmdType::CHARGE;
                        cmd.tx = pred.x; cmd.ty = pred.y;
                        if (nearest && best_d < 9.f) {
                            Vec2 k = (u.pos - nearest->pos).norm();
                            cmd.dx = k.x; cmd.dy = k.y;
                        }
                    }
                } else if (nearest && best_d < 8.f) {
                    Vec2 k = steer_toward(map, u.pos, u.pos + (u.pos - nearest->pos).norm() * 8.f);
                    cmd.type = CmdType::MOVE; cmd.dx = k.x; cmd.dy = k.y;
                } else {
                    Vec2 tgt = nearest ? predict_pos(*nearest, 0.2f) : rally;
                    Vec2 d = steer_toward(map, u.pos, tgt);
                    cmd.type = CmdType::MOVE; cmd.dx = d.x; cmd.dy = d.y;
                }
            } else if (u.cls == UnitClass::ICE) {
                if (best_ice_tgt && u.atk_cd <= 0.f) {
                    Vec2 pred = predict_pos(*best_ice_tgt, 0.5f); // 0.3s delay + 0.5s lob flight lead!
                    cmd.type = CmdType::ATTACK;
                    cmd.tx = pred.x; cmd.ty = pred.y;
                } else if (nearest && best_d < 7.5f) {
                    Vec2 k = steer_toward(map, u.pos, u.pos + (u.pos - nearest->pos).norm() * 8.f);
                    cmd.type = CmdType::MOVE; cmd.dx = k.x; cmd.dy = k.y;
                } else {
                    Vec2 tgt = nearest ? predict_pos(*nearest, 0.3f) : rally;
                    Vec2 d = steer_toward(map, u.pos, tgt);
                    cmd.type = CmdType::MOVE; cmd.dx = d.x; cmd.dy = d.y;
                }
            } else if (u.cls == UnitClass::WATER) {
                // Reworked WATER AI: predict enemy positions 0.6s ahead (0.1s channel + 0.5s fuse + 0.3s delay),
                // pick the best secret spray direction hitting the highest-value cluster, deploy, then kite during 3.0s CD!
                if (u.water_channel_ticks > 0) {
                    cmd.type = CmdType::IDLE; // finish 0.1s stationary channel
                } else if (u.atk_cd <= 0.f && !u.visible_enemies.empty()) {
                    Vec2 best_aim{};
                    float best_score = 0.f;
                    float cos_half = std::cos(38.f * PI_F / 180.f);
                    // Candidate directions toward predicted enemy positions within 12.5u
                    for (const auto& cand : u.visible_enemies) {
                        Vec2 cp = predict_pos(cand, 0.6f);
                        Vec2 rel0 = cp - u.pos;
                        float r0 = rel0.len();
                        if (r0 > 13.5f || r0 < 0.1f) continue;
                        Vec2 dir = rel0.norm();
                        float sc = 0.f;
                        for (const auto& e : u.visible_enemies) {
                            Vec2 ep = predict_pos(e, 0.6f);
                            Vec2 rel = ep - u.pos;
                            float r = rel.len();
                            if (r <= 12.4f && (r < 0.9f || dot(rel.norm(), dir) >= cos_half) && has_los(map, u.pos, ep)) {
                                sc += 20.f;
                                if (e.cls == UnitClass::MELEE) sc += 16.f; // punish Melee divers!
                                if (e.aura == Element::ICE) sc += 28.f;    // FREEZE combo!
                                if (e.aura == Element::FIRE) sc += 10.f;
                            }
                        }
                        if (sc > best_score) { best_score = sc; best_aim = dir; }
                    }
                    if (best_score >= 18.f) {
                        cmd.type = CmdType::ATTACK;
                        cmd.tx = u.pos.x + best_aim.x * 8.f;
                        cmd.ty = u.pos.y + best_aim.y * 8.f;
                    } else {
                        Vec2 tgt = nearest ? predict_pos(*nearest, 0.2f) : rally;
                        Vec2 d = steer_toward(map, u.pos, tgt);
                        cmd.type = CmdType::MOVE; cmd.dx = d.x; cmd.dy = d.y;
                    }
                } else if (nearest && best_d < 8.5f) {
                    // Kite safely during 3.0s sprayer cooldown!
                    Vec2 k = steer_toward(map, u.pos, u.pos + (u.pos - nearest->pos).norm() * 8.f);
                    cmd.type = CmdType::MOVE; cmd.dx = k.x; cmd.dy = k.y;
                } else {
                    Vec2 tgt = nearest ? predict_pos(*nearest, 0.2f) : rally;
                    Vec2 d = steer_toward(map, u.pos, tgt);
                    cmd.type = CmdType::MOVE; cmd.dx = d.x; cmd.dy = d.y;
                }
            }

            cmds.push_back(cmd);
        }
        return cmds;
    }
};

// Dynamic Counter-Draft Bot: reads opponent's live picks during 1-2-2-...-2-1 Snake Draft
// and counters All-Melee (with Water+Ice+Melee peel) or All-Ranged (with Melee divers + Scout vision + Ice)!
class CounterDraftBot : public ArchetypeBot {
public:
    explicit CounterDraftBot(std::string nm = "CounterDraft_动态反选")
        : ArchetypeBot(std::move(nm), Roster{{6, 12, 12, 10, 10}}, 1.05f, true) {}

    std::vector<UnitClass> draft_pick(
        const MapData&, int, int /*turn*/, int pick_count,
        const Roster& my_cur, const Roster& opp_cur) override {
        int opp_total = 0;
        for (int c : opp_cur.counts) opp_total += c;

        // Baseline versatile target
        Roster target{{6, 12, 12, 10, 10}};
        if (opp_total >= 4) {
            float opp_melee_r = (float)opp_cur.counts[(int)UnitClass::MELEE] / (float)opp_total;
            float opp_ranged_r = (float)(opp_cur.counts[(int)UnitClass::FIRE] +
                                         opp_cur.counts[(int)UnitClass::ICE] +
                                         opp_cur.counts[(int)UnitClass::WATER]) / (float)opp_total;
            if (opp_melee_r >= 0.55f) {
                // Counter heavy/all melee: Fire melt burst + Ice freeze + Water traps + Melee peel + Scout vision!
                target = Roster{{6, 10, 15, 10, 9}};
            } else if (opp_ranged_r >= 0.78f && opp_cur.counts[(int)UnitClass::MELEE] <= 2) {
                // Counter pure/heavy ranged: fast Melee gap-closers into ICE's 5u minimum range + Scout vision!
                target = Roster{{6, 18, 10, 9, 7}};
            } else if (opp_cur.counts[(int)UnitClass::SCOUT] == 0 && opp_total >= 12) {
                // Opponent has zero Scouts -> win vision war easily with 7 Scouts + balanced core
                target = Roster{{7, 13, 12, 10, 8}};
            }
        }
        target.normalize();

        Roster cur = my_cur;
        std::vector<UnitClass> out;
        out.reserve(pick_count);
        for (int k = 0; k < pick_count; ++k) {
            int best_c = 1, best_def = -999;
            for (int c = 0; c < 5; ++c) {
                int def = target.counts[c] - cur.counts[c];
                if (def > best_def) { best_def = def; best_c = c; }
            }
            cur.counts[best_c]++;
            out.push_back((UnitClass)best_c);
        }
        return out;
    }
};

inline ArchetypeBot make_balanced_bot() {
    return ArchetypeBot("Balanced_均衡协同", Roster{{6, 12, 12, 10, 10}}, 1.0f, true);
}
inline ArchetypeBot make_vanguard_bot() {
    return ArchetypeBot("Vanguard_近战推崖", Roster{{6, 18, 10, 8, 8}}, 1.15f, true);
}
inline ArchetypeBot make_melt_bot() {
    return ArchetypeBot("Melt_冰火融化", Roster{{6, 8, 16, 11, 9}}, 0.90f, true);
}
inline CounterDraftBot make_counter_draft_bot() {
    return CounterDraftBot("CounterDraft_动态反选");
}
inline ArchetypeBot make_all_melee_bot() {
    return ArchetypeBot("AllMelee_全近战", Roster{{0, 50, 0, 0, 0}}, 1.15f, false);
}
inline ArchetypeBot make_all_ranged_bot() {
    return ArchetypeBot("AllRanged_全远程", Roster{{0, 0, 18, 16, 16}}, 0.90f, false);
}

} // namespace elemwar
