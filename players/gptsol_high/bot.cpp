#include "include/bot_sdk.hpp"

#include <queue>
#include <utility>

using namespace elemwar;

namespace {
constexpr int Cells = MAP_W * MAP_H;
constexpr int Slots = 2 * TEAM_SIZE;
constexpr float Inf = 1e8f;
constexpr std::array<int, 8> StepX{1, 1, 0, -1, -1, -1, 0, 1};
constexpr std::array<int, 8> StepY{0, 1, 1, 1, 0, -1, -1, -1};

float clip(float x, float high = 1.f) { return std::clamp(x, 0.f, high); }
Vec2 side(Vec2 v) { return {-v.y, v.x}; }
Vec2 rotate(Vec2 v, float cs, float sn) { return v * cs + side(v) * sn; }

UnitCmd order(int id, CmdType type, Vec2 dir = {}, Vec2 aim = {}, int target = -1) {
    return {id, type, dir.x, dir.y, aim.x, aim.y, target};
}

struct Arena {
    std::array<float, Cells> cliff{};
    std::array<float, Cells> wall{};
    std::array<float, Cells> fromHome{};
    std::array<float, Cells> fromEnemy{};
    std::array<std::array<int, 8>, Cells> edge{};
    std::array<std::array<float, 8>, Cells> cost{};
    std::array<int, Cells> component{};
    const MapData* map = nullptr;
    Vec2 home, enemy, axis, center;
    float cover = 0.f;
    float rift = 0.f;
    float choke = 0.f;

    static int cell(Vec2 p) {
        int x = std::clamp(static_cast<int>(p.x), 0, MAP_W - 1);
        int y = std::clamp(static_cast<int>(p.y), 0, MAP_H - 1);
        return y * MAP_W + x;
    }

    static Vec2 point(int c) {
        return {static_cast<float>(c % MAP_W) + .5f, static_cast<float>(c / MAP_W) + .5f};
    }

    bool open(Vec2 p) const { return map->at_pos(p) == Tile::OPEN; }

    void distanceTo(Tile obstacle, std::array<float, Cells>& result) const {
        std::array<int, Cells> pending{};
        int first = 0, last = 0;
        result.fill(20.f);
        for (int c = 0; c < Cells; ++c) {
            if (map->tiles[c] != obstacle) continue;
            result[c] = 0.f;
            pending[last++] = c;
        }
        while (first < last) {
            int c = pending[first++];
            if (result[c] >= 19.f) continue;
            for (int k = 0; k < 8; ++k) {
                int x = c % MAP_W + StepX[k], y = c / MAP_W + StepY[k];
                if (x < 0 || y < 0 || x >= MAP_W || y >= MAP_H) continue;
                int n = y * MAP_W + x;
                if (result[n] < 20.f) continue;
                result[n] = result[c] + 1.f;
                pending[last++] = n;
            }
        }
    }

    void route(int root, std::array<float, Cells>& result) const {
        using Node = std::pair<float, int>;
        std::priority_queue<Node, std::vector<Node>, std::greater<Node>> queue;
        result.fill(Inf);
        result[root] = 0.f;
        queue.emplace(0.f, root);
        while (!queue.empty()) {
            auto [d, c] = queue.top();
            queue.pop();
            if (d > result[c]) continue;
            for (int k = 0; k < 8; ++k) {
                int n = edge[c][k];
                if (n < 0) continue;
                float arrive = d + cost[c][k];
                if (arrive >= result[n]) continue;
                result[n] = arrive;
                queue.emplace(arrive, n);
            }
        }
    }

    int nearestOpen(Vec2 p) const {
        if (open(p)) return cell(p);
        int best = cell(p);
        float bestDistance = Inf;
        for (int c = 0; c < Cells; ++c) {
            if (map->tiles[c] != Tile::OPEN) continue;
            float d = dist2(point(c), p);
            if (d < bestDistance) {
                best = c;
                bestDistance = d;
            }
        }
        return best;
    }

    void labelComponents() {
        component.fill(-1);
        std::array<int, Cells> pending{};
        for (int c = 0; c < Cells; ++c) {
            if (component[c] >= 0 || map->tiles[c] != Tile::OPEN) continue;
            int count = 1;
            pending[0] = c;
            component[c] = c;
            for (int i = 0; i < count; ++i) {
                for (int next : edge[pending[i]]) {
                    if (next >= 0 && component[next] < 0) {
                        component[next] = c;
                        pending[count++] = next;
                    }
                }
            }
        }
    }

    void prepare(const MapData& m, int team) {
        map = &m;
        home = team == 0 ? m.spawn_blue : m.spawn_red;
        enemy = team == 0 ? m.spawn_red : m.spawn_blue;
        axis = (enemy - home).norm();
        center = (home + enemy) * .5f;
        distanceTo(Tile::CLIFF, cliff);
        distanceTo(Tile::WALL, wall);
        float samples = 0;
        for (int c = 0; c < Cells; ++c) {
            edge[c].fill(-1);
            Vec2 offset = point(c) - center;
            if (std::abs(dot(offset, axis)) < 27 && std::abs(dot(offset, side(axis))) < 25) {
                samples += 1.f;
                cover += wall[c] <= 2.f ? 1.f : 0.f;
                rift += cliff[c] <= 4.f ? 1.f : 0.f;
            }
            if (m.tiles[c] != Tile::OPEN) continue;
            int x = c % MAP_W, y = c / MAP_W;
            for (int k = 0; k < 8; ++k) {
                int dx = StepX[k], dy = StepY[k];
                if (m.at(x + dx, y + dy) != Tile::OPEN) continue;
                if (dx && dy && (m.at(x + dx, y) != Tile::OPEN || m.at(x, y + dy) != Tile::OPEN)) continue;
                int n = c + dx + dy * MAP_W;
                edge[c][k] = n;
                cost[c][k] = (dx && dy ? 1.414214f : 1.f)
                    + .32f * clip(4.f - cliff[n], 4.f)
                    + .16f * clip(2.f - wall[n], 2.f);
            }
        }
        cover /= std::max(samples, 1.f);
        rift /= std::max(samples, 1.f);
        labelComponents();
        route(nearestOpen(home), fromHome);
        route(nearestOpen(enemy), fromEnemy);
        float narrowest = 26.f;
        for (int offset : {-20, -10, 0, 10, 20}) {
            float passage = 0.f;
            for (int c = 0; c < Cells; ++c) {
                if (fromHome[c] >= Inf || fromEnemy[c] >= Inf) continue;
                Vec2 p = point(c) - center;
                if (std::abs(dot(p, axis) - static_cast<float>(offset)) < 1.08f &&
                    std::abs(dot(p, side(axis))) < 13.f) {
                    passage += .5f + .5f * clip(std::min(cliff[c], wall[c]) / 3.f);
                }
            }
            narrowest = std::min(narrowest, passage * .5f);
        }
        choke = clip((19.f - narrowest) / 16.f);
    }

    // Use sub-tile steps so a dash or predicted knockback cannot skip a cliff.
    Vec2 advance(Vec2 start, Vec2 dir, float distance, Tile* hit = nullptr) const {
        int samples = std::max(1, static_cast<int>(std::ceil(distance * 4.f)));
        Vec2 step = dir * (distance / static_cast<float>(samples));
        Vec2 last = start;
        for (int k = 1; k <= samples; ++k) {
            Vec2 p = start + step * static_cast<float>(k);
            Tile tile = map->at_pos(p);
            if (tile != Tile::OPEN) {
                if (hit) *hit = tile;
                return last;
            }
            last = p;
        }
        if (hit) *hit = Tile::OPEN;
        return last;
    }

    bool walkLine(Vec2 a, Vec2 b, float clearance = 0.f) const {
        Vec2 delta = b - a;
        int samples = std::max(1, static_cast<int>(std::ceil(delta.len() * 2.5f)));
        Vec2 step = delta * (1.f / static_cast<float>(samples));
        for (int i = 1; i <= samples; ++i) {
            Vec2 p = a + step * static_cast<float>(i);
            if (!open(p) || (clearance > 0 && cliff[cell(p)] < clearance)) return false;
        }
        return true;
    }

    float routeScore(const std::array<float, Cells>& field, Vec2 p) const {
        int c = cell(p);
        Vec2 delta = p - point(c);
        int x = c + (delta.x < 0.f ? -1 : 1);
        int y = c + (delta.y < 0.f ? -MAP_W : MAP_W);
        float score = field[c];
        if (x >= 0 && x < Cells && x / MAP_W == c / MAP_W && field[x] < Inf) {
            score += (field[x] - field[c]) * std::abs(delta.x);
        }
        if (y >= 0 && y < Cells && field[y] < Inf) {
            score += (field[y] - field[c]) * std::abs(delta.y);
        }
        return score;
    }
};

struct Track {
    int tick = -100;
    Vec2 pos{}, velocity{};
    float turnRate = 0.f;
};

struct Contact {
    Sighting sight;
    Vec2 velocity;
    int age;
    float turnRate;

    Vec2 estimate(const Arena& arena, float ahead, float scale = 1.f) const {
        float elapsed = clip(static_cast<float>(age) + ahead, 13.f);
        float motion = std::max(0.f, elapsed - static_cast<float>(sight.freeze_timer));
        float length = motion * velocity.len() * scale;
        if (length < .02f) return sight.pos;
        return arena.advance(sight.pos, velocity.norm(), length);
    }

    float certainty() const { return 1.f - .055f * clip(static_cast<float>(age - 3), 13.f); }
};

struct Target {
    Contact contact;
    Vec2 now, aim, shortAim;
    float distance;
};

struct BattleContext {
    struct SprayRisk {
        Vec2 origin;
        Vec2 likelyDirection;
        float strength;
    };

    const UnitObs& u;
    std::vector<Target> enemies;
    std::vector<const UnitObs*> allies;
    std::vector<SprayRisk> sprayers;
    float nearestDistance = Inf;
    float enemyClose = 0.f, allyClose = 0.f;
    float support = 0.f;
    int nearest = -1;
    Vec2 retreat;

    explicit BattleContext(const UnitObs& unit) : u(unit) {}
};

class FrontlineBot : public IBot {
    struct RouteCache {
        std::array<float, Cells> cost{};
        int root = -1;
        int used = -1000;
    };
    struct IceImpact {
        Vec2 point;
        int tick;
    };

    Arena arena;
    // An observer only extrapolates tracks present in its own SDK sighting history.
    std::array<std::array<Track, Slots>, Slots> tracks{};
    std::array<float, Cells> field{};
    std::array<int, Cells> localGoal{};
    std::array<uint16_t, Cells> pushExposure{};
    std::array<RouteCache, 2> wings{};
    std::array<Vec2, 24> directions{};
    std::array<int, Slots> buildBlocked{}, focus{}, lastEncounter{}, rosterRank{};
    std::array<int, Slots> lane{};
    std::array<int, 5> ownRoster{}, enemyRoster{};
    std::array<Vec2, Slots> lastPosition{};
    std::array<std::array<Vec2, Slots>, 5> friendlyHistory{};
    // Same-tick reservations are consulted only after finding a legal target.
    std::array<float, Slots> promisedDamage{}, promisedPush{};
    std::array<RouteCache, 6> combatRoutes{};
    std::vector<IceImpact> pendingIce;
    int routeBudget = 0;
    int buildCandidate = -1, activeBuilders = 0, anchorCell = -1, fieldTick = -1000;
    Vec2 anchor;

    void prepare(const MapData& map, int team) {
        if (arena.map) return;
        arena.prepare(map, team);
        lastEncounter.fill(-1000);
        focus.fill(-1);
        for (int i = 0; i < static_cast<int>(directions.size()); ++i) {
            float phi = 2.f * PI_F * static_cast<float>(i) / static_cast<float>(directions.size());
            directions[i] = rotate(arena.axis, std::cos(phi), std::sin(phi));
        }
        for (int c = 0; c < Cells; ++c) {
            if (arena.cliff[c] > 5.f || map.tiles[c] != Tile::OPEN) continue;
            for (int k = 0; k < 12; ++k) {
                Tile hit;
                arena.advance(Arena::point(c), directions[k * 2], PUSH_DISTANCE, &hit);
                if (hit == Tile::CLIFF) pushExposure[c] |= static_cast<uint16_t>(1u << k);
            }
        }
    }

    void updateObjective(const TeamObs& obs) {
        if (obs.tick - fieldTick < 45) return;
        fieldTick = obs.tick;
        bool rushDefense = enemyRoster[1] >= 35;
        float depth = rushDefense ? 10.5f : 3.5f;
        Vec2 desired = arena.center * .73f + obs.zone_center * .27f - arena.axis * depth;
        float transition = clip((static_cast<float>(obs.tick) - 510.f) / 515.f);
        desired = desired * (1.f - transition) + obs.zone_center * transition;
        float best = Inf;
        int destination = arena.nearestOpen(desired);
        for (int c = 0; c < Cells; ++c) {
            if (arena.fromHome[c] >= Inf) continue;
            Vec2 p = Arena::point(c);
            float away = dist(p, desired);
            if (away > 35.f) continue;
            float zonePenalty = obs.tick >= 500
                ? clip(dist(p, obs.zone_center) + 4.f - obs.zone_radius, 120.f) : 0.f;
            float clearance = rushDefense ? 8.f : 6.f;
            float value = away + 1.35f * clip(clearance - arena.cliff[c], clearance)
                + .62f * clip(4.f - arena.wall[c], 4.f) + zonePenalty * 4.f
                + .025f * (arena.fromHome[c] + std::min(200.f, arena.fromEnemy[c]));
            if (value < best) {
                best = value;
                destination = c;
            }
        }
        if (destination != anchorCell) {
            anchorCell = destination;
            anchor = Arena::point(anchorCell);
            arena.route(anchorCell, field);
        }
        localGoal.fill(-1);
        std::array<float, Cells> localValue{};
        localValue.fill(Inf);
        for (int c = 0; c < Cells; ++c) {
            int section = arena.component[c];
            if (section < 0 || field[c] < Inf) continue;
            Vec2 p = Arena::point(c);
            float zone = dist(p, obs.zone_center);
            float score = dist(p, desired) + 4.f * clip(zone + 3.f - obs.zone_radius, 120.f)
                + 1.4f * clip(5.f - arena.cliff[c], 5.f) + .6f * clip(2.f - arena.wall[c], 2.f);
            if (score < localValue[section]) {
                localValue[section] = score;
                localGoal[section] = c;
            }
        }
        for (int k = 0; k < static_cast<int>(wings.size()); ++k) {
            Vec2 intended = anchor + side(arena.axis) * (k == 0 ? -10.5f : 10.5f);
            int root = -1;
            float bestWing = Inf;
            for (int c = 0; c < Cells; ++c) {
                if (arena.fromHome[c] > arena.fromHome[anchorCell] + 13.f || arena.cliff[c] < 3.f ||
                    arena.wall[c] < 2.f) continue;
                Vec2 p = Arena::point(c);
                if (dist2(p, intended) > 46.f || dist(p, obs.zone_center) > obs.zone_radius - 4.f) continue;
                float quality = dist(p, intended) + .55f * clip(5.f - arena.cliff[c], 5.f)
                    + .18f * clip(arena.fromHome[c] - arena.fromHome[anchorCell], 35.f);
                if (quality < bestWing) {
                    bestWing = quality;
                    root = c;
                }
            }
            if (root >= 0 && root != wings[k].root) arena.route(root, wings[k].cost);
            wings[k].root = root;
        }
    }

    Track& updateTrack(int observer, const Sighting& sight) {
        Track& track = tracks[observer][sight.unit_id];
        if (sight.tick <= track.tick) return track;
        int gap = sight.tick - track.tick;
        Vec2 change = sight.pos - track.pos;
        float cap = get_spec(sight.cls).speed * DT;
        float plausible = cap * static_cast<float>(gap) + .38f;
        if (gap > 8 || sight.freeze_timer > 0 || change.len2() > plausible * plausible) {
            track.velocity = {};
            track.turnRate = .2f;
        } else {
            Vec2 instant = change * (1.f / static_cast<float>(gap));
            float speed = instant.len();
            if (speed > cap) instant = instant * (cap / speed);
            float mismatch = (instant - track.velocity).len() / std::max(.15f, cap);
            track.turnRate = clip(.68f * track.turnRate + .32f * mismatch);
            float weight = dot(instant, track.velocity) < 0.f ? .87f : .67f;
            track.velocity = instant * weight + track.velocity * (1.f - weight);
        }
        track.tick = sight.tick;
        track.pos = sight.pos;
        return track;
    }

    BattleContext context(const TeamObs& obs, const UnitObs& u) {
        BattleContext ctx(u);
        ctx.enemies.reserve(u.visible_enemies.size());
        Vec2 repel{};
        for (const Sighting& sight : u.visible_enemies) {
            if (sight.unit_id < 0 || sight.unit_id >= Slots || sight.hp <= 0.f) continue;
            int age = std::max(OBS_DELAY_TICKS, obs.tick - sight.tick);
            if (age > 21) continue;
            Track& track = updateTrack(u.id, sight);
            Contact contact{sight, track.velocity, age, track.turnRate};
            Vec2 p = contact.estimate(arena, 0.f);
            Vec2 delta = p - u.pos;
            float distance = delta.len();
            if (distance < ctx.nearestDistance) {
                ctx.nearest = static_cast<int>(ctx.enemies.size());
                ctx.nearestDistance = distance;
            }
            if (distance < 12.f) {
                float presence = clip((12.f - distance) / 7.f) * contact.certainty();
                ctx.enemyClose += presence * (sight.cls == UnitClass::MELEE ? 1.25f : .75f);
                repel = repel - delta.norm() * presence;
            }
            ctx.enemies.push_back({contact, p, p, p, distance});
        }
        if (ctx.nearest >= 0) {
            lastEncounter[u.id] = obs.tick;
            lastPosition[u.id] = ctx.enemies[ctx.nearest].now;
        }
        ctx.retreat = repel.len2() > .02f ? repel.norm() : arena.axis * -1.f;
        ctx.allies.reserve(obs.my_units.size());
        for (const UnitObs& ally : obs.my_units) {
            if (ally.id == u.id || dist2(u.pos, ally.pos) >= 15.f * 15.f) continue;
            ctx.allies.push_back(&ally);
            if (dist2(u.pos, ally.pos) < 8.f * 8.f) {
                ctx.allyClose += ally.cls == UnitClass::MELEE ? 1.25f : .75f;
            }
            if (ally.cls != UnitClass::MELEE && ally.cls != UnitClass::SCOUT &&
                dist2(u.pos, ally.pos) < 13.f * 13.f && ally.freeze_timer < 4) {
                ctx.support += ally.atk_cd < 9.f ? 1.f : .50f;
            }
        }
        for (const SprayerObs& sprayer : obs.sprayers) {
            if (sprayer.team == obs.team || sprayer.fuse_ticks < OBS_DELAY_TICKS ||
                dist2(sprayer.pos, u.pos) >= 14.f * 14.f) continue;
            int oldTick = std::max(0, obs.tick - OBS_DELAY_TICKS - 1);
            const auto& oldPositions = friendlyHistory[oldTick % friendlyHistory.size()];
            Vec2 likely{};
            float mass = 0.f;
            for (const UnitObs* ally : ctx.allies) {
                Vec2 delta = oldPositions[ally->id] - sprayer.pos;
                float d = delta.len();
                if (d < 1.f || d > 12.f) continue;
                float weight = clip((13.f - d) * .17f);
                likely = likely + delta.norm() * weight;
                mass += weight;
            }
            Vec2 ownRay = (oldPositions[u.id] - sprayer.pos).norm();
            likely = likely + ownRay * .7f;
            float strength = clip(likely.len() / (mass + .7f));
            ctx.sprayers.push_back({sprayer.pos, likely.norm(), strength});
        }
        return ctx;
    }

    float terrainRisk(Vec2 p) const {
        int c = Arena::cell(p);
        float danger = clip(6.f - arena.cliff[c], 6.f);
        return .18f * danger * danger + .35f * clip(2.f - arena.wall[c], 2.f);
    }

    float pushRisk(Vec2 p, const BattleContext& ctx) const {
        uint16_t exposure = pushExposure[Arena::cell(p)];
        if (!exposure) return 0.f;
        float risk = 0.f;
        for (const Target& e : ctx.enemies) {
            if (e.contact.sight.cls != UnitClass::MELEE || e.distance > 16.f || e.contact.age > 9) continue;
            Vec2 delta = p - e.now;
            float d2 = delta.len2();
            if (d2 > 7.3f * 7.3f) continue;
            if (d2 <= 1.5f * 1.5f) return 1.f;
            float d = std::sqrt(d2);
            for (int k = 0; k < 12; ++k) {
                if ((exposure & (1u << k)) && dot(delta, directions[k * 2]) > .21f * d) {
                    float reach = clip((7.25f - d) / 3.8f);
                    risk = std::max(risk, reach * e.contact.certainty());
                    break;
                }
            }
        }
        return risk;
    }

    float crowdAt(const BattleContext& ctx, Vec2 p, float range) const {
        float penalty = 0.f;
        float limit = range * range;
        for (const UnitObs* ally : ctx.allies) {
            float d = dist2(p, ally->pos);
            if (d < limit) penalty += (limit - d) / limit;
        }
        return penalty;
    }

    float reaction(Element incoming, const Sighting& e) const {
        if (incoming == Element::FIRE && (e.aura == Element::ICE || e.freeze_timer > 0)) return 2.f;
        if (incoming == Element::FIRE && e.aura == Element::WATER) return 1.5f;
        if (incoming == Element::ICE && e.aura == Element::FIRE) return 1.5f;
        return 1.f;
    }

    float hitValue(const Target& e, float damage) const {
        float hp = e.contact.sight.hp;
        float kill = hp <= damage ? 17.f : 0.f;
        float wounded = 12.f * (1.f - hp / e.contact.sight.max_hp);
        float remaining = hp - promisedDamage[e.contact.sight.unit_id];
        float overlap = clip((damage - remaining) / std::max(damage, 1.f)) * 12.f;
        if (remaining <= 0.f) overlap += 18.f;
        return (damage + kill + wounded - overlap) * e.contact.certainty();
    }

    float knockValue(Vec2 p, Vec2 dir, float length, float wallBonus = 0.f) const {
        int c = Arena::cell(p);
        if (arena.cliff[c] > length + 1.f && (wallBonus == 0.f || arena.wall[c] > length + 1.f)) return 0.f;
        Tile hit;
        arena.advance(p, dir, length, &hit);
        if (hit == Tile::CLIFF) return 105.f;
        return hit == Tile::WALL ? wallBonus : 0.f;
    }

    bool inPush(Vec2 anchor, Vec2 dir, const Target& e) const {
        Vec2 delta = e.now - anchor;
        float d = delta.len2();
        return d <= 3.85f * 3.85f && (d <= 2.25f || dot(delta, dir) >= .26f * std::sqrt(d));
    }

    UnitCmd meleeAttack(const BattleContext& ctx) {
        const UnitObs& u = ctx.u;
        float best = 0.f;
        int candidate = -1;
        for (const Target& e : ctx.enemies) {
            float originalDistance = dist(e.contact.sight.pos, u.pos);
            if (e.distance > 3.14f || (e.distance > 2.78f && originalDistance > 3.5f)) continue;
            float value = hitValue(e, 30.f) - 6.f * e.distance
                + (e.contact.sight.unit_id == focus[u.id] ? 3.f : 0.f);
            if (value > best) {
                best = value;
                candidate = e.contact.sight.unit_id;
            }
        }

        if (u.push_cd <= 0 && ctx.nearestDistance < 4.04f) {
            float pushBest = std::max(26.f, best + 2.f);
            Vec2 selected{};
            for (Vec2 dir : directions) {
                float score = 0.f;
                for (const Target& e : ctx.enemies) {
                    if (!inPush(u.pos, dir, e)) continue;
                    float knock = knockValue(e.now, dir, PUSH_DISTANCE, 8.f);
                    if (knock > 8.f && e.contact.velocity.len2() > .035f) {
                        Vec2 alternate = e.now - e.contact.velocity * 1.35f;
                        if (!arena.open(alternate) || knockValue(alternate, dir, PUSH_DISTANCE) == 0.f) knock *= .58f;
                    }
                    float success = e.contact.certainty() * (1.f - promisedPush[e.contact.sight.unit_id]);
                    float benefit = 18.f + knock + (e.contact.sight.charge_ticks > 0 ? 9.f : 0.f);
                    score += benefit * success;
                    if (e.contact.sight.hp <= 18.f) score += 19.f;
                    if (e.distance > 3.3f) score -= 6.f;
                    if (knock <= 8.f && e.distance < 3.f && e.contact.sight.cls != UnitClass::MELEE) score -= 5.f;
                }
                if (score > pushBest) {
                    pushBest = score;
                    selected = dir;
                }
            }
            if (selected.len2() > 0.f) {
                for (const Target& e : ctx.enemies) {
                    if (inPush(u.pos, selected, e)) {
                        int id = e.contact.sight.unit_id;
                        promisedPush[id] = std::max(promisedPush[id], .8f * e.contact.certainty());
                        promisedDamage[id] += 15.f;
                    }
                }
                return order(u.id, CmdType::PUSH, selected);
            }
        }
        if (candidate >= 0 && u.atk_cd <= 0.f) {
            promisedDamage[candidate] += 24.f;
            return order(u.id, CmdType::ATTACK, {}, {}, candidate);
        }
        return order(u.id, CmdType::IDLE);
    }

    UnitCmd straightAttack(const TeamObs& obs, const BattleContext& ctx) {
        const UnitObs& u = ctx.u;
        bool fire = u.cls == UnitClass::FIRE;
        float charge = std::min(1.f, static_cast<float>(u.charge_ticks) / 15.f);
        float range = fire ? 10.f + 8.f * charge : 12.5f;
        float damage = fire ? 20.f + 26.f * charge : 17.f;
        float velocity = fire ? 3.2f : 2.8f;
        Vec2 aim;
        float best = 0.f;
        int target = -1;
        float expected = 0.f;
        for (const Target& e : ctx.enemies) {
            if (e.distance > range + 1.7f) continue;
            float lead = 1.f - .26f * e.contact.turnRate;
            Vec2 intercept = e.contact.estimate(arena, e.distance / velocity, lead);
            intercept = e.contact.estimate(arena, dist(u.pos, intercept) / velocity, lead);
            float d = dist(intercept, u.pos);
            if (d > range - .10f || !has_los(*arena.map, u.pos, intercept)) continue;
            float impact = damage * (fire ? reaction(Element::FIRE, e.contact.sight) : 1.f);
            if (fire && impact < damage * 1.9f) {
                int arrival = obs.tick + std::max(1, static_cast<int>(std::ceil(d / velocity)));
                for (const IceImpact& pending : pendingIce) {
                    if (pending.tick < obs.tick || pending.tick > arrival) continue;
                    if (dist2(pending.point, intercept) < 3.7f) {
                        impact = std::max(impact, damage * 1.55f);
                        break;
                    }
                }
            }
            float score = hitValue(e, impact) - 1.0f * d;
            if (e.contact.sight.freeze_timer > e.contact.age + 1) score += 5.f;
            if (fire && charge >= .8f) score += knockValue(intercept, (intercept - u.pos).norm(), 2.5f);
            if (fire && charge < .8f && e.distance > 6.f && e.contact.sight.hp > impact) score -= 40.f;
            if (score > best) {
                best = score;
                aim = intercept;
                target = e.contact.sight.unit_id;
                expected = impact * e.contact.certainty();
            }
        }
        if (target >= 0) {
            promisedDamage[target] += expected * .58f;
            return order(u.id, fire ? CmdType::RELEASE : CmdType::ATTACK, {}, aim);
        }
        if (u.charge_ticks >= 12 || !fire) {
            for (const Tower& tower : obs.towers) {
                if (tower.owner == obs.team || tower.owner < 0 || tower.is_watchtower) continue;
                if (dist2(tower.pos, u.pos) < range * range && has_los(*arena.map, u.pos, tower.pos)) {
                    return order(u.id, fire ? CmdType::RELEASE : CmdType::ATTACK, {}, tower.pos, tower.id);
                }
            }
        }
        return order(u.id, CmdType::IDLE);
    }

    UnitCmd iceAttack(BattleContext& ctx, int tick) {
        const UnitObs& u = ctx.u;
        for (Target& e : ctx.enemies) {
            e.aim = e.contact.estimate(arena, 5.f, 1.f - .1f * e.contact.turnRate);
            e.shortAim = e.contact.estimate(arena, 5.f, .64f - .15f * e.contact.turnRate);
        }
        float best = 14.f;
        Vec2 aim{};
        auto evaluate = [&](Vec2 p) {
            Vec2 delta = p - u.pos;
            float d = delta.len();
            if (d > 17.8f || d < 2.65f) return;
            p = u.pos + delta.norm() * std::clamp(d, 5.02f, 15.96f);
            p = {std::clamp(p.x, .03f, MAP_W - .03f), std::clamp(p.y, .03f, MAP_H - .03f)};
            float score = 0.f;
            for (const Target& e : ctx.enemies) {
                float sd = dist2(p, e.aim), alt = dist2(p, e.shortAim);
                if (std::min(sd, alt) >= 2.4f * 2.4f) continue;
                float normal = sd < 5.76f ? 22.f - 13.f * std::sqrt(sd) / 2.4f : 0.f;
                float shortHit = alt < 5.76f ? 22.f - 13.f * std::sqrt(alt) / 2.4f : 0.f;
                float weight = .25f + .27f * e.contact.turnRate;
                float damage = (normal * (1.f - weight) + shortHit * weight) * reaction(Element::ICE, e.contact.sight);
                score += hitValue(e, damage);
                if (e.contact.sight.aura == Element::WATER) score += 9.f;
                if (sd < 1.69f && sd > .025f) score += .7f * knockValue(e.aim, (e.aim - p).norm(), 1.8f);
            }
            if (score > best) {
                best = score;
                aim = p;
            }
        };
        for (size_t i = 0; i < ctx.enemies.size(); ++i) {
            const Target& e = ctx.enemies[i];
            Vec2 center = e.aim * .68f + e.shortAim * .32f;
            evaluate(center);
            if (e.distance > 18.f) continue;
            Vec2 cluster{};
            float mass = 0.f;
            int clusterSize = 0;
            for (const Target& neighbor : ctx.enemies) {
                Vec2 expected = neighbor.aim * .68f + neighbor.shortAim * .32f;
                float d2 = dist2(expected, center);
                if (d2 > 9.f) continue;
                float auraWeight = neighbor.contact.sight.aura == Element::NONE ? 1.f : 1.23f;
                float weight = auraWeight * neighbor.contact.certainty() / (1.f + .47f * d2);
                cluster = cluster + expected * weight;
                mass += weight;
                ++clusterSize;
            }
            if (clusterSize >= 3 && mass > .01f) evaluate(cluster * (1.f / mass));
            int extra = 0;
            for (size_t j = i + 1; j < ctx.enemies.size() && extra < 3; ++j) {
                if (dist2(e.aim, ctx.enemies[j].aim) < 13.f) {
                    evaluate((e.aim + ctx.enemies[j].aim) * .5f);
                    ++extra;
                }
            }
            if (arena.cliff[Arena::cell(e.aim)] <= 3.f) {
                for (int k = 0; k < static_cast<int>(directions.size()); k += 6) {
                    evaluate(e.aim + directions[k] * .8f);
                }
            }
        }
        if (best <= 14.f) return order(u.id, CmdType::IDLE);
        pendingIce.push_back({aim, tick + 5});
        for (const Target& e : ctx.enemies) {
            float d = dist(aim, e.aim);
            if (d < 2.4f) {
                float expectation = (22.f - 13.f * d / 2.4f) * reaction(Element::ICE, e.contact.sight);
                promisedDamage[e.contact.sight.unit_id] += expectation * .66f * e.contact.certainty();
            }
        }
        return order(u.id, CmdType::ATTACK, {}, aim);
    }

    UnitCmd waterAttack(BattleContext& ctx) const {
        const UnitObs& u = ctx.u;
        std::vector<std::pair<Vec2, float>> candidates;
        for (const Target& e : ctx.enemies) {
            Vec2 p = e.contact.estimate(arena, 6.f);
            float distance = dist(u.pos, p);
            if (distance > 10.90f || !has_los(*arena.map, u.pos, p)) continue;
            Vec2 dir = (p - u.pos).norm();
            float score = hitValue(e, 17.f) + (e.contact.sight.aura == Element::ICE ? 13.f : 4.f);
            score += knockValue(p, dir, 1.4f);
            candidates.emplace_back(dir, score);
        }
        float best = 18.f;
        Vec2 chosen{};
        auto scoreDirection = [&](Vec2 dir) {
            float score = 0.f;
            for (const auto& [enemyDir, value] : candidates) {
                float alignment = dot(dir, enemyDir);
                if (alignment >= .848f) score += value * (.68f + 2.1f * (alignment - .848f));
            }
            if (score > best) {
                best = score;
                chosen = dir;
            }
        };
        for (Vec2 dir : directions) scoreDirection(dir);
        for (const auto& candidate : candidates) scoreDirection(candidate.first);
        if (chosen.len2() == 0.f) return order(u.id, CmdType::IDLE);
        return order(u.id, CmdType::ATTACK, chosen, u.pos + chosen * 11.f);
    }

    UnitCmd dash(const TeamObs& obs, const BattleContext& ctx, bool escapeCliff = false) const {
        const UnitObs& u = ctx.u;
        if ((u.dash_cd > 0 && u.dash_recast_timer <= 0) || ctx.enemies.empty()) {
            return order(u.id, CmdType::IDLE);
        }
        const Target& nearest = ctx.enemies[ctx.nearest];
        bool retreat = escapeCliff || (u.hp < 68.f && (ctx.enemyClose > 1.65f || nearest.distance < 3.9f));
        if (ctx.nearestDistance < 2.7f && !retreat) return order(u.id, CmdType::IDLE);
        float best = retreat ? 2.7f : 3.8f;
        Vec2 chosen{};
        auto evaluate = [&](Vec2 dir) {
            Vec2 p = arena.advance(u.pos, dir, DASH_DISTANCE);
            if (dist2(p, u.pos) < 7.0f) return;
            float closest = Inf, nearCount = 0.f, softTarget = 0.f;
            const Target* endpoint = nullptr;
            float cliffPlay = 0.f;
            for (const Target& e : ctx.enemies) {
                Vec2 intercept = e.now + e.contact.velocity * .95f;
                float d = dist(p, intercept);
                if (d < closest) {
                    closest = d;
                    endpoint = &e;
                }
                if (d < 4.3f) nearCount += 1.f;
                if (d < 3.3f && e.contact.sight.cls != UnitClass::MELEE) softTarget += 1.f;
                if (d < 3.6f && u.push_cd <= 0 && arena.cliff[Arena::cell(e.now)] <= 5.f) {
                    for (int k = 0; k < static_cast<int>(directions.size()); k += 3) {
                        Vec2 impulse = directions[k];
                        if (inPush(p, impulse, e) && knockValue(e.now, impulse, PUSH_DISTANCE) > 0.f) {
                            cliffPlay = 2.9f;
                            break;
                        }
                    }
                }
            }
            float score = retreat ? (closest - ctx.nearestDistance) * 1.1f : ctx.nearestDistance - closest;
            score += (terrainRisk(u.pos) - terrainRisk(p)) * .85f;
            score -= crowdAt(ctx, p, 2.2f) * .82f;
            if (escapeCliff) score += 7.5f * (.80f - pushRisk(p, ctx));
            else score -= 4.4f * pushRisk(p, ctx);
            if (!retreat) {
                if (enemyRoster[1] >= 35 && ctx.enemyClose >= 3.2f &&
                    nearCount >= 2.f && cliffPlay == 0.f && ctx.support < 5.5f) return;
                if (arena.cliff[Arena::cell(p)] < 3.f && nearCount > 1.f && cliffPlay == 0.f) {
                    score -= 5.5f;
                }
                if (obs.tick < 175 && ownRoster[2] + ownRoster[3] + ownRoster[4] >= 8 &&
                    ctx.support < 2.5f && nearCount >= 2.f) {
                    score -= (2.5f - ctx.support) * 2.f;
                }
                if (closest > 4.15f) {
                    // Keep a first landing within supporting distance if the attack needs both stages.
                    if (u.dash_recast_timer > 0 || !endpoint || closest > 8.7f ||
                        ctx.allyClose < 3.75f || ctx.nearestDistance < 11.f ||
                        !arena.walkLine(p, endpoint->now, 2.f)) return;
                    score -= 3.8f + .2f * closest;
                }
                if (ctx.nearestDistance - closest < 2.f && cliffPlay <= 0.f) return;
                score += cliffPlay;
                score += .65f * softTarget;
                score += u.push_cd <= 0 ? .43f * std::min(5.f, nearCount) : 0.f;
                score -= .83f * clip(nearCount - ctx.allyClose - 3.f, 12.f);
                score -= .18f * closest;
            }
            if (obs.tick >= 500 && dist(p, obs.zone_center) > obs.zone_radius - 1.f) score -= 5.f;
            if (score > best) {
                best = score;
                chosen = dir;
            }
        };
        evaluate((nearest.now - u.pos).norm());
        for (Vec2 dir : directions) evaluate(dir);
        return chosen.len2() > 0.f ? order(u.id, CmdType::DASH, chosen) : order(u.id, CmdType::IDLE);
    }

    const std::array<float, Cells>* combatRoute(Vec2 goal, Vec2 start, int tick) {
        RouteCache* cached = nullptr;
        RouteCache* oldest = &combatRoutes.front();
        float radius = 4.25f * 4.25f;
        for (RouteCache& entry : combatRoutes) {
            if (entry.used < oldest->used) oldest = &entry;
            if (entry.root < 0 || entry.cost[Arena::cell(start)] >= Inf) continue;
            float d = dist2(Arena::point(entry.root), goal);
            if (d < radius) {
                radius = d;
                cached = &entry;
            }
        }
        if (cached) {
            cached->used = tick;
            return &cached->cost;
        }
        if (routeBudget <= 0 || oldest->used == tick) return nullptr;
        int cell = arena.nearestOpen(goal);
        if (arena.component[cell] != arena.component[Arena::cell(start)]) return nullptr;
        --routeBudget;
        oldest->root = cell;
        oldest->used = tick;
        arena.route(cell, oldest->cost);
        return &oldest->cost;
    }

    Vec2 formationGoal(const TeamObs& obs, const UnitObs& u) const {
        int rank = rosterRank[u.id];
        int section = lane[u.id];
        Vec2 groupAnchor = anchor;
        if (section != 0 && wings[section < 0 ? 0 : 1].root >= 0) {
            groupAnchor = Arena::point(wings[section < 0 ? 0 : 1].root);
        }
        float wing = static_cast<float>(rank % 7 - 3) * 1.05f;
        float depth = u.cls == UnitClass::MELEE ? 1.5f : (u.cls == UnitClass::SCOUT ? .2f : -2.5f);
        depth += static_cast<float>((rank / 5) % 4) * 1.10f - 1.5f;
        float spread = clip((obs.zone_radius - 2.f) / 15.f);
        Vec2 goal = groupAnchor + (side(arena.axis) * wing + arena.axis * depth) * spread;
        if (!arena.open(goal) || arena.cliff[Arena::cell(goal)] < 3.f ||
            dist(goal, obs.zone_center) > obs.zone_radius - 1.2f) goal = groupAnchor;
        if (u.cls == UnitClass::SCOUT && rank % 5 == 2 && obs.tick < 650) {
            float value = Inf;
            for (const Tower& tower : obs.towers) {
                if (!tower.is_watchtower || tower.owner == obs.team) continue;
                if (arena.cliff[Arena::cell(tower.pos)] < 3.f || !arena.open(tower.pos)) continue;
                float score = dist(tower.pos, goal) + .2f * dist(u.pos, tower.pos);
                if (score < value && dist(tower.pos, goal) < 14.f &&
                    dist(tower.pos, obs.zone_center) < obs.zone_radius - 4.f) {
                    value = score;
                    goal = tower.pos;
                }
            }
        }
        return goal;
    }

    Vec2 firingPosition(const TeamObs& obs, const BattleContext& ctx, const Target& target,
                        float desiredRange) const {
        const UnitObs& u = ctx.u;
        float best = Inf;
        Vec2 result = u.pos;
        float reach = get_spec(u.cls).range;
        for (float stride : {2.6f, 5.1f}) {
            for (int k = 0; k < static_cast<int>(directions.size()); k += 2) {
                Vec2 p = u.pos + directions[k] * stride;
                float distance = dist(p, target.now);
                if (distance > reach - .25f || !arena.open(p) ||
                    (obs.tick >= 500 && dist(p, obs.zone_center) > obs.zone_radius - 1.5f)) continue;
                if (!has_los(*arena.map, p, target.now) || !arena.walkLine(u.pos, p, 2.f)) continue;
                float value = .7f * stride + .55f * std::abs(distance - desiredRange)
                    + terrainRisk(p) * 1.6f + 4.f * pushRisk(p, ctx) + crowdAt(ctx, p, 2.5f);
                if (value < best) {
                    best = value;
                    result = p;
                }
            }
            if (best < 4.f) break;
        }
        return result;
    }

    Vec2 movement(const TeamObs& obs, const BattleContext& ctx) {
        const UnitObs& u = ctx.u;
        Vec2 goal = formationGoal(obs, u);
        float targetRange = 0.f;
        bool melee = u.cls == UnitClass::MELEE;
        bool rangedCombat = !melee && ctx.nearest >= 0;
        bool cliffDanger = pushRisk(u.pos, ctx) > .66f;
        bool escaping = cliffDanger || (u.hp < (melee ? 68.f : 43.f) && ctx.enemyClose > 1.3f);
        bool outside = obs.tick >= 500 && dist(u.pos, obs.zone_center) > obs.zone_radius - 2.f;
        const std::array<float, Cells>* route = nullptr;
        if (ctx.nearest >= 0 && !outside) {
            const Target* opponent = &ctx.enemies[ctx.nearest];
            if (melee && !escaping && ctx.nearestDistance > 3.3f) {
                float priority = Inf;
                for (const Target& candidate : ctx.enemies) {
                    if (candidate.distance > ctx.nearestDistance + 4.3f) continue;
                    Vec2 preferred = candidate.now - (candidate.now - u.pos).norm() * 2.1f;
                    float value = candidate.distance
                        + .72f * crowdAt(ctx, preferred, 2.6f)
                        + .23f * terrainRisk(preferred)
                        + (candidate.contact.sight.cls == UnitClass::MELEE ? 1.2f : 0.f)
                        + .021f * candidate.contact.sight.hp;
                    if (value < priority) {
                        priority = value;
                        opponent = &candidate;
                    }
                }
            }
            const Target& e = *opponent;
            if (e.distance < (melee ? 26.f : 22.f)) {
                switch (u.cls) {
                    case UnitClass::MELEE: targetRange = 1.7f; break;
                    case UnitClass::SCOUT: targetRange = 10.5f; break;
                    case UnitClass::ICE: targetRange = 12.f; break;
                    case UnitClass::FIRE: targetRange = 13.2f; break;
                    case UnitClass::WATER: targetRange = 8.f; break;
                }
                if (e.contact.sight.cls == UnitClass::MELEE && !melee) targetRange += 1.3f;
                if (escaping) targetRange += melee ? 8.4f : 4.5f;
                if (enemyRoster[1] >= 35 && melee && e.distance > 3.6f && ctx.enemyClose > 2.f &&
                    obs.tick < 770 && !escaping) {
                    float supportGap = clip(4.7f - ctx.support, 4.7f);
                    targetRange = std::max(targetRange, 3.f + .63f * supportGap);
                }
                if (melee && !escaping && obs.tick < 155 && e.distance > 4.7f && e.distance < 15.f &&
                    ctx.support < 2.5f && ownRoster[2] + ownRoster[3] + ownRoster[4] >= 8) {
                    float pressure = ctx.enemyClose > 2.5f ? 6.1f : 3.9f;
                    targetRange = std::max(1.7f, pressure - ctx.support * 1.1f);
                }
                Vec2 back = (u.pos - e.now).norm();
                if (melee && e.distance > 3.6f && !escaping) {
                    float angle = (u.id % 2 == 0 ? .43f : -.43f);
                    back = rotate(back, .903f, angle);
                }
                Vec2 combatGoal = e.now + back * targetRange;
                if (!melee && u.cls != UnitClass::ICE && !escaping && e.distance > 6.5f &&
                    e.distance < get_spec(u.cls).range + 2.f && !has_los(*arena.map, u.pos, e.now)) {
                    Vec2 angle = firingPosition(obs, ctx, e, targetRange);
                    if (dist2(angle, u.pos) > 1.f) combatGoal = angle;
                }
                if (arena.walkLine(u.pos, combatGoal, melee ? 2.f : 1.f)) {
                    goal = combatGoal;
                } else if (escaping || (!melee && e.distance < targetRange)) {
                    goal = u.pos + ctx.retreat * 6.f;
                } else if (melee && e.distance < 6.f && arena.walkLine(u.pos, combatGoal)) {
                    goal = combatGoal;
                } else if (e.distance > targetRange + 2.2f && arena.open(combatGoal)) {
                    route = combatRoute(combatGoal, u.pos, obs.tick);
                    if (route) goal = combatGoal;
                }
            }
        } else if (obs.tick - lastEncounter[u.id] < 42 && !outside &&
                   dist2(u.pos, lastPosition[u.id]) > 36.f &&
                   arena.walkLine(u.pos, lastPosition[u.id], 3.f)) {
            Vec2 p = lastPosition[u.id];
            goal = p + (u.pos - p).norm() * (melee ? 2.7f : 9.f);
        }

        float distance = dist(u.pos, goal);
        int current = Arena::cell(u.pos);
        int section = arena.component[current];
        if (section >= 0 && localGoal[section] >= 0 && arena.component[Arena::cell(goal)] != section &&
            !escaping) {
            goal = Arena::point(localGoal[section]);
            distance = dist(u.pos, goal);
            if (!arena.walkLine(u.pos, goal)) route = combatRoute(goal, u.pos, obs.tick);
        }
        if (!route && distance > 1.7f && !arena.walkLine(u.pos, goal, 1.f) &&
            field[current] < Inf && !escaping) {
            int assigned = lane[u.id];
            const RouteCache& wing = wings[assigned < 0 ? 0 : 1];
            bool useWing = assigned != 0 && wing.root >= 0 && dist2(goal, Arena::point(wing.root)) < 35.f;
            route = useWing ? &wing.cost : &field;
        }
        float stride = get_spec(u.cls).speed * DT * (u.slow_timer > 0 ? .62f : 1.f);
        float lookahead = melee ? 1.35f : 1.55f;
        float zoneLimit = obs.zone_radius - 1.8f;
        Vec2 juke{};
        if (!melee && ctx.nearestDistance > 5.5f && ctx.nearestDistance < 15.f &&
            u.atk_cd > 1.f && !outside && !escaping) {
            const Target& e = ctx.enemies[ctx.nearest];
            if (e.contact.sight.cls == UnitClass::FIRE || e.contact.sight.cls == UnitClass::ICE ||
                e.contact.sight.cls == UnitClass::SCOUT) {
                int phase = (obs.tick + u.id * 3) / 4;
                juke = side((e.now - u.pos).norm()) * (phase % 2 == 0 ? 1.f : -1.f);
            }
        }
        auto evaluate = [&](Vec2 p) {
            float score = (route ? arena.routeScore(*route, p) : dist(p, goal)) * (melee ? 2.45f : 2.1f);
            float riskScale = ctx.nearestDistance < 13.f ? 1.8f : .65f;
            score += terrainRisk(p) * riskScale;
            score += 6.3f * pushRisk(p, ctx);
            float spreadThreat = std::min(.8f, .027f * (enemyRoster[3] * 2 + enemyRoster[1]));
            float spacing = melee ? (ctx.nearestDistance < 4.f ? 1.9f : 2.45f + spreadThreat) : 3.2f;
            score += crowdAt(ctx, p, spacing) * (melee ? 1.05f : 1.4f);
            if (obs.tick >= 500) {
                float rate = route && outside ? .9f : 5.3f;
                score += rate * clip(dist(p, obs.zone_center) - zoneLimit, 100.f);
            }
            if (rangedCombat && ctx.nearestDistance < 18.f) {
                for (const Target& e : ctx.enemies) {
                    if (e.distance > 12.5f || e.contact.sight.cls != UnitClass::MELEE) continue;
                    float d2 = dist2(p, e.now);
                    if (d2 < 64.f) score += (64.f - d2) * (escaping ? .075f : .052f);
                }
                if ((u.cls == UnitClass::SCOUT || u.cls == UnitClass::FIRE || u.cls == UnitClass::WATER) &&
                    ctx.nearestDistance > 5.f && ctx.nearestDistance < 16.f &&
                    !has_los(*arena.map, p, ctx.enemies[ctx.nearest].now)) score += .8f;
            }
            for (const BattleContext::SprayRisk& spray : ctx.sprayers) {
                Vec2 ray = p - spray.origin;
                float d = ray.len();
                if (d < 11.1f && has_los(*arena.map, p, spray.origin)) {
                    float cone = clip((dot(ray.norm(), spray.likelyDirection) - .61f) * 3.2f);
                    score += 1.2f + .17f * (11.1f - d) + 3.7f * cone * spray.strength;
                }
            }
            score -= .73f * dot(juke, p - u.pos);
            return score;
        };

        float tiebreak = ((u.id * 13 + obs.tick / 7) % 4 == 0 ? -1.f : 1.f) * .07f;
        float best = evaluate(u.pos) - .05f;
        Vec2 chosen{};
        auto checkDirection = [&](Vec2 dir) {
            Vec2 p = arena.advance(u.pos, dir, lookahead);
            if (dist2(p, u.pos) < stride * stride * .74f || !arena.open(u.pos + dir * stride)) return;
            float value = evaluate(p) + dot(dir, side(arena.axis)) * tiebreak;
            if (value < best) {
                best = value;
                chosen = dir;
            }
        };
        if (distance > .05f) checkDirection((goal - u.pos).norm());
        for (int k = 0; k < static_cast<int>(directions.size()); k += 2) checkDirection(directions[k]);
        if (route && chosen.len2() == 0.f && (outside || ctx.nearestDistance > 11.f) && distance > 3.3f) {
            int c = Arena::cell(u.pos);
            float down = (*route)[c];
            for (int next : arena.edge[c]) {
                if (next < 0 || (*route)[next] >= down) continue;
                Vec2 dir = (Arena::point(next) - u.pos).norm();
                if (!arena.walkLine(u.pos, u.pos + dir * stride)) continue;
                chosen = dir;
                down = (*route)[next];
            }
        }
        return chosen;
    }

    void chooseBuilder(const TeamObs& obs) {
        buildCandidate = -1;
        activeBuilders = 0;
        float best = -Inf;
        for (const UnitObs& u : obs.my_units) {
            if (u.cls != UnitClass::SCOUT || u.built_tower || u.freeze_timer > 0) continue;
            if (u.build_ticks > 0) ++activeBuilders;
            if (obs.tick < 32 || obs.tick > 1050 || buildBlocked[u.id] > obs.tick) continue;
            if (dist2(u.pos, anchor) > 25.f * 25.f || dist(u.pos, obs.zone_center) > obs.zone_radius - 7.f) continue;
            if (arena.cliff[Arena::cell(u.pos)] < 3.f) continue;
            bool closeEnemy = false;
            for (const Sighting& sight : u.visible_enemies) {
                if (obs.tick - sight.tick < 15 && dist2(u.pos, sight.pos) < 16.f * 16.f) {
                    closeEnemy = true;
                    break;
                }
            }
            if (closeEnemy) continue;
            bool nearTower = false;
            for (const Tower& tower : obs.towers) {
                if (tower.owner == obs.team && dist2(tower.pos, u.pos) < 14.f * 14.f) {
                    nearTower = true;
                    break;
                }
            }
            if (nearTower) continue;
            float score = -dist(u.pos, anchor) + (u.build_ticks > 0 ? 100.f : 0.f);
            if (score > best) {
                best = score;
                buildCandidate = u.id;
            }
        }
    }

    UnitCmd decideUnit(const TeamObs& obs, const UnitObs& u) {
        if (u.freeze_timer > 0 || u.water_channel_ticks > 0) return order(u.id, CmdType::IDLE);
        BattleContext ctx = context(obs, u);
        if (u.build_ticks > 0 && ctx.nearestDistance < 13.f) buildBlocked[u.id] = obs.tick + 45;
        if (u.id == buildCandidate && ctx.nearestDistance > 14.f &&
            (activeBuilders == 0 || u.build_ticks > 0)) return order(u.id, CmdType::BUILD_TOWER);
        if (obs.tick > 1000 && u.hp < u.max_hp * .33f &&
            dist(u.pos, obs.zone_center) > obs.zone_radius + 1.f && ctx.nearestDistance > 3.9f) {
            Vec2 move = movement(obs, ctx);
            if (move.len2() > .01f) return order(u.id, CmdType::MOVE, move);
        }

        UnitCmd cmd = order(u.id, CmdType::IDLE);
        float danger = pushRisk(u.pos, ctx);
        if (danger > .70f) {
            if (u.cls == UnitClass::MELEE) {
                cmd = dash(obs, ctx, true);
                if (cmd.type != CmdType::IDLE) return cmd;
            }
            if (u.cls != UnitClass::MELEE || u.push_cd > 0) {
                Vec2 escape = movement(obs, ctx);
                Vec2 step = u.pos + escape * (get_spec(u.cls).speed * DT);
                if (escape.len2() > .01f &&
                    (pushRisk(step, ctx) + .08f < danger || terrainRisk(step) + .12f < terrainRisk(u.pos))) {
                    return order(u.id, CmdType::MOVE, escape);
                }
            }
        }
        if (u.cls == UnitClass::MELEE) {
            if (u.hp < 42.f && ctx.enemyClose > 2.1f) cmd = dash(obs, ctx);
            if (cmd.type == CmdType::IDLE) cmd = meleeAttack(ctx);
            if (cmd.type == CmdType::IDLE) cmd = dash(obs, ctx);
            if (cmd.type == CmdType::IDLE && u.atk_cd <= 0.f) {
                for (const Tower& tower : obs.towers) {
                    if (tower.is_watchtower || tower.owner < 0 || tower.owner == obs.team) continue;
                    if (dist2(tower.pos, u.pos) <= 9.f && has_los(*arena.map, u.pos, tower.pos)) {
                        cmd = order(u.id, CmdType::ATTACK, {}, tower.pos, tower.id);
                        break;
                    }
                }
            }
        } else if (u.atk_cd <= 0.f) {
            switch (u.cls) {
                case UnitClass::SCOUT:
                case UnitClass::FIRE: cmd = straightAttack(obs, ctx); break;
                case UnitClass::ICE: cmd = iceAttack(ctx, obs.tick); break;
                case UnitClass::WATER: cmd = waterAttack(ctx); break;
                case UnitClass::MELEE: break;
            }
        }
        if (cmd.type != CmdType::IDLE) {
            if (cmd.type == CmdType::ATTACK && cmd.target_id >= 0) focus[u.id] = cmd.target_id;
            return cmd;
        }
        Vec2 move = movement(obs, ctx);
        if (u.cls == UnitClass::FIRE && u.atk_cd <= 0.f &&
            (ctx.nearestDistance < 20.f || (dist2(u.pos, anchor) < 100.f && move.len2() < .05f) ||
             (u.charge_ticks > 0 && obs.tick - lastEncounter[u.id] < 24))) {
            return order(u.id, CmdType::CHARGE, move);
        }
        return order(u.id, move.len2() > .01f ? CmdType::MOVE : CmdType::IDLE, move);
    }

public:
    std::string name() const override { return "RidgeGuard"; }

    std::vector<UnitClass> draft_pick(const MapData& map, int team, int turnIndex, int picks,
                                     const Roster& mine, const Roster& theirs) override {
        prepare(map, team);
        int observed = 0;
        for (int n : theirs.counts) observed += n;
        float total = static_cast<float>(observed) + 4.f;
        float evidence = clip(static_cast<float>(observed) / 22.f);
        float rush = (theirs.counts[1] + 1.6f) / total;
        float archers = (theirs.counts[0] + .65f) / total;
        float artillery = (theirs.counts[3] + .7f) / total;
        float fire = (theirs.counts[2] + .65f) / total;
        float heavy = clip((rush - .52f) * 2.6f) * evidence;
        float fastTargets = clip((archers - .22f) * 2.2f) * evidence;
        float rangedLine = clip((fire + artillery - .45f) * 2.5f) * evidence;
        float walls = clip(arena.cover * 4.2f);
        float rift = clip(arena.rift * 4.f);
        std::array<float, 5> quota{
            8.4f - 1.1f * heavy + 1.4f * fastTargets - 1.f * walls,
            26.f - 3.25f * heavy + 2.1f * fastTargets + 2.2f * rangedLine * (1.f - arena.choke)
                + 1.3f * rift - 2.6f * arena.choke,
            1.8f + 1.4f * (1.f - walls) * (1.f - heavy) + .8f * artillery - .7f * fastTargets,
            11.3f + 4.35f * heavy + 3.4f * arena.choke + 1.9f * walls
                + 1.6f * artillery * evidence - 2.5f * fastTargets,
            2.3f + 3.25f * heavy + .8f * arena.choke - .7f * fastTargets
        };
        float sum = 0.f;
        for (float x : quota) sum += x;
        Roster cur = mine;
        std::vector<UnitClass> result;
        result.reserve(picks);
        for (int k = 0; k < picks; ++k) {
            int best = 1;
            float bestValue = -Inf;
            for (int cls = 0; cls < 5; ++cls) {
                float margin = quota[cls] * 50.f / sum - cur.counts[cls];
                if (turnIndex < 17 && cls == 1) margin += 1.6f;
                if (margin > bestValue) {
                    bestValue = margin;
                    best = cls;
                }
            }
            ++cur.counts[best];
            result.push_back(static_cast<UnitClass>(best));
        }
        return result;
    }

    void on_draft_complete(const MapData& map, int team, const Roster& blue, const Roster& red) override {
        prepare(map, team);
        ownRoster = (team == 0 ? blue : red).counts;
        enemyRoster = (team == 0 ? red : blue).counts;
    }

    std::vector<UnitCmd> decide(const MapData& map, const TeamObs& obs) override {
        prepare(map, obs.team);
        promisedDamage.fill(0.f);
        promisedPush.fill(0.f);
        std::erase_if(pendingIce, [&](const IceImpact& impact) { return impact.tick < obs.tick; });
        routeBudget = 1;
        updateObjective(obs);
        auto& positions = friendlyHistory[obs.tick % friendlyHistory.size()];
        for (const UnitObs& u : obs.my_units) positions[u.id] = u.pos;
        if (obs.tick == 0) {
            std::array<std::vector<const UnitObs*>, 5> classes;
            for (const UnitObs& u : obs.my_units) {
                int cls = static_cast<int>(u.cls);
                classes[cls].push_back(&u);
            }
            Vec2 lateral = side(arena.axis);
            for (auto& group : classes) {
                std::sort(group.begin(), group.end(), [&](const UnitObs* a, const UnitObs* b) {
                    return dot(a->pos, lateral) < dot(b->pos, lateral);
                });
                for (int i = 0; i < static_cast<int>(group.size()); ++i) {
                    int wingCount = static_cast<int>(group.size()) / 4;
                    lane[group[i]->id] = i < wingCount ? -1 : i >= static_cast<int>(group.size()) - wingCount ? 1 : 0;
                    rosterRank[group[i]->id] = i;
                }
            }
        }
        chooseBuilder(obs);
        std::vector<UnitCmd> cmds;
        cmds.reserve(obs.my_units.size());
        for (const UnitObs& u : obs.my_units) cmds.push_back(decideUnit(obs, u));
        return cmds;
    }
};
} // namespace

int main() {
    static FrontlineBot bot;
    return run_stdio_bot(bot);
}
