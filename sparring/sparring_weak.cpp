// Weak-tier Sparring Bot (弱档陪练):
// - Fixed basic roster, ignores Snake Draft counter-picking
// - No 0.3s delay velocity lead prediction (aims at stale coordinates)
// - Basic march/attack, no cliff-push optimization, no Scout relay network
#include "../src/bot_sdk.hpp"
#include "../src/builtin_bots.hpp"

class WeakSparringBot : public elemwar::IBot {
public:
    std::string name() const override { return "sparring_weak"; }
    elemwar::Roster choose_roster(const elemwar::MapData&, int) override {
        return elemwar::Roster{{4, 12, 14, 10, 10}};
    }

    std::vector<elemwar::UnitCmd> decide(const elemwar::MapData& map, const elemwar::TeamObs& obs) override {
        using namespace elemwar;
        std::vector<UnitCmd> cmds;
        cmds.reserve(obs.my_units.size());
        Vec2 enemy_spawn = (obs.team == 0) ? map.spawn_red : map.spawn_blue;

        for (const auto& u : obs.my_units) {
            UnitCmd cmd;
            cmd.unit_id = u.id;
            if (u.freeze_timer > 0) { cmds.push_back(cmd); continue; }

            if (dist(u.pos, obs.zone_center) > obs.zone_radius - 2.f) {
                Vec2 d = steer_toward(map, u.pos, obs.zone_center);
                cmd.type = CmdType::MOVE; cmd.dx = d.x; cmd.dy = d.y;
                cmds.push_back(cmd); continue;
            }

            const Sighting* near = nullptr;
            float best_d = 1e9f;
            for (const auto& e : u.visible_enemies) {
                float d = dist(u.pos, e.pos);
                if (d < best_d) { best_d = d; near = &e; }
            }

            if (u.cls == UnitClass::MELEE) {
                if (near && best_d <= 2.9f && u.atk_cd <= 0.f) {
                    cmd.type = CmdType::ATTACK; cmd.target_id = near->unit_id;
                } else if (near && best_d <= 12.f && best_d >= 6.f && u.dash_cd == 0 && u.dash_recast_timer == 0) {
                    Vec2 d = (near->pos - u.pos).norm();
                    cmd.type = CmdType::DASH; cmd.dx = d.x; cmd.dy = d.y;
                } else {
                    Vec2 tgt = near ? near->pos : ((obs.tick < 250) ? obs.zone_center : enemy_spawn);
                    Vec2 d = steer_toward(map, u.pos, tgt);
                    cmd.type = CmdType::MOVE; cmd.dx = d.x; cmd.dy = d.y;
                }
            } else if (u.cls == UnitClass::FIRE) {
                if (near && best_d <= 10.f && u.atk_cd <= 0.f && has_los(map, u.pos, near->pos)) {
                    cmd.type = CmdType::RELEASE; cmd.tx = near->pos.x; cmd.ty = near->pos.y; // tap shot, no charge/lead!
                } else {
                    Vec2 d = steer_toward(map, u.pos, near ? near->pos : obs.zone_center);
                    cmd.type = CmdType::MOVE; cmd.dx = d.x; cmd.dy = d.y;
                }
            } else if (u.cls == UnitClass::ICE) {
                if (near && best_d >= 5.f && best_d <= 15.5f && u.atk_cd <= 0.f) {
                    cmd.type = CmdType::ATTACK; cmd.tx = near->pos.x; cmd.ty = near->pos.y; // no lead!
                } else {
                    Vec2 d = steer_toward(map, u.pos, near ? near->pos : obs.zone_center);
                    cmd.type = CmdType::MOVE; cmd.dx = d.x; cmd.dy = d.y;
                }
            } else if (u.cls == UnitClass::WATER) {
                if (u.water_channel_ticks > 0) {
                    cmd.type = CmdType::IDLE;
                } else if (near && best_d <= 10.5f && u.atk_cd <= 0.f) {
                    cmd.type = CmdType::ATTACK; cmd.tx = near->pos.x; cmd.ty = near->pos.y; // no lead!
                } else {
                    Vec2 d = steer_toward(map, u.pos, near ? near->pos : obs.zone_center);
                    cmd.type = CmdType::MOVE; cmd.dx = d.x; cmd.dy = d.y;
                }
            } else { // SCOUT
                if (near && best_d <= 12.f && u.atk_cd <= 0.f && has_los(map, u.pos, near->pos)) {
                    cmd.type = CmdType::ATTACK; cmd.tx = near->pos.x; cmd.ty = near->pos.y;
                } else {
                    Vec2 d = steer_toward(map, u.pos, near ? near->pos : obs.zone_center);
                    cmd.type = CmdType::MOVE; cmd.dx = d.x; cmd.dy = d.y;
                }
            }
            cmds.push_back(cmd);
        }
        return cmds;
    }
};

int main() {
    WeakSparringBot bot;
    return elemwar::run_stdio_bot(bot);
}
