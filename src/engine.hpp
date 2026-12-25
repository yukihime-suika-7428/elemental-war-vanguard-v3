#pragma once
#include "common.hpp"
#include <deque>
#include <fstream>
#include <iomanip>
#include <queue>
#include <unordered_map>

namespace elemwar {

struct ReplayEvent {
    int tick = 0;
    std::string type; // "dash","push","melt","vap","rmelt","freeze","cliff_kill","kill","tower_built","tower_cap","tower_kill","net_break","fire_shot","ice_hit","water_spray","melee_hit"
    int actor = -1;
    int target = -1;
    int team = 0;
    float x = 0.f, y = 0.f, x2 = 0.f, y2 = 0.f;
    float val = 0.f;
};

struct Engine {
    MapData map;
    uint32_t seed = 42;
    int tick = 0;
    bool record_replay = false;
    std::string blue_name = "Blue", red_name = "Red";
    std::string blue_char = "", red_char = "";
    int first_pick_team = 0;
    Roster rosters[2];
    std::vector<DraftTurnLog> draft_log;

    std::vector<Unit> units;
    std::vector<Tower> towers;
    std::vector<Projectile> projs;
    std::vector<IceBoulder> boulders;
    std::vector<WaterSprayer> sprayers;
    int next_tower_id = 0;
    int next_proj_id = 0;
    int next_sprayer_id = 0;

    // Storm zone
    Vec2 zone_center{60.f, 40.f};
    float zone_radius = 74.f;

    // Fog-of-war per-unit local sighting memory & 0.3s (3-tick) delayed opponent observation snapshots!
    std::vector<std::unordered_map<int, Sighting>> unit_mem;
    struct DelayedEnemySnap {
        int tick = 0;
        std::array<std::vector<Sighting>, TEAM_SIZE> unit_sightings;
        std::vector<Tower> enemy_temp_towers;
        std::vector<SprayerObs> enemy_sprayers; // ALWAYS dir_known=false, dx=0, dy=0!
    };
    std::deque<DelayedEnemySnap> enemy_intel_hist[2];
    std::vector<std::pair<int, int>> active_links[2]; // tower id pairs connected this tick
    int prev_net_links[2] = {0, 0};

    TeamStats stats[2];

    // Replay buffers
    std::ostringstream replay_frames;
    bool first_frame = true;
    std::vector<ReplayEvent> tick_events;
    std::vector<ReplayEvent> all_highlights;

    void init(int map_id, uint32_t s, const Roster& r_blue, const Roster& r_red,
              bool swap_sides = false, bool rec = false,
              std::string bname = "Blue", std::string rname = "Red") {
        MapData mp = build_map(map_id);
        if (swap_sides) std::swap(mp.spawn_blue, mp.spawn_red);
        init_with_map(mp, s, r_blue, r_red, rec, std::move(bname), std::move(rname));
    }

    void init_with_map(const MapData& custom_map, uint32_t s, const Roster& r_blue, const Roster& r_red,
                       bool rec = false, std::string bname = "Blue", std::string rname = "Red") {
        seed = s;
        record_replay = rec;
        blue_name = std::move(bname);
        red_name = std::move(rname);
        map = custom_map;

        rosters[0] = r_blue; rosters[0].normalize();
        rosters[1] = r_red;  rosters[1].normalize();

        std::mt19937 rng(seed);
        std::uniform_real_distribution<float> zx(48.f, 72.f);
        std::uniform_real_distribution<float> zy(24.f, 56.f);
        // Pick an OPEN final zone center
        for (int tries = 0; tries < 40; ++tries) {
            Vec2 cand{zx(rng), zy(rng)};
            if (map.at_pos(cand) == Tile::OPEN) { zone_center = cand; break; }
        }
        zone_radius = 74.f;

        tick = 0;
        units.clear();
        towers.clear();
        projs.clear();
        boulders.clear();
        sprayers.clear();
        next_tower_id = 0;
        next_proj_id = 0;
        next_sprayer_id = 0;
        enemy_intel_hist[0].clear();
        enemy_intel_hist[1].clear();
        stats[0] = {}; stats[1] = {};
        prev_net_links[0] = prev_net_links[1] = 0;
        replay_frames.str(""); replay_frames.clear();
        first_frame = true;
        tick_events.clear();
        all_highlights.clear();

        // Spawn neutral watchtowers
        for (Vec2 wp : map.watchtowers) {
            Tower t;
            t.id = next_tower_id++;
            t.is_watchtower = true;
            t.owner = -1;
            t.pos = wp;
            t.hp = t.max_hp = 9999.f;
            t.vision = 20.f;
            t.relay = 30.f;
            towers.push_back(t);
        }

        // Spawn 50 units per team in crisp formation around spawn point
        for (int team = 0; team < 2; ++team) {
            Vec2 sp = (team == 0) ? map.spawn_blue : map.spawn_red;
            float dir_x = (sp.x < MAP_W * 0.5f) ? 1.f : -1.f;
            std::vector<UnitClass> lineup;
            // Frontline MELEE, mid WATER/ICE, back FIRE/SCOUT
            UnitClass order[5] = {UnitClass::MELEE, UnitClass::WATER, UnitClass::ICE, UnitClass::FIRE, UnitClass::SCOUT};
            for (UnitClass cls : order) {
                for (int k = 0; k < rosters[team].counts[(int)cls]; ++k) lineup.push_back(cls);
            }
            for (int i = 0; i < TEAM_SIZE; ++i) {
                int col = i / 10;      // 5 columns deep
                int row = i % 10;      // 10 rows tall
                Vec2 p{
                    std::clamp(sp.x + dir_x * (4.f - col * 1.9f), 2.5f, MAP_W - 2.5f),
                    std::clamp(sp.y + (row - 4.5f) * 2.0f, 2.5f, MAP_H - 2.5f)
                };
                // Nudge to open tile if needed
                if (map.at_pos(p) != Tile::OPEN) {
                    for (int r = 1; r <= 6; ++r) {
                        bool ok = false;
                        for (int dy = -r; dy <= r && !ok; ++dy)
                            for (int dx = -r; dx <= r && !ok; ++dx) {
                                Vec2 q{p.x + dx, p.y + dy};
                                if (map.at_pos(q) == Tile::OPEN) { p = q; ok = true; }
                            }
                        if (ok) break;
                    }
                }
                Unit u;
                u.id = team * TEAM_SIZE + i;
                u.team = team;
                u.cls = lineup[i];
                auto spec = get_spec(u.cls);
                u.pos = p;
                u.facing = {dir_x, 0.f};
                u.hp = u.max_hp = spec.hp;
                units.push_back(u);
            }
        }
        unit_mem.assign(units.size(), {});
        rebuild_networks_and_vision();
        if (record_replay) append_replay_frame();
    }

    bool is_walkable(Vec2 p) const {
        if (p.x < 1.2f || p.x > MAP_W - 1.2f || p.y < 1.2f || p.y > MAP_H - 1.2f) return false;
        return map.at_pos(p) == Tile::OPEN;
    }

    // Normal walking: slides along WALL, refuses to step into CLIFF
    void move_unit_safe(Unit& u, Vec2 dir, float dist_step) {
        if (dir.len2() < 1e-6f || dist_step <= 0.f) return;
        Vec2 nd = dir.norm();
        u.facing = nd;
        Vec2 cand = u.pos + nd * dist_step;
        if (is_walkable(cand)) { u.pos = cand; return; }
        Vec2 cx{u.pos.x + nd.x * dist_step, u.pos.y};
        if (is_walkable(cx)) { u.pos = cx; return; }
        Vec2 cy{u.pos.x, u.pos.y + nd.y * dist_step};
        if (is_walkable(cy)) { u.pos = cy; return; }
    }

    // MELEE Dash: stepped 0.25u along direction, stops before WALL or CLIFF edge (never self-suicides!)
    void dash_unit(Unit& u, Vec2 dir, float total_dist) {
        Vec2 nd = dir.norm();
        u.facing = nd;
        Vec2 start = u.pos;
        const float step = 0.25f;
        int n = (int)std::ceil(total_dist / step);
        for (int i = 0; i < n; ++i) {
            float d = std::min(step, total_dist - i * step);
            Vec2 nxt = u.pos + nd * d;
            if (!is_walkable(nxt)) break;
            u.pos = nxt;
        }
        tick_events.push_back({tick, "dash", u.id, -1, u.team, start.x, start.y, u.pos.x, u.pos.y, dist(start, u.pos)});
    }

    void kill_unit(Unit& victim, int killer_id, bool is_cliff) {
        if (!victim.alive) return;
        victim.alive = false;
        victim.hp = 0.f;
        int kteam = (killer_id >= 0 && killer_id < (int)units.size()) ? units[killer_id].team : (1 - victim.team);
        if (kteam != victim.team) {
            stats[kteam].kills++;
            if (is_cliff) stats[kteam].cliff_kills++;
            if (killer_id >= 0 && killer_id < (int)units.size()) {
                stats[kteam].kills_by_class[(int)units[killer_id].cls]++;
            }
        }
        ReplayEvent ev{tick, is_cliff ? "cliff_kill" : "kill", killer_id, victim.id, kteam, victim.pos.x, victim.pos.y, 0.f, 0.f, 0.f};
        tick_events.push_back(ev);
        if (is_cliff) all_highlights.push_back(ev);
    }

    // Apply damage + Elemental attachment & reactions!
    void deal_damage(Unit& victim, float base_dmg, Element elem, int attacker_id) {
        if (!victim.alive) return;
        int ateam = (attacker_id >= 0 && attacker_id < (int)units.size()) ? units[attacker_id].team : (1 - victim.team);
        float dmg = base_dmg;

        if (elem != Element::NONE) {
            if (victim.aura == Element::NONE || victim.aura == elem) {
                victim.aura = elem;
                victim.aura_timer = 40;
            } else {
                // Trigger Elemental Reaction & consume existing aura!
                Element prev = victim.aura;
                victim.aura = Element::NONE;
                victim.aura_timer = 0;
                if (prev == Element::WATER && elem == Element::FIRE) {
                    dmg *= 1.5f;
                    stats[ateam].vap_procs++;
                    tick_events.push_back({tick, "vap", attacker_id, victim.id, ateam, victim.pos.x, victim.pos.y, 0, 0, dmg});
                } else if (prev == Element::ICE && elem == Element::FIRE) {
                    dmg *= 2.0f;
                    victim.freeze_timer = 0; // shatter!
                    stats[ateam].melt_procs++;
                    ReplayEvent ev{tick, "melt", attacker_id, victim.id, ateam, victim.pos.x, victim.pos.y, 0, 0, dmg};
                    tick_events.push_back(ev);
                    if (dmg >= 70.f) all_highlights.push_back(ev);
                } else if (prev == Element::FIRE && elem == Element::ICE) {
                    dmg *= 1.5f;
                    stats[ateam].melt_procs++;
                    tick_events.push_back({tick, "rmelt", attacker_id, victim.id, ateam, victim.pos.x, victim.pos.y, 0, 0, dmg});
                } else if ((prev == Element::WATER && elem == Element::ICE) || (prev == Element::ICE && elem == Element::WATER)) {
                    if (victim.freeze_immune <= 0) {
                        victim.freeze_timer = 10;
                        victim.freeze_immune = 42; // 10 frozen + 32 immune
                        victim.charge_ticks = 0;
                        victim.build_ticks = 0;
                        victim.water_channel_ticks = 0;
                        stats[ateam].freeze_procs++;
                        tick_events.push_back({tick, "freeze", attacker_id, victim.id, ateam, victim.pos.x, victim.pos.y, 0, 0, 1.f});
                    }
                }
            }
        }

        // Also if target is currently FROZEN and hit by FIRE -> 2.0x MELT shatter!
        if (elem == Element::FIRE && victim.freeze_timer > 0) {
            dmg *= 2.0f;
            victim.freeze_timer = 0;
            stats[ateam].melt_procs++;
            ReplayEvent ev{tick, "melt", attacker_id, victim.id, ateam, victim.pos.x, victim.pos.y, 0, 0, dmg};
            tick_events.push_back(ev);
            if (dmg >= 70.f) all_highlights.push_back(ev);
        }

        float actual = std::min(victim.hp, dmg);
        victim.hp -= actual;
        victim.last_attacker = attacker_id;
        if (attacker_id >= 0 && attacker_id < (int)units.size()) {
            stats[ateam].total_damage += actual;
            stats[ateam].dmg_by_class[(int)units[attacker_id].cls] += actual;
        }
        if (victim.hp <= 0.f) kill_unit(victim, attacker_id, false);
    }

    // Forced knockback / directional push: CLIFF = instant death, WALL = stop + optional bonus dmg!
    void apply_knockback(Unit& victim, Vec2 dir, float kb_dist, int attacker_id, float wall_bonus = 0.f) {
        if (!victim.alive || kb_dist <= 0.f) return;
        Vec2 nd = dir.norm();
        const float step = 0.25f;
        int n = (int)std::ceil(kb_dist / step);
        for (int i = 0; i < n; ++i) {
            float d = std::min(step, kb_dist - i * step);
            Vec2 nxt = victim.pos + nd * d;
            Tile t = map.at_pos(nxt);
            if (t == Tile::CLIFF) {
                victim.pos = nxt;
                kill_unit(victim, attacker_id, true);
                return;
            }
            if (t == Tile::WALL || nxt.x < 1.1f || nxt.x > MAP_W - 1.1f || nxt.y < 1.1f || nxt.y > MAP_H - 1.1f) {
                if (wall_bonus > 0.f) deal_damage(victim, wall_bonus, Element::NONE, attacker_id);
                return;
            }
            victim.pos = nxt;
        }
    }

    void damage_tower(Tower& tw, float dmg, int attacker_id) {
        if (!tw.alive || tw.is_watchtower) return;
        tw.hp -= dmg;
        if (tw.hp <= 0.f) {
            tw.hp = 0.f;
            tw.alive = false;
            int ateam = (attacker_id >= 0 && attacker_id < (int)units.size()) ? units[attacker_id].team : (1 - tw.owner);
            stats[ateam].towers_destroyed++;
            ReplayEvent ev{tick, "tower_kill", attacker_id, tw.id, ateam, tw.pos.x, tw.pos.y, 0, 0, (float)tw.owner};
            tick_events.push_back(ev);
            all_highlights.push_back(ev);
        }
    }

    // Rebuild communication tower graph (BFS connected components) + update per-unit local sighting memory
    void rebuild_networks_and_vision() {
        for (int team = 0; team < 2; ++team) {
            active_links[team].clear();
            std::vector<int> tids;
            for (int i = 0; i < (int)towers.size(); ++i) {
                if (towers[i].alive && towers[i].owner == team) {
                    towers[i].net_comp = -1;
                    tids.push_back(i);
                }
            }
            std::unordered_map<int, std::vector<int>> adj;
            for (size_t a = 0; a < tids.size(); ++a) {
                for (size_t b = a + 1; b < tids.size(); ++b) {
                    const Tower& ta = towers[tids[a]];
                    const Tower& tb = towers[tids[b]];
                    float r = std::min(ta.relay, tb.relay);
                    if (dist2(ta.pos, tb.pos) <= r * r && has_los(map, ta.pos, tb.pos)) {
                        adj[tids[a]].push_back(tids[b]);
                        adj[tids[b]].push_back(tids[a]);
                        active_links[team].push_back({ta.id, tb.id});
                    }
                }
            }
            int comp = 0;
            for (int idx : tids) {
                if (towers[idx].net_comp != -1) continue;
                std::queue<int> q;
                q.push(idx);
                towers[idx].net_comp = comp;
                while (!q.empty()) {
                    int cur = q.front(); q.pop();
                    for (int nb : adj[cur]) {
                        if (towers[nb].net_comp == -1) {
                            towers[nb].net_comp = comp;
                            q.push(nb);
                        }
                    }
                }
                comp++;
            }
            // Detect network break event!
            if ((int)active_links[team].size() < prev_net_links[team]) {
                stats[1 - team].net_breaks_caused++;
                ReplayEvent ev{tick, "net_break", -1, -1, team, 60.f, 40.f, 0, 0, (float)active_links[team].size()};
                tick_events.push_back(ev);
                all_highlights.push_back(ev);
            }
            prev_net_links[team] = (int)active_links[team].size();
        }

        // Expire old memory & record direct self-sightings
        for (Unit& u : units) {
            if (!u.alive) continue;
            auto& mem = unit_mem[u.id];
            for (auto it = mem.begin(); it != mem.end(); ) {
                if (tick - it->second.tick > INTEL_TTL_TICKS || !units[it->first].alive)
                    it = mem.erase(it);
                else ++it;
            }
            float vr2 = get_spec(u.cls).vision;
            vr2 *= vr2;
            int enemy_base = (1 - u.team) * TEAM_SIZE;
            for (int j = 0; j < TEAM_SIZE; ++j) {
                const Unit& e = units[enemy_base + j];
                if (!e.alive) continue;
                if (dist2(u.pos, e.pos) <= vr2 && has_los(map, u.pos, e.pos)) {
                    mem[e.id] = {e.id, e.cls, e.pos, e.hp, e.max_hp, e.aura, e.freeze_timer, e.charge_ticks, tick};
                }
            }
        }

        // Tower-network vision aggregation per (team, component)
        for (int team = 0; team < 2; ++team) {
            std::unordered_map<int, std::unordered_map<int, Sighting>> comp_intel;
            int enemy_base = (1 - team) * TEAM_SIZE;
            // 1) Towers directly spot enemies inside their vision radius
            for (const Tower& tw : towers) {
                if (!tw.alive || tw.owner != team || tw.net_comp < 0) continue;
                float vr2 = tw.vision * tw.vision;
                for (int j = 0; j < TEAM_SIZE; ++j) {
                    const Unit& e = units[enemy_base + j];
                    if (!e.alive) continue;
                    if (dist2(tw.pos, e.pos) <= vr2 && has_los(map, tw.pos, e.pos)) {
                        comp_intel[tw.net_comp][e.id] = {e.id, e.cls, e.pos, e.hp, e.max_hp, e.aura, e.freeze_timer, e.charge_ticks, tick};
                    }
                }
            }
            // 2) Units inside any tower's relay range upload their sightings to that component
            std::vector<int> unit_comp(TEAM_SIZE, -1);
            int my_base = team * TEAM_SIZE;
            for (int i = 0; i < TEAM_SIZE; ++i) {
                const Unit& u = units[my_base + i];
                if (!u.alive) continue;
                for (const Tower& tw : towers) {
                    if (!tw.alive || tw.owner != team || tw.net_comp < 0) continue;
                    if (dist2(u.pos, tw.pos) <= tw.relay * tw.relay) {
                        unit_comp[i] = tw.net_comp;
                        auto& ci = comp_intel[tw.net_comp];
                        for (const auto& [eid, sg] : unit_mem[u.id]) {
                            auto it = ci.find(eid);
                            if (it == ci.end() || sg.tick > it->second.tick) ci[eid] = sg;
                        }
                        break;
                    }
                }
            }
            // 3) Broadcast component intel back to all units inside that network
            for (int i = 0; i < TEAM_SIZE; ++i) {
                if (unit_comp[i] < 0) continue;
                auto& mem = unit_mem[my_base + i];
                for (const auto& [eid, sg] : comp_intel[unit_comp[i]]) {
                    auto it = mem.find(eid);
                    if (it == mem.end() || sg.tick > it->second.tick) mem[eid] = sg;
                }
            }
            // 4) Peer-to-peer nearby ally sync (<= 8.0 units)
            float pr2 = PEER_SYNC_RANGE * PEER_SYNC_RANGE;
            auto snapshot_mem = unit_mem;
            for (int i = 0; i < TEAM_SIZE; ++i) {
                const Unit& a = units[my_base + i];
                if (!a.alive) continue;
                for (int j = i + 1; j < TEAM_SIZE; ++j) {
                    const Unit& b = units[my_base + j];
                    if (!b.alive) continue;
                    if (dist2(a.pos, b.pos) <= pr2) {
                        for (const auto& [eid, sg] : snapshot_mem[b.id]) {
                            auto it = unit_mem[a.id].find(eid);
                            if (it == unit_mem[a.id].end() || sg.tick > it->second.tick) unit_mem[a.id][eid] = sg;
                        }
                        for (const auto& [eid, sg] : snapshot_mem[a.id]) {
                            auto it = unit_mem[b.id].find(eid);
                            if (it == unit_mem[b.id].end() || sg.tick > it->second.tick) unit_mem[b.id][eid] = sg;
                        }
                    }
                }
            }

            // 5) Record current-tick legal enemy intel snapshot for 0.3s (OBS_DELAY_TICKS = 3) delayed delivery!
            DelayedEnemySnap snap;
            snap.tick = tick;
            for (int i = 0; i < TEAM_SIZE; ++i) {
                const Unit& u = units[my_base + i];
                if (!u.alive) continue;
                auto& dst = snap.unit_sightings[i];
                dst.reserve(unit_mem[u.id].size());
                for (const auto& [eid, sg] : unit_mem[u.id]) dst.push_back(sg);
            }
            // Enemy temp towers sighted by any friendly unit or tower right now
            for (const Tower& tw : towers) {
                if (!tw.alive || tw.is_watchtower || tw.owner != (1 - team)) continue;
                bool seen = false;
                for (int i = 0; i < TEAM_SIZE && !seen; ++i) {
                    const Unit& u = units[my_base + i];
                    if (!u.alive) continue;
                    float vr = get_spec(u.cls).vision;
                    if (dist2(u.pos, tw.pos) <= vr * vr && has_los(map, u.pos, tw.pos)) seen = true;
                }
                for (const Tower& ft : towers) {
                    if (seen) break;
                    if (ft.alive && ft.owner == team && dist2(ft.pos, tw.pos) <= ft.vision * ft.vision && has_los(map, ft.pos, tw.pos)) seen = true;
                }
                if (seen) snap.enemy_temp_towers.push_back(tw);
            }
            // Enemy deployed WaterSprayers sighted right now -> opponent sees position & fuse, NEVER spray direction!
            for (const WaterSprayer& sp : sprayers) {
                if (!sp.active || sp.team != (1 - team)) continue;
                bool seen = false;
                for (int i = 0; i < TEAM_SIZE && !seen; ++i) {
                    const Unit& u = units[my_base + i];
                    if (!u.alive) continue;
                    float vr = get_spec(u.cls).vision;
                    if (dist2(u.pos, sp.pos) <= vr * vr && has_los(map, u.pos, sp.pos)) seen = true;
                }
                for (const Tower& ft : towers) {
                    if (seen) break;
                    if (ft.alive && ft.owner == team && dist2(ft.pos, sp.pos) <= ft.vision * ft.vision && has_los(map, ft.pos, sp.pos)) seen = true;
                }
                if (seen) {
                    snap.enemy_sprayers.push_back({sp.id, sp.team, sp.pos, 0.f, 0.f, sp.fuse_ticks, false});
                }
            }
            auto& hist = enemy_intel_hist[team];
            if (!hist.empty() && hist.back().tick == tick) hist.back() = std::move(snap);
            else hist.push_back(std::move(snap));
            while ((int)hist.size() > OBS_DELAY_TICKS + 4) hist.pop_front();
        }
    }

    TeamObs build_obs(int team) const {
        TeamObs obs;
        obs.team = team;
        obs.tick = tick;
        obs.zone_center = zone_center;
        obs.zone_radius = zone_radius;
        int my_base = team * TEAM_SIZE;

        // Locate 0.3s-delayed (tick - OBS_DELAY_TICKS) opponent observation snapshot!
        const DelayedEnemySnap* delayed = nullptr;
        int target_t = std::max(0, tick - OBS_DELAY_TICKS);
        const auto& hist = enemy_intel_hist[team];
        for (auto it = hist.rbegin(); it != hist.rend(); ++it) {
            if (it->tick <= target_t) { delayed = &(*it); break; }
        }
        if (!delayed && !hist.empty()) delayed = &hist.front();

        // Own real-time units + 0.3s-delayed opponent sightings
        for (int i = 0; i < TEAM_SIZE; ++i) {
            const Unit& u = units[my_base + i];
            if (!u.alive) continue;
            UnitObs uo;
            uo.id = u.id; uo.cls = u.cls; uo.pos = u.pos;
            uo.hp = u.hp; uo.max_hp = u.max_hp;
            uo.atk_cd = u.atk_cd;
            uo.charge_ticks = u.charge_ticks; uo.build_ticks = u.build_ticks;
            uo.built_tower = u.built_tower;
            uo.dash_cd = u.dash_cd; uo.dash_recast_timer = u.dash_recast_timer; uo.push_cd = u.push_cd;
            uo.water_channel_ticks = u.water_channel_ticks;
            uo.aura = u.aura; uo.freeze_timer = u.freeze_timer; uo.slow_timer = u.slow_timer;
            for (const Tower& tw : towers) {
                if (tw.alive && tw.owner == team && dist2(u.pos, tw.pos) <= tw.relay * tw.relay) {
                    uo.in_network = true; break;
                }
            }
            if (delayed) {
                uo.visible_enemies = delayed->unit_sightings[i];
                for (const Tower& etw : delayed->enemy_temp_towers) {
                    float vr = get_spec(u.cls).vision;
                    if (dist2(u.pos, etw.pos) <= vr * vr && has_los(map, u.pos, etw.pos)) {
                        uo.visible_enemy_towers.push_back(etw.id);
                    }
                }
            }
            obs.my_units.push_back(std::move(uo));
        }
        // Watchtowers & own temp towers (real-time) + 0.3s-delayed sighted enemy temp towers
        for (const Tower& tw : towers) {
            if (!tw.alive) continue;
            if (tw.is_watchtower || tw.owner == team) obs.towers.push_back(tw);
        }
        if (delayed) {
            for (const Tower& etw : delayed->enemy_temp_towers) obs.towers.push_back(etw);
        }
        // Own WaterSprayers (real-time WITH secret direction!) + 0.3s-delayed enemy WaterSprayers (WITHOUT direction!)
        for (const WaterSprayer& sp : sprayers) {
            if (sp.active && sp.team == team) {
                obs.sprayers.push_back({sp.id, sp.team, sp.pos, sp.dir.x, sp.dir.y, sp.fuse_ticks, true});
            }
        }
        if (delayed) {
            for (const SprayerObs& esp : delayed->enemy_sprayers) obs.sprayers.push_back(esp);
        }
        return obs;
    }

    // Advance one simulation tick (0.1s)
    void step(const std::vector<UnitCmd>& blue_cmds, const std::vector<UnitCmd>& red_cmds) {
        tick++;
        tick_events.clear();

        // Map commands by unit_id
        std::array<UnitCmd, TEAM_SIZE * 2> cmds{};
        for (const auto& c : blue_cmds)
            if (c.unit_id >= 0 && c.unit_id < TEAM_SIZE) cmds[c.unit_id] = c;
        for (const auto& c : red_cmds)
            if (c.unit_id >= TEAM_SIZE && c.unit_id < TEAM_SIZE * 2) cmds[c.unit_id] = c;

        // 1. Tick timers & cooldowns
        for (Unit& u : units) {
            if (!u.alive) continue;
            u.anim_state = 0;
            float cd_step = (u.slow_timer > 0) ? 0.70f : 1.0f;
            if (u.atk_cd > 0.f) u.atk_cd = std::max(0.f, u.atk_cd - cd_step);
            if (u.dash_cd > 0) u.dash_cd--;
            if (u.push_cd > 0) u.push_cd--;
            if (u.dash_recast_timer > 0) {
                u.dash_recast_timer--;
                if (u.dash_recast_timer == 0) {
                    // Recast window expired without using 2nd dash -> shorter 5.0s cooldown!
                    u.dash_cd = 50;
                }
            }
            if (u.aura_timer > 0) {
                u.aura_timer--;
                if (u.aura_timer == 0) u.aura = Element::NONE;
            }
            if (u.freeze_timer > 0) u.freeze_timer--;
            if (u.freeze_immune > 0) u.freeze_immune--;
            if (u.slow_timer > 0) u.slow_timer--;

            // Complete finished 0.1s (1-tick) WATER deployable sprayer channel!
            if (u.cls == UnitClass::WATER && u.water_channel_ticks > 0) {
                if (u.freeze_timer > 0) {
                    u.water_channel_ticks = 0;
                } else {
                    u.water_channel_ticks--;
                    if (u.water_channel_ticks == 0) {
                        WaterSprayer sp;
                        sp.id = next_sprayer_id++;
                        sp.owner_id = u.id;
                        sp.team = u.team;
                        sp.pos = u.pos;
                        sp.dir = u.water_aim_dir.norm();
                        sp.fuse_ticks = 6; // Decremented to 5 at end of placement tick -> erupts exactly 0.5s (5 ticks) later!
                        sp.active = true;
                        sprayers.push_back(sp);
                        u.atk_cd = (float)get_spec(UnitClass::WATER).cd_ticks; // 3.0s = 30 ticks CD!
                        stats[u.team].sprayers_placed++;
                        tick_events.push_back({tick, "sprayer_place", u.id, sp.id, u.team, sp.pos.x, sp.pos.y,
                                               sp.pos.x + sp.dir.x * 3.f, sp.pos.y + sp.dir.y * 3.f, 0.f});
                    }
                }
            }
        }

        // 2. Process unit actions (randomized order per tick for tie-break fairness!)
        std::vector<int> order(units.size());
        for (size_t i = 0; i < units.size(); ++i) order[i] = (int)i;
        std::mt19937 trng(seed ^ (uint32_t)(tick * 2654435761u));
        std::shuffle(order.begin(), order.end(), trng);

        for (int uid : order) {
            Unit& u = units[uid];
            if (!u.alive) continue;
            if (u.freeze_timer > 0) {
                u.anim_state = 7;
                continue;
            }
            const UnitCmd& cmd = cmds[uid];
            auto spec = get_spec(u.cls);
            float spd = spec.speed * ((u.slow_timer > 0) ? 0.62f : 1.0f);

            // Cancel Scout building if command isn't BUILD_TOWER
            if (u.cls == UnitClass::SCOUT && cmd.type != CmdType::BUILD_TOWER) u.build_ticks = 0;

            // Cancel Fire charging if command isn't CHARGE or RELEASE
            if (u.cls == UnitClass::FIRE && cmd.type != CmdType::CHARGE && cmd.type != CmdType::RELEASE) u.charge_ticks = 0;

            switch (cmd.type) {
                case CmdType::IDLE:
                    break;

                case CmdType::MOVE: {
                    move_unit_safe(u, {cmd.dx, cmd.dy}, spd * DT);
                    u.anim_state = 1;
                    break;
                }

                case CmdType::DASH: {
                    if (u.cls == UnitClass::MELEE) {
                        bool can_first = (u.dash_cd == 0 && u.dash_recast_timer == 0);
                        bool can_second = (u.dash_recast_timer > 0);
                        if (can_first || can_second) {
                            Vec2 d = (Vec2{cmd.dx, cmd.dy}.len2() > 1e-6f) ? Vec2{cmd.dx, cmd.dy} : u.facing;
                            dash_unit(u, d, DASH_DISTANCE);
                            u.anim_state = 4;
                            stats[u.team].dashes_used++;
                            if (can_first) {
                                u.dash_recast_timer = 25; // 2.5s free 2nd dash window!
                            } else {
                                u.dash_recast_timer = 0;
                                u.dash_cd = DASH_COOLDOWN;
                                stats[u.team].free_second_dashes++;
                            }
                        } else if (Vec2{cmd.dx, cmd.dy}.len2() > 1e-6f) {
                            move_unit_safe(u, {cmd.dx, cmd.dy}, spd * DT);
                            u.anim_state = 1;
                        }
                    }
                    break;
                }

                case CmdType::PUSH: {
                    if (u.cls == UnitClass::MELEE && u.push_cd == 0) {
                        Vec2 pdir = (Vec2{cmd.dx, cmd.dy}.len2() > 1e-6f) ? Vec2{cmd.dx, cmd.dy}.norm() : u.facing.norm();
                        u.facing = pdir;
                        u.push_cd = PUSH_COOLDOWN;
                        u.anim_state = 5;
                        stats[u.team].pushes_used++;
                        float cos_half = std::cos(75.f * PI_F / 180.f);
                        int hits = 0;
                        int enemy_base = (1 - u.team) * TEAM_SIZE;
                        for (int j = 0; j < TEAM_SIZE; ++j) {
                            Unit& e = units[enemy_base + j];
                            if (!e.alive) continue;
                            Vec2 rel = e.pos - u.pos;
                            float r = rel.len();
                            if (r <= 3.8f && (r <= 1.5f || dot(rel.norm(), pdir) >= cos_half)) {
                                if (!has_los(map, u.pos, e.pos)) continue;
                                hits++;
                                e.charge_ticks = 0;
                                e.build_ticks = 0;
                                e.water_channel_ticks = 0;
                                deal_damage(e, 18.f, Element::NONE, u.id);
                                if (e.alive) apply_knockback(e, pdir, PUSH_DISTANCE, u.id, 8.f);
                            }
                        }
                        stats[u.team].push_hits += hits;
                        ReplayEvent pev{tick, "push", u.id, -1, u.team, u.pos.x, u.pos.y,
                                        u.pos.x + pdir.x * 4.2f, u.pos.y + pdir.y * 4.2f, (float)hits};
                        tick_events.push_back(pev);
                        if (hits >= 3) all_highlights.push_back(pev);
                    }
                    break;
                }

                case CmdType::BUILD_TOWER: {
                    if (u.cls == UnitClass::SCOUT && !u.built_tower) {
                        u.build_ticks++;
                        u.anim_state = 6;
                        if (u.build_ticks >= 30) {
                            u.build_ticks = 0;
                            u.built_tower = true;
                            Tower tw;
                            tw.id = next_tower_id++;
                            tw.is_watchtower = false;
                            tw.owner = u.team;
                            tw.pos = u.pos;
                            tw.hp = tw.max_hp = 120.f;
                            tw.vision = 14.f;
                            tw.relay = 26.f;
                            towers.push_back(tw);
                            stats[u.team].towers_built++;
                            tick_events.push_back({tick, "tower_built", u.id, tw.id, u.team, tw.pos.x, tw.pos.y, 0, 0, 0});
                        }
                    }
                    break;
                }

                case CmdType::CHARGE: {
                    if (u.cls == UnitClass::FIRE && u.atk_cd <= 0.f) {
                        u.charge_ticks = std::min(15, u.charge_ticks + 1);
                        if (Vec2{cmd.dx, cmd.dy}.len2() > 1e-6f) {
                            float cspd = 1.8f * ((u.slow_timer > 0) ? 0.65f : 1.0f);
                            move_unit_safe(u, {cmd.dx, cmd.dy}, cspd * DT);
                        }
                        if (Vec2{cmd.tx, cmd.ty}.len2() > 0.f) {
                            Vec2 aim = Vec2{cmd.tx, cmd.ty} - u.pos;
                            if (aim.len2() > 1e-6f) u.facing = aim.norm();
                        }
                        u.anim_state = 3;
                    }
                    break;
                }

                case CmdType::RELEASE:
                case CmdType::ATTACK: {
                    if (u.atk_cd > 0.f) {
                        // Allow moving if waiting on cooldown and dx,dy provided
                        if (Vec2{cmd.dx, cmd.dy}.len2() > 1e-6f) {
                            move_unit_safe(u, {cmd.dx, cmd.dy}, spd * DT);
                            u.anim_state = 1;
                        }
                        break;
                    }
                    if (u.cls == UnitClass::MELEE) {
                        // Melee basic slash: hit specified or nearest enemy/tower within 3.1
                        Unit* best_e = nullptr;
                        float best_d2 = spec.range * spec.range;
                        int enemy_base = (1 - u.team) * TEAM_SIZE;
                        for (int j = 0; j < TEAM_SIZE; ++j) {
                            Unit& e = units[enemy_base + j];
                            if (!e.alive) continue;
                            float d2 = dist2(u.pos, e.pos);
                            if (d2 <= best_d2 && has_los(map, u.pos, e.pos)) {
                                if (e.id == cmd.target_id || !best_e || d2 < best_d2) {
                                    best_e = &e; best_d2 = d2;
                                    if (e.id == cmd.target_id) break;
                                }
                            }
                        }
                        if (best_e) {
                            u.facing = (best_e->pos - u.pos).norm();
                            u.atk_cd = (float)spec.cd_ticks;
                            u.anim_state = 2;
                            deal_damage(*best_e, spec.damage, Element::NONE, u.id);
                            tick_events.push_back({tick, "melee_hit", u.id, best_e->id, u.team, u.pos.x, u.pos.y, best_e->pos.x, best_e->pos.y, spec.damage});
                        } else {
                            // Check nearby enemy temp tower
                            for (Tower& tw : towers) {
                                if (tw.alive && !tw.is_watchtower && tw.owner == (1 - u.team) && dist2(u.pos, tw.pos) <= 3.0f * 3.0f) {
                                    u.facing = (tw.pos - u.pos).norm();
                                    u.atk_cd = (float)spec.cd_ticks;
                                    u.anim_state = 2;
                                    damage_tower(tw, spec.damage, u.id);
                                    break;
                                }
                            }
                        }
                    } else if (u.cls == UnitClass::FIRE) {
                        float ratio = std::clamp(u.charge_ticks / 15.f, 0.f, 1.f);
                        float range = 10.f + 8.f * ratio;
                        float dmg = 20.f + 26.f * ratio;
                        float kb = (ratio >= 0.80f) ? 2.5f : 0.f;
                        Vec2 aim = (Vec2{cmd.tx, cmd.ty} - u.pos);
                        if (aim.len2() < 1e-6f) aim = (Vec2{cmd.dx, cmd.dy}.len2() > 1e-6f) ? Vec2{cmd.dx, cmd.dy} : u.facing;
                        aim = aim.norm();
                        u.facing = aim;
                        u.charge_ticks = 0;
                        u.atk_cd = (float)spec.cd_ticks;
                        u.anim_state = 2;
                        Projectile pr;
                        pr.id = next_proj_id++;
                        pr.owner_id = u.id; pr.team = u.team; pr.cls = UnitClass::FIRE;
                        pr.pos = u.pos + aim * 0.5f;
                        pr.vel = aim * 32.f;
                        pr.remaining_dist = range;
                        pr.damage = dmg; pr.knockback = kb; pr.elem = Element::FIRE;
                        projs.push_back(pr);
                        tick_events.push_back({tick, "fire_shot", u.id, -1, u.team, u.pos.x, u.pos.y, u.pos.x + aim.x * range, u.pos.y + aim.y * range, ratio});
                    } else if (u.cls == UnitClass::SCOUT) {
                        Vec2 aim = Vec2{cmd.tx, cmd.ty} - u.pos;
                        if (aim.len2() < 1e-6f) aim = u.facing;
                        aim = aim.norm();
                        u.facing = aim;
                        u.atk_cd = (float)spec.cd_ticks;
                        u.anim_state = 2;
                        Projectile pr;
                        pr.id = next_proj_id++;
                        pr.owner_id = u.id; pr.team = u.team; pr.cls = UnitClass::SCOUT;
                        pr.pos = u.pos + aim * 0.4f;
                        pr.vel = aim * 28.f;
                        pr.remaining_dist = 12.5f;
                        pr.damage = 17.f; pr.knockback = 0.f; pr.elem = Element::NONE;
                        projs.push_back(pr);
                    } else if (u.cls == UnitClass::ICE) {
                        Vec2 tgt{cmd.tx, cmd.ty};
                        Vec2 d = tgt - u.pos;
                        float L = d.len();
                        // Artillery mortar minimum range 5u (cannot drop boulders on its own feet when dived by Melees!)
                        if (L < 5.f) {
                            Vec2 nd = (L > 1e-4f) ? (d * (1.f / L)) : u.facing.norm();
                            tgt = u.pos + nd * 5.f;
                        } else if (L > 16.f) {
                            tgt = u.pos + d * (16.f / L);
                        }
                        tgt.x = std::clamp(tgt.x, 1.f, MAP_W - 1.f);
                        tgt.y = std::clamp(tgt.y, 1.f, MAP_H - 1.f);
                        if (L > 1e-5f) u.facing = d.norm();
                        u.atk_cd = (float)spec.cd_ticks;
                        u.anim_state = 2;
                        IceBoulder b;
                        b.id = next_proj_id++;
                        b.owner_id = u.id; b.team = u.team;
                        b.start = u.pos; b.target = tgt;
                        b.ticks_left = b.total_ticks = 5;
                        boulders.push_back(b);
                    } else if (u.cls == UnitClass::WATER) {
                        // Start stationary 0.1s (1-tick) channel to deploy hidden-direction Hydro Sprayer!
                        if (u.water_channel_ticks == 0) {
                            Vec2 aim = Vec2{cmd.tx, cmd.ty} - u.pos;
                            if (aim.len2() < 1e-6f) aim = (Vec2{cmd.dx, cmd.dy}.len2() > 1e-6f) ? Vec2{cmd.dx, cmd.dy} : u.facing;
                            aim = aim.norm();
                            u.facing = aim;
                            u.water_aim_dir = aim;
                            u.water_channel_ticks = 1; // 0.1s stationary channel -> spawns sprayer at start of next tick!
                            u.anim_state = 6;
                        }
                    }
                    break;
                }
            }
        }

        // 3. Soft unit-unit separation so 50v50 armies don't stack into 1 pixel
        for (size_t i = 0; i < units.size(); ++i) {
            if (!units[i].alive) continue;
            for (size_t j = i + 1; j < units.size(); ++j) {
                if (!units[j].alive) continue;
                Vec2 d = units[j].pos - units[i].pos;
                float r2 = d.len2();
                float min_d = UNIT_RADIUS * 1.9f;
                if (r2 < min_d * min_d && r2 > 1e-6f) {
                    float r = std::sqrt(r2);
                    Vec2 push = d * ((min_d - r) * 0.35f / r);
                    Vec2 pi = units[i].pos - push;
                    Vec2 pj = units[j].pos + push;
                    if (is_walkable(pi)) units[i].pos = pi;
                    if (is_walkable(pj)) units[j].pos = pj;
                }
            }
        }

        // 4. Advance straight projectiles (sub-stepped for crisp hit detection!)
        for (Projectile& pr : projs) {
            if (!pr.active) continue;
            float step_dist = pr.vel.len() * DT;
            float move_d = std::min(step_dist, pr.remaining_dist);
            Vec2 nd = pr.vel.norm();
            int sub = std::max(1, (int)std::ceil(move_d / 0.45f));
            for (int s = 0; s < sub && pr.active; ++s) {
                float d = move_d / (float)sub;
                pr.pos = pr.pos + nd * d;
                pr.remaining_dist -= d;
                if (map.at_pos(pr.pos) == Tile::WALL) { pr.active = false; break; }
                // Check hit on enemy units
                int enemy_base = (1 - pr.team) * TEAM_SIZE;
                for (int j = 0; j < TEAM_SIZE; ++j) {
                    Unit& e = units[enemy_base + j];
                    if (!e.alive) continue;
                    if (dist2(pr.pos, e.pos) <= (UNIT_RADIUS + 0.35f) * (UNIT_RADIUS + 0.35f)) {
                        deal_damage(e, pr.damage, pr.elem, pr.owner_id);
                        if (e.alive && pr.knockback > 0.f) {
                            e.charge_ticks = 0;
                            apply_knockback(e, nd, pr.knockback, pr.owner_id, 0.f);
                        }
                        pr.active = false;
                        break;
                    }
                }
                if (!pr.active) break;
                // Check hit on enemy temp towers
                for (Tower& tw : towers) {
                    if (tw.alive && !tw.is_watchtower && tw.owner == (1 - pr.team)) {
                        if (dist2(pr.pos, tw.pos) <= 1.1f * 1.1f) {
                            damage_tower(tw, pr.damage, pr.owner_id);
                            pr.active = false;
                            break;
                        }
                    }
                }
            }
            if (pr.remaining_dist <= 0.01f) pr.active = false;
        }
        projs.erase(std::remove_if(projs.begin(), projs.end(), [](const Projectile& p) { return !p.active; }), projs.end());

        // 5. Advance lobbed Ice Boulders (flies OVER WALL!)
        for (IceBoulder& b : boulders) {
            if (!b.active) continue;
            b.ticks_left--;
            if (b.ticks_left <= 0) {
                b.active = false;
                tick_events.push_back({tick, "ice_hit", b.owner_id, -1, b.team, b.target.x, b.target.y, 0, 0, 2.4f});
                int enemy_base = (1 - b.team) * TEAM_SIZE;
                for (int j = 0; j < TEAM_SIZE; ++j) {
                    Unit& e = units[enemy_base + j];
                    if (!e.alive) continue;
                    float r = dist(b.target, e.pos);
                    if (r <= 2.4f) {
                        float dmg = 22.f - (13.f * (r / 2.4f));
                        deal_damage(e, dmg, Element::ICE, b.owner_id);
                        if (e.alive && r < 1.3f) {
                            Vec2 kd = (r > 1e-4f) ? (e.pos - b.target).norm() : (b.target - b.start).norm();
                            apply_knockback(e, kd, 1.8f, b.owner_id, 0.f);
                        }
                    }
                }
                for (Tower& tw : towers) {
                    if (tw.alive && !tw.is_watchtower && tw.owner == (1 - b.team)) {
                        if (dist(b.target, tw.pos) <= 3.2f) damage_tower(tw, 24.f, b.owner_id);
                    }
                }
            }
        }
        boulders.erase(std::remove_if(boulders.begin(), boulders.end(), [](const IceBoulder& b) { return !b.active; }), boulders.end());

        // 5b. Advance deployed WaterSprayers -> erupt 0.5s (5 ticks) after placement, then disappear!
        for (WaterSprayer& sp : sprayers) {
            if (!sp.active) continue;
            sp.fuse_ticks--;
            if (sp.fuse_ticks <= 0) {
                sp.active = false;
                float cos_half = std::cos(32.f * PI_F / 180.f);
                int enemy_base = (1 - sp.team) * TEAM_SIZE;
                int hits = 0;
                for (int j = 0; j < TEAM_SIZE; ++j) {
                    Unit& e = units[enemy_base + j];
                    if (!e.alive) continue;
                    Vec2 rel = e.pos - sp.pos;
                    float r = rel.len();
                    // Pure directional 64-deg cone (can be flanked/dashed behind!)
                    if (r >= 0.4f && r <= 11.0f && dot(rel.norm(), sp.dir) >= cos_half) {
                        if (!has_los(map, sp.pos, e.pos)) continue;
                        hits++;
                        e.slow_timer = 25; // 2.5s slow (-38% move, -30% cd rate)
                        deal_damage(e, 17.f, Element::WATER, sp.owner_id);
                        if (e.alive) apply_knockback(e, sp.dir, 1.4f, sp.owner_id, 0.f);
                    }
                }
                stats[sp.team].sprayer_hits += hits;
                tick_events.push_back({tick, "water_spray", sp.owner_id, sp.id, sp.team,
                                       sp.pos.x, sp.pos.y, sp.pos.x + sp.dir.x * 11.0f, sp.pos.y + sp.dir.y * 11.0f, (float)hits});
            }
        }
        sprayers.erase(std::remove_if(sprayers.begin(), sprayers.end(), [](const WaterSprayer& s) { return !s.active; }), sprayers.end());

        // 6. Watchtower Capture Logic (3.0s = 30 ticks uncontested within radius 4.5)
        for (Tower& tw : towers) {
            if (!tw.is_watchtower) continue;
            int cnt[2] = {0, 0};
            for (const Unit& u : units) {
                if (!u.alive) continue;
                if (dist2(u.pos, tw.pos) <= 4.5f * 4.5f) cnt[u.team]++;
            }
            if (cnt[0] > 0 && cnt[1] == 0) {
                if (tw.owner != 0) {
                    if (tw.cap_team == 0) tw.cap_ticks++;
                    else { tw.cap_team = 0; tw.cap_ticks = 1; }
                    if (tw.cap_ticks >= 30) {
                        tw.owner = 0; tw.cap_ticks = 0; tw.cap_team = -1;
                        tick_events.push_back({tick, "tower_cap", -1, tw.id, 0, tw.pos.x, tw.pos.y, 0, 0, 0});
                    }
                }
            } else if (cnt[1] > 0 && cnt[0] == 0) {
                if (tw.owner != 1) {
                    if (tw.cap_team == 1) tw.cap_ticks++;
                    else { tw.cap_team = 1; tw.cap_ticks = 1; }
                    if (tw.cap_ticks >= 30) {
                        tw.owner = 1; tw.cap_ticks = 0; tw.cap_team = -1;
                        tick_events.push_back({tick, "tower_cap", -1, tw.id, 1, tw.pos.x, tw.pos.y, 0, 0, 0});
                    }
                }
            } else if (cnt[0] == 0 && cnt[1] == 0) {
                if (tw.cap_ticks > 0) tw.cap_ticks--;
            }
        }

        // 7. Storm Zone Shrink & Outside Damage
        if (tick >= 500) {
            float prog = std::clamp((tick - 500.f) / 1100.f, 0.f, 1.f);
            zone_radius = 74.f - (74.f - 12.f) * prog;
            float dps_pct = (tick >= 1400) ? 0.14f : ((tick >= 1000) ? 0.08f : 0.04f);
            for (Unit& u : units) {
                if (!u.alive) continue;
                if (dist(u.pos, zone_center) > zone_radius) {
                    u.hp -= u.max_hp * dps_pct * DT;
                    if (u.hp <= 0.f) kill_unit(u, u.last_attacker, false);
                }
            }
        }

        // 8. Rebuild networks & vision
        rebuild_networks_and_vision();

        // 9. Record replay keyframe (every 2 ticks or on highlight ticks)
        if (record_replay && (tick % 2 == 0 || !tick_events.empty())) {
            append_replay_frame();
        }
    }

    bool is_over() const {
        if (tick >= MAX_TICKS) return true;
        int ab = 0, ar = 0;
        for (const Unit& u : units) if (u.alive) (u.team == 0 ? ab : ar)++;
        return ab == 0 || ar == 0;
    }

    MatchResult get_result() const {
        MatchResult res;
        res.ticks = tick;
        res.stats[0] = stats[0]; res.stats[1] = stats[1];
        float hpb = 0.f, mhb = 0.f, hpr = 0.f, mhr = 0.f;
        for (const Unit& u : units) {
            if (u.team == 0) { mhb += u.max_hp; if (u.alive) { res.alive_blue++; hpb += u.hp; } }
            else             { mhr += u.max_hp; if (u.alive) { res.alive_red++;  hpr += u.hp; } }
        }
        res.hp_pct_blue = mhb > 0 ? (hpb / mhb) : 0.f;
        res.hp_pct_red  = mhr > 0 ? (hpr / mhr) : 0.f;
        if (res.alive_blue != res.alive_red) {
            res.winner = (res.alive_blue > res.alive_red) ? 0 : 1;
            res.reason = (res.alive_blue == 0 || res.alive_red == 0) ? "annihilation" : "alive_count";
        } else if (std::abs(res.hp_pct_blue - res.hp_pct_red) > 1e-4f) {
            res.winner = (res.hp_pct_blue > res.hp_pct_red) ? 0 : 1;
            res.reason = "hp_pct";
        } else if (std::abs(stats[0].total_damage - stats[1].total_damage) > 0.5f) {
            res.winner = (stats[0].total_damage > stats[1].total_damage) ? 0 : 1;
            res.reason = "total_damage";
        } else {
            res.winner = -1;
            res.reason = "draw";
        }
        return res;
    }

    // Execute exact 1-2-2-...-2-1 alternating Snake Draft (51 turns -> 50 picks per team!) on any MapData
    void run_snake_draft_on_map(IBot& blue, IBot& red, const MapData& mp, int first_team,
                                Roster& out_blue, Roster& out_red) {
        first_pick_team = (first_team == 1) ? 1 : 0;
        draft_log.clear();
        draft_log.reserve(DRAFT_TURNS);

        out_blue.counts = {0, 0, 0, 0, 0};
        out_red.counts  = {0, 0, 0, 0, 0};

        for (int turn = 0; turn < DRAFT_TURNS; ++turn) {
            int team = (turn % 2 == 0) ? first_pick_team : (1 - first_pick_team);
            int pick_count = (turn == 0 || turn == DRAFT_TURNS - 1) ? 1 : 2;
            IBot& actor = (team == 0) ? blue : red;
            Roster& my_r  = (team == 0) ? out_blue : out_red;
            const Roster& opp_r = (team == 0) ? out_red : out_blue;

            auto raw_picks = actor.draft_pick(mp, team, turn, pick_count, my_r, opp_r);
            std::vector<UnitClass> validated;
            validated.reserve(pick_count);
            for (int k = 0; k < pick_count; ++k) {
                int c = (k < (int)raw_picks.size()) ? std::clamp((int)raw_picks[k], 0, 4) : 1;
                my_r.counts[c]++;
                validated.push_back((UnitClass)c);
            }
            draft_log.push_back({turn, team, std::move(validated)});
        }
        blue.on_draft_complete(mp, 0, out_blue, out_red);
        red.on_draft_complete(mp, 1, out_blue, out_red);
    }

    void run_snake_draft(IBot& blue, IBot& red, int map_id, bool swap_sides, int first_team,
                         Roster& out_blue, Roster& out_red) {
        MapData mp = build_map(map_id);
        if (swap_sides) std::swap(mp.spawn_blue, mp.spawn_red);
        run_snake_draft_on_map(blue, red, mp, first_team, out_blue, out_red);
    }

    MatchResult run_match_on_map(IBot& blue, IBot& red, const MapData& custom_map, uint32_t s,
                                 bool swap_sides = false, bool rec = false, int first_team = -1,
                                 std::string bname_override = "", std::string rname_override = "") {
        MapData mp = custom_map;
        if (swap_sides) std::swap(mp.spawn_blue, mp.spawn_red);
        int fp = (first_team >= 0) ? first_team : (swap_sides ? 1 : 0);
        Roster rb{}, rr{};
        run_snake_draft_on_map(blue, red, mp, fp, rb, rr);
        std::string bn = bname_override.empty() ? blue.name() : std::move(bname_override);
        std::string rn = rname_override.empty() ? red.name() : std::move(rname_override);
        init_with_map(mp, s, rb, rr, rec, std::move(bn), std::move(rn));
        while (!is_over()) {
            TeamObs ob = build_obs(0);
            TeamObs or_ = build_obs(1);
            auto cb = blue.decide(map, ob);
            auto cr = red.decide(map, or_);
            step(cb, cr);
        }
        if (record_replay) append_replay_frame();
        return get_result();
    }

    MatchResult run_match(IBot& blue, IBot& red, int map_id, uint32_t s, bool swap_sides = false, bool rec = false,
                          int first_team = -1, std::string bname_override = "", std::string rname_override = "") {
        return run_match_on_map(blue, red, build_map(map_id), s, swap_sides, rec, first_team,
                                std::move(bname_override), std::move(rname_override));
    }

    void append_replay_frame() {
        auto& o = replay_frames;
        if (!first_frame) o << ",";
        first_frame = false;
        o << std::fixed << std::setprecision(1);
        o << "{\"t\":" << tick << ",\"zr\":" << zone_radius << ",\"u\":[";
        bool fu = true;
        for (const Unit& u : units) {
            if (!u.alive) continue;
            if (!fu) o << ",";
            fu = false;
            // Compact array: [id, x, y, hp, fx, fy, aura, freeze, anim, recast]
            o << "[" << u.id << "," << u.pos.x << "," << u.pos.y << "," << (int)std::ceil(u.hp)
              << "," << u.facing.x << "," << u.facing.y << "," << (int)u.aura << ","
              << (u.freeze_timer > 0 ? 1 : (u.slow_timer > 0 ? 2 : 0)) << ","
              << (int)u.anim_state << "," << (u.dash_recast_timer > 0 ? 1 : 0) << "]";
        }
        o << "],\"tw\":[";
        bool ft = true;
        for (const Tower& tw : towers) {
            if (!tw.alive) continue;
            if (!ft) o << ",";
            ft = false;
            o << "[" << tw.id << "," << (tw.is_watchtower ? 1 : 0) << "," << tw.owner << ","
              << tw.pos.x << "," << tw.pos.y << "," << (int)tw.hp << "," << tw.cap_team << "," << tw.cap_ticks << "]";
        }
        o << "],\"lk\":[[";
        for (size_t i = 0; i < active_links[0].size(); ++i) {
            if (i) o << ",";
            o << "[" << active_links[0][i].first << "," << active_links[0][i].second << "]";
        }
        o << "],[";
        for (size_t i = 0; i < active_links[1].size(); ++i) {
            if (i) o << ",";
            o << "[" << active_links[1][i].first << "," << active_links[1][i].second << "]";
        }
        o << "]],\"pr\":[";
        for (size_t i = 0; i < projs.size(); ++i) {
            if (i) o << ",";
            o << "[" << projs[i].team << "," << (int)projs[i].cls << "," << projs[i].pos.x << "," << projs[i].pos.y << "]";
        }
        o << "],\"ib\":[";
        for (size_t i = 0; i < boulders.size(); ++i) {
            if (i) o << ",";
            float p = 1.f - (float)boulders[i].ticks_left / (float)boulders[i].total_ticks;
            o << "[" << boulders[i].team << "," << boulders[i].start.x << "," << boulders[i].start.y
              << "," << boulders[i].target.x << "," << boulders[i].target.y << "," << p << "]";
        }
        o << "],\"sp\":[";
        for (size_t i = 0; i < sprayers.size(); ++i) {
            if (i) o << ",";
            const auto& sp = sprayers[i];
            o << "[" << sp.id << "," << sp.team << "," << sp.pos.x << "," << sp.pos.y << ","
              << sp.dir.x << "," << sp.dir.y << "," << sp.fuse_ticks << "]";
        }
        o << "],\"ev\":[";
        for (size_t i = 0; i < tick_events.size(); ++i) {
            const auto& e = tick_events[i];
            if (i) o << ",";
            o << "[\"" << e.type << "\"," << e.team << "," << e.x << "," << e.y << "," << e.x2 << "," << e.y2 << "," << (int)e.val << "]";
        }
        o << "]}";
    }

    void save_replay_json(const std::string& path) const {
        MatchResult res = get_result();
        std::ofstream f(path, std::ios::binary);
        f << "{\n";
        f << "\"meta\":{\"map_id\":" << map.map_id << ",\"map_name\":\"" << map.name << "\",\"seed\":" << seed
          << ",\"w\":" << MAP_W << ",\"h\":" << MAP_H
          << ",\"blue\":\"" << blue_name << "\",\"red\":\"" << red_name << "\""
          << ",\"blue_char\":\"" << blue_char << "\",\"red_char\":\"" << red_char << "\""
          << ",\"first_pick\":" << first_pick_team
          << ",\"obs_delay_ticks\":" << OBS_DELAY_TICKS
          << ",\"max_threads\":" << MAX_BOT_THREADS << ",\"memory_limit_mb\":" << BOT_MEMORY_LIMIT_MB
          << ",\"zc\":[" << zone_center.x << "," << zone_center.y << "]"
          << ",\"winner\":" << res.winner << ",\"ticks\":" << res.ticks
          << ",\"alive\":[" << res.alive_blue << "," << res.alive_red << "]"
          << ",\"dmg\":[" << (int)res.stats[0].total_damage << "," << (int)res.stats[1].total_damage << "]"
          << ",\"cliff_kills\":[" << res.stats[0].cliff_kills << "," << res.stats[1].cliff_kills << "]"
          << ",\"melts\":[" << res.stats[0].melt_procs << "," << res.stats[1].melt_procs << "]"
          << ",\"freezes\":[" << res.stats[0].freeze_procs << "," << res.stats[1].freeze_procs << "]"
          << ",\"dashes\":[" << res.stats[0].dashes_used << "," << res.stats[1].dashes_used << "]"
          << ",\"pushes\":[" << res.stats[0].pushes_used << "," << res.stats[1].pushes_used << "]"
          << ",\"rosters\":[[" << rosters[0].counts[0] << "," << rosters[0].counts[1] << "," << rosters[0].counts[2] << "," << rosters[0].counts[3] << "," << rosters[0].counts[4] << "],"
          << "[" << rosters[1].counts[0] << "," << rosters[1].counts[1] << "," << rosters[1].counts[2] << "," << rosters[1].counts[3] << "," << rosters[1].counts[4] << "]]},\n";

        // Unit metadata (id -> team, class, max_hp)
        f << "\"units\":[";
        for (size_t i = 0; i < units.size(); ++i) {
            if (i) f << ",";
            f << "[" << units[i].id << "," << units[i].team << "," << (int)units[i].cls << "," << (int)units[i].max_hp << "]";
        }
        f << "],\n";

        // Compact terrain grid strings (80 lines of 120 chars: '.'=OPEN, '#'=WALL, 'X'=CLIFF)
        f << "\"grid\":[";
        for (int y = 0; y < MAP_H; ++y) {
            if (y) f << ",";
            f << "\"";
            for (int x = 0; x < MAP_W; ++x) {
                Tile t = map.at(x, y);
                f << (t == Tile::WALL ? '#' : (t == Tile::CLIFF ? 'X' : '.'));
            }
            f << "\"";
        }
        f << "],\n";

        // Snake Draft 1-2-2-...-1 history: [[turn, team, [cls...]], ...]
        f << "\"draft\":[";
        for (size_t i = 0; i < draft_log.size(); ++i) {
            const auto& dl = draft_log[i];
            if (i) f << ",";
            f << "[" << dl.turn << "," << dl.team << ",[";
            for (size_t k = 0; k < dl.picks.size(); ++k) {
                if (k) f << ",";
                f << (int)dl.picks[k];
            }
            f << "]]";
        }
        f << "],\n";

        // Highlight markers
        f << "\"highlights\":[";
        for (size_t i = 0; i < all_highlights.size() && i < 60; ++i) {
            const auto& h = all_highlights[i];
            if (i) f << ",";
            f << "{\"t\":" << h.tick << ",\"type\":\"" << h.type << "\",\"team\":" << h.team
              << ",\"x\":" << h.x << ",\"y\":" << h.y << ",\"val\":" << (int)h.val << "}";
        }
        f << "],\n";

        f << "\"frames\":[" << replay_frames.str() << "]\n}\n";
    }
};

} // namespace elemwar
