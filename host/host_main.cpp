/**
 * ORGANIZER-ONLY Host Judge Executable (supports ALL 9 maps: 0..2 public + 3..8 hidden official maps!)
 * NEVER copy this binary or hidden_maps.hpp into contestant workspaces!
 * Usage:
 *   elemwar_host_engine --verify-hidden
 *   elemwar_host_engine --sparring-ladder <weak.exe> <med.exe> <strong.exe>
 *   elemwar_host_engine --match <blue.exe|builtin> <red.exe|builtin> --map 3..8 [--seed 42] [--swap] [--replay out.json]
 */
#include "../src/common.hpp"
#include "../src/engine.hpp"
#include "../src/builtin_bots.hpp"
#include "hidden_maps.hpp"
#include <cassert>
#include <chrono>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <memory>
#include <queue>

#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#include <psapi.h>
#include <tlhelp32.h>
#endif

using namespace elemwar;

#ifdef _WIN32
inline int count_process_threads(DWORD pid) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snap == INVALID_HANDLE_VALUE) return -1;
    THREADENTRY32 te{}; te.dwSize = sizeof(te);
    int cnt = 0;
    if (Thread32First(snap, &te)) { do { if (te.th32OwnerProcessID == pid) cnt++; } while (Thread32Next(snap, &te)); }
    CloseHandle(snap);
    return cnt;
}

class HostProcessBot : public IBot {
    std::string exe_path, bot_name, read_buf;
    HANDLE hChildInW = nullptr, hChildOutR = nullptr, hJob = nullptr;
    PROCESS_INFORMATION pi{};
    int swap_saved = 0, first_pick_saved = 0, max_threads = MAX_BOT_THREADS;
    size_t mem_limit_mb = BOT_MEMORY_LIMIT_MB;
    bool initialized = false, disqualified = false;
public:
    int peak_threads = 0; double peak_mem_mb = 0.0;
private:
    bool write_all(const std::string& s) {
        if (disqualified || !hChildInW) return false;
        DWORD w = 0, tot = 0;
        while (tot < s.size()) {
            if (!WriteFile(hChildInW, s.data() + tot, (DWORD)(s.size() - tot), &w, nullptr)) return false;
            tot += w;
        }
        return true;
    }
    bool read_line(std::string& line) {
        if (disqualified || !hChildOutR) return false;
        while (true) {
            auto nl = read_buf.find('\n');
            if (nl != std::string::npos) {
                line = read_buf.substr(0, nl);
                if (!line.empty() && line.back() == '\r') line.pop_back();
                read_buf.erase(0, nl + 1);
                return true;
            }
            char tmp[4096]; DWORD got = 0;
            if (!ReadFile(hChildOutR, tmp, sizeof(tmp), &got, nullptr) || got == 0) return false;
            read_buf.append(tmp, got);
        }
    }
    void sample_limits() {
        if (!pi.hProcess || disqualified) return;
        PROCESS_MEMORY_COUNTERS_EX pmc{}; pmc.cb = sizeof(pmc);
        if (K32GetProcessMemoryInfo(pi.hProcess, (PROCESS_MEMORY_COUNTERS*)&pmc, sizeof(pmc))) {
            double mb = (double)pmc.PeakPagefileUsage / (1024.0 * 1024.0);
            if (mb > peak_mem_mb) peak_mem_mb = mb;
        }
        int tc = count_process_threads(pi.dwProcessId);
        if (tc > peak_threads) peak_threads = tc;
    }
    void ensure_init(const MapData& mp, int team) {
        if (initialized) return;
        initialized = true;
        std::ostringstream oss;
        oss << "INIT " << mp.map_id << " " << team << " " << swap_saved << " "
            << first_pick_saved << " " << max_threads << " " << mem_limit_mb << " " << OBS_DELAY_TICKS << "\n";
        oss << "MAP " << mp.name << " " << MAP_W << " " << MAP_H << " "
            << mp.spawn_blue.x << " " << mp.spawn_blue.y << " "
            << mp.spawn_red.x << " " << mp.spawn_red.y << " "
            << mp.watchtowers.size() << "\n";
        for (const Vec2& wt : mp.watchtowers) oss << wt.x << " " << wt.y << "\n";
        for (int y = 0; y < MAP_H; ++y) {
            for (int x = 0; x < MAP_W; ++x) {
                Tile t = mp.at(x, y);
                oss << (t == Tile::WALL ? '#' : (t == Tile::CLIFF ? 'X' : '.'));
            }
            oss << "\n";
        }
        oss << "ENDMAP\n";
        write_all(oss.str());
    }
public:
    HostProcessBot(std::string exe, bool swap_sides, int first_pick, size_t mem_mb = BOT_MEMORY_LIMIT_MB)
        : exe_path(std::move(exe)), swap_saved(swap_sides ? 1 : 0), first_pick_saved(first_pick), mem_limit_mb(mem_mb) {
        bot_name = std::filesystem::path(exe_path).stem().string();
        SECURITY_ATTRIBUTES sa{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
        HANDLE hChildInR = nullptr, hChildOutW = nullptr;
        CreatePipe(&hChildInR, &hChildInW, &sa, 0);
        CreatePipe(&hChildOutR, &hChildOutW, &sa, 0);
        SetHandleInformation(hChildInW, HANDLE_FLAG_INHERIT, 0);
        SetHandleInformation(hChildOutR, HANDLE_FLAG_INHERIT, 0);

        hJob = CreateJobObjectA(nullptr, nullptr);
        DWORD_PTR pm = 0, sm = 0; GetProcessAffinityMask(GetCurrentProcess(), &pm, &sm);
        DWORD_PTR cm = 0; int pc = 0;
        for (int b = 0; b < 64 && pc < max_threads; ++b) if (pm & (DWORD_PTR(1) << b)) { cm |= (DWORD_PTR(1) << b); pc++; }
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION jeli{};
        jeli.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_PROCESS_MEMORY | JOB_OBJECT_LIMIT_JOB_MEMORY | JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if (cm) { jeli.BasicLimitInformation.LimitFlags |= JOB_OBJECT_LIMIT_AFFINITY; jeli.BasicLimitInformation.Affinity = cm; }
        jeli.ProcessMemoryLimit = mem_limit_mb * 1024ULL * 1024ULL;
        jeli.JobMemoryLimit     = mem_limit_mb * 1024ULL * 1024ULL;
        SetInformationJobObject(hJob, JobObjectExtendedLimitInformation, &jeli, sizeof(jeli));

        STARTUPINFOA si{}; si.cb = sizeof(si); si.dwFlags = STARTF_USESTDHANDLES;
        si.hStdInput = hChildInR; si.hStdOutput = hChildOutW; si.hStdError = GetStdHandle(STD_ERROR_HANDLE);
        std::string cmd = "\"" + exe_path + "\"";
        BOOL ok = CreateProcessA(nullptr, cmd.data(), nullptr, nullptr, TRUE, CREATE_SUSPENDED, nullptr, nullptr, &si, &pi);
        CloseHandle(hChildInR); CloseHandle(hChildOutW);
        if (!ok) throw std::runtime_error("Failed to launch bot: " + exe_path);
        AssignProcessToJobObject(hJob, pi.hProcess);
        ResumeThread(pi.hThread);
    }
    ~HostProcessBot() override {
        sample_limits();
        if (hChildInW) { write_all("QUIT\n"); CloseHandle(hChildInW); }
        if (hChildOutR) CloseHandle(hChildOutR);
        if (pi.hProcess) { WaitForSingleObject(pi.hProcess, 400); TerminateProcess(pi.hProcess, 0); CloseHandle(pi.hProcess); CloseHandle(pi.hThread); }
        if (hJob) CloseHandle(hJob);
    }
    std::string name() const override { return bot_name; }
    std::vector<UnitClass> draft_pick(const MapData& mp, int team, int turn, int pick_count, const Roster& my_cur, const Roster& opp_cur) override {
        ensure_init(mp, team);
        std::ostringstream oss; oss << "DRAFT " << turn << " " << pick_count;
        for (int c = 0; c < 5; ++c) oss << " " << my_cur.counts[c];
        for (int c = 0; c < 5; ++c) oss << " " << opp_cur.counts[c];
        oss << "\n"; write_all(oss.str());
        std::vector<UnitClass> picks; std::string line;
        if (read_line(line)) { std::istringstream iss(line); std::string tag; iss >> tag; int c = 1; while ((int)picks.size() < pick_count && (iss >> c)) picks.push_back((UnitClass)std::clamp(c, 0, 4)); }
        while ((int)picks.size() < pick_count) picks.push_back(UnitClass::MELEE);
        return picks;
    }
    void on_draft_complete(const MapData& mp, int team, const Roster& rb, const Roster& rr) override {
        ensure_init(mp, team);
        std::ostringstream oss; oss << "DRAFT_DONE";
        for (int c = 0; c < 5; ++c) oss << " " << rb.counts[c];
        for (int c = 0; c < 5; ++c) oss << " " << rr.counts[c];
        oss << "\n"; write_all(oss.str());
    }
    std::vector<UnitCmd> decide(const MapData&, const TeamObs& obs) override {
        std::ostringstream oss; oss << std::fixed << std::setprecision(2);
        oss << "TICK " << obs.tick << " " << obs.zone_center.x << " " << obs.zone_center.y << " " << obs.zone_radius
            << " " << obs.my_units.size() << " " << obs.towers.size() << " " << obs.sprayers.size() << "\n";
        for (const auto& u : obs.my_units) {
            oss << "U " << u.id << " " << (int)u.cls << " " << u.pos.x << " " << u.pos.y << " " << u.hp << " " << u.max_hp
                << " " << u.atk_cd << " " << u.charge_ticks << " " << u.build_ticks << " " << (u.built_tower ? 1 : 0)
                << " " << u.dash_cd << " " << u.dash_recast_timer << " " << u.push_cd << " " << u.water_channel_ticks
                << " " << (int)u.aura << " " << u.freeze_timer << " " << u.slow_timer << " " << (u.in_network ? 1 : 0)
                << " " << u.visible_enemies.size() << "\n";
            for (const auto& e : u.visible_enemies)
                oss << "E " << e.unit_id << " " << (int)e.cls << " " << e.pos.x << " " << e.pos.y << " " << e.hp << " " << e.max_hp
                    << " " << (int)e.aura << " " << e.freeze_timer << " " << e.charge_ticks << " " << e.tick << "\n";
        }
        for (const auto& tw : obs.towers)
            oss << "T " << tw.id << " " << (tw.is_watchtower ? 1 : 0) << " " << tw.owner << " " << tw.pos.x << " " << tw.pos.y
                << " " << tw.hp << " " << tw.cap_team << " " << tw.cap_ticks << "\n";
        for (const auto& sp : obs.sprayers)
            oss << "S " << sp.id << " " << sp.team << " " << sp.pos.x << " " << sp.pos.y << " " << sp.dx << " " << sp.dy
                << " " << sp.fuse_ticks << " " << (sp.dir_known ? 1 : 0) << "\n";
        oss << "ENDTICK\n"; write_all(oss.str());
        std::vector<UnitCmd> cmds; std::string line;
        if (read_line(line)) {
            std::istringstream iss(line); std::string tag; int n = 0; iss >> tag >> n; cmds.reserve(n);
            for (int i = 0; i < n && read_line(line); ++i) {
                std::istringstream cs(line); UnitCmd c; int ct = 0;
                cs >> c.unit_id >> ct >> c.dx >> c.dy >> c.tx >> c.ty >> c.target_id; c.type = (CmdType)ct;
                cmds.push_back(c);
            }
            read_line(line);
        }
        if (obs.tick % 40 == 0) sample_limits();
        return cmds;
    }
};
#endif

int verify_hidden_maps() {
    std::cout << "=== Verifying All 6 Hidden Official Maps (map_id = 3..8) ===\n";
    for (int id = 3; id <= 8; ++id) {
        MapData m = build_hidden_map(id);
        int open = 0, wall = 0, cliff = 0, sym_err = 0;
        for (int y = 0; y < MAP_H; ++y) {
            for (int x = 0; x < MAP_W; ++x) {
                Tile t = m.at(x, y);
                if (t == Tile::OPEN) open++;
                else if (t == Tile::WALL) wall++;
                else cliff++;
                if (t != m.at(MAP_W - 1 - x, MAP_H - 1 - y)) sym_err++;
            }
        }
        // BFS connectivity check from spawn_blue -> spawn_red & all watchtowers!
        std::vector<uint8_t> vis(MAP_W * MAP_H, 0);
        std::queue<int> q;
        int s = (int)m.spawn_blue.y * MAP_W + (int)m.spawn_blue.x;
        assert(m.tiles[s] == Tile::OPEN);
        vis[s] = 1; q.push(s);
        const int dx4[4] = {1,-1,0,0}, dy4[4] = {0,0,1,-1};
        while (!q.empty()) {
            int cur = q.front(); q.pop();
            int cx = cur % MAP_W, cy = cur / MAP_W;
            for (int k = 0; k < 4; ++k) {
                int nx = cx + dx4[k], ny = cy + dy4[k];
                if (nx < 0 || nx >= MAP_W || ny < 0 || ny >= MAP_H) continue;
                int ni = ny * MAP_W + nx;
                if (!vis[ni] && m.tiles[ni] == Tile::OPEN) { vis[ni] = 1; q.push(ni); }
            }
        }
        int r_idx = (int)m.spawn_red.y * MAP_W + (int)m.spawn_red.x;
        assert(vis[r_idx] == 1);
        for (Vec2 wt : m.watchtowers) assert(vis[(int)wt.y * MAP_W + (int)wt.x] == 1);
        assert(sym_err == 0);
        std::cout << "  [PASS] map " << id << " (" << std::left << std::setw(23) << m.name << ")"
                  << " | OPEN=" << std::right << std::setw(4) << open
                  << " WALL=" << std::setw(4) << wall << " CLIFF=" << std::setw(4) << cliff
                  << " | WTs=" << m.watchtowers.size() << " | 180-deg Sym=100% | Connected=OK\n";
    }
    return 0;
}

int main(int argc, char** argv) {
    std::string mode = (argc > 1) ? argv[1] : "--verify-hidden";
    if (mode == "--verify-hidden") return verify_hidden_maps();

    if (mode == "--sparring-ladder" && argc >= 5) {
        std::string paths[3] = {argv[2], argv[3], argv[4]};
        const char* names[3] = {"Weak", "Medium", "Strong"};
        int wins[3] = {0, 0, 0}, losses[3] = {0, 0, 0}, h2h[3][3] = {};
        // Test across ALL 9 maps (3 public + 6 hidden!) BO2 swapped!
        for (int map_id = 0; map_id <= 8; ++map_id) {
            MapData mp = build_hidden_map(map_id);
            for (int a = 0; a < 3; ++a) {
                for (int b = a + 1; b < 3; ++b) {
                    for (int swap = 0; swap < 2; ++swap) {
                        HostProcessBot ba(paths[a], swap == 1, swap == 1 ? 1 : 0);
                        HostProcessBot bb(paths[b], swap == 1, swap == 1 ? 1 : 0);
                        Engine eng;
                        MatchResult r = eng.run_match_on_map(ba, bb, mp, (uint32_t)(500 + map_id * 17), swap == 1, false);
                        if (r.winner == 0) { wins[a]++; losses[b]++; h2h[a][b]++; }
                        else if (r.winner == 1) { wins[b]++; losses[a]++; h2h[b][a]++; }
                    }
                }
            }
        }
        std::cout << "\n=== 3-Tier Sparring Ladder Across ALL 9 Maps (3 Public + 6 Hidden, 27 BO2 pairs, 54 games) ===\n";
        for (int i = 0; i < 3; ++i) {
            double wr = 100.0 * wins[i] / std::max(1, wins[i] + losses[i]);
            std::cout << "  " << std::left << std::setw(8) << names[i]
                      << " | " << std::right << std::setw(2) << wins[i] << "W-" << std::setw(2) << losses[i] << "L"
                      << " | WR=" << std::fixed << std::setprecision(1) << wr << "%"
                      << " | vs [W:" << h2h[i][0] << ", M:" << h2h[i][1] << ", S:" << h2h[i][2] << "]\n";
        }
        return 0;
    }

    if (mode == "--match" && argc >= 4) {
        std::string bspec = argv[2], rspec = argv[3];
        int map_id = 3; uint32_t seed = 42; bool swap = false; int fp = -1;
        std::string replay_out, bname, rname, bchar, rchar;
        for (int i = 4; i < argc; ++i) {
            std::string a = argv[i];
            if (a == "--map" && i + 1 < argc) map_id = std::stoi(argv[++i]);
            else if (a == "--seed" && i + 1 < argc) seed = (uint32_t)std::stoul(argv[++i]);
            else if (a == "--swap") swap = true;
            else if (a == "--first" && i + 1 < argc) fp = std::stoi(argv[++i]);
            else if (a == "--replay" && i + 1 < argc) replay_out = argv[++i];
            else if (a == "--blue-name" && i + 1 < argc) bname = argv[++i];
            else if (a == "--red-name" && i + 1 < argc) rname = argv[++i];
            else if (a == "--blue-char" && i + 1 < argc) bchar = argv[++i];
            else if (a == "--red-char" && i + 1 < argc) rchar = argv[++i];
        }
        int first_p = (fp >= 0) ? fp : (swap ? 1 : 0);
        MapData mp = build_hidden_map(map_id);
        HostProcessBot b(bspec, swap, first_p);
        HostProcessBot r(rspec, swap, first_p);
        Engine eng; eng.blue_char = bchar; eng.red_char = rchar;
        MatchResult res = eng.run_match_on_map(b, r, mp, seed, swap, !replay_out.empty(), first_p, bname, rname);
        std::cout << "HostMatch [" << mp.name << " seed=" << seed << "] " << eng.blue_name << " vs " << eng.red_name
                  << " -> Winner: " << (res.winner == 0 ? eng.blue_name : eng.red_name)
                  << " (" << res.alive_blue << ":" << res.alive_red << " in " << (res.ticks / 10.0) << "s)\n";
        if (!replay_out.empty()) eng.save_replay_json(replay_out);
        return 0;
    }
    return 0;
}
