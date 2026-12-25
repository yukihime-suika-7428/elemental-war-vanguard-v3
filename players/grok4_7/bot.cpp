// 《元素战争·锋刃》V3 选手程序 — grok4_7
// 通用隐藏图：实时 MapData、悬崖代价流场、0.3s 提前量、战线微操、地图+反选 BP
#include "include/bot_sdk.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <queue>
#include <unordered_map>
#include <vector>

using namespace elemwar;

namespace {

constexpr int GW = MAP_W;
constexpr int GH = MAP_H;
constexpr int GC = GW * GH;
constexpr float INF = 1e9f;
constexpr int DX8[8] = {1, -1, 0, 0, 1, 1, -1, -1};
constexpr int DY8[8] = {0, 0, 1, -1, 1, -1, 1, -1};
constexpr float DC8[8] = {1.f, 1.f, 1.f, 1.f, 1.41421356f, 1.41421356f, 1.41421356f, 1.41421356f};

inline int iclamp(int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); }
inline float fclamp(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }
inline int cell_x(Vec2 p) { return iclamp((int)std::floor(p.x), 0, GW - 1); }
inline int cell_y(Vec2 p) { return iclamp((int)std::floor(p.y), 0, GH - 1); }
inline int cid(int x, int y) { return y * GW + x; }
inline Vec2 cell_center(int x, int y) { return {(float)x + 0.5f, (float)y + 0.5f}; }
inline float ang_of(Vec2 v) { return std::atan2(v.y, v.x); }
inline Vec2 from_ang(float a) { return {std::cos(a), std::sin(a)}; }
inline float wrap_pi(float a) {
    while (a > PI_F) a -= 2.f * PI_F;
    while (a < -PI_F) a += 2.f * PI_F;
    return a;
}

struct Track {
    int id = -1;
    UnitClass cls = UnitClass::SCOUT;
    Vec2 pos{};
    Vec2 vel{};
    float hp = 0.f, max_hp = 100.f;
    Element aura = Element::NONE;
    int freeze_timer = 0;
    int charge_ticks = 0;
    int last_tick = -999;
};

struct MapFeat {
    int open = 0, wall = 0, cliff = 0;
    float cliff_ratio = 0.f;
    float wall_ratio = 0.f;
    int n_towers = 0;
    int choke = 0;
};

class ContestBot : public IBot {
    MapFeat feat_{};
    bool feat_ready_ = false;
    int team_ = 0;
    Vec2 my_spawn_{}, opp_spawn_{};

    std::array<uint8_t, GC> walk_{};
    std::array<uint8_t, GC> cliff_near_{};
    std::array<float, GC> flow_{};
    Vec2 flow_goal_{};
    int flow_tick_ = -999;
    bool flow_ok_ = false;

    std::unordered_map<int, Track> tracks_;
    std::vector<const Tower*> enemy_towers_;
    std::vector<const Tower*> watch_;
    std::vector<SprayerObs> enemy_sprayers_;
    Vec2 army_{}, enemy_cent_{}, melee_cent_{}, ranged_cent_{}, last_enemy_cent_{};
    int enemy_seen_ = 0;
    int last_enemy_tick_ = -999;
    int my_alive_ = 0;
    float my_hp_ = 0.f, enemy_hp_ = 0.f;
    int focus_id_ = -1;

    void analyze_map(const MapData& map, int team) {
        team_ = team;
        my_spawn_ = (team == 0) ? map.spawn_blue : map.spawn_red;
        opp_spawn_ = (team == 0) ? map.spawn_red : map.spawn_blue;
        feat_ = {};
        feat_.n_towers = (int)map.watchtowers.size();
        for (int y = 0; y < GH; ++y) {
            for (int x = 0; x < GW; ++x) {
                Tile t = map.at(x, y);
                int i = cid(x, y);
                walk_[i] = (t == Tile::OPEN) ? 1 : 0;
                if (t == Tile::OPEN) feat_.open++;
                else if (t == Tile::WALL) feat_.wall++;
                else feat_.cliff++;
            }
        }
        int tot = std::max(1, feat_.open + feat_.wall + feat_.cliff);
        feat_.cliff_ratio = (float)feat_.cliff / (float)tot;
        feat_.wall_ratio = (float)feat_.wall / (float)tot;
        cliff_near_.fill(0);
        for (int y = 1; y < GH - 1; ++y) {
            for (int x = 1; x < GW - 1; ++x) {
                int i = cid(x, y);
                if (!walk_[i]) continue;
                for (int k = 0; k < 8; ++k) {
                    if (map.at(x + DX8[k], y + DY8[k]) == Tile::CLIFF) {
                        cliff_near_[i] = 1;
                        break;
                    }
                }
            }
        }
        int mid_open = 0, mid_tot = 0, mx = GW / 2;
        for (int y = 2; y < GH - 2; ++y)
            for (int x = mx - 4; x <= mx + 4; ++x) {
                mid_tot++;
                if (map.at(x, y) == Tile::OPEN) mid_open++;
            }
        feat_.choke = (mid_tot > 0 && mid_open * 3 < mid_tot) ? 1 : 0;
        feat_ready_ = true;
        flow_ok_ = false;
        tracks_.clear();
        last_enemy_cent_ = opp_spawn_;
        last_enemy_tick_ = -999;
    }

    bool walkable_pos(const MapData& map, Vec2 p) const {
        if (p.x < 0.6f || p.y < 0.6f || p.x > GW - 0.6f || p.y > GH - 0.6f) return false;
        return map.at_pos(p) == Tile::OPEN;
    }

    bool on_cliff_edge(Vec2 p) const {
        return cliff_near_[cid(cell_x(p), cell_y(p))] != 0;
    }

    bool tower_risky(const MapData& map, Vec2 p) const {
        int x = cell_x(p), y = cell_y(p);
        for (int dy = -7; dy <= 7; ++dy)
            for (int dx = -7; dx <= 7; ++dx)
                if (map.at(x + dx, y + dy) == Tile::CLIFF) return true;
        return false;
    }

    Vec2 nearest_open(const MapData& map, Vec2 p) const {
        if (walkable_pos(map, p)) return p;
        int sx = cell_x(p), sy = cell_y(p);
        for (int r = 1; r <= 14; ++r) {
            for (int dy = -r; dy <= r; ++dy)
                for (int dx = -r; dx <= r; ++dx) {
                    if (std::max(std::abs(dx), std::abs(dy)) != r) continue;
                    int x = sx + dx, y = sy + dy;
                    if (x < 1 || y < 1 || x >= GW - 1 || y >= GH - 1) continue;
                    if (walk_[cid(x, y)]) return cell_center(x, y);
                }
        }
        return my_spawn_;
    }

    Vec2 inland_from_cliff(const MapData& map, Vec2 p) const {
        if (!on_cliff_edge(p)) return p;
        Vec2 acc{0.f, 0.f};
        int x = cell_x(p), y = cell_y(p);
        for (int k = 0; k < 8; ++k) {
            if (map.at(x + DX8[k], y + DY8[k]) == Tile::CLIFF)
                acc = acc + Vec2{(float)-DX8[k], (float)-DY8[k]};
        }
        if (acc.len2() < 1e-6f) return p;
        Vec2 q = p + acc.norm() * 2.4f;
        return nearest_open(map, q);
    }

    void build_flow(const MapData& map, Vec2 goal) {
        goal = nearest_open(map, goal);
        int gx = cell_x(goal), gy = cell_y(goal);
        flow_.fill(INF);
        using Node = std::pair<float, int>;
        std::priority_queue<Node, std::vector<Node>, std::greater<Node>> pq;
        int start = cid(gx, gy);
        if (!walk_[start]) {
            flow_ok_ = false;
            return;
        }
        flow_[start] = 0.f;
        pq.push({0.f, start});
        while (!pq.empty()) {
            auto [d, i] = pq.top();
            pq.pop();
            if (d > flow_[i] + 1e-4f) continue;
            int x = i % GW, y = i / GW;
            for (int k = 0; k < 8; ++k) {
                int nx = x + DX8[k], ny = y + DY8[k];
                if (nx < 0 || ny < 0 || nx >= GW || ny >= GH) continue;
                int ni = cid(nx, ny);
                if (!walk_[ni]) continue;
                if (k >= 4 && (!walk_[cid(x + DX8[k], y)] || !walk_[cid(x, y + DY8[k])])) continue;
                float step = DC8[k] + (cliff_near_[ni] ? 1.35f : 0.f);
                float nd = d + step;
                if (nd + 1e-4f < flow_[ni]) {
                    flow_[ni] = nd;
                    pq.push({nd, ni});
                }
            }
        }
        flow_goal_ = goal;
        flow_ok_ = true;
        (void)map;
    }

    Vec2 flow_dir(const MapData& map, Vec2 pos, Vec2 fallback) const {
        if (!flow_ok_) return (fallback - pos).norm();
        int x = cell_x(pos), y = cell_y(pos);
        int i = cid(x, y);
        if (!walk_[i] || flow_[i] >= INF / 2) return (nearest_open(map, pos) - pos).norm();
        float best = flow_[i];
        Vec2 bestp = cell_center(x, y);
        bool found = false;
        for (int k = 0; k < 8; ++k) {
            int nx = x + DX8[k], ny = y + DY8[k];
            if (nx < 0 || ny < 0 || nx >= GW || ny >= GH) continue;
            int ni = cid(nx, ny);
            if (!walk_[ni]) continue;
            if (flow_[ni] + 0.01f < best) {
                best = flow_[ni];
                bestp = cell_center(nx, ny);
                found = true;
            }
        }
        if (!found) {
            Vec2 to = flow_goal_ - pos;
            return to.len() < 1.2f ? Vec2{0.f, 0.f} : to.norm();
        }
        Vec2 d = bestp - pos;
        if (d.len() < 0.15f) d = flow_goal_ - pos;
        return d.norm();
    }

    Vec2 safe_step(const MapData& map, Vec2 pos, Vec2 dir) const {
        if (dir.len2() < 1e-8f) return {0.f, 0.f};
        dir = dir.norm();
        auto ok = [&](Vec2 o) {
            Vec2 np = pos + o * 0.9f;
            if (!walkable_pos(map, np)) return false;
            if (map.at_pos(pos + o * 1.55f) == Tile::CLIFF) return false;
            return true;
        };
        if (ok(dir) && !(on_cliff_edge(pos + dir * 0.9f) && enemy_seen_ > 0)) return dir;
        Vec2 left{-dir.y, dir.x}, right{dir.y, -dir.x};
        Vec2 opts[8] = {left, right, (dir + left).norm(), (dir + right).norm(),
                        (dir + left * 0.4f).norm(), (dir + right * 0.4f).norm(), left, right};
        float best = -1e9f;
        Vec2 pick{0.f, 0.f};
        bool found = false;
        for (Vec2 o : opts) {
            o = o.norm();
            if (!ok(o)) continue;
            float sc = dot(o, dir) - (on_cliff_edge(pos + o * 0.9f) ? 0.45f : 0.f);
            if (sc > best) {
                best = sc;
                pick = o;
                found = true;
            }
        }
        if (found) return pick;
        for (int k = 0; k < 8; ++k) {
            Vec2 o = Vec2{(float)DX8[k], (float)DY8[k]}.norm();
            if (ok(o)) return o;
        }
        return {0.f, 0.f};
    }

    Vec2 predict(const Track& t, int now, float extra_s) const {
        float dt = (float)std::max(0, now - t.last_tick) * DT + extra_s;
        dt = fclamp(dt, 0.f, 1.15f);
        Vec2 p = t.pos + t.vel * dt;
        p.x = fclamp(p.x, 1.f, GW - 1.f);
        p.y = fclamp(p.y, 1.f, GH - 1.f);
        return p;
    }

    void ingest(const TeamObs& obs) {
        for (auto& kv : tracks_) kv.second.last_tick = kv.second.last_tick; // keep
        std::unordered_map<int, Sighting> uniq;
        army_ = {};
        melee_cent_ = {};
        ranged_cent_ = {};
        my_alive_ = (int)obs.my_units.size();
        my_hp_ = 0.f;
        int nm = 0, nr = 0;
        for (const auto& u : obs.my_units) {
            army_ = army_ + u.pos;
            my_hp_ += u.hp;
            if (u.cls == UnitClass::MELEE) {
                melee_cent_ = melee_cent_ + u.pos;
                nm++;
            } else if (u.cls != UnitClass::SCOUT) {
                ranged_cent_ = ranged_cent_ + u.pos;
                nr++;
            }
            for (const auto& e : u.visible_enemies) {
                auto it = uniq.find(e.unit_id);
                if (it == uniq.end() || e.tick >= it->second.tick) uniq[e.unit_id] = e;
            }
        }
        if (my_alive_ > 0) army_ = army_ * (1.f / (float)my_alive_);
        else army_ = my_spawn_;
        melee_cent_ = nm ? melee_cent_ * (1.f / (float)nm) : army_;
        ranged_cent_ = nr ? ranged_cent_ * (1.f / (float)nr) : army_;

        enemy_cent_ = {};
        enemy_seen_ = 0;
        enemy_hp_ = 0.f;
        for (auto& kv : uniq) {
            const Sighting& e = kv.second;
            Track& tr = tracks_[e.unit_id];
            if (tr.last_tick >= 0 && e.tick > tr.last_tick) {
                float dt = (float)(e.tick - tr.last_tick) * DT;
                if (dt > 1e-3f && dt < 1.5f) {
                    Vec2 nv = (e.pos - tr.pos) * (1.f / dt);
                    float cap = get_spec(e.cls).speed + 1.8f;
                    if (nv.len() > cap) nv = nv.norm() * cap;
                    tr.vel = tr.vel * 0.30f + nv * 0.70f;
                }
            } else if (tr.last_tick < 0) {
                tr.vel = {};
            }
            tr.id = e.unit_id;
            tr.cls = e.cls;
            tr.pos = e.pos;
            tr.hp = e.hp;
            tr.max_hp = e.max_hp;
            tr.aura = e.aura;
            tr.freeze_timer = e.freeze_timer;
            tr.charge_ticks = e.charge_ticks;
            tr.last_tick = e.tick;
            enemy_cent_ = enemy_cent_ + predict(tr, obs.tick, 0.f);
            enemy_hp_ += e.hp;
            enemy_seen_++;
        }
        enemy_cent_ = enemy_seen_ ? enemy_cent_ * (1.f / (float)enemy_seen_) : opp_spawn_;
        if (enemy_seen_ > 0) {
            last_enemy_cent_ = enemy_cent_;
            last_enemy_tick_ = obs.tick;
        }

        for (auto it = tracks_.begin(); it != tracks_.end();) {
            if (obs.tick - it->second.last_tick > 22) it = tracks_.erase(it);
            else ++it;
        }

        watch_.clear();
        enemy_towers_.clear();
        for (const auto& tw : obs.towers) {
            if (tw.is_watchtower) watch_.push_back(&tw);
            else if (tw.owner != team_ && tw.owner >= 0 && tw.hp > 0.f) enemy_towers_.push_back(&tw);
        }
        enemy_sprayers_.clear();
        for (const auto& sp : obs.sprayers)
            if (sp.team != team_) enemy_sprayers_.push_back(sp);

        // 集火：可见敌人中综合最低有效生命 + 高威胁
        focus_id_ = -1;
        float best = 1e9f;
        for (const auto& kv : tracks_) {
            const Track& t = kv.second;
            if (obs.tick - t.last_tick > 8) continue;
            float score = t.hp;
            if (t.cls == UnitClass::FIRE) score -= 18.f;
            if (t.cls == UnitClass::ICE) score -= 12.f;
            if (t.cls == UnitClass::SCOUT) score -= 8.f;
            if (t.aura == Element::ICE) score -= 32.f;
            if (t.aura == Element::WATER) score -= 18.f;
            if (t.hp < 38.f) score -= 16.f;
            if (t.charge_ticks >= 6) score -= 16.f;
            if (score < best) {
                best = score;
                focus_id_ = t.id;
            }
        }
    }

    Vec2 choose_goal(const MapData& map, const TeamObs& obs) const {
        Vec2 z = obs.zone_center;
        float zr = obs.zone_radius;
        if (obs.tick >= 500 && dist(army_, z) > zr - 7.f) return z;

        const Tower* best = nullptr;
        float best_s = -1e9f;
        Vec2 mid = (my_spawn_ + opp_spawn_) * 0.5f;
        for (const Tower* tw : watch_) {
            if (tw->owner == team_) continue;
            if (tower_risky(map, tw->pos)) continue; // 贴崖塔只派哨兵，主力不进深渊
            float ds = dist(army_, tw->pos);
            float sc = 36.f - ds * 0.28f + (tw->owner < 0 ? 6.f : 12.f);
            sc -= dist(tw->pos, mid) * 0.08f;
            if (obs.tick >= 500 && dist(tw->pos, z) > zr - 2.f) sc -= 40.f;
            if (sc > best_s) {
                best_s = sc;
                best = tw;
            }
        }

        float fight = enemy_seen_ >= 2 ? dist(army_, enemy_cent_) : 1e9f;
        // 接敌后不再分兵占塔，全军保持战线
        if (fight < 28.f) {
            Vec2 hold = enemy_cent_;
            // 停在敌阵前方约 12 格，让远程先输出
            Vec2 away = (army_ - enemy_cent_);
            if (away.len() > 0.4f) hold = enemy_cent_ + away.norm() * 11.5f;
            if (on_cliff_edge(hold) || tower_risky(map, hold)) hold = inland_from_cliff(map, hold);
            if (obs.tick >= 500 && dist(hold, z) > zr - 3.f) hold = z;
            return hold;
        }
        if (enemy_seen_ > 0 && (enemy_seen_ <= 6 || advantage())) return enemy_cent_;
        if (best && obs.tick < 700) return best->pos;
        if (enemy_seen_ >= 3) return enemy_cent_;
        if (enemy_seen_ == 0 && last_enemy_tick_ >= 0 && obs.tick - last_enemy_tick_ < 90)
            return last_enemy_cent_;
        if (enemy_seen_ == 0 && obs.tick > 160) return opp_spawn_;
        if (obs.tick >= 350) return z;
        return mid;
    }

    bool in_zone(const TeamObs& obs, Vec2 p, float margin = 1.5f) const {
        return dist(p, obs.zone_center) <= obs.zone_radius - margin;
    }

    Vec2 dodge_sprayer(const MapData& map, Vec2 pos) const {
        Vec2 push{};
        for (const auto& sp : enemy_sprayers_) {
            float d = dist(pos, sp.pos);
            if (d > 12.2f || d < 0.05f) continue;
            Vec2 away = (pos - sp.pos).norm();
            Vec2 side{-away.y, away.x};
            float w = (12.2f - d) / 12.2f;
            if (sp.fuse_ticks <= 3) w *= 1.7f;
            push = push + away * w + side * (w * 0.6f);
        }
        return push.len2() < 1e-6f ? Vec2{} : safe_step(map, pos, push);
    }

    const Track* get_focus(int now) const {
        if (focus_id_ < 0) return nullptr;
        auto it = tracks_.find(focus_id_);
        if (it == tracks_.end() || now - it->second.last_tick > 8) return nullptr;
        return &it->second;
    }

    const Track* best_enemy(Vec2 pos, float max_r, bool need_los, const MapData& map, int now, bool prefer_focus) const {
        if (prefer_focus) {
            const Track* f = get_focus(now);
            if (f) {
                Vec2 p = predict(*f, now, 0.f);
                float d = dist(pos, p);
                if (d <= max_r && (!need_los || has_los(map, pos, p))) return f;
            }
        }
        const Track* best = nullptr;
        float best_s = -1e9f;
        for (const auto& kv : tracks_) {
            const Track& t = kv.second;
            if (now - t.last_tick > 12) continue;
            Vec2 p = predict(t, now, 0.f);
            float d = dist(pos, p);
            if (d > max_r) continue;
            if (need_los && !has_los(map, pos, p)) continue;
            float sc = 40.f - d - t.hp * 0.12f;
            if (t.cls == UnitClass::FIRE) sc += 7.f;
            if (t.cls == UnitClass::MELEE) sc += 3.f;
            if (t.charge_ticks >= 6) sc += 9.f;
            if (t.aura == Element::ICE) sc += 18.f;
            if (t.aura == Element::WATER) sc += 10.f;
            if (t.hp < 36.f) sc += 8.f;
            if (sc > best_s) {
                best_s = sc;
                best = &t;
            }
        }
        return best;
    }

    int count_near_enemy(Vec2 p, float r, int now) const {
        int c = 0;
        for (const auto& kv : tracks_) {
            if (now - kv.second.last_tick > 10) continue;
            if (dist(predict(kv.second, now, 0.f), p) <= r) c++;
        }
        return c;
    }
    int count_near_ally(Vec2 p, float r, const TeamObs& obs) const {
        int c = 0;
        for (const auto& u : obs.my_units)
            if (dist(u.pos, p) <= r) c++;
        return c;
    }

    Vec2 cliff_push_dir(const MapData& map, Vec2 me, int now) const {
        Vec2 best_dir{};
        float best = -1e9f;
        for (int k = 0; k < 16; ++k) {
            float a = (float)k * (PI_F / 8.f);
            Vec2 dir = from_ang(a);
            float sc = 0.f;
            int hits = 0, kills = 0;
            for (const auto& kv : tracks_) {
                const Track& t = kv.second;
                if (now - t.last_tick > 8) continue;
                Vec2 ep = predict(t, now, 0.05f);
                Vec2 rel = ep - me;
                float d = rel.len();
                if (d > 3.8f) continue;
                bool point = d <= 1.5f;
                float ang = std::fabs(wrap_pi(ang_of(rel) - a));
                if (!point && ang > 75.f * PI_F / 180.f) continue;
                hits++;
                Vec2 land = ep + dir * 4.5f;
                Tile lt = map.at_pos(land);
                if (lt == Tile::CLIFF || land.x < 0.5f || land.y < 0.5f || land.x > GW - 0.5f || land.y > GH - 0.5f) {
                    sc += 90.f;
                    kills++;
                } else if (lt == Tile::WALL) sc += 16.f;
                else sc += 7.f;
                if (t.charge_ticks > 0) sc += 6.f;
            }
            if (!hits) continue;
            sc += hits * 3.f + kills * 10.f;
            if (sc > best) {
                best = sc;
                best_dir = dir;
            }
        }
        return best < 6.f ? Vec2{} : best_dir;
    }

    Vec2 ice_aim(Vec2 me, int now) const {
        Vec2 best{};
        float best_s = -1e9f;
        for (const auto& kv : tracks_) {
            const Track& t = kv.second;
            if (now - t.last_tick > 10) continue;
            Vec2 p = predict(t, now, 0.50f);
            float d = dist(me, p);
            if (d < 4.6f || d > 16.2f) continue;
            int near = 0;
            float hp = 0.f;
            bool water = false, fire = false;
            for (const auto& kv2 : tracks_) {
                if (now - kv2.second.last_tick > 10) continue;
                Vec2 q = predict(kv2.second, now, 0.50f);
                if (dist(p, q) <= 2.45f) {
                    near++;
                    hp += kv2.second.hp;
                    if (kv2.second.aura == Element::WATER) water = true;
                    if (kv2.second.aura == Element::FIRE) fire = true;
                }
            }
            float sc = near * 13.f - hp * 0.015f - std::fabs(d - 11.5f) * 0.25f;
            if (water) sc += 16.f;
            if (fire) sc += 9.f;
            if (t.cls == UnitClass::FIRE) sc += 6.f;
            if (t.aura == Element::NONE) sc += 3.f;
            if (t.id == focus_id_) sc += 6.f;
            if (sc > best_s) {
                best_s = sc;
                best = p;
            }
        }
        if (best_s < -1e8f) return {};
        Vec2 v = best - me;
        float d = v.len();
        if (d < 5.f && d > 1e-3f) best = me + v.norm() * 5.2f;
        best.x = fclamp(best.x, 1.f, GW - 1.f);
        best.y = fclamp(best.y, 1.f, GH - 1.f);
        return best;
    }

    Vec2 water_aim(Vec2 me, int now) const {
        Vec2 best{};
        float best_s = -1e9f;
        for (int k = 0; k < 16; ++k) {
            float a = (float)k * (PI_F / 8.f);
            Vec2 dir = from_ang(a);
            float sc = 0.f;
            for (const auto& kv : tracks_) {
                if (now - kv.second.last_tick > 10) continue;
                Vec2 p = predict(kv.second, now, 0.55f);
                Vec2 rel = p - me;
                float d = rel.len();
                if (d < 0.4f || d > 11.2f) continue;
                float ang = std::fabs(wrap_pi(ang_of(rel) - a));
                if (ang <= 32.f * PI_F / 180.f) {
                    sc += 8.f + (11.2f - d) * 0.25f;
                    if (kv.second.cls == UnitClass::MELEE) sc += 5.f;
                    if (kv.second.aura == Element::ICE) sc += 7.f;
                }
            }
            if (sc > best_s) {
                best_s = sc;
                best = dir;
            }
        }
        return best_s < 6.f ? Vec2{} : best;
    }

    UnitCmd move_cmd(int id, Vec2 dir) const {
        UnitCmd c;
        c.unit_id = id;
        if (dir.len2() < 1e-8f) {
            c.type = CmdType::IDLE;
            return c;
        }
        dir = dir.norm();
        c.type = CmdType::MOVE;
        c.dx = dir.x;
        c.dy = dir.y;
        return c;
    }

    bool advantage() const {
        if (enemy_seen_ <= 0) return false;
        if (my_alive_ >= enemy_seen_ + 4) return true;
        if (my_hp_ > enemy_hp_ * 1.18f && my_alive_ >= enemy_seen_) return true;
        return false;
    }

    Roster target_roster(const Roster& opp, int turn) const {
        Roster t;
        t.counts = {6, 11, 14, 10, 9};
        if (feat_.cliff_ratio > 0.05f) {
            if (turn >= 8 && opp.counts[2] >= 14) {
                t.counts[3] += 1;
                t.counts[4] += 1;
                t.counts[1] -= 1;
                t.counts[2] -= 1;
            } else {
                t.counts[1] += 2;
                t.counts[2] -= 1;
                t.counts[3] -= 1;
            }
        }
        if (feat_.wall_ratio > 0.10f) {
            t.counts[3] += 3;
            t.counts[2] -= 2;
            t.counts[4] += 1;
            t.counts[1] -= 2;
        }
        if (feat_.n_towers >= 5) {
            t.counts[0] += 1;
            t.counts[4] -= 1;
        }
        if (feat_.choke) {
            t.counts[4] += 2;
            t.counts[3] += 1;
            t.counts[2] -= 2;
            t.counts[1] -= 1;
        }
        if (feat_.cliff_ratio < 0.02f && feat_.wall_ratio < 0.06f) {
            t.counts[2] += 3;
            t.counts[0] += 1;
            t.counts[1] -= 3;
            t.counts[4] -= 1;
        }

        int om = opp.counts[1], os = opp.counts[0], of = opp.counts[2], oi = opp.counts[3], ow = opp.counts[4];
        if (om >= 16) {
            t.counts[4] += 3;
            t.counts[3] += 2;
            t.counts[2] -= 3;
            t.counts[1] -= 2;
        }
        if (om <= 6 && turn >= 8) {
            t.counts[1] += 4;
            t.counts[0] += 1;
            t.counts[2] -= 3;
            t.counts[3] -= 2;
        }
        if (of >= 14) {
            t.counts[1] += 2;
            t.counts[3] += 3;
            t.counts[4] += 2;
            t.counts[2] -= 4;
            t.counts[0] -= 1;
        }
        if (oi >= 14) {
            t.counts[1] += 2;
            t.counts[4] += 2;
            t.counts[3] -= 2;
            t.counts[2] -= 2;
        }
        if (ow >= 14) {
            t.counts[1] += 3;
            t.counts[2] += 1;
            t.counts[4] -= 3;
            t.counts[0] -= 1;
        }
        if (os <= 3 && turn >= 6) {
            t.counts[0] += 2;
            t.counts[2] -= 1;
            t.counts[4] -= 1;
        }
        if (of + oi + ow >= 36) {
            t.counts[1] += 3;
            t.counts[0] += 1;
            t.counts[3] -= 2;
            t.counts[4] -= 2;
        }

        for (int c = 0; c < 5; ++c) t.counts[c] = std::max(0, t.counts[c]);
        t.normalize();
        auto bump = [&](int idx, int need, int floor_other) {
            while (t.counts[idx] < need) {
                int donor = -1, mx = -1;
                for (int c = 0; c < 5; ++c) {
                    if (c == idx) continue;
                    if (t.counts[c] > floor_other && t.counts[c] > mx) {
                        mx = t.counts[c];
                        donor = c;
                    }
                }
                if (donor < 0) break;
                t.counts[donor]--;
                t.counts[idx]++;
            }
        };
        bump(0, 5, 6);
        bump(1, 8, 6);
        bump(2, 8, 6);
        bump(3, 7, 6);
        bump(4, 6, 6);
        if (t.counts[1] > 14) {
            int extra = t.counts[1] - 14;
            t.counts[1] -= extra;
            t.counts[2] += extra;
        }
        t.normalize();
        return t;
    }

public:
    std::string name() const override { return "grok4_7"; }

    std::vector<UnitClass> draft_pick(const MapData& map, int team, int turn, int pick_count,
                                      const Roster& my_cur, const Roster& opp_cur) override {
        if (!feat_ready_) analyze_map(map, team);
        Roster target = target_roster(opp_cur, turn);
        Roster cur = my_cur;
        std::vector<UnitClass> picks;
        picks.reserve(pick_count);
        for (int k = 0; k < pick_count; ++k) {
            int best_c = 2, best_def = -9999;
            for (int c = 0; c < 5; ++c) {
                int def = (target.counts[c] - cur.counts[c]) * 10;
                if (c == 0 && cur.counts[0] < 4) def += 8;
                if (c == 2 && cur.counts[2] < 6) def += 5;
                if (c == 1 && cur.counts[1] >= 13) def -= 12;
                if (def > best_def) {
                    best_def = def;
                    best_c = c;
                }
            }
            cur.counts[best_c]++;
            picks.push_back((UnitClass)best_c);
        }
        return picks;
    }

    void on_draft_complete(const MapData& map, int team, const Roster& blue, const Roster& red) override {
        analyze_map(map, team);
        tracks_.clear();
        flow_ok_ = false;
        (void)blue;
        (void)red;
    }

    std::vector<UnitCmd> decide(const MapData& map, const TeamObs& obs) override {
        if (!feat_ready_) analyze_map(map, obs.team);
        ingest(obs);

        Vec2 goal = choose_goal(map, obs);
        if (!flow_ok_ || dist(goal, flow_goal_) > 3.2f || obs.tick - flow_tick_ >= 7) {
            build_flow(map, goal);
            flow_tick_ = obs.tick;
        }

        const int n = (int)obs.my_units.size();
        std::vector<UnitCmd> cmds(n);
        float fight_d = enemy_seen_ >= 2 ? dist(army_, enemy_cent_) : 1e9f;
        bool fighting = fight_d < 26.f;
        bool commit = fighting && (advantage() || fight_d < 12.f || obs.tick > 140);

        std::vector<int> cap_assign(n, -1);
        if (!fighting) {
            for (int ti = 0; ti < (int)watch_.size(); ++ti) {
                const Tower* tw = watch_[ti];
                if (tw->owner == team_) continue;
                if (obs.tick >= 500 && dist(tw->pos, obs.zone_center) > obs.zone_radius) continue;
                bool risky = tower_risky(map, tw->pos);
                int need = risky ? 2 : 3;
                for (int k = 0; k < need; ++k) {
                    int best = -1;
                    float bd = 1e9f;
                    for (int i = 0; i < n; ++i) {
                        if (cap_assign[i] >= 0) continue;
                        const UnitObs& u = obs.my_units[i];
                        if (u.cls == UnitClass::FIRE || u.cls == UnitClass::ICE) continue;
                        if (risky && u.cls != UnitClass::SCOUT) continue;
                        float d = dist(u.pos, tw->pos);
                        if (u.cls == UnitClass::SCOUT) d -= 5.f;
                        if (d < bd) {
                            bd = d;
                            best = i;
                        }
                    }
                    if (best >= 0 && bd < 48.f) cap_assign[best] = ti;
                }
            }
        }

        Vec2 to_enemy = (enemy_cent_ - army_);
        Vec2 fwd = to_enemy.len() > 0.4f ? to_enemy.norm() : (opp_spawn_ - my_spawn_).norm();
        Vec2 back = fwd * -1.f;

        for (int idx = 0; idx < n; ++idx) {
            const UnitObs& u = obs.my_units[idx];
            UnitCmd cmd;
            cmd.unit_id = u.id;
            if (u.freeze_timer > 0) {
                cmds[idx] = cmd;
                continue;
            }

            Vec2 dodge = dodge_sprayer(map, u.pos);
            bool out_zone = obs.tick >= 490 && !in_zone(obs, u.pos, 2.0f);

            if (u.cls == UnitClass::WATER && u.water_channel_ticks > 0) {
                cmd.type = CmdType::IDLE;
                cmds[idx] = cmd;
                continue;
            }
            if (u.cls == UnitClass::SCOUT && u.build_ticks > 0) {
                int threat = count_near_enemy(u.pos, 8.5f, obs.tick);
                if (threat == 0 || u.build_ticks >= 16) {
                    cmd.type = CmdType::BUILD_TOWER;
                    cmds[idx] = cmd;
                    continue;
                }
            }
            if (u.cls == UnitClass::FIRE && u.charge_ticks > 0) {
                const Track* tgt = best_enemy(u.pos, 19.5f, true, map, obs.tick, true);
                bool danger = false;
                for (const auto& kv : tracks_) {
                    if (obs.tick - kv.second.last_tick > 8) continue;
                    if (kv.second.cls == UnitClass::MELEE && dist(u.pos, predict(kv.second, obs.tick, 0.25f)) < 6.8f)
                        danger = true;
                }
                if (tgt && !danger && dodge.len2() < 1e-6f) {
                    float extra = 0.30f + dist(u.pos, tgt->pos) / 32.f;
                    Vec2 aim = predict(*tgt, obs.tick, extra);
                    bool melt = tgt->aura == Element::ICE || tgt->aura == Element::WATER;
                    if (u.charge_ticks >= 14 || (u.charge_ticks >= 7 && melt) || (u.charge_ticks >= 8 && tgt->hp < 30.f)) {
                        cmd.type = CmdType::RELEASE;
                        cmd.tx = aim.x;
                        cmd.ty = aim.y;
                        cmds[idx] = cmd;
                        continue;
                    }
                    cmd.type = CmdType::CHARGE;
                    Vec2 hold = back;
                    if (dist(u.pos, enemy_cent_) < 11.f) hold = (u.pos - enemy_cent_).norm();
                    hold = safe_step(map, u.pos, hold);
                    cmd.dx = hold.x;
                    cmd.dy = hold.y;
                    cmds[idx] = cmd;
                    continue;
                }
                if (tgt) {
                    Vec2 aim = predict(*tgt, obs.tick, 0.35f);
                    cmd.type = CmdType::RELEASE;
                    cmd.tx = aim.x;
                    cmd.ty = aim.y;
                    cmds[idx] = cmd;
                    continue;
                }
            }

            if (dodge.len2() > 1e-6f && u.cls != UnitClass::MELEE) {
                cmds[idx] = move_cmd(u.id, dodge);
                continue;
            }
            if (out_zone) {
                Vec2 dir = (obs.zone_center - u.pos).norm();
                cmds[idx] = move_cmd(u.id, safe_step(map, u.pos, dir));
                continue;
            }

            // 站在崖边且附近有敌：立刻内撤，防止被推
            if (on_cliff_edge(u.pos) && count_near_enemy(u.pos, 7.5f, obs.tick) > 0) {
                Vec2 inland = inland_from_cliff(map, u.pos);
                cmds[idx] = move_cmd(u.id, safe_step(map, u.pos, inland - u.pos));
                continue;
            }

            if (u.cls == UnitClass::MELEE) {
                Vec2 pdir = (u.push_cd <= 0) ? cliff_push_dir(map, u.pos, obs.tick) : Vec2{};
                if (pdir.len2() > 1e-6f) {
                    cmd.type = CmdType::PUSH;
                    cmd.dx = pdir.x;
                    cmd.dy = pdir.y;
                    cmds[idx] = cmd;
                    continue;
                }
                const Track* tgt = best_enemy(u.pos, 16.f, false, map, obs.tick, false);
                const Track* backline = nullptr;
                float bsc = -1e9f;
                for (const auto& kv : tracks_) {
                    if (obs.tick - kv.second.last_tick > 8) continue;
                    if (kv.second.cls != UnitClass::FIRE && kv.second.cls != UnitClass::ICE) continue;
                    float d = dist(u.pos, predict(kv.second, obs.tick, 0.1f));
                    if (d > 15.5f) continue;
                    float sc = 20.f - d + (kv.second.cls == UnitClass::FIRE ? 6.f : 0.f);
                    if (sc > bsc) { bsc = sc; backline = &kv.second; }
                }
                if (backline && fighting) tgt = backline;
                if (tgt) {
                    Vec2 ep = predict(*tgt, obs.tick, 0.12f);
                    float d = dist(u.pos, ep);
                    if (d <= 3.05f && u.atk_cd <= 0.f) {
                        cmd.type = CmdType::ATTACK;
                        cmd.target_id = tgt->id;
                        cmds[idx] = cmd;
                        continue;
                    }
                    int local_e = count_near_enemy(u.pos, 8.f, obs.tick);
                    int local_a = count_near_ally(u.pos, 8.f, obs);
                    bool can_dash = (u.dash_cd <= 0) || (u.dash_recast_timer > 0);
                    bool dive_ok = commit || tgt->cls != UnitClass::MELEE || local_a >= local_e;
                    if (can_dash && dive_ok && d > 3.4f && d < 14.8f && !on_cliff_edge(ep)) {
                        Vec2 dir = (ep - u.pos).norm();
                        if (u.dash_recast_timer > 0 && (local_e > local_a + 1 || d < 3.8f))
                            dir = (u.pos - ep).norm();
                        cmd.type = CmdType::DASH;
                        cmd.dx = dir.x;
                        cmd.dy = dir.y;
                        cmds[idx] = cmd;
                        continue;
                    }
                    // 未到总攻时机：在远程前方 4 格列阵，不单独冲锋
                    if (!commit && fighting) {
                        Vec2 line = enemy_cent_ + back * 8.5f;
                        Vec2 dir = flow_dir(map, u.pos, line);
                        cmds[idx] = move_cmd(u.id, safe_step(map, u.pos, dir));
                        continue;
                    }
                    cmds[idx] = move_cmd(u.id, safe_step(map, u.pos, flow_dir(map, u.pos, ep)));
                    continue;
                }
            }

            if (u.cls == UnitClass::FIRE && u.atk_cd <= 0.f) {
                const Track* tgt = best_enemy(u.pos, 18.2f, true, map, obs.tick, true);
                if (tgt) {
                    float extra = 0.30f + dist(u.pos, tgt->pos) / 32.f;
                    Vec2 aim = predict(*tgt, obs.tick, extra);
                    float d = dist(u.pos, aim);
                    bool close_melee = false;
                    for (const auto& kv : tracks_) {
                        if (kv.second.cls == UnitClass::MELEE && obs.tick - kv.second.last_tick <= 8 &&
                            dist(u.pos, predict(kv.second, obs.tick, 0.2f)) < 7.2f)
                            close_melee = true;
                    }
                    if (d <= 18.2f && has_los(map, u.pos, aim)) {
                        if (!close_melee && d >= 9.2f) {
                            cmd.type = CmdType::CHARGE;
                            cmds[idx] = cmd;
                            continue;
                        }
                        if (d <= 10.5f) {
                            cmd.type = CmdType::ATTACK;
                            cmd.tx = aim.x;
                            cmd.ty = aim.y;
                            cmds[idx] = cmd;
                            continue;
                        }
                    }
                }
                for (const Tower* tw : enemy_towers_) {
                    float d = dist(u.pos, tw->pos);
                    if (d <= 18.f && has_los(map, u.pos, tw->pos)) {
                        if (d >= 9.5f) {
                            cmd.type = CmdType::CHARGE;
                        } else {
                            cmd.type = CmdType::ATTACK;
                            cmd.tx = tw->pos.x;
                            cmd.ty = tw->pos.y;
                            cmd.target_id = tw->id;
                        }
                        cmds[idx] = cmd;
                        break;
                    }
                }
                if (cmd.type != CmdType::IDLE) continue;
            }

            if (u.cls == UnitClass::ICE && u.atk_cd <= 0.f) {
                Vec2 aim = ice_aim(u.pos, obs.tick);
                if (aim.len2() > 1e-4f) {
                    cmd.type = CmdType::ATTACK;
                    cmd.tx = aim.x;
                    cmd.ty = aim.y;
                    cmds[idx] = cmd;
                    continue;
                }
                for (const Tower* tw : enemy_towers_) {
                    float d = dist(u.pos, tw->pos);
                    if (d >= 5.f && d <= 16.f) {
                        cmd.type = CmdType::ATTACK;
                        cmd.tx = tw->pos.x;
                        cmd.ty = tw->pos.y;
                        cmd.target_id = tw->id;
                        cmds[idx] = cmd;
                        break;
                    }
                }
                if (cmd.type != CmdType::IDLE) continue;
            }

            if (u.cls == UnitClass::WATER && u.atk_cd <= 0.f) {
                Vec2 aim = water_aim(u.pos, obs.tick);
                if (aim.len2() > 1e-6f) {
                    cmd.type = CmdType::ATTACK;
                    cmd.tx = u.pos.x + aim.x * 8.f;
                    cmd.ty = u.pos.y + aim.y * 8.f;
                    cmd.dx = aim.x;
                    cmd.dy = aim.y;
                    cmds[idx] = cmd;
                    continue;
                }
            }

            if (u.cls == UnitClass::SCOUT) {
                if (!u.built_tower && u.build_ticks == 0 && !fighting) {
                    int allies = count_near_ally(u.pos, 7.f, obs);
                    int foes = count_near_enemy(u.pos, 11.f, obs.tick);
                    bool near_home = dist(u.pos, my_spawn_) < 9.f;
                    if (allies >= 3 && foes == 0 && !near_home && walkable_pos(map, u.pos) && obs.tick > 35) {
                        cmd.type = CmdType::BUILD_TOWER;
                        cmds[idx] = cmd;
                        continue;
                    }
                }
                if (u.atk_cd <= 0.f) {
                    const Track* tgt = best_enemy(u.pos, 12.5f, true, map, obs.tick, true);
                    if (tgt) {
                        Vec2 aim = predict(*tgt, obs.tick, 0.30f + dist(u.pos, tgt->pos) / 28.f);
                        if (has_los(map, u.pos, aim) && dist(u.pos, aim) <= 12.6f) {
                            cmd.type = CmdType::ATTACK;
                            cmd.tx = aim.x;
                            cmd.ty = aim.y;
                            cmds[idx] = cmd;
                            continue;
                        }
                    }
                    for (const Tower* tw : enemy_towers_) {
                        if (dist(u.pos, tw->pos) <= 12.5f && has_los(map, u.pos, tw->pos)) {
                            cmd.type = CmdType::ATTACK;
                            cmd.tx = tw->pos.x;
                            cmd.ty = tw->pos.y;
                            cmd.target_id = tw->id;
                            cmds[idx] = cmd;
                            break;
                        }
                    }
                    if (cmd.type != CmdType::IDLE) continue;
                }
            }

            Vec2 dest = goal;
            if (cap_assign[idx] >= 0) dest = watch_[cap_assign[idx]]->pos;
            else if (u.cls == UnitClass::FIRE || u.cls == UnitClass::ICE || u.cls == UnitClass::WATER) {
                dest = melee_cent_ + back * ((u.cls == UnitClass::FIRE) ? 6.5f : 5.2f);
                const Track* tgt = best_enemy(u.pos, 22.f, false, map, obs.tick, true);
                if (tgt) {
                    Vec2 ep = predict(*tgt, obs.tick, 0.2f);
                    float d = dist(u.pos, ep);
                    float want = (u.cls == UnitClass::ICE) ? 12.f : (u.cls == UnitClass::FIRE ? 14.f : 9.0f);
                    if (d > want + 1.8f) dest = ep + (u.pos - ep).norm() * want;
                    else if (d < want - 2.2f) dest = u.pos + (u.pos - ep).norm() * 4.0f;
                    else dest = u.pos;
                }
                for (const auto& kv : tracks_) {
                    if (kv.second.cls != UnitClass::MELEE) continue;
                    if (obs.tick - kv.second.last_tick > 8) continue;
                    Vec2 ep = predict(kv.second, obs.tick, 0.15f);
                    if (dist(u.pos, ep) < 6.5f) dest = u.pos + (u.pos - ep).norm() * 5.5f;
                }
            } else if (u.cls == UnitClass::SCOUT) {
                dest = fighting ? (army_ + back * 2.f) : (army_ + fwd * 5.5f);
                if (enemy_seen_ == 0 && obs.tick > 140) {
                    dest = last_enemy_tick_ >= 0 ? last_enemy_cent_ : opp_spawn_;
                    dest.y += ((u.id % 5) - 2) * 6.f;
                }
            } else if (u.cls == UnitClass::MELEE && fighting && !commit) {
                dest = enemy_cent_ + back * 8.5f;
            }

            dest = inland_from_cliff(map, dest);
            if (obs.tick >= 500 && dist(dest, obs.zone_center) > obs.zone_radius - 3.f) dest = obs.zone_center;

            Vec2 dir = flow_dir(map, u.pos, dest);
            if (dist(u.pos, dest) < 1.3f && cap_assign[idx] < 0) {
                Vec2 sep{};
                for (const auto& o : obs.my_units) {
                    if (o.id == u.id) continue;
                    float d = dist(u.pos, o.pos);
                    if (d < 2.15f && d > 0.05f) sep = sep + (u.pos - o.pos).norm() * (2.15f - d);
                }
                dir = sep.len2() > 1e-4f ? sep.norm() : Vec2{};
            }
            cmds[idx] = move_cmd(u.id, safe_step(map, u.pos, dir));
        }
        return cmds;
    }
};

}  // namespace

int main() {
    ContestBot bot;
    return elemwar::run_stdio_bot(bot);
}
