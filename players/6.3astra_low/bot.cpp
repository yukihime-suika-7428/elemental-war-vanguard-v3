// Astra | Elemental War V3
// All geometry comes from INIT/MAP. Enemy tracks are local to each observer.
#include "include/bot_sdk.hpp"
#include <memory>

using namespace elemwar;
using namespace std;

using V = Vec2;
using C = UnitClass;
using A = CmdType;
constexpr int W = MAP_W, H = MAP_H, N = W*H;

int cell(V p) { return clamp(int(p.y), 0, H-1)*W+clamp(int(p.x), 0, W-1); }
V center(int i) {return {i%W+.5f, i/W+.5f};}
V rotateBy(V p, float a) {return {p.x*cosf(a)-p.y*sinf(a), p.y*cosf(a)+p.x*sinf(a)};}
V limit(V v, float r) { return v.len2()>r*r ? v.norm()*r : v; }

struct Arena {
    const MapData* map;
    vector<int> edges[N];
    float danger[N] = {};
    int nearest[N], cliffs = 0, walls = 0;
    // Cache on demand. Even the full 9600 x 9600 table fits in 176 MiB.
    using Field = array<short, N>;
    unique_ptr<Field> fields[N];

    void init(const MapData& m) {
        map = &m;
        int q[N], n = 0;
        for (int i = 0; i<N; i++) {
            nearest[i] = -1;
            cliffs += m.tiles[i] == Tile::CLIFF;
            walls += m.tiles[i] == Tile::WALL;
            if (m.tiles[i] != Tile::OPEN) continue;
            nearest[i] = i; q[n++] = i;
            for (int d : {1, -1, W, -W}) {
                int j = i+d;
                if (j >= 0 && j<N && abs(j%W-i%W) <= 1 && m.tiles[j] == Tile::OPEN) edges[i].push_back(j);
            }
        }
        // Distance to the nearest lethal edge within one push.
        for (int i = 0; i<N; i++) if (nearest[i] == i) {
            for (int y = -4; y <= 4; y++) for (int x = -4; x <= 4; x++)
                if (m.at(i%W+x, i/W+y) == Tile::CLIFF)
                    danger[i] = max(danger[i], 5.f-sqrtf(float(x*x+y*y)));
        }
        // Project rally points embedded in rock or void onto open terrain.
        for (int h = 0; h<n; h++) {
            int i = q[h];
            for (int d : {1, -1, W, -W}) {
                int j = i+d;
                if (j >= 0 && j<N && abs(j%W-i%W) <= 1 && nearest[j]<0) {
                    nearest[j] = nearest[i]; q[n++] = j;
                }
            }
        }
    }

    // Four-way reverse BFS, followed by line-of-travel smoothing in steer().
    const Field& field(int goal) {
        if (!fields[goal]) {
            auto& f = *(fields[goal] = make_unique<Field>());
            f.fill(30000);
            int q[N], n = 1;
            q[0] = goal;
            f[goal] = 0;
            for (int h = 0; h<n; h++) {
                int i = q[h];
                for (int j : edges[i]) if (f[j] == 30000) {
                    f[j] = f[i]+1;
                    q[n++] = j;
                }
            }
        }
        return *fields[goal];
    }

    Tile ray(V a, V b) const {
        int n = int(dist(a, b)*6)+1;
        V step = (b-a)*(1.f/n);
        for (int i = 1; i <= n; i++) {
            Tile t = map->at_pos(a+step*float(i));
            if (t != Tile::OPEN) return t;
        }
        return Tile::OPEN;
    }

    V steer(V p, V goal) {
        int g = nearest[cell(goal)], i = nearest[cell(p)];
        if (g != cell(goal)) goal = center(g);
        if (ray(p, goal) == Tile::OPEN) return (goal-p).norm();
        // If the goal is on another island, approach its nearest reachable shore.
        if (field(g)[i] == 30000) {
            const auto& reach = field(i);
            float best = 1e9f;
            for (int j = 0; j<N; j++) if (reach[j]<30000) {
                float score = dist2(center(j), goal);
                if (score<best) { best = score; g = j; }
            }
            goal = center(g);
        }
        auto& f = field(g);
        V point = center(i);
        for (int k = 0; k<12 && i != g; k++) {
            int next = i; float best = 1e9f;
            for (int j : edges[i]) if (f[j]<f[i]) {
                float v = dist2(center(j), goal);
                if (v<best) { next = j; best = v; }
            }
            if (next == i || ray(p, center(next)) != Tile::OPEN) break;
            point = center(next); i = next;
        }
        return (point-p).norm();
    }
};

struct Track {
    V p, v;
    int tick = -100;
};

struct Target {
    Sighting s;
    V p, v; // Extrapolated position and velocity per tick.
    float d;
    int age;
};

struct Astra : IBot {
    Arena arena;
    // Track local observations and detect units stuck behind a corner.
    V progress[100]{};
    int retry[100]{}, lastContact[100]{};
    Track history[100][100];
    V directions[32];

    string name() const override { return "Astra"; }

    vector<C> draft_pick(const MapData& m, int /*team*/, int turn, int count,
                         const Roster& mine, const Roster& opp) override {
        if (turn <= 1) {
            arena.init(m);
            for (int i = 0; i<32; i++) directions[i] = rotateBy({1, 0}, i*PI_F/16);
        }
        // Keep the last few picks flexible until the opponent reveals its front line.
        int scouts = 3+(arena.walls>1000)+(arena.cliffs>900 && opp.counts[1]<18);
        if (opp.counts[1] >= 36 && arena.walls<800) scouts = 2;
        Roster target{{scouts, 50-scouts, 0, 0, 0}};
        auto cur = mine.counts;
        vector<C> out;
        while (count--) {
            int b = 0;
            for (int j = 1; j<5; j++) if (target.counts[j]-cur[j]>target.counts[b]-cur[b]) b = j;
            cur[b]++;
            out.push_back(C(b));
        }
        return out;
    }

    vector<Target> predict(const UnitObs& u, int tick) {
        vector<Target> enemies;
        enemies.reserve(u.visible_enemies.size());
        for (const Sighting& e : u.visible_enemies) {
            Track& h = history[u.id][e.unit_id];
            int dt = e.tick-h.tick;
            if (dt>0) {
                // A dash or knockback is not sustainable velocity.
                V v = (e.pos-h.p)*(1.f/dt);
                h.v = dt>4 || v.len()>.82f ? V{} : h.v*.36f+v*.64f;
                h.p = e.pos;
                h.tick = e.tick;
            }
            int age = max(0, tick-e.tick);
            V v = e.freeze_timer>age ? V{} : h.v;
            V x = e.pos+v*min(3.f, age*.83f);
            if (arena.ray(e.pos, x) != Tile::OPEN) x = e.pos;
            enemies.push_back({e, x, v, dist(x, u.pos), age});
        }
        return enemies;
    }

    V pushDirection(const UnitObs& u, const vector<Target>& enemies) const {
        float best = 0;
        V dir{};
        for (V v : directions) {
            float sum = 0;
            for (const auto& e : enemies) {
                if (e.age>6 || e.d>3.74f) continue;
                if (e.d>1.45f && dot(e.p-u.pos, v)<.27f*e.d) continue;
                Tile t = arena.ray(e.p, e.p+v*PUSH_DISTANCE);
                float value = t == Tile::CLIFF ? 15.f : t == Tile::WALL ? 3.5f : 1.f;
                sum += value*(e.d>3.2f ? .74f : 1.f);
            }
            if (sum>best) { best = sum; dir = v; }
        }
        // Keep the displacement available for a cliff kill or a packed group.
        return best >= (u.atk_cd <= 0 ? 12.f : 7.5f) ? dir : V{};
    }

    V dashDirection(const UnitObs& u, const vector<Target>& enemies, const Target& prey,
                    V walk, const int* assigned, const TeamObs& o) const {
        float trigger = u.dash_recast_timer>0 ? 9.5f : 10.5f;
        if (prey.d <= 4.4f || prey.d >= trigger || prey.age >= 10) return {};
        float best = 2.25f;
        V dash{};
        for (V v : directions) {
            if (dot(v, walk)<.24f) continue;
            V q = u.pos+v*DASH_DISTANCE;
            if (arena.ray(u.pos, q) != Tile::OPEN) continue;
            if (o.tick>500 && dist(q, o.zone_center)>o.zone_radius-1) continue;
            float quality = -50;
            for (const auto& e : enemies) {
                if (e.age>10) continue;
                float d = dist(e.p+e.v, q);
                float score = prey.d-d-.36f*assigned[e.s.unit_id]+(e.s.cls == C::MELEE ? 0 : 1.3f);
                if (d<2.55f) score += 3;
                quality = max(quality, score);
            }
            quality += dot(v, walk)-arena.danger[cell(q)]*.8f;
            if (quality>best) { best = quality; dash = v; }
        }
        return dash;
    }

    vector<UnitCmd> decide(const MapData& m, const TeamObs& o) override {
        vector<UnitCmd> result;
        // Reservations only affect the ranking of locally visible opponents.
        int assigned[100] = {};
        result.reserve(o.my_units.size());
        V home = o.team ? m.spawn_red : m.spawn_blue;
        V forward = ((m.spawn_blue+m.spawn_red)*.5f-home).norm();
        V side = {-forward.y, forward.x};
        V mid = (m.spawn_blue+m.spawn_red)*.5f;
        V rally = mid;
        float best = 1e9f;
        // Prefer a central tower with room to fight away from a cliff.
        if (o.tick<500) for (V t : m.watchtowers) {
            float score = dist(t, mid)+.13f*dist(t, home)+2*arena.danger[cell(t)];
            if (score<best) { best = score; rally = t; }
        }
        if (o.tick>500) {
            float margin = max(0.f, o.zone_radius-12);
            rally = o.zone_center+limit(mid-o.zone_center, margin);
        }
        for (const auto& u : o.my_units) {
            UnitCmd& cmd = result.emplace_back();
            cmd.unit_id = u.id;
            V p = u.pos;
            auto direct = [&](A a, V v) { cmd.type = a; cmd.dx = v.x; cmd.dy = v.y; };
            auto aim = [&](V t) { cmd.type = A::ATTACK; cmd.tx = t.x; cmd.ty = t.y; };
            auto enemies = predict(u, o.tick);
            int id = u.id;
            if (o.tick%12 == 0) {
                if (dist(progress[id], p)<1.5f) retry[id] = o.tick+10;
                progress[id] = p;
            }
            if (u.freeze_timer) continue;
            bool melee = u.cls == C::MELEE;
            float range = get_spec(u.cls).range;

            // Pursuit and the next swing may have different optimal targets.
            Target *prey = nullptr, *hit = nullptr;
            float high = -1e8f, shot = -1e8f;
            for (auto& e : enemies) {
                int id = e.s.unit_id;
                float score = -e.d-.65f*e.age-.009f*e.s.hp-.56f*assigned[id];
                if (melee && e.s.cls != C::MELEE) score += 1.2f;
                bool visible = has_los(m, p, e.p);
                if (!visible) score -= 6;
                if (melee && arena.ray(p, e.p) != Tile::OPEN) score -= 7;
                if (score>high) { high = score; prey = &e; }
                if (e.d>range+.14f || e.age>7 || !visible) continue;
                float value = -.022f*e.s.hp-.6f*e.d-2.f*max(0, assigned[id]-int(e.s.hp/30));
                if (melee && e.d>2.6f) value -= 3;
                if (e.s.hp <= 30) value += 3;
                if (value>shot) { shot = value; hit = &e; }
            }
            if (prey) lastContact[id] = o.tick;
            if (melee && u.push_cd <= 0 && prey) {
                V dir = pushDirection(u, enemies);
                if (dir.len2()>0) { direct(A::PUSH, dir); continue; }
            }
            if (hit && u.atk_cd <= 0) {
                assigned[hit->s.unit_id]++;
                aim(hit->p+hit->v*(melee ? 0.f : hit->d/3.5f));
                if (melee) cmd.target_id = hit->s.unit_id;
                continue;
            }

            // Keep the front spread out on approach, then converge on contact.
            float lane = (u.id%10-4.5f)*2.65f;
            if (side.y<0) lane = -lane;
            lane *= min(1.f, o.zone_radius/25.f);
            V goal = rally+side*lane-forward*(melee ? 0.f : 1.f);
            if (!prey && o.tick>165 && o.tick-lastContact[id]>25) {
                // Sweep through the circle when contact is lost; each file has its own phase.
                float span = min(21.f, max(1.f, o.zone_radius-5.f));
                float a = (o.tick/85+id%5)*1.256637f;
                goal = o.zone_center+rotateBy(forward, a)*span;
                if (o.tick<500 && id%4 == 0) goal = mid+forward*23.f+side*lane;
                if (!melee && !u.built_tower && dist(p, mid)<19 && o.tick<500) {
                    cmd.type = A::BUILD_TOWER;
                    continue;
                }
            }
            bool retreat = false;
            if (prey) {
                goal = prey->p;
                if (melee) assigned[prey->s.unit_id]++;
                if (!melee && prey->d<11 && has_los(m, p, goal)) {
                    retreat = true;
                    goal = p+(p-goal).norm()*5;
                }
            }
            // Don't chase a decoy out of the last safe circle.
            float margin = o.zone_radius-dist(p, o.zone_center);
            if (o.tick>500 && margin<3 && (!prey || prey->d>4 || o.tick>1350)) {
                goal = o.zone_center;
                retreat = false;
            }
            if (o.tick>900 && !retreat) {
                goal = o.zone_center+limit(goal-o.zone_center, o.zone_radius-2);
            }
            bool stuck = !prey && retry[id]>o.tick;
            V walk = arena.steer(p, goal);
            if (retreat) walk = (goal-p).norm();
            if (melee && o.tick>500 && margin<-3 && (u.dash_cd <= 0 || u.dash_recast_timer>0)) {
                V q = p+walk*DASH_DISTANCE;
                if (arena.ray(p, q) == Tile::OPEN && dist(q, o.zone_center)<dist(p, o.zone_center)-4) {
                    direct(A::DASH, walk);
                    continue;
                }
            }
            if (melee && prey && (u.dash_cd <= 0 || u.dash_recast_timer>0)) {
                V dash = dashDirection(u, enemies, *prey, walk, assigned, o);
                if (dash.len2()>0) { direct(A::DASH, dash); continue; }
            }

            // Combine local separation, lateral feints and cliff clearance.
            V spread{};
            for (auto& a : o.my_units) if (a.id != u.id && dist2(a.pos, p)<6.25f)
                spread = spread+(p-a.pos).norm()*(2.5f-dist(a.pos, p));
            float avoid = melee && prey && prey->d<4 ? .14f : .62f;
            V wish = walk+limit(spread*avoid, 1.16f);
            if (prey && prey->d>5) {
                V lateral = {-walk.y, walk.x};
                wish = wish+lateral*((o.tick/5+u.id)%2 == 0 ? .4f : -.4f);
            }
            // The sprayer direction is secret. Move out of range or across its axis.
            for (const auto& sp : o.sprayers) if (sp.team != o.team && sp.fuse_ticks>2) {
                float d = dist(p, sp.pos);
                if (d>12 || d<.01f) continue;
                V away = (p-sp.pos).norm();
                if (d>10) wish = wish+away*.55f;
                else if (d<4) {
                    V tangent = {-away.y, away.x};
                    wish = wish+tangent*(dot(tangent, walk)>0 ? .48f : -.48f);
                }
            }
            if (stuck) wish = walk;
            float bestMove = -1e8f;
            V move{};
            for (V v : directions) {
                if (m.at_pos(p+v*get_spec(u.cls).speed*.1f) != Tile::OPEN) continue;
                float quality = dot(v, wish);
                if (o.tick>500 && margin<2) quality += dot(v, (o.zone_center-p).norm())*.8f;
                if (!stuck && m.at_pos(p+v*1.8f) == Tile::CLIFF) quality -= .85f;
                if (!stuck) quality -= arena.danger[cell(p+v*1.25f)]*(prey ? .42f : .14f);
                if (quality>bestMove) { move = v; bestMove = quality; }
            }
            if (dist(p, goal)<.5f) move = {};
            direct(A::MOVE, move);
        }
        return result;
    }
};

int main() {
    static Astra bot;
    return run_stdio_bot(bot);
}
