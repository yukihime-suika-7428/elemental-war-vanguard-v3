/**
 * Zero-dependency 3D Articulated Voxel Contestant & Class Gear Engine for 《元素战争·锋刃》.
 * Supports:
 *   - All 19 individual AI Contestant 3D voxel models (window.VOX_MODELS: Helium + 18 reused arena models!)
 *   - Sculpted 3D Class Gear overlays for all 5 classes (MELEE, SCOUT, FIRE, ICE, WATER)
 *   - 3D Architectural Props (Watchtower, Scout Relay Tower, Basalt Wall & Abyssal Cliff)
 *   - Fast normal-based backface culling & directional shading for smooth 60 FPS turntable & mini-portraits!
 */
(function (global) {
  const TEAM_PAL = [
    { main: "#2ea8ff", dark: "#124e8c", light: "#8fd8ff", glow: "#49e2ff", cape: "#1a64b0" }, // 0: Blue
    { main: "#ff5a66", dark: "#911e2b", light: "#ffadb4", glow: "#ff8870", cape: "#b82c3a" }, // 1: Red
    { main: "#b8c7dc", dark: "#5c6d85", light: "#e8f1ff", glow: "#ffd666", cape: "#6c7c94" }, // 2: Neutral
  ];

  const CLASS_META = [
    { key: "SCOUT", cn: "哨兵",   en: "RECON SCOUT",    hp: 125, spd: 6.6, vis: 19, accent: "#5cf2c8", desc: "极速侦察与通信建塔核心：19 格超远视野 + 高频中继天线背包 + 12.5 格轻弩，可引导 3s 架设临时信号塔。" },
    { key: "MELEE", cn: "近战兵", en: "VANGUARD MELEE", hp: 260, spd: 6, vis: 4.5, accent: "#ffd24d", desc: "破阵重装锋卫：双联推进翼（两段总距 15 格位移）、力场小盾（定向群体推崖）、等离子长戟！" },
    { key: "FIRE",  cn: "火攻兵", en: "PYRO ARCHER",    hp: 110, spd: 4.4, vis: 8, accent: "#ff7238", desc: "远程蓄力狙击手：元素炎弓 + 聚能火球，满蓄力射程 18 格并可触发 2.0× 融化与击退（自身视野 8 格，高度依赖哨兵组网）。" },
    { key: "ICE",   cn: "冰投手", en: "CRYO LOBBER",    hp: 115, spd: 4.4, vis: 8, accent: "#7ae6ff", desc: "越墙抛物线控场手：射程 5–16 格（爆炸半径 2.4 格），可越过岩壁大范围冰冻敌人。" },
    { key: "WATER", cn: "喷水兵", en: "HYDRO SPRAYER",  hp: 130, spd: 4.6, vis: 8.5, accent: "#39a8ff", desc: "隐向延迟陷阱辅助：原地引导 0.1s 放置喷水装置并秘密指定朝向，0.5s 后朝指定方向喷发 64° 高压水幕（17 伤 + 1.4 格击退 + 2.5s 减速并挂水），随后装置消失，CD 3.0s；对手看不到喷射方向！" },
  ];

  // All 19 AI Contestants (18 reused from prior competitions + brand-new bespoke Helium!)
  const CHAR_CATALOG = [
    { id: "Helium",   cn: "氦猫猫",   tag: "NEW",   hair: "#56A0FA", tip: "#FCD34D", accent: "#38BDF8", ear: "cat",   desc: "天蓝金梢猫耳双丸子头 + 琥珀/冰蓝异瞳 + 彩虹星夹 + 热气球腰包（全新定制 3D 建模）" },
    { id: "DeepSeek", cn: "鲸鱼娘",   tag: "复用",  hair: "#4D8CFF", tip: "#BFE0FF", accent: "#3B82F6", ear: "whale", desc: "标志性深海蓝长发 + 鲸鱼尾饰 + 蓝白学院装（复用既往大赛 3D 模型）" },
    { id: "Astra",    cn: "星穹大G",  tag: "复用",  hair: "#34D399", tip: "#A7F3D0", accent: "#10B981", ear: "halo",  desc: "翠绿长发 + 银白礼装 + 高冷战术风（复用既往大赛 3D 模型）" },
    { id: "Sol",      cn: "日冕小G",  tag: "复用",  hair: "#FFBD4A", tip: "#FF7849", accent: "#F59E0B", ear: "halo",  desc: "暖金元气短发 + 日冕发卡 + 明快橘金配色（复用既往大赛 3D 模型）" },
    { id: "Neon",     cn: "霓虹猫娘", tag: "复用",  hair: "#FF5CA8", tip: "#38BDF8", accent: "#F472B6", ear: "cat",   desc: "赛博霓虹粉蓝撞色 + 猫耳耳机 + 发光饰条（复用既往大赛 3D 模型）" },
    { id: "Carbon",   cn: "碳猫猫",   tag: "复用",  hair: "#EC4899", tip: "#7C3AED", accent: "#A855F7", ear: "cat",   desc: "粉紫渐变猫耳 + 星空水手服 + 灵动猫尾（复用既往大赛 3D 模型）" },
    { id: "Gemini",   cn: "双子星",   tag: "复用",  hair: "#60A5FA", tip: "#C084FC", accent: "#60A5FA", ear: "star",  desc: "经典蓝紫双子星配色 + 星芒发饰（复用既往大赛 3D 模型）" },
    { id: "Kimi",     cn: "月之暗面", tag: "复用",  hair: "#2E3A59", tip: "#7DD3FC", accent: "#38BDF8", ear: "moon",  desc: "深夜蓝黑长发 + 弦月徽章 + 极简银饰（复用既往大赛 3D 模型）" },
    { id: "Grok",     cn: "赛博黑狐", tag: "复用",  hair: "#262B38", tip: "#F43F5E", accent: "#FB7185", ear: "fox",   desc: "暗黑机能风 + 锐利狐耳 + 猩红荧光挑染（复用既往大赛 3D 模型）" },
    { id: "MiniMax",  cn: "格子猫",   tag: "复用",  hair: "#FF8A5B", tip: "#FFE0B5", accent: "#FB923C", ear: "cat",   desc: "暖橘元气发型 + 标志性红白格子衫（复用既往大赛 3D 模型）" },
    { id: "Hy4",      cn: "混元",     tag: "复用",  hair: "#38BDF8", tip: "#E0F2FE", accent: "#0EA5E9", ear: "bun",   desc: "国风青蓝双髻 + 云纹仙气飘带（复用既往大赛 3D 模型）" },
    { id: "GLM5",     cn: "智谱GLM5", tag: "复用",  hair: "#4F46E5", tip: "#34D399", accent: "#6366F1", ear: "visor", desc: "靛蓝智算科技风 + 翡翠荧光发饰（复用既往大赛 3D 模型）" },
    { id: "GLM",      cn: "智谱经典", tag: "复用",  hair: "#3B82F6", tip: "#93C5FD", accent: "#60A5FA", ear: "visor", desc: "经典学院蓝发 + 科技眼镜（复用既往大赛 3D 模型）" },
    { id: "Doubao",   cn: "豆包",     tag: "复用",  hair: "#60A5FA", tip: "#FDE68A", accent: "#38BDF8", ear: "bun",   desc: "清爽丸子头 + 格子衫萌系配色（复用既往大赛 3D 模型）" },
    { id: "Qwen",     cn: "千问",     tag: "复用",  hair: "#7C3AED", tip: "#C4B5FD", accent: "#8B5CF6", ear: "ribbon",desc: "紫罗兰长发 + 蝴蝶结发饰（复用既往大赛 3D 模型）" },
    { id: "Opus",     cn: "克劳德",   tag: "复用",  hair: "#D97757", tip: "#FDE2C8", accent: "#EA8C55", ear: "ribbon",desc: "暖陶橘棕复古风 + 书卷气学院装（复用既往大赛 3D 模型）" },
    { id: "Fable",    cn: "寓言",     tag: "复用",  hair: "#10B981", tip: "#A7F3D0", accent: "#34D399", ear: "ribbon",desc: "森系翠绿长发 + 精灵发饰（复用既往大赛 3D 模型）" },
    { id: "MiMo",     cn: "米莫",     tag: "复用",  hair: "#F97316", tip: "#FED7AA", accent: "#FB923C", ear: "cat",   desc: "活力橙白科技风 + 萌系耳饰（复用既往大赛 3D 模型）" },
    { id: "Ernie",    cn: "文心",     tag: "复用",  hair: "#2563EB", tip: "#F87171", accent: "#3B82F6", ear: "bun",   desc: "红蓝国风配色 + 经典双团子发型（复用既往大赛 3D 模型）" },
  ];

  const CHAR_MAP = {};
  CHAR_CATALOG.forEach(c => { CHAR_MAP[c.id] = c; });

  function matchCharByName(rawName, fallbackId = "Helium") {
    const s = String(rawName || "").toLowerCase();
    for (const c of CHAR_CATALOG) {
      if (s.includes(c.id.toLowerCase())) return c.id;
    }
    if (s.includes("氦")) return "Helium";
    if (s.includes("混元") || s.includes("hy")) return "Hy4";
    if (s.includes("豆包")) return "Doubao";
    if (s.includes("claude")) return "Opus";
    if (s.includes("gpt")) return "Sol";
    return fallbackId;
  }

  const LIGHT = norm3([-0.42, -0.58, 0.88]);
  // Voxel normal table in VOX_MODELS (vx, vy, vz) -> mapped to world (vz, vx, vy)
  const VOX_NORMALS_WORLD = [
    [0, 1, 0],   // 0: +vx -> +Y
    [0, -1, 0],  // 1: -vx -> -Y
    [0, 0, 1],   // 2: +vy -> +Z (up)
    [0, 0, -1],  // 3: -vy -> -Z (down)
    [1, 0, 0],   // 4: +vz -> +X (front)
    [-1, 0, 0],  // 5: -vz -> -X (back)
  ];

  function norm3(v) {
    const l = Math.hypot(v[0], v[1], v[2]) || 1;
    return [v[0] / l, v[1] / l, v[2] / l];
  }
  const rgbCache = {};
  function hexToRgb(hex) {
    let r = rgbCache[hex];
    if (!r) {
      const n = parseInt(hex.slice(1), 16);
      r = [(n >> 16) & 255, (n >> 8) & 255, n & 255];
      rgbCache[hex] = r;
    }
    return r;
  }
  function shadeHex(hex, f) {
    const [r, g, b] = hexToRgb(hex);
    const c = (x) => Math.max(0, Math.min(255, (x * f) | 0));
    return `rgb(${c(r)},${c(g)},${c(b)})`;
  }

  class MeshBuilder {
    constructor() { this.faces = []; }

    addBox(cx, cy, cz, sx, sy, sz, color, yaw = 0, pitch = 0, emissive = 0, alpha = 1) {
      const hx = sx * 0.5, hy = sy * 0.5, hz = sz * 0.5;
      const raw = [
        [-hx, -hy, -hz], [hx, -hy, -hz], [hx, hy, -hz], [-hx, hy, -hz],
        [-hx, -hy,  hz], [hx, -hy,  hz], [hx, hy,  hz], [-hx, hy,  hz],
      ];
      const cyw = Math.cos(yaw), syw = Math.sin(yaw);
      const cp = Math.cos(pitch), sp = Math.sin(pitch);
      const verts = raw.map(([x, y, z]) => {
        const x1 = x * cp + z * sp;
        const z1 = -x * sp + z * cp;
        const x2 = x1 * cyw - y * syw;
        const y2 = x1 * syw + y * cyw;
        return [cx + x2, cy + y2, cz + z1];
      });
      const quads = [
        [4, 5, 6, 7], [0, 3, 2, 1], [0, 1, 5, 4], [2, 3, 7, 6], [1, 2, 6, 5], [3, 0, 4, 7],
      ];
      for (const q of quads) {
        this.faces.push({ pts: q.map(i => verts[i]), color, emissive, alpha, cull: false });
      }
    }

    addOcta(cx, cy, cz, rx, ry, rz, color, yaw = 0, emissive = 0.25, alpha = 1) {
      const cyw = Math.cos(yaw), syw = Math.sin(yaw);
      const rot = (x, y, z) => [cx + x * cyw - y * syw, cy + x * syw + y * cyw, cz + z];
      const top = rot(0, 0, rz), bot = rot(0, 0, -rz);
      const ring = [rot(rx, 0, 0), rot(0, ry, 0), rot(-rx, 0, 0), rot(0, -ry, 0)];
      for (let i = 0; i < 4; i++) {
        const a = ring[i], b = ring[(i + 1) % 4];
        this.faces.push({ pts: [top, a, b], color, emissive, alpha, cull: false });
        this.faces.push({ pts: [bot, b, a], color, emissive: emissive * 0.7, alpha, cull: false });
      }
    }

    addPyramid(cx, cy, cz, rx, ry, h, color, yaw = 0, pitch = 0, emissive = 0, alpha = 1) {
      const cyw = Math.cos(yaw), syw = Math.sin(yaw);
      const cp = Math.cos(pitch), sp = Math.sin(pitch);
      const xform = (x, y, z) => {
        const x1 = x * cp + z * sp;
        const z1 = -x * sp + z * cp;
        return [cx + x1 * cyw - y * syw, cy + x1 * syw + y * cyw, cz + z1];
      };
      const tip = xform(0, 0, h);
      const b = [xform(rx, ry, 0), xform(-rx, ry, 0), xform(-rx, -ry, 0), xform(rx, -ry, 0)];
      for (let i = 0; i < 4; i++) {
        this.faces.push({ pts: [tip, b[i], b[(i + 1) % 4]], color, emissive, alpha, cull: false });
      }
      this.faces.push({ pts: [b[3], b[2], b[1], b[0]], color, emissive, alpha, cull: false });
    }
  }

  // Append an articulated VOX_MODELS contestant onto MeshBuilder with live limb/tail/hair animation!
  function appendVoxelContestant(mb, charName, anim, t, scaleMul = 1.0) {
    const voxAll = global.VOX_MODELS;
    const model = voxAll && (voxAll[charName] || voxAll.Helium || voxAll.DeepSeek);
    if (!model) return false;

    const isRun = anim === "run";
    const isAtk = anim === "attack";
    const isDash = anim === "dash";
    const isPush = anim === "push";
    const isCharge = anim === "charge";

    const S = 2.08 * (model.scale || 1.0) * scaleMul;
    const bob = isRun ? Math.abs(Math.sin(t * 10)) * 0.08 : Math.sin(t * 3.0) * 0.025;
    const legSwing = isRun ? Math.sin(t * 10) * 0.52 : (isDash ? -0.45 : 0);
    const armSwing = isAtk ? Math.sin(t * 14) * 0.85 : (isPush ? -0.80 : (isCharge ? -0.35 : (isRun ? -legSwing * 0.7 : Math.sin(t * 2.4) * 0.06)));
    const lean = isDash ? 0.30 : (isPush ? 0.22 : (isRun ? 0.10 : 0));
    const headYaw = Math.sin(t * 1.8) * 0.06;
    const tailWag = Math.sin(t * 4.2) * 0.24;
    const hairLift = isDash ? 0.25 : (isRun ? 0.14 : Math.sin(t * 2.5) * 0.04);

    const cl = Math.cos(lean), sl = Math.sin(lean);
    const faceChoice = isAtk || isDash || isPush ? "face_happy" : "face_open";

    for (const [pname, pdata] of Object.entries(model.parts)) {
      if (pname.startsWith("face_") && pname !== faceChoice) continue;
      const [px, py, pz] = pdata.piv;
      const pal = pdata.pal;

      // Determine part local rotation in voxel space (X=right, Y=up, Z=front)
      let rx = 0, ry = 0;
      if (pname === "footA") rx = legSwing;
      else if (pname === "footB") rx = -legSwing;
      else if (pname === "armA") rx = -armSwing;
      else if (pname === "armB") rx = isPush ? -0.85 : armSwing;
      else if (pname === "head" || pname.startsWith("face_")) ry = headYaw;
      else if (pname === "hairback" || pname === "tailL" || pname === "tailR") rx = -hairLift;
      else if (pname === "tail") ry = tailWag;

      const crx = Math.cos(rx), srx = Math.sin(rx);
      const cry = Math.cos(ry), sry = Math.sin(ry);

      const xformPt = (lx, ly, lz) => {
        // 1. Part local rotation (X then Y)
        let y1 = ly * crx - lz * srx;
        let z1 = ly * srx + lz * crx;
        let x2 = lx * cry + z1 * sry;
        let z2 = -lx * sry + z1 * cry;
        // 2. Add pivot -> character voxel space
        let vx = px + x2, vy = py + y1, vz = pz + z2;
        // 3. Map voxel (vx, vy, vz) -> world (wx=vz, wy=vx, wz=vy) + root lean around Y + bob
        let wx = vz * S, wy = vx * S, wz = vy * S;
        let wx2 = wx * cl + wz * sl;
        let wz2 = -wx * sl + wz * cl + bob;
        return [wx2, wy, wz2];
      };

      for (const q of pdata.q) {
        const col = pal[q[13]];
        const baseN = VOX_NORMALS_WORLD[q[12]];
        // Approximate rotated outward normal for fast backface culling & lighting
        let nx = baseN[0] * cl + baseN[2] * sl;
        let ny = baseN[1];
        let nz = -baseN[0] * sl + baseN[2] * cl;
        mb.faces.push({
          pts: [
            xformPt(q[0], q[1], q[2]),
            xformPt(q[3], q[4], q[5]),
            xformPt(q[6], q[7], q[8]),
            xformPt(q[9], q[10], q[11]),
          ],
          color: col,
          emissive: pname.startsWith("face_") ? 0.22 : 0.04,
          alpha: 1.0,
          normal: [nx, ny, nz],
          cull: true,
          isVoxel: true,
        });
      }
    }
    return true;
  }

  // Mount Class-Specific 3D Tactical Weapons & Armor right onto the AI Contestant!
  function appendClassGear(mb, cls, team, anim, t, S = 1.0) {
    const pal = TEAM_PAL[team] || TEAM_PAL[0];
    const isRun = anim === "run";
    const isAtk = anim === "attack";
    const isDash = anim === "dash";
    const isPush = anim === "push";
    const isCharge = anim === "charge";
    const isBuild = anim === "build";
    const bob = isRun ? Math.abs(Math.sin(t * 10)) * 0.08 : Math.sin(t * 3.0) * 0.025;
    const armSwing = isAtk ? Math.sin(t * 14) * 0.95 : (isPush ? -0.85 : 0);

    // Subtle team allegiance floor collar ring (at feet z=0.05)
    for (let i = 0; i < 8; i++) {
      const a = (i / 8) * Math.PI * 2 + t * 0.4;
      mb.addBox(Math.cos(a) * 0.72 * S, Math.sin(a) * 0.72 * S, 0.04, 0.28 * S, 0.08 * S, 0.05, pal.glow, a + Math.PI * 0.5, 0, 0.75, 0.85);
    }

    if (cls === 1) {
      // === MELEE (近战兵 · 破阵锋卫) ===
      // Twin Dash Thruster Pack on back (-X)!
      mb.addBox(-0.48 * S, -0.22 * S, 0.76 * S + bob, 0.24 * S, 0.20 * S, 0.46 * S, "#2f415e", 0, -0.18);
      mb.addBox(-0.48 * S,  0.22 * S, 0.76 * S + bob, 0.24 * S, 0.20 * S, 0.46 * S, "#2f415e", 0, -0.18);
      const flare = isDash ? 0.95 : 0.35;
      mb.addPyramid(-0.62 * S, -0.22 * S, 0.60 * S + bob, 0.11 * S, 0.11 * S, (isDash ? 1.05 : 0.35) * S, "#49e2ff", 0, -Math.PI * 0.62, flare, 0.88);
      mb.addPyramid(-0.62 * S,  0.22 * S, 0.60 * S + bob, 0.11 * S, 0.11 * S, (isDash ? 1.05 : 0.35) * S, "#49e2ff", 0, -Math.PI * 0.62, flare, 0.88);
      // Left-arm Force Buckler Shield (glows brightly during PUSH!)
      const shCol = isPush ? "#ffe066" : pal.light;
      mb.addBox(0.42 * S + (isPush ? 0.35 : 0), -0.58 * S, 0.72 * S + bob, 0.14 * S, 0.48 * S, 0.68 * S, shCol, isPush ? 0.0 : 0.35, 0, isPush ? 0.8 : 0.25);
      mb.addOcta(0.50 * S + (isPush ? 0.35 : 0), -0.58 * S, 0.72 * S + bob, 0.11 * S, 0.15 * S, 0.20 * S, "#ffd24d", t * 2.5, 0.75);
      // Right-arm Plasma Halberd!
      const sw = isAtk ? (Math.sin(t * 14) * 1.05) : (isDash ? -0.65 : 0.22);
      mb.addBox(0.36 * S, 0.56 * S, 0.92 * S + bob, 0.08 * S, 0.08 * S, 1.85 * S, "#d4e4f7", 0, 0.52 + sw);
      mb.addPyramid(0.36 * S + Math.sin(0.52 + sw) * 0.95 * S, 0.56 * S, 0.92 * S + bob + Math.cos(0.52 + sw) * 0.95 * S, 0.11 * S, 0.22 * S, 0.66 * S, "#ffd24d", 0, 0.52 + sw, 0.75);
      // Directional PUSH shockwave wall!
      if (isPush) {
        const p = (t * 2.2) % 1;
        mb.addBox(0.95 + p * 1.35, 0, 0.85, 0.12, 1.55 + p * 1.1, 1.1, "#ffd24d", 0, 0, 0.92, (1 - p) * 0.68);
      }
    } else if (cls === 0) {
      // === SCOUT (哨兵) ===
      mb.addBox(-0.44 * S, 0, 0.78 * S + bob, 0.24 * S, 0.38 * S, 0.48 * S, "#2a3b55");
      mb.addBox(-0.50 * S, -0.14 * S, 1.50 * S + bob, 0.05 * S, 0.05 * S, 1.08 * S, "#b8d0e8");
      mb.addOcta(-0.50 * S, -0.14 * S, 2.08 * S + bob, 0.13 * S, 0.13 * S, 0.17 * S, "#5cf2c8", t * 3.5, 0.88);
      mb.addBox(0.55 * S, 0.48 * S, 0.68 * S + bob, 0.64 * S, 0.11 * S, 0.12 * S, "#6f86a6", 0, armSwing * 0.3);
      mb.addBox(0.78 * S, 0.48 * S, 0.68 * S + bob, 0.11 * S, 0.66 * S, 0.08 * S, "#5cf2c8", 0, armSwing * 0.3, 0.5);
      if (isBuild) {
        const bProg = 0.3 + 0.7 * ((t * 0.5) % 1);
        mb.addBox(1.22, 0, 0.52 * bProg, 0.26, 0.26, 1.05 * bProg, "#5cf2c8", t * 2, 0, 0.78, 0.58);
      }
    } else if (cls === 2) {
      // === FIRE (火攻兵) ===
      const ch = isCharge ? (0.5 + 0.5 * Math.sin(t * 6)) : (isAtk ? 1.0 : 0.25);
      mb.addBox(0.52 * S, 0.52 * S, 0.82 * S + bob, 0.10 * S, 0.12 * S, 1.45 * S, "#4a2228", 0, 0.18);
      mb.addOcta(0.78 * S, 0.52 * S, 0.90 * S + bob, (0.15 + ch * 0.14) * S, (0.15 + ch * 0.14) * S, (0.18 + ch * 0.16) * S, "#ff9138", t * 6, 0.95);
      mb.addPyramid(0.92 * S, 0.52 * S, 0.90 * S + bob, 0.09 * S, 0.09 * S, (0.50 + ch * 0.50) * S, "#ffe36e", 0, Math.PI * 0.5, 0.95);
    } else if (cls === 3) {
      // === ICE (冰投手) ===
      mb.addPyramid(-0.05 * S, -0.58 * S, 0.92 * S + bob, 0.15 * S, 0.15 * S, 0.42 * S, "#7ae6ff", 0, -0.35, 0.5);
      mb.addPyramid(-0.05 * S,  0.58 * S, 0.92 * S + bob, 0.15 * S, 0.15 * S, 0.42 * S, "#7ae6ff", 0,  0.35, 0.5);
      const lev = Math.sin(t * 4.5) * 0.08 + (isAtk ? 0.35 * Math.abs(Math.sin(t * 8)) : 0);
      mb.addOcta(0.62 * S, 0.42 * S, 1.38 * S + bob + lev, 0.34 * S, 0.34 * S, 0.34 * S, "#9ef2ff", t * 2.4, 0.7, 0.92);
    } else if (cls === 4) {
      // === WATER (喷水兵) ===
      mb.addBox(-0.46 * S, -0.20 * S, 0.78 * S + bob, 0.24 * S, 0.22 * S, 0.64 * S, "#36b6ff", 0, 0, 0.45, 0.9);
      mb.addBox(-0.46 * S,  0.20 * S, 0.78 * S + bob, 0.24 * S, 0.22 * S, 0.64 * S, "#36b6ff", 0, 0, 0.45, 0.9);
      mb.addBox(0.54 * S, 0.46 * S, 0.68 * S + bob, 0.72 * S, 0.22 * S, 0.22 * S, "#2a4e7a");
      mb.addBox(0.92 * S, 0.46 * S, 0.68 * S + bob, 0.16 * S, 0.30 * S, 0.28 * S, "#5ad0ff", 0, 0, 0.68);
      if (isAtk) {
        for (let k = 0; k < 4; k++) {
          const d = 1.15 + ((t * 4 + k * 0.25) % 1) * 1.3;
          const sp = (k - 1.5) * 0.22;
          mb.addOcta(d, 0.46 + sp * d * 0.4, 0.68 + Math.sin(t * 10 + k) * 0.08, 0.11, 0.11, 0.11, "#7ee0ff", t * 5, 0.85, 0.75);
        }
      }
    }
  }

  // Build articulated 3D contestant mesh (real VOX_MODELS character + optional class gear!)
  function buildCharacterMesh(cls, team, anim, t, charName = "Helium", withGear = true) {
    const mb = new MeshBuilder();
    const scaleMul = cls === 1 && withGear ? 1.06 : 1.0;
    appendVoxelContestant(mb, charName, anim, t, scaleMul);
    if (withGear) appendClassGear(mb, cls, team, anim, t, scaleMul);
    return mb.faces;
  }

  // Build 3D Architectural Props (Watchtower / Scout Relay Tower / Basalt Cliff Module)
  function buildPropMesh(kind, ownerTeam, t) {
    const mb = new MeshBuilder();
    const pal = TEAM_PAL[ownerTeam >= 0 ? ownerTeam : 2];
    if (kind === "watchtower") {
      mb.addBox(0, 0, 0.22, 2.3, 2.3, 0.44, "#40516a");
      mb.addBox(0, 0, 0.62, 1.75, 1.75, 0.38, "#516684");
      mb.addBox(0, 0, 1.55, 1.10, 1.10, 1.55, "#607898");
      for (const [dx, dy] of [[-0.65, -0.65], [0.65, -0.65], [0.65, 0.65], [-0.65, 0.65]]) {
        mb.addBox(dx, dy, 1.45, 0.26, 0.26, 1.45, pal.dark);
      }
      mb.addBox(0, 0, 2.42, 1.42, 1.42, 0.22, pal.main, 0, 0, 0.25);
      mb.addOcta(0, 0, 3.25 + Math.sin(t * 3) * 0.15, 0.48, 0.48, 0.74, pal.glow, t * 1.8, 0.85);
      for (let i = 0; i < 4; i++) {
        const a = t * 2.2 + i * Math.PI * 0.5;
        mb.addBox(Math.cos(a) * 0.85, Math.sin(a) * 0.85, 3.15, 0.18, 0.18, 0.18, pal.light, a, 0, 0.65);
      }
    } else if (kind === "temptower") {
      mb.addBox(0, 0, 0.15, 1.3, 1.3, 0.30, "#293950");
      mb.addBox(0, 0, 1.35, 0.26, 0.26, 2.15, "#8da6c6");
      mb.addBox(0, 0, 0.85, 0.72, 0.72, 0.22, pal.main, t * 0.8, 0, 0.3);
      mb.addBox(0, 0, 2.48, 1.15, 0.14, 0.24, pal.light, t * 2.4, 0, 0.4);
      mb.addOcta(0, 0, 2.90, 0.26, 0.26, 0.34, pal.glow, -t * 3.0, 0.9);
    } else {
      mb.addBox(-1.1, 0, 0.1, 1.8, 2.6, 0.25, "#2d405c");
      mb.addBox(-1.2, -0.2, 0.85, 1.25, 1.35, 1.35, "#4d5f78");
      mb.addBox(-1.2, -0.2, 1.58, 1.10, 1.20, 0.22, "#6c82a1");
      mb.addBox(1.1, 0, -0.45, 1.8, 2.6, 0.6, "#0c1428", 0, 0, 0.2);
      mb.addBox(1.1, 0, -0.10, 1.6, 2.3, 0.08, "#284888", 0, 0, 0.55, 0.65);
      mb.addBox(0.15, 0, 0.24, 0.12, 2.6, 0.06, "#ff6858", 0, 0, 0.7);
    }
    return mb.faces;
  }

  // Render face list onto 2D Canvas with fast backface culling & perspective camera
  function renderTurntable(ctx, w, h, faces, yaw, pitch, camDist, t, opts = {}) {
    ctx.clearRect(0, 0, w, h);
    const compact = !!opts.compact;
    const grad = ctx.createRadialGradient(w * 0.5, h * 0.45, 12, w * 0.5, h * 0.5, Math.max(w, h) * 0.68);
    grad.addColorStop(0, opts.bg0 || "#1a2d4c");
    grad.addColorStop(1, opts.bg1 || "#09111f");
    ctx.fillStyle = grad;
    ctx.fillRect(0, 0, w, h);

    const cy = Math.cos(yaw), sy = Math.sin(yaw);
    const cp = Math.cos(pitch), sp = Math.sin(pitch);
    const fov = Math.min(w, h) * (compact ? 1.05 : 0.94);
    const targetZ = opts.targetZ !== undefined ? opts.targetZ : 1.08;
    // Exact unit vector pointing from scene origin TOWARD camera in world space!
    const toCam = [-sy * cp, -cy * cp, sp];

    const proj = (p) => {
      const x = p[0], y = p[1], z = p[2] - targetZ;
      const rx = x * cy - y * sy;
      const ry = x * sy + y * cy;
      const y2 = ry * cp - z * sp;
      const z2 = ry * sp + z * cp;
      const depth = camDist + y2;
      const sc = fov / Math.max(1.2, depth);
      return [w * 0.5 + rx * sc, h * (compact ? 0.56 : 0.55) - z2 * sc, depth];
    };

    if (!compact) {
      ctx.save();
      ctx.beginPath();
      for (let i = 0; i < 24; i++) {
        const a = (i / 24) * Math.PI * 2;
        const [px, py] = proj([Math.cos(a) * 1.85, Math.sin(a) * 1.85, 0]);
        if (i === 0) ctx.moveTo(px, py); else ctx.lineTo(px, py);
      }
      ctx.closePath();
      ctx.fillStyle = "rgba(42, 136, 224, 0.13)";
      ctx.fill();
      ctx.strokeStyle = "rgba(110, 210, 255, 0.55)";
      ctx.lineWidth = 2;
      ctx.stroke();

      ctx.beginPath();
      for (let i = 0; i < 16; i++) {
        const a = (i / 16) * Math.PI * 2;
        const [px, py] = proj([Math.cos(a) * 0.78, Math.sin(a) * 0.78, 0.02]);
        if (i === 0) ctx.moveTo(px, py); else ctx.lineTo(px, py);
      }
      ctx.closePath();
      ctx.fillStyle = "rgba(3, 8, 18, 0.52)";
      ctx.fill();
      ctx.restore();
    }

    const drawList = [];
    for (let i = 0; i < faces.length; i++) {
      const f = faces[i];
      let n = f.normal;
      if (f.cull && n) {
        const visDot = n[0] * toCam[0] + n[1] * toCam[1] + n[2] * toCam[2];
        if (visDot < -0.06) continue; // Fast 3D backface cull!
      }
      const p2 = f.pts.map(proj);
      let dSum = 0;
      for (let k = 0; k < p2.length; k++) dSum += p2[k][2];
      if (!n) {
        const a = f.pts[0], b = f.pts[1], c = f.pts[2];
        const u = [b[0] - a[0], b[1] - a[1], b[2] - a[2]];
        const v = [c[0] - a[0], c[1] - a[1], c[2] - a[2]];
        n = norm3([u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0]]);
      }
      const ndl = f.isVoxel ? (0.35 + 0.65 * Math.max(0, n[0] * LIGHT[0] + n[1] * LIGHT[1] + n[2] * LIGHT[2] * 0.9 + 0.25)) : Math.abs(n[0] * LIGHT[0] + n[1] * LIGHT[1] + n[2] * LIGHT[2]);
      const lit = Math.min(1.18, (f.isVoxel ? 0.56 : 0.42) + ndl * 0.52 + f.emissive * 0.55);
      drawList.push({ p2, depth: dSum / p2.length, fill: shadeHex(f.color, lit), alpha: f.alpha, emissive: f.emissive, isVoxel: f.isVoxel });
    }
    drawList.sort((a, b) => b.depth - a.depth);

    for (let i = 0; i < drawList.length; i++) {
      const item = drawList[i];
      ctx.globalAlpha = item.alpha;
      ctx.beginPath();
      const pts = item.p2;
      ctx.moveTo(pts[0][0], pts[0][1]);
      for (let k = 1; k < pts.length; k++) ctx.lineTo(pts[k][0], pts[k][1]);
      ctx.closePath();
      ctx.fillStyle = item.fill;
      ctx.fill();
      if (!item.isVoxel) {
        ctx.strokeStyle = item.emissive > 0.5 ? "rgba(255,255,255,0.35)" : "rgba(6,12,24,0.32)";
        ctx.lineWidth = 1.0;
        ctx.stroke();
      } else {
        // Ultra-subtle same-color seam fill prevents hairline gaps between adjacent voxel quads!
        ctx.strokeStyle = item.fill;
        ctx.lineWidth = 0.6;
        ctx.stroke();
      }
    }
    ctx.globalAlpha = 1.0;
  }

  global.ElemModels3D = {
    TEAM_PAL,
    CLASS_META,
    CHAR_CATALOG,
    CHAR_MAP,
    matchCharByName,
    buildCharacterMesh,
    buildPropMesh,
    renderTurntable,
  };
})(window);
