#pragma once
/**
 * ORGANIZER-ONLY: 6 Distinct Hidden Official Tournament Maps (map_id = 3..8)
 * NEVER copy this file into contestant workspaces!
 * All 6 maps are strictly 180-degree rotationally symmetric for fair BO2 matches,
 * transmitted dynamically to bots via the INIT/MAP wire protocol at match start.
 */
#include "../src/common.hpp"

namespace elemwar {

inline MapData build_hidden_map(int map_id) {
    if (map_id >= 0 && map_id <= 2) return build_map(map_id);

    MapData m;
    m.map_id = map_id;
    m.tiles.fill(Tile::OPEN);
    for (int x = 0; x < MAP_W; ++x) {
        m.tiles[x] = Tile::WALL;
        m.tiles[(MAP_H - 1) * MAP_W + x] = Tile::WALL;
    }
    for (int y = 0; y < MAP_H; ++y) {
        m.tiles[y * MAP_W] = Tile::WALL;
        m.tiles[y * MAP_W + (MAP_W - 1)] = Tile::WALL;
    }

    auto clear_spawn_sym = [&](int x0, int y0, int x1, int y1) {
        m.set_sym_rect(x0, y0, x1, y1, Tile::OPEN);
    };

    if (map_id == 3) {
        // H1: 十字迷宫阵 (Grid Labyrinth) - urban checkerboard crossroads + flank cliff pockets!
        m.name = "H1_grid_labyrinth";
        m.spawn_blue = {10.f, 40.f};
        m.spawn_red  = {110.f, 40.f};
        // Symmetric grid of 5x5 basalt blocks separated by 6-tile wide streets
        for (int bx = 22; bx <= 55; bx += 11) {
            for (int by = 9; by <= 65; by += 11) {
                if (std::abs(bx + 2 - 60) <= 6 && std::abs(by + 2 - 40) <= 6) continue;
                m.set_sym_rect(bx, by, bx + 4, by + 4, Tile::WALL);
            }
        }
        m.set_sym_rect(44, 2, 54, 6, Tile::CLIFF);
        m.set_sym_rect(65, 2, 75, 6, Tile::CLIFF);
        clear_spawn_sym(2, 29, 18, 50);
        m.watchtowers = {{60.f, 40.f}, {33.f, 20.f}, {87.f, 60.f}, {33.f, 60.f}, {87.f, 20.f}};
    } else if (map_id == 4) {
        // H2: 深渊群岛桥 (Archipelago Bridges) - 5 open islands separated by huge CLIFF abysses & narrow bridges!
        m.name = "H2_archipelago_bridges";
        m.spawn_blue = {12.f, 40.f};
        m.spawn_red  = {108.f, 40.f};
        m.set_rect(2, 2, MAP_W - 3, MAP_H - 3, Tile::CLIFF);
        // West & East Base Islands (symmetric: x=2..28 <-> 91..117, y=14..65 <-> 14..65)
        m.set_sym_rect(2, 14, 28, 65, Tile::OPEN);
        // Central Citadel Island (x=46..73, y=26..53)
        m.set_rect(46, 26, 73, 53, Tile::OPEN);
        // North & South Flank Islands (x=42..77, y=3..17 <-> y=62..76)
        m.set_sym_rect(42, 3, 77, 17, Tile::OPEN);
        // Narrow stone bridges (strictly symmetric!)
        m.set_sym_rect(28, 36, 46, 43, Tile::OPEN); // West <-> Center <-> East
        m.set_sym_rect(22, 8,  42, 14, Tile::OPEN); // West <-> North & South <-> East
        m.set_sym_rect(22, 65, 42, 71, Tile::OPEN); // West <-> South & North <-> East
        m.set_sym_rect(56, 17, 63, 26, Tile::OPEN); // Center <-> North & South
        m.set_sym_rect(51, 31, 53, 35, Tile::WALL);
        m.set_sym_rect(51, 44, 53, 48, Tile::WALL);
        m.watchtowers = {{60.f, 40.f}, {60.f, 10.f}, {60.f, 70.f}};
    } else if (map_id == 5) {
        // H3: 双环角斗场 (Ring Colosseum) - concentric fortress ring with 4 cardinal gates + outer cliff moat!
        m.name = "H3_ring_colosseum";
        m.spawn_blue = {11.f, 40.f};
        m.spawn_red  = {109.f, 40.f};
        for (int y = 12; y <= 67; ++y) {
            for (int x = 32; x <= 87; ++x) {
                float dx = (x - 59.5f) / 26.f;
                float dy = (y - 39.5f) / 24.f;
                float r = std::sqrt(dx * dx + dy * dy);
                if (r >= 0.72f && r <= 0.84f) {
                    bool gate_ew = std::abs(y - 39.5f) <= 4.5f;
                    bool gate_ns = std::abs(x - 59.5f) <= 5.0f;
                    if (!gate_ew && !gate_ns) m.tiles[y * MAP_W + x] = Tile::WALL;
                }
                if (r >= 1.04f && r <= 1.24f && std::abs(x - 59.5f) > 9.f && std::abs(y - 39.5f) > 8.f) {
                    m.tiles[y * MAP_W + x] = Tile::CLIFF;
                }
            }
        }
        m.set_sym_rect(51, 31, 53, 34, Tile::WALL);
        m.set_sym_rect(51, 45, 53, 48, Tile::WALL);
        clear_spawn_sym(2, 29, 19, 50);
        m.watchtowers = {{60.f, 40.f}, {60.f, 11.f}, {60.f, 69.f}, {33.f, 40.f}, {87.f, 40.f}};
    } else if (map_id == 6) {
        // H4: 沙漏峡口 (Hourglass Funnel)
        m.name = "H4_hourglass_funnel";
        m.spawn_blue = {12.f, 40.f};
        m.spawn_red  = {108.f, 40.f};
        for (int x = 30; x <= 59; ++x) {
            float t = 1.f - std::abs(x - 59.5f) / 30.f;
            int depth = (int)(t * 22.f);
            if (depth >= 2) {
                m.set_sym_rect(x, 7, x, 7 + depth, Tile::CLIFF);
                m.set_sym_rect(x, 72 - depth, x, 72, Tile::CLIFF);
            }
        }
        m.set_rect(57, 36, 62, 43, Tile::WALL);
        m.set_sym_rect(25, 22, 27, 32, Tile::WALL);
        m.set_sym_rect(25, 47, 27, 57, Tile::WALL);
        clear_spawn_sym(3, 29, 20, 50);
        m.watchtowers = {{42.f, 40.f}, {78.f, 40.f}, {60.f, 32.f}, {60.f, 48.f}};
    } else if (map_id == 7) {
        // H5: 迷雾石林 (Pillars of Mist)
        m.name = "H5_pillars_of_mist";
        m.spawn_blue = {12.f, 22.f};
        m.spawn_red  = {108.f, 58.f};
        const int pillars[][4] = {
            {24, 12, 27, 16}, {26, 32, 29, 36}, {24, 54, 28, 58}, {36, 20, 39, 24},
            {38, 42, 42, 45}, {34, 65, 38, 68}, {48, 11, 51, 15}, {49, 29, 52, 33},
            {48, 51, 51, 55}, {56, 19, 59, 22}, {56, 38, 58, 41}, {52, 65, 56, 68}
        };
        for (const auto& p : pillars) m.set_sym_rect(p[0], p[1], p[2], p[3], Tile::WALL);
        m.set_sym_rect(35, 30, 41, 36, Tile::CLIFF);
        m.set_sym_rect(44, 60, 50, 64, Tile::CLIFF);
        clear_spawn_sym(3, 11, 20, 33);
        m.watchtowers = {{60.f, 40.f}, {38.f, 56.f}, {82.f, 24.f}, {44.f, 18.f}, {76.f, 62.f}};
    } else {
        // H6: 三路空中走廊 (Sky Citadel Lanes)
        m.name = "H6_sky_citadel_lanes";
        m.spawn_blue = {11.f, 40.f};
        m.spawn_red  = {109.f, 40.f};
        m.set_sym_rect(23, 20, 96, 31, Tile::CLIFF);
        m.set_sym_rect(42, 20, 47, 31, Tile::OPEN);
        m.set_sym_rect(42, 48, 47, 59, Tile::OPEN);
        m.set_sym_rect(34, 8,  36, 13, Tile::WALL);
        m.set_sym_rect(54, 11, 56, 15, Tile::WALL);
        m.set_sym_rect(33, 37, 35, 42, Tile::WALL);
        m.set_sym_rect(51, 35, 53, 38, Tile::WALL);
        m.set_sym_rect(34, 66, 36, 71, Tile::WALL);
        clear_spawn_sym(2, 29, 19, 50);
        m.watchtowers = {{60.f, 11.f}, {60.f, 40.f}, {60.f, 69.f}, {34.f, 40.f}, {86.f, 40.f}};
    }

    // Safety guarantee: symmetrically ensure every watchtower tile & halo around it is OPEN!
    for (Vec2 wt : m.watchtowers) {
        m.set_sym_rect((int)wt.x - 2, (int)wt.y - 2, (int)wt.x + 2, (int)wt.y + 2, Tile::OPEN);
    }
    return m;
}

} // namespace elemwar
