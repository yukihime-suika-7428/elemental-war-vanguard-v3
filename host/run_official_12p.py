"""
Official 12-Player Round-Robin Tournament Runner for 《元素战争·锋刃》 V3!
Format:
  - 12 official contestants (mystery_boss excluded)
  - 6 hidden official maps (map_id = 3..8)
  - BO2 True-Swapped per (pair, map): Game 1 (A=Blue/1st, B=Red/2nd) & Game 2 (B=Blue/1st, A=Red/2nd)
  - 66 pairings * 6 maps * 2 games = 792 total matches!
  - Saves 396 Game-1 3D JSON replays under rematch_v3/replays/official_12p/
  - Outputs official_12p_results.json & OFFICIAL_12P_REPORT.md under rematch_v3/results/
"""
import json
import pathlib
import re
import subprocess
import time
from collections import defaultdict
from concurrent.futures import ThreadPoolExecutor

R3 = pathlib.Path(r"c:\suikaSpace\aiWorkSpace\ai算法对抗大赛\元素战争对抗赛1\rematch_v3")
HOST = R3 / "host" / "elemwar_host_engine.exe"
REPLAY_DIR = R3 / "replays" / "official_12p"
RESULT_DIR = R3 / "results"
REPLAY_DIR.mkdir(parents=True, exist_ok=True)
RESULT_DIR.mkdir(parents=True, exist_ok=True)

# 12 official players -> (folder_name, display_name, 3D_char_id)
PLAYERS = [
    ("6.3astra_low",          "Astra",    "Astra"),
    ("Carbon_high",           "Carbon",   "Carbon"),
    ("deepseekv4_1flash_Max", "DeepSeek", "DeepSeek"),
    ("doubao",                "Doubao",   "Doubao"),
    ("gptsol_high",           "Sol",      "Sol"),
    ("grok4_7",               "Grok",     "Grok"),
    ("helium_high",           "Helium",   "Helium"),
    ("hy4flash_high",         "Hy4",      "Hy4"),
    ("hydrogen_high",         "Hydrogen", "Gemini"),
    ("kimi3_2flash_high",     "Kimi",     "Kimi"),
    ("miniMaxM4_high",        "MiniMax",  "MiniMax"),
    ("neon_high",             "Neon",     "Neon"),
]

MAPS = [
    (3, "H1_grid_labyrinth",      "十字迷宫阵"),
    (4, "H2_archipelago_bridges", "深渊群岛桥"),
    (5, "H3_ring_colosseum",      "双环角斗场"),
    (6, "H4_hourglass_funnel",    "沙漏峡口"),
    (7, "H5_pillars_of_mist",     "迷雾石林"),
    (8, "H6_sky_citadel_lanes",   "三路空中走廊"),
]


def run_match(task):
    idx_a, idx_b, map_id, map_name, seed, leg = task
    fa, na, ca = PLAYERS[idx_a]
    fb, nb, cb = PLAYERS[idx_b]
    if leg == 0:
        b_dir, b_nm, b_ch = fa, na, ca
        r_dir, r_nm, r_ch = fb, nb, cb
        rep = REPLAY_DIR / f"m{map_id}_{na.lower()}_vs_{nb.lower()}.json"
    else:
        b_dir, b_nm, b_ch = fb, nb, cb
        r_dir, r_nm, r_ch = fa, na, ca
        rep = None

    b_exe = R3 / "players" / b_dir / "bot.exe"
    r_exe = R3 / "players" / r_dir / "bot.exe"
    cmd = [
        str(HOST), "--match", str(b_exe), str(r_exe),
        "--map", str(map_id), "--seed", str(seed),
        "--blue-name", b_nm, "--red-name", r_nm,
        "--blue-char", b_ch, "--red-char", r_ch,
    ]
    if rep:
        cmd += ["--replay", str(rep)]

    try:
        p = subprocess.run(cmd, capture_output=True, text=True, encoding="utf-8", errors="replace", timeout=150)
        m = re.search(r"Winner:\s*(.+?)\s*\((\d+):(\d+)\s+in\s+([0-9.]+)s\)", p.stdout)
        if not m:
            return {"ok": False, "a": na, "b": nb, "map_id": map_id, "map": map_name, "leg": leg,
                    "blue": b_nm, "red": r_nm, "err": (p.stdout + p.stderr)[:200]}
        win_name, ab, ar, dur = m.group(1).strip(), int(m.group(2)), int(m.group(3)), float(m.group(4))
        extra = {}
        if rep and rep.exists():
            meta = json.loads(rep.read_text(encoding="utf-8"))["meta"]
            extra = {
                "rosters": meta["rosters"],
                "cliff_kills": meta["cliff_kills"],
                "melts": meta["melts"],
                "freezes": meta["freezes"],
                "dashes": meta["dashes"],
                "pushes": meta["pushes"],
                "dmg": meta["dmg"],
                "replay": rep.name,
            }
        return {
            "ok": True, "a": na, "b": nb, "map_id": map_id, "map": map_name, "seed": seed, "leg": leg,
            "blue": b_nm, "red": r_nm, "winner": win_name, "alive_blue": ab, "alive_red": ar,
            "dur": dur, **extra
        }
    except Exception as e:
        return {"ok": False, "a": na, "b": nb, "map_id": map_id, "map": map_name, "leg": leg,
                "blue": b_nm, "red": r_nm, "err": str(e)}


def main():
    tasks = []
    for map_id, map_name, _ in MAPS:
        seed = 1000 + map_id * 101
        for i in range(len(PLAYERS)):
            for j in range(i + 1, len(PLAYERS)):
                tasks.append((i, j, map_id, map_name, seed, 0))
                tasks.append((i, j, map_id, map_name, seed, 1))

    t0 = time.time()
    print(f"=== Starting Official 12-Player V3 Tournament: {len(tasks)} matches (6 hidden maps x 66 pairs x BO2 true-swap) ===", flush=True)
    results = []
    done = 0
    with ThreadPoolExecutor(max_workers=6) as ex:
        for res in ex.map(run_match, tasks):
            results.append(res)
            done += 1
            if done % 66 == 0 or done == len(tasks):
                print(f"  Progress: {done:3d}/{len(tasks)} games ({100*done/len(tasks):5.1f}%) | elapsed {time.time()-t0:5.1f}s", flush=True)

    elapsed = time.time() - t0
    errors = [r for r in results if not r["ok"]]
    print(f"Completed {len(results)} games in {elapsed:.1f}s | errors={len(errors)}", flush=True)

    # Aggregate statistics
    names = [p[1] for p in PLAYERS]
    wins = defaultdict(int)
    losses = defaultdict(int)
    draws = defaultdict(int)
    alive_diff = defaultdict(int)
    h2h = {a: {b: [0, 0] for b in names} for a in names}
    map_wins = {m[1]: defaultdict(int) for m in MAPS}
    series_wins = defaultdict(int)   # 2-0 or higher diff in 12-game match
    series_ties = defaultdict(int)
    series_losses = defaultdict(int)
    roster_samples = defaultdict(list)
    total_cliff = defaultdict(int)
    total_melt = defaultdict(int)
    total_freeze = defaultdict(int)
    total_dash = defaultdict(int)
    total_push = defaultdict(int)
    total_dmg = defaultdict(int)
    rep_games = defaultdict(int)

    pair_score = defaultdict(lambda: [0, 0, 0, 0])  # (a,b) -> [wa, wb, da, db]
    for r in results:
        if not r["ok"]:
            continue
        b, rd, w = r["blue"], r["red"], r["winner"]
        ab, ar = r["alive_blue"], r["alive_red"]
        a, b2 = r["a"], r["b"]
        if w == b:
            wins[b] += 1; losses[rd] += 1
            h2h[b][rd][0] += 1; h2h[rd][b][1] += 1
            map_wins[r["map"]][b] += 1
        elif w == rd:
            wins[rd] += 1; losses[b] += 1
            h2h[rd][b][0] += 1; h2h[b][rd][1] += 1
            map_wins[r["map"]][rd] += 1
        else:
            draws[b] += 1; draws[rd] += 1
        alive_diff[b] += (ab - ar)
        alive_diff[rd] += (ar - ab)

        ps = pair_score[(a, b2)]
        if w == a: ps[0] += 1
        elif w == b2: ps[1] += 1
        if b == a:
            ps[2] += (ab - ar); ps[3] += (ar - ab)
        else:
            ps[2] += (ar - ab); ps[3] += (ab - ar)

        if "rosters" in r:
            roster_samples[b].append(r["rosters"][0])
            roster_samples[rd].append(r["rosters"][1])
            for side, nm in ((0, b), (1, rd)):
                total_cliff[nm] += r["cliff_kills"][side]
                total_melt[nm] += r["melts"][side]
                total_freeze[nm] += r["freezes"][side]
                total_dash[nm] += r["dashes"][side]
                total_push[nm] += r["pushes"][side]
                total_dmg[nm] += r["dmg"][side]
                rep_games[nm] += 1

    for (a, b2), (wa, wb, da, db) in pair_score.items():
        if wa > wb: series_wins[a] += 1; series_losses[b2] += 1
        elif wb > wa: series_wins[b2] += 1; series_losses[a] += 1
        else: series_ties[a] += 1; series_ties[b2] += 1

    standings = sorted(names, key=lambda n: (wins[n], alive_diff[n]), reverse=True)

    # Save raw JSON
    out_json = {
        "meta": {
            "tournament": "元素战争·锋刃 V3 十二人正式大循环赛（去除了神秘魔王）",
            "format": "6 张隐藏正式图 (map_id 3..8) × 66 组对阵 × BO2 真换边（阵营/出生点/BP先手全互换）= 792 局",
            "total_games": len(results),
            "errors": len(errors),
            "elapsed_sec": round(elapsed, 1),
        },
        "standings": [
            {
                "rank": i + 1, "name": n, "wins": wins[n], "losses": losses[n], "draws": draws[n],
                "win_rate": round(100.0 * wins[n] / max(1, wins[n] + losses[n] + draws[n]), 2),
                "alive_diff_total": alive_diff[n],
                "alive_diff_avg": round(alive_diff[n] / max(1, wins[n] + losses[n] + draws[n]), 2),
                "series_w_t_l": [series_wins[n], series_ties[n], series_losses[n]],
                "avg_roster": [round(sum(x[k] for x in roster_samples[n]) / max(1, len(roster_samples[n])), 1) for k in range(5)],
                "avg_cliff": round(total_cliff[n] / max(1, rep_games[n]), 1),
                "avg_melt": round(total_melt[n] / max(1, rep_games[n]), 1),
                "avg_freeze": round(total_freeze[n] / max(1, rep_games[n]), 1),
                "avg_dash": round(total_dash[n] / max(1, rep_games[n]), 1),
                "avg_push": round(total_push[n] / max(1, rep_games[n]), 1),
            }
            for i, n in enumerate(standings)
        ],
        "h2h": h2h,
        "games": results,
    }
    (RESULT_DIR / "official_12p_results.json").write_text(json.dumps(out_json, ensure_ascii=False, indent=2), encoding="utf-8")

    # Build Markdown report
    lines = [
        "# 《元素战争·锋刃》V3 十二人正式大循环赛成绩总报",
        "",
        f"- **赛制**：12 名正式选手（已移除 `mystery_boss`）× **6 张隐藏正式图** × BO2 真换边（阵营/出生点/BP 先手全互换）= **{len(results)} 局**",
        f"- **耗时**：`{elapsed:.1f}s` | 异常局数：`{len(errors)}`",
        "",
        "## 一、最终总积分榜（每人 132 局）",
        "",
        "| 排名 | 选手 | 胜-负 | 胜率 | 对局场均净胜 | 系列赛 (胜-平-负) | 均配兵 `[哨,近,火,冰,水]` | 场均推崖 | 场均融化 | 场均冻结 |",
        "|---:|---|---:|---:|---:|---:|---|---:|---:|---:|",
    ]
    for st in out_json["standings"]:
        wtl = f"{st['series_w_t_l'][0]}-{st['series_w_t_l'][1]}-{st['series_w_t_l'][2]}"
        lines.append(
            f"| **{st['rank']}** | **`{st['name']}`** | {st['wins']}-{st['losses']} | **{st['win_rate']:.1f}%** | "
            f"{st['alive_diff_avg']:+.1f} | {wtl} | `{st['avg_roster']}` | {st['avg_cliff']:.1f} | {st['avg_melt']:.1f} | {st['avg_freeze']:.1f} |"
        )

    lines += ["", "## 二、12×12 两两交锋胜负矩阵（行对列，每格满分 12 局）", ""]
    hdr = "| 选手 \\ 对手 | " + " | ".join(standings) + " |"
    sep = "|---|" + "|".join(["---:"] * len(standings)) + "|"
    lines += [hdr, sep]
    for a in standings:
        cells = [("—" if a == b else f"{h2h[a][b][0]}-{h2h[a][b][1]}") for b in standings]
        lines.append(f"| **{a}** | " + " | ".join(cells) + " |")

    lines += ["", "## 三、六张隐藏正式图各图王座（每人每图 22 局）", ""]
    mhdr = "| 隐藏地图 | " + " | ".join(standings[:6]) + " |"
    msep = "|---|" + "|".join(["---:"] * 6) + "|"
    lines += [mhdr, msep]
    for mid, mname, mcn in MAPS:
        row = [f"{map_wins[mname][p]}W" for p in standings[:6]]
        lines.append(f"| `{mname}`（{mcn}） | " + " | ".join(row) + " |")

    (RESULT_DIR / "OFFICIAL_12P_REPORT.md").write_text("\n".join(lines) + "\n", encoding="utf-8")

    # Print summary to stdout too!
    print("\n================ OFFICIAL 12-PLAYER V3 STANDINGS ================")
    for st in out_json["standings"]:
        wtl = f"{st['series_w_t_l'][0]}-{st['series_w_t_l'][1]}-{st['series_w_t_l'][2]}"
        print(f"  #{st['rank']:2d} {st['name']:9s} | {st['wins']:3d}W-{st['losses']:3d}L ({st['win_rate']:5.1f}%) | "
              f"diff {st['alive_diff_avg']:+5.1f} | series {wtl:7s} | roster={st['avg_roster']} | "
              f"cliff={st['avg_cliff']:4.1f} melt={st['avg_melt']:4.1f} frz={st['avg_freeze']:4.1f}")
    if errors:
        print("\nErrors:")
        for e in errors[:10]:
            print(" ", e)
    print(f"\nSaved JSON  -> {RESULT_DIR / 'official_12p_results.json'}")
    print(f"Saved MD    -> {RESULT_DIR / 'OFFICIAL_12P_REPORT.md'}")
    print(f"Saved Replays (396 files) -> {REPLAY_DIR}")


if __name__ == "__main__":
    main()
