/**
 * Hardware-Accelerated WebGL2 3D Art & Animation Engine for 《元素战争·锋刃》
 * Renders:
 *   - All 19 real articulated 3D voxel AI contestants (window.VOX_MODELS) right on the 50v50 battlefield!
 *   - Detailed 3D Class Gear kits (MELEE/SCOUT/FIRE/ICE/WATER)
 *   - Sculpted Floating-Island Canyon Arena Diorama (tiered basalt walls, glowing abyssal chasms,
 *     ancient rune paths, spawn citadels, perimeter trees, lanterns & floating rock spires)
 *   - Multi-part animated 3D Buildings (Octagonal High-Ground Watchtower with dual orbiting rune rings,
 *     High-Tech Scout Relay Tower with spinning radar dish)
 *   - Expressive combat animations (wind-up slash, dash lunge + afterimages, directional shield push,
 *     bow charge, overhead ice lob, water cannon recoil, build channel, frozen crystal encasement)
 */
(function (global) {
  const TEAM_RGB = [
    { main: [0.18, 0.66, 1.00], dark: [0.08, 0.30, 0.58], light: [0.58, 0.86, 1.00], glow: [0.30, 0.90, 1.00] }, // 0: Blue
    { main: [1.00, 0.36, 0.42], dark: [0.58, 0.12, 0.18], light: [1.00, 0.68, 0.72], glow: [1.00, 0.56, 0.46] }, // 1: Red
    { main: [0.74, 0.80, 0.90], dark: [0.34, 0.42, 0.54], light: [0.92, 0.96, 1.00], glow: [1.00, 0.84, 0.42] }, // 2: Neutral
  ];

  const NORMALS = [
    [1, 0, 0], [-1, 0, 0], [0, 1, 0], [0, -1, 0], [0, 0, 1], [0, 0, -1]
  ];

  function hexRgb(hex) {
    const v = parseInt(hex.slice(1), 16);
    return [((v >> 16) & 255) / 255, ((v >> 8) & 255) / 255, (v & 255) / 255];
  }

  // Column-major 4x4 Matrix Math
  const M4 = {
    ident() { return new Float32Array([1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1]); },
    mul(a, b) {
      const o = new Float32Array(16);
      for (let c = 0; c < 4; c++) {
        const b0 = b[c*4], b1 = b[c*4+1], b2 = b[c*4+2], b3 = b[c*4+3];
        o[c*4]   = a[0]*b0 + a[4]*b1 + a[8]*b2  + a[12]*b3;
        o[c*4+1] = a[1]*b0 + a[5]*b1 + a[9]*b2  + a[13]*b3;
        o[c*4+2] = a[2]*b0 + a[6]*b1 + a[10]*b2 + a[14]*b3;
        o[c*4+3] = a[3]*b0 + a[7]*b1 + a[11]*b2 + a[15]*b3;
      }
      return o;
    },
    persp(fov, asp, n, f) {
      const t = 1 / Math.tan(fov * 0.5), nf = 1 / (n - f);
      return new Float32Array([t/asp,0,0,0, 0,t,0,0, 0,0,(f+n)*nf,-1, 0,0,2*f*n*nf,0]);
    },
    lookAt(eye, tgt, up) {
      let zx = eye[0]-tgt[0], zy = eye[1]-tgt[1], zz = eye[2]-tgt[2];
      let zl = Math.hypot(zx, zy, zz) || 1; zx/=zl; zy/=zl; zz/=zl;
      let xx = up[1]*zz - up[2]*zy, xy = up[2]*zx - up[0]*zz, xz = up[0]*zy - up[1]*zx;
      let xl = Math.hypot(xx, xy, xz) || 1; xx/=xl; xy/=xl; xz/=xl;
      let yx = zy*xz - zz*xy, yy = zz*xx - zx*xz, yz = zx*xy - zy*xx;
      return new Float32Array([
        xx, yx, zx, 0,
        xy, yy, zy, 0,
        xz, yz, zz, 0,
        -(xx*eye[0]+xy*eye[1]+xz*eye[2]),
        -(yx*eye[0]+yy*eye[1]+yz*eye[2]),
        -(zx*eye[0]+zy*eye[1]+zz*eye[2]),
        1
      ]);
    },
    translate(m, x, y, z) {
      const t = M4.ident(); t[12]=x; t[13]=y; t[14]=z; return M4.mul(m, t);
    },
    scale(m, x, y, z) {
      const s = M4.ident(); s[0]=x; s[5]=y; s[10]=z; return M4.mul(m, s);
    },
    rotX(m, a) {
      const c = Math.cos(a), s = Math.sin(a), r = M4.ident();
      r[5]=c; r[6]=s; r[9]=-s; r[10]=c; return M4.mul(m, r);
    },
    rotY(m, a) {
      const c = Math.cos(a), s = Math.sin(a), r = M4.ident();
      r[0]=c; r[2]=-s; r[8]=s; r[10]=c; return M4.mul(m, r);
    },
    rotZ(m, a) {
      const c = Math.cos(a), s = Math.sin(a), r = M4.ident();
      r[0]=c; r[1]=s; r[4]=-s; r[5]=c; return M4.mul(m, r);
    },
    project(vp, x, y, z, w, h) {
      const cx = vp[0]*x + vp[4]*y + vp[8]*z + vp[12];
      const cy = vp[1]*x + vp[5]*y + vp[9]*z + vp[13];
      const cw = vp[3]*x + vp[7]*y + vp[11]*z + vp[15];
      if (cw <= 0.1) return null;
      return [(cx / cw * 0.5 + 0.5) * w, (0.5 - cy / cw * 0.5) * h, cw];
    }
  };

  // Geometry Builder (Y-up standard WebGL space! In Arena: world X = map x, world Z = map y, world Y = elevation!)
  class GeoBuilder {
    constructor() { this.p = []; this.n = []; this.c = []; }

    quad(p0, p1, p2, p3, n, rgb) {
      this.p.push(...p0, ...p1, ...p2, ...p0, ...p2, ...p3);
      for (let i = 0; i < 6; i++) {
        this.n.push(n[0], n[1], n[2]);
        this.c.push(rgb[0], rgb[1], rgb[2]);
      }
    }

    tri(p0, p1, p2, rgb) {
      const ux = p1[0]-p0[0], uy = p1[1]-p0[1], uz = p1[2]-p0[2];
      const vx = p2[0]-p0[0], vy = p2[1]-p0[1], vz = p2[2]-p0[2];
      let nx = uy*vz - uz*vy, ny = uz*vx - ux*vz, nz = ux*vy - uy*vx;
      const l = Math.hypot(nx, ny, nz) || 1;
      nx/=l; ny/=l; nz/=l;
      this.p.push(...p0, ...p1, ...p2);
      for (let i = 0; i < 3; i++) {
        this.n.push(nx, ny, nz);
        this.c.push(rgb[0], rgb[1], rgb[2]);
      }
    }

    // Tapered box along Y (x0..x1, y0..y1, z0..z1)
    taperBox(x0, x1, y0, y1, z0, z1, topShrink, rgbTop, rgbSide, includeBottom = false) {
      const cx = (x0+x1)*0.5, cz = (z0+z1)*0.5;
      const tx0 = cx + (x0-cx)*topShrink, tx1 = cx + (x1-cx)*topShrink;
      const tz0 = cz + (z0-cz)*topShrink, tz1 = cz + (z1-cz)*topShrink;
      this.quad([tx0,y1,tz1],[tx1,y1,tz1],[tx1,y1,tz0],[tx0,y1,tz0],[0,1,0],rgbTop);
      if (includeBottom) {
        this.quad([x0,y0,z0],[x1,y0,z0],[x1,y0,z1],[x0,y0,z1],[0,-1,0],rgbSide);
      }
      const ny = topShrink < 1 ? 0.25 : 0, nl = Math.hypot(ny, 1);
      this.quad([x0,y0,z1],[x1,y0,z1],[tx1,y1,tz1],[tx0,y1,tz1],[0,ny/nl,1/nl],rgbSide);
      this.quad([x1,y0,z0],[x0,y0,z0],[tx0,y1,tz0],[tx1,y1,tz0],[0,ny/nl,-1/nl],rgbSide);
      this.quad([x1,y0,z1],[x1,y0,z0],[tx1,y1,tz0],[tx1,y1,tz1],[1/nl,ny/nl,0],rgbSide);
      this.quad([x0,y0,z0],[x0,y0,z1],[tx0,y1,tz1],[tx0,y1,tz0],[-1/nl,ny/nl,0],rgbSide);
    }

    // Centered box
    box(cx, cy, cz, sx, sy, sz, rgbTop, rgbSide = null) {
      const s = rgbSide || rgbTop;
      this.taperBox(cx-sx*0.5, cx+sx*0.5, cy-sy*0.5, cy+sy*0.5, cz-sz*0.5, cz+sz*0.5, 1.0, rgbTop, s, true);
    }

    // Regular prism / octagonal column along Y
    prism(cx, y0, y1, cz, rBot, rTop, segs, rgbTop, rgbSide) {
      for (let i = 0; i < segs; i++) {
        const a0 = (i / segs) * Math.PI * 2, a1 = ((i + 1) / segs) * Math.PI * 2;
        const c0 = Math.cos(a0), s0 = Math.sin(a0), c1 = Math.cos(a1), s1 = Math.sin(a1);
        const b0 = [cx + c0*rBot, y0, cz + s0*rBot];
        const b1 = [cx + c1*rBot, y0, cz + s1*rBot];
        const t0 = [cx + c0*rTop, y1, cz + s0*rTop];
        const t1 = [cx + c1*rTop, y1, cz + s1*rTop];
        const am = (a0 + a1) * 0.5;
        this.quad(b0, b1, t1, t0, [Math.cos(am), 0.12, Math.sin(am)], rgbSide);
        this.tri([cx, y1, cz], t1, t0, rgbTop);
      }
    }

    // Octahedron crystal centered at (cx, cy, cz)
    octa(cx, cy, cz, rx, ry, rz, rgb) {
      const top = [cx, cy + ry, cz], bot = [cx, cy - ry, cz];
      const ring = [[cx+rx, cy, cz], [cx, cy, cz+rz], [cx-rx, cy, cz], [cx, cy, cz-rz]];
      for (let i = 0; i < 4; i++) {
        const a = ring[i], b = ring[(i + 1) % 4];
        this.tri(top, b, a, rgb);
        this.tri(bot, a, b, [rgb[0]*0.8, rgb[1]*0.8, rgb[2]*0.8]);
      }
    }

    // Ring / halo torus-like band in XZ plane
    ring(cx, cy, cz, rIn, rOut, h, segs, rgb) {
      const y0 = cy - h*0.5, y1 = cy + h*0.5;
      for (let i = 0; i < segs; i++) {
        const a0 = (i / segs) * Math.PI * 2, a1 = ((i + 1) / segs) * Math.PI * 2;
        const c0 = Math.cos(a0), s0 = Math.sin(a0), c1 = Math.cos(a1), s1 = Math.sin(a1);
        const am = (a0+a1)*0.5;
        const i0t=[cx+c0*rIn,y1,cz+s0*rIn], i1t=[cx+c1*rIn,y1,cz+s1*rIn];
        const o0t=[cx+c0*rOut,y1,cz+s0*rOut], o1t=[cx+c1*rOut,y1,cz+s1*rOut];
        const o0b=[cx+c0*rOut,y0,cz+s0*rOut], o1b=[cx+c1*rOut,y0,cz+s1*rOut];
        this.quad(i0t, o0t, o1t, i1t, [0,1,0], rgb);
        this.quad(o0b, o1b, o1t, o0t, [Math.cos(am), 0, Math.sin(am)], [rgb[0]*0.85, rgb[1]*0.85, rgb[2]*0.85]);
      }
    }

    // Pyramid pointing +Y from base y0 to tip y1
    cone(cx, y0, y1, cz, rx, rz, rgb) {
      const tip = [cx, y1, cz];
      const b = [[cx+rx,y0,cz+rz],[cx-rx,y0,cz+rz],[cx-rx,y0,cz-rz],[cx+rx,y0,cz-rz]];
      for (let i = 0; i < 4; i++) this.tri(tip, b[(i+1)%4], b[i], rgb);
      this.quad(b[0], b[1], b[2], b[3], [0,-1,0], [rgb[0]*0.75, rgb[1]*0.75, rgb[2]*0.75]);
    }
  }

  // ============================================================================
  // Hardware WebGL2 Renderer Class (used for BOTH Replay Battlefield & Studio!)
  // ============================================================================
  class ElemGLRenderer {
    constructor(canvas) {
      this.canvas = canvas;
      const gl = canvas.getContext("webgl2", { antialias: true, alpha: false, preserveDrawingBuffer: true });
      this.gl = gl;
      this.charCache = {};
      this.arenaMesh = null;
      this.arenaKey = "";
      this.particles = [];
      let state=411;
      const rand=()=>((state=Math.imul(1664525,state)+1013904223>>>0)/4294967296);
      for (let i = 0; i < 64; i++) {
        this.particles.push({
          x: rand() * 124 - 2,
          y: 1.5 + rand() * 14,
          z: rand() * 84 - 2,
          spd: 0.4 + rand() * 0.7,
          phase: rand() * Math.PI * 2,
          sz: 0.14 + rand() * 0.16,
          kind: i % 3
        });
      }
      if (gl) {
        this._initShaders();
        this._initPrimitives();
      }
    }

    _initShaders() {
      const gl = this.gl;
      const vs = `#version 300 es
        layout(location=0) in vec3 aPos;
        layout(location=1) in vec3 aNorm;
        layout(location=2) in vec3 aCol;
        uniform mat4 uVP;
        uniform mat4 uModel;
        out vec3 vNorm;
        out vec3 vCol;
        out vec3 vWorld;
        out vec2 vLocal;
        void main() {
          vec4 w = uModel * vec4(aPos, 1.0);
          vWorld = w.xyz;
          vLocal = aPos.xz;
          vNorm = normalize(mat3(uModel) * aNorm);
          vCol = aCol;
          gl_Position = uVP * w;
        }`;
      const fs = `#version 300 es
        precision mediump float;
        in vec3 vNorm;
        in vec3 vCol;
        in vec3 vWorld;
        in vec2 vLocal;
        uniform vec3 uSunDir;
        uniform vec3 uSunCol;
        uniform vec3 uAmbCol;
        uniform vec3 uFogCol;
        uniform vec3 uCamPos;
        uniform vec2 uFogRange;
        uniform vec4 uTint;
        uniform float uEmissive;
        uniform float uAlpha;
        out vec4 fragColor;
        void main() {
          // Negative emission denotes an unlit, camera-facing falloff disc.
          if (uEmissive < 0.0) {
            float falloff = max(0.0, 1.0 - length(vLocal));
            fragColor = vec4(uTint.rgb, uAlpha*falloff*falloff);
            return;
          }
          vec3 N = normalize(vNorm);
          vec3 L = normalize(uSunDir);
          vec3 V = normalize(uCamPos - vWorld);
          float ndotl = max(dot(N, L), 0.0);
          float backFill = max(dot(N, -L), 0.0) * 0.22;
          float hemi = 0.5 + 0.5 * N.y;
          // Crisp rim highlight makes characters & towers pop against dark canyon!
          float rim = pow(1.0 - max(dot(N, V), 0.0), 3.0) * 0.24;
          vec3 base = mix(vCol, uTint.rgb, uTint.a);
          vec3 light = uAmbCol * (0.62 + 0.38 * hemi) + uSunCol * (ndotl * 0.72 + backFill);
          vec3 lit = base * (light + vec3(uEmissive)) + vec3(0.45, 0.72, 1.0) * rim * (0.4 + 0.6 * hemi);
          float d = length(vWorld - uCamPos);
          float fogF = clamp((d - uFogRange.x) / max(1.0, uFogRange.y), 0.0, 0.52);
          // Recessed faces catch reflected light from the rift below the arena.
          if (vWorld.y < -0.4) {
            float deep=smoothstep(.4,6.2,-vWorld.y);
            vec2 q=vWorld.xz;
            float waves=.5+.25*sin(q.x*.59+sin(q.y*.44))+.25*cos(q.y*.71+sin(q.x*.65));
            lit+=vec3(.018,.048,.145)*deep*(.38+waves);
            lit+=vec3(.012,.065,.094)*deep*max(0.,N.y)*waves;
          }
          vec3 col = mix(lit, uFogCol, fogF);
          fragColor = vec4(col, uAlpha);
        }`;

      const compile = (type, src) => {
        const s = gl.createShader(type);
        gl.shaderSource(s, src);
        gl.compileShader(s);
        return s;
      };
      const prog = gl.createProgram();
      gl.attachShader(prog, compile(gl.VERTEX_SHADER, vs));
      gl.attachShader(prog, compile(gl.FRAGMENT_SHADER, fs));
      gl.linkProgram(prog);
      this.prog = prog;
      this.u = {
        uVP: gl.getUniformLocation(prog, "uVP"),
        uModel: gl.getUniformLocation(prog, "uModel"),
        uSunDir: gl.getUniformLocation(prog, "uSunDir"),
        uSunCol: gl.getUniformLocation(prog, "uSunCol"),
        uAmbCol: gl.getUniformLocation(prog, "uAmbCol"),
        uFogCol: gl.getUniformLocation(prog, "uFogCol"),
        uCamPos: gl.getUniformLocation(prog, "uCamPos"),
        uFogRange: gl.getUniformLocation(prog, "uFogRange"),
        uTint: gl.getUniformLocation(prog, "uTint"),
        uEmissive: gl.getUniformLocation(prog, "uEmissive"),
        uAlpha: gl.getUniformLocation(prog, "uAlpha"),
      };
    }

    createMesh(pos, norm, col) {
      const gl = this.gl;
      const vao = gl.createVertexArray();
      gl.bindVertexArray(vao);
      const bind = (loc, arr) => {
        const buf = gl.createBuffer();
        gl.bindBuffer(gl.ARRAY_BUFFER, buf);
        gl.bufferData(gl.ARRAY_BUFFER, new Float32Array(arr), gl.STATIC_DRAW);
        gl.enableVertexAttribArray(loc);
        gl.vertexAttribPointer(loc, 3, gl.FLOAT, false, 0, 0);
        return buf;
      };
      const b0 = bind(0, pos), b1 = bind(1, norm), b2 = bind(2, col);
      gl.bindVertexArray(null);
      return { vao, count: pos.length / 3, bufs: [b0, b1, b2] };
    }

    deleteMesh(m) {
      if (!m || !this.gl) return;
      m.bufs.forEach(b => this.gl.deleteBuffer(b));
      this.gl.deleteVertexArray(m.vao);
    }

    _initPrimitives() {
      // 1. Unit primitives (box, octa crystal, disc, flat ring, arc slash, shockwave cone)
      const gbBox = new GeoBuilder(); gbBox.box(0, 0, 0, 1, 1, 1, [1,1,1], [1,1,1]);
      this.mBox = this.createMesh(gbBox.p, gbBox.n, gbBox.c);

      const gbOcta = new GeoBuilder(); gbOcta.octa(0, 0, 0, 0.5, 0.72, 0.5, [1,1,1]);
      this.mCrystal = this.createMesh(gbOcta.p, gbOcta.n, gbOcta.c);

      const gbCone = new GeoBuilder(); gbCone.cone(0, 0, 1, 0, 0.45, 0.45, [1,1,1]);
      this.mCone = this.createMesh(gbCone.p, gbCone.n, gbCone.c);

      const gbRing = new GeoBuilder(); gbRing.ring(0, 0, 0, 0.936, 1.0, 0.032, 28, [1,1,1]);
      this.mRing = this.createMesh(gbRing.p, gbRing.n, gbRing.c);

      const gbDisc = new GeoBuilder();
      for (let i = 0; i < 24; i++) {
        const a0 = (i/24)*Math.PI*2, a1 = ((i+1)/24)*Math.PI*2;
        gbDisc.tri([0,0,0],[Math.cos(a1),0,Math.sin(a1)],[Math.cos(a0),0,Math.sin(a0)],[1,1,1]);
      }
      this.mDisc = this.createMesh(gbDisc.p, gbDisc.n, gbDisc.c);

      // 3D Fan / Sector Cone in XZ plane (for PUSH shockwave & WATER spray!)
      const buildFan = (halfRad, segs) => {
        const g = new GeoBuilder();
        for (let i = 0; i < segs; i++) {
          const a0 = -halfRad + (i/segs)*halfRad*2;
          const a1 = -halfRad + ((i+1)/segs)*halfRad*2;
          g.tri([0,0,0],[Math.sin(a0),0,Math.cos(a0)],[Math.sin(a1),0,Math.cos(a1)],[1,1,1]);
          // Raised edge rim
          g.quad([Math.sin(a0),0,Math.cos(a0)],[Math.sin(a1),0,Math.cos(a1)],
                 [Math.sin(a1),0.28,Math.cos(a1)],[Math.sin(a0),0.28,Math.cos(a0)],
                 [Math.sin((a0+a1)*0.5), 0.2, Math.cos((a0+a1)*0.5)], [1,1,1]);
        }
        return this.createMesh(g.p, g.n, g.c);
      };
      this.mPushFan = buildFan(75*Math.PI/180, 12);
      this.mWaterFan = buildFan(32*Math.PI/180, 10);

      // 3D Curved Slash Arc (Melee sword/halberd cleave VFX!)
      const gbSlash = new GeoBuilder();
      for (let i = 0; i < 10; i++) {
        const a0 = -1.1 + (i/10)*2.2, a1 = -1.1 + ((i+1)/10)*2.2;
        const r0 = 0.55, r1 = 1.05;
        gbSlash.quad(
          [Math.sin(a0)*r0, 0, Math.cos(a0)*r0], [Math.sin(a0)*r1, 0.08, Math.cos(a0)*r1],
          [Math.sin(a1)*r1, 0.08, Math.cos(a1)*r1], [Math.sin(a1)*r0, 0, Math.cos(a1)*r0],
          [0, 1, 0], [1, 0.92, 0.45]
        );
      }
      this.mSlash = this.createMesh(gbSlash.p, gbSlash.n, gbSlash.c);

      // 2. Build Upgraded High-Detail 3D Architectural Building Meshes!
      // === B. Scout Deployable Relay Tower (high-tech tripod + glowing core + spinning radar head!) ===
      const gbTT = new GeoBuilder();
      const tMetal = hexRgb("#334766"), tSteel = hexRgb("#8ba6c9"), tMint = hexRgb("#5cf2c8");
      gbTT.prism(0, 0, 0.24, 0, 1.15, 0.85, 6, tSteel, tMetal);
      // 3 armored tripod stabilizer struts
      for (let i = 0; i < 3; i++) {
        const a = (i / 3) * Math.PI * 2;
        const x1 = Math.cos(a)*0.85, z1 = Math.sin(a)*0.85;
        gbTT.box(x1, 0.22, z1, 0.30, 0.44, 0.30, tSteel, tMetal);
        gbTT.box(x1*0.55, 0.65, z1*0.55, 0.20, 0.75, 0.20, tMetal, tMetal);
      }
      // Central mast + energy condenser rings
      gbTT.prism(0, 0.24, 2.35, 0, 0.24, 0.16, 6, tSteel, tMetal);
      gbTT.ring(0, 0.95, 0, 0.25, 0.50, 0.14, 6, tMint);
      gbTT.ring(0, 1.55, 0, 0.22, 0.42, 0.12, 6, tMint);
      this.mTempTowerBase = this.createMesh(gbTT.p, gbTT.n, gbTT.c);

      // Spinning radar dish head for Scout Relay Tower
      const gbRadar = new GeoBuilder();
      gbRadar.box(0, 0, 0, 1.45, 0.14, 0.22, tSteel, tMetal);
      gbRadar.box(-0.72, 0.08, 0, 0.14, 0.56, 0.44, tMint, tSteel);
      gbRadar.box( 0.72, 0.08, 0, 0.14, 0.56, 0.44, tMint, tSteel);
      gbRadar.octa(0, 0.46, 0, 0.24, 0.36, 0.24, [1,1,1]);
      this.mTempTowerHead = this.createMesh(gbRadar.p, gbRadar.n, gbRadar.c);

      // 3. Build Detailed 3D Class Weapon & Gear Meshes (in VOX character local space: +Z is front, +Y is up!)
      this._initClassGearMeshes();
    }

    _initClassGearMeshes() {
      const steel = hexRgb("#c8daf0"), darkM = hexRgb("#2a3a54"), gold = hexRgb("#ffd24d");
      const cyan = hexRgb("#49e2ff"), mint = hexRgb("#5cf2c8"), flame = hexRgb("#ff7834");
      const ember = hexRgb("#ffe36e"), ice = hexRgb("#8af0ff"), aqua = hexRgb("#38b6ff");

      // MELEE: Back Twin Dash Thruster Pack
      const gbThr = new GeoBuilder();
      gbThr.taperBox(-0.22, -0.06, 0.10, 0.38, -0.26, -0.10, 0.85, steel, darkM, true);
      gbThr.taperBox( 0.06,  0.22, 0.10, 0.38, -0.26, -0.10, 0.85, steel, darkM, true);
      gbThr.box(0, 0.26, -0.14, 0.26, 0.14, 0.10, gold, gold);
      // Thruster wing fins
      gbThr.box(-0.28, 0.28, -0.20, 0.16, 0.06, 0.22, cyan, cyan);
      gbThr.box( 0.28, 0.28, -0.20, 0.16, 0.06, 0.22, cyan, cyan);
      this.mGearMeleePack = this.createMesh(gbThr.p, gbThr.n, gbThr.c);

      // MELEE: Plasma Halberd (pivoted at right hand!)
      const gbHal = new GeoBuilder();
      gbHal.box(0, 0.22, 0, 0.045, 0.96, 0.045, steel, darkM);
      gbHal.cone(0, 0.68, 1.04, 0, 0.06, 0.12, gold);
      gbHal.box(0, 0.66, 0.10, 0.04, 0.22, 0.14, cyan, cyan);
      this.mGearHalberd = this.createMesh(gbHal.p, gbHal.n, gbHal.c);

      // MELEE: Left-arm Force Buckler Shield
      const gbSh = new GeoBuilder();
      gbSh.box(0, 0, 0, 0.26, 0.34, 0.06, steel, darkM);
      gbSh.octa(0, 0, 0.05, 0.09, 0.12, 0.05, gold);
      this.mGearShield = this.createMesh(gbSh.p, gbSh.n, gbSh.c);

      // SCOUT: Radio Backpack + Tall Folding Antenna
      const gbSc = new GeoBuilder();
      gbSc.box(0, 0.24, -0.17, 0.24, 0.28, 0.14, darkM, darkM);
      gbSc.box(-0.08, 0.62, -0.20, 0.035, 0.62, 0.035, steel, steel);
      gbSc.octa(-0.08, 0.96, -0.20, 0.08, 0.11, 0.08, mint);
      this.mGearScoutPack = this.createMesh(gbSc.p, gbSc.n, gbSc.c);

      // SCOUT: Light Crossbow
      const gbXb = new GeoBuilder();
      gbXb.box(0, 0, 0.16, 0.06, 0.06, 0.34, darkM, darkM);
      gbXb.box(0, 0, 0.28, 0.34, 0.04, 0.05, mint, mint);
      this.mGearCrossbow = this.createMesh(gbXb.p, gbXb.n, gbXb.c);

      // FIRE: Elemental Flame Bow + Blazing Arrow
      const gbBow = new GeoBuilder();
      gbBow.box(0, 0.05, 0.18, 0.05, 0.66, 0.06, hexRgb("#5a2428"), darkM);
      gbBow.box(0, 0.36, 0.10, 0.04, 0.10, 0.16, flame, flame);
      gbBow.box(0, -0.26, 0.10, 0.04, 0.10, 0.16, flame, flame);
      gbBow.octa(0, 0.06, 0.28, 0.09, 0.09, 0.11, ember);
      this.mGearFireBow = this.createMesh(gbBow.p, gbBow.n, gbBow.c);

      // ICE: Crystalline Shoulder Spikes
      const gbIce = new GeoBuilder();
      gbIce.cone(-0.24, 0.30, 0.56, -0.02, 0.08, 0.08, ice);
      gbIce.cone( 0.24, 0.30, 0.56, -0.02, 0.08, 0.08, ice);
      this.mGearIcePack = this.createMesh(gbIce.p, gbIce.n, gbIce.c);

      // WATER: Twin Pressurized Hydro Tanks + Front Spray Nozzle
      const gbWat = new GeoBuilder();
      gbWat.prism(-0.10, 0.10, 0.44, -0.18, 0.075, 0.075, 6, steel, aqua);
      gbWat.prism( 0.10, 0.10, 0.44, -0.18, 0.075, 0.075, 6, steel, aqua);
      gbWat.box(0, 0.26, -0.15, 0.22, 0.08, 0.06, steel, darkM);
      this.mGearWaterPack = this.createMesh(gbWat.p, gbWat.n, gbWat.c);

      const gbNoz = new GeoBuilder();
      gbNoz.box(0, 0, 0.20, 0.10, 0.11, 0.38, darkM, darkM);
      gbNoz.box(0, 0, 0.40, 0.16, 0.14, 0.08, cyan, aqua);
      this.mGearWaterNozzle = this.createMesh(gbNoz.p, gbNoz.n, gbNoz.c);

      // WATER Deployable Hydro Sprayer Device (arming tripod + pressurized aqua tank + directional emitter!)
      const gbSp = new GeoBuilder();
      gbSp.prism(0, 0.0, 0.22, 0, 0.55, 0.42, 6, steel, darkM);
      gbSp.prism(0, 0.22, 0.85, 0, 0.30, 0.26, 6, cyan, aqua);
      gbSp.ring(0, 0.55, 0, 0.32, 0.46, 0.10, 8, steel);
      gbSp.box(0, 0.62, 0.34, 0.22, 0.20, 0.44, darkM, darkM);
      gbSp.box(0, 0.62, 0.58, 0.30, 0.24, 0.10, cyan, aqua);
      gbSp.octa(0, 1.08, 0, 0.16, 0.22, 0.16, cyan);
      this.mSprayerDevice = this.createMesh(gbSp.p, gbSp.n, gbSp.c);

      // STUDIO TERRAIN DIORAMA MODULE (high-detail miniature rock cliff + rune bridge + crystal tree)
      const gbTer = new GeoBuilder();
      gbTer.taperBox(-2.2, 0.2, -0.6, 0.0, -1.6, 1.6, 1.0, hexRgb("#2c4160"), hexRgb("#1a273d"), true);
      gbTer.taperBox(-2.0, -0.4, 0.0, 0.35, -1.3, 1.2, 0.94, hexRgb("#4f6686"), hexRgb("#33445e"));
      gbTer.taperBox(-1.9, -0.5, 0.35, 1.35, -1.2, 1.1, 0.88, hexRgb("#6a84a6"), hexRgb("#445875"));
      gbTer.taperBox(-1.7, -0.7, 1.35, 1.75, -1.0, 0.9, 0.72, hexRgb("#58b88c"), hexRgb("#4d6584"));
      gbTer.octa(-0.9, 1.95, 0.2, 0.22, 0.36, 0.22, cyan);
      // Cliff edge glowing warning trim
      gbTer.box(0.16,0.03,0,.082,.06,3.1,hexRgb("#fb9142"));
      for(let j=-3;j<=3;j++)gbTer.box(.03,.032,j*.44,.055,.039,.28,hexRgb("#aa6033"));
      gbTer.box(.17,-.72,0,.045,.43,3.2,hexRgb("#112039"));
      // Abyssal chasm lower ledge
      gbTer.taperBox(0.2, 2.2, -1.4, -0.9, -1.6, 1.6, 1.0, hexRgb("#102248"), hexRgb("#071024"), true);
      for(let i=0;i<7;i++)gbTer.octa(.61+i%3*.42,-.64,i*.42-1.28,.16,.23+i%3*.17,.16,hexRgb("#375289"));
      this.mStudioTerrain = this.createMesh(gbTer.p, gbTer.n, gbTer.c);
    }

    // Upload an articulated VOX_MODELS character to GPU once and cache!
    getCharGpu(charName) {
      if (this.charCache[charName]) return this.charCache[charName];
      const vox = global.VOX_MODELS && (global.VOX_MODELS[charName] || global.VOX_MODELS.Helium || global.VOX_MODELS.DeepSeek);
      if (!vox || !this.gl) return null;
      const parts = {};
      for (const [pname, pdata] of Object.entries(vox.parts)) {
        const gb = new GeoBuilder();
        const pal = pdata.pal.map(hexRgb);
        for (const q of pdata.q) {
          gb.quad(
            [q[0], q[1], q[2]], [q[3], q[4], q[5]], [q[6], q[7], q[8]], [q[9], q[10], q[11]],
            NORMALS[q[12]], pal[q[13]]
          );
        }
        parts[pname] = { piv: pdata.piv, mesh: this.createMesh(gb.p, gb.n, gb.c) };
      }
      this.charCache[charName] = { scale: vox.scale || 1.0, parts };
      return this.charCache[charName];
    }

    // ============================================================================
    // Sculpted 3D Floating Sky-Island Canyon Arena Diorama!
    // ============================================================================
    buildArenaMesh(grid, mapId, seed, spawns=[]) {
      const key = `${mapId}:${seed}:${grid.length}x${grid[0].length}`+grid.join("")+spawns.join(",");
      if (this.arenaMesh && this.arenaKey === key) return this.arenaMesh;
      this.deleteMesh(this.arenaMesh);

      const H = grid.length, W = grid[0].length;
      const gb = new GeoBuilder();
      const hash = (x, y) => ((((x * 73856093) ^ (y * 19349663) ^ (seed * 83492791)) >>> 0) % 1000) / 1000;

      // Per-map scenic color palette (sunlit twilight citadel / amber fortress / crystal abyss!)
      const palettes = [
        { // 01_rift_ridge: Sunlit Alpine Stone & Emerald Ruins
          gA: "#273d59", gB: "#2d4664", gAcc: "#355570", lane: "#3b5678",
          rim: "#587499", cliffSkirt: "#1a2840", cliffDeep: "#0e172a", abyss: "#030610", abyssGlow: "#0b1a36",
          wBase: "#2e3f58", wMid: "#4b6282", wTop: "#6d88ab", moss: "#4ca88a", crystal: "#5ce4ff",
          treeA: "#2d6f6a", treeB: "#439982", treeAcc: "#7be8c6", trunk: "#4f3a30"
        },
        { // 02_twin_canyon: Warm Sandstone & Obsidian Canyon Fortress
          gA: "#333952", gB: "#3a405c", gAcc: "#4a4b68", lane: "#555068",
          rim: "#756d82", cliffSkirt: "#232538", cliffDeep: "#141524", abyss: "#040510", abyssGlow: "#141232",
          wBase: "#3c394f", wMid: "#615973", wTop: "#897e99", moss: "#c99259", crystal: "#ffb454",
          treeA: "#704d40", treeB: "#a86b4a", treeAcc: "#f0b465", trunk: "#47332c"
        },
        { // 03_crossroads_abyss: Glacial Starlight Citadel
          gA: "#223656", gB: "#284066", gAcc: "#31517a", lane: "#3a608f",
          rim: "#6086b5", cliffSkirt: "#172540", cliffDeep: "#0b1428", abyss: "#020510", abyssGlow: "#0a1c3d",
          wBase: "#283c5e", wMid: "#44628c", wTop: "#7aa0cf", moss: "#66d2e8", crystal: "#88ecff",
          treeA: "#285880", treeB: "#4186b5", treeAcc: "#96e6ff", trunk: "#38465c"
        }
      ];
      const P = palettes[mapId % 3];
      const cGA = hexRgb(P.gA), cGB = hexRgb(P.gB), cGAcc = hexRgb(P.gAcc), cLane = hexRgb(P.lane);
      const cRim = hexRgb(P.rim), cSkirt = hexRgb(P.cliffSkirt), cDeep = hexRgb(P.cliffDeep);
      const cAbyss = hexRgb(P.abyss), cAbyssG = hexRgb(P.abyssGlow);
      const cWB = hexRgb(P.wBase), cWM = hexRgb(P.wMid), cWT = hexRgb(P.wTop), cMoss = hexRgb(P.moss), cCrys = hexRgb(P.crystal);
      const cTA = hexRgb(P.treeA), cTB = hexRgb(P.treeB), cTAcc = hexRgb(P.treeAcc), cTrunk = hexRgb(P.trunk);

      // 1. Massive Floating Island Foundation & Stepped Cliff Skirt under the 120x80 battlefield!
      gb.taperBox(-6,W+6,-10,-6.3,-6,H+6,.98,cAbyss,cDeep);
      for(const z of [-8,H-1]) gb.taperBox(-8,W+8,-6.3,-.14,z,z+9,1,cSkirt,cDeep);
      for(const x of [-8,W-1]) gb.taperBox(x,x+9,-6.3,-.14,1,H-1,1,cSkirt,cDeep);
      // Decorative outer parapet curbs & corner citadel bastions
      gb.taperBox(-0.6, W + 0.6, -0.35, 0.35, -0.6, 0.8, 0.96, cWT, cWB);
      gb.taperBox(-0.6, W + 0.6, -0.35, 0.35, H - 0.8, H + 0.6, 0.96, cWT, cWB);
      gb.taperBox(-0.6, 0.8, -0.35, 0.35, 0.8, H - 0.8, 0.96, cWT, cWB);
      gb.taperBox(W - 0.8, W + 0.6, -0.35, 0.35, 0.8, H - 0.8, 0.96, cWT, cWB);
      for (const [bx, bz] of [[0,0],[W,0],[0,H],[W,H]]) {
        gb.prism(bx, -0.5, 2.2, bz, 2.6, 2.1, 8, cWT, cWB);
        gb.prism(bx, 2.2, 3.2, bz, 1.9, 1.5, 8, cMoss, cWM);
        gb.octa(bx, 4.1, bz, 0.65, 1.0, 0.65, cCrys);
      }

      // One continuous surface under each walkable cell. The edge of a chasm
      // is always the boundary between X and non-X, never a partition seam.
      const mix = (a,b,t) => a.map((v,i)=>v+(b[i]-v)*t);
      const mul = (a,k) => a.map(v=>v*k);
      const floor = (x,y,z,w,d,color) => gb.quad([x,y,z+d],[x+w,y,z+d],[x+w,y,z],[x,y,z],[0,1,0],color);
      const dirs=[[1,0],[-1,0],[0,1],[0,-1]];
      const amber=hexRgb('#fb9142'), brass=hexRgb('#aa6033');
      const vein = mix(cCrys,hexRgb('#5262fe'),0.68);
      for(let z=1;z<H-1;z++)for(let x=1;x<W-1;x++){
        const r=hash(x,z);
        if(grid[z][x]==='X'){
          for(const [dx,dz] of dirs){
            if(grid[z+dz][x+dx]==='X')continue;
            const cx=x+.5+dx*.5,cz=z+.5+dz*.5;
            const side=(offset,along,h)=>[cx-dx*offset+dz*along,h,cz-dz*offset-dx*along];
            const strata=(a,b,near,far,c)=>gb.quad(side(near,-.5,a),side(near,.5,a),
              side(far,.5,b),side(far,-.5,b),[-dx,.08,-dz],c);
            const depth=1.1+r*1.6;
            strata(0,-.27,0,0,cWM);
            strata(-.27,-depth,0,0,mul(cSkirt,.86+.28*r));
            strata(-depth,-4,0,0,cDeep);
            strata(-4,-6.4,0,0,cAbyssG);
            strata(-.26,-.34,.008,.008,brass);
            strata(-depth,-depth-.075,.012,.012,mul(vein,.55));
            const lip=(offset,w,len,y,color)=>floor(cx+dx*offset-(dx?w:len)/2,y,cz+dz*offset-(dz?w:len)/2,dx?w:len,dz?w:len,color);
            lip(.14,.28,1,.010,cDeep);
            lip(.05,.095,1,.015,amber);
            lip(.19,.07,.61,.018,brass);
            if(r>.78) gb.octa(cx-dx*.23,-1.4,cz-dz*.23,.19,.52,.19,mul(vein,.73));
          }
          if(r>.964){
            const c=mul(vein,.54);
            gb.octa(x+.5,-2.3+hash(z,x),z+.52,.088,.17,.088,c);
          }
          if(r>.865){
            const s=.35+r*.16;
            gb.octa(x+.5,-4.5,z+.5,s,1.3+1.1*hash(z,x),s,mul(cWM,.52));
            gb.octa(x+.68,-3.55,z+.4,.11,.43,.11,mul(vein,.8));
          }
          continue;
        }
        const nearWall=dirs.some(([dx,dz])=>grid[z+dz][x+dx]==='#');
        const nearPit=dirs.some(([dx,dz])=>grid[z+dz][x+dx]==='X');
        const lane=Math.min(Math.abs(z+.5-H/2),Math.abs(x+.5-W/2));
        const row=Math.floor(z/2),col=Math.floor((x+row%2)/3);
        const stone=hash(col+240,row+113);
        const moss=hash(Math.floor(x/5),Math.floor(z/5));
        let color=mix(cGA,cGB,.18+.74*stone);
        color=mix(color,cLane,.43*Math.max(0,1-lane/7));
        color=mix(color,cMoss,Math.max(0,moss-.66)*.3);
        const ao=nearWall?.66:nearPit?.84:1;
        color=mul(color,ao*(.78+.045*r));
        floor(x,0,z,1,1,color);
        if(grid[z][x]==='#')continue;
        if((x+row%2)%3===0)floor(x,.004,z,.028,1,mul(color,.62));
        if(z%2===0)floor(x,.0045,z,1,.03,mul(color,.62));
        if(lane===3.5 && !nearPit && !nearWall){
          const vert=Math.abs(x+.5-W/2)===3.5;
          floor(x+(vert?.46:0),.008,z+(vert?0:.46),vert?.065:.94,vert?.94:.065,mix(color,cWT,.32));
        }
        if((nearWall || r>.988) && r>.56){
          floor(x+.13,.009,z+.57,.47,.13,mul(color,.76));
          floor(x+.35,.011,z+.42,.24,.1,mix(color,cMoss,.57));
          if(nearWall && r>.78)gb.taperBox(x+.18,x+.44,0,.12,z+.58,z+.76,.7,cMoss,cWB);
        }
      }

      // Flush spawn insignia follow actual initial positions, including swapped matches.
      for(let team=0;team<2;team++){
        const sp=spawns[team]; if(!sp)continue;
        for(let j=0;j<32;j++){
          const a=j*Math.PI/16, b=a+.142;
          const pt=(r,t)=>[sp[0]+r*Math.sin(t),.022,sp[1]+r*Math.cos(t)];
          const p=pt(4.95,a);
          if(grid[Math.floor(p[2])]?.[Math.floor(p[0])]!=='.')continue;
          gb.quad(pt(j%4?4.91:4.66,a),pt(5.03,a),pt(5.03,b),pt(j%4?4.91:4.66,b),[0,1,0],TEAM_RGB[team].main);
        }
      }

      // 5. Multi-Tiered Sculpted Basalt Ruin Walls (WALL = '#')
      const seenWall = new Uint8Array(W * H);
      for (let y = 1; y < H - 1; y++) {
        for (let x = 1; x < W - 1; x++) {
          if (grid[y][x] !== '#' || seenWall[y*W + x]) continue;
          let x2 = x;
          while (x2 < W - 1 && grid[y][x2] === '#' && !seenWall[y*W + x2]) x2++;
          let y2 = y;
          outerW: while (y2 < H - 1) {
            for (let xx = x; xx < x2; xx++) if (grid[y2][xx] !== '#' || seenWall[y2*W + xx]) break outerW;
            y2++;
          }
          for (let yy = y; yy < y2; yy++) for (let xx = x; xx < x2; xx++) seenWall[yy*W + xx] = 1;

          const h = 1.65 + hash(x, y) * .48;
          gb.taperBox(x+.02,x2-.02,0,.29,y+.02,y2-.02,.99,cWM,cWB);
          gb.taperBox(x+.09,x2-.09,.29,h-.19,y+.09,y2-.09,.99,cWB,cWM);
          // Split the crown into individual chamfered capstones.
          for(let z=y;z<y2;z+=2)for(let a=x;a<x2;a+=2){
            const w=Math.min(2,x2-a),d=Math.min(2,y2-z);
            const hue=mix(cWT,cMoss,.12+hash(a,z)*.38);
            gb.taperBox(a+.066,a+w-.066,h-.19,h,z+.066,z+d-.066,.91,hue,cWB);
            if(hash(a,z)>.72)floor(a+.24,h+.004,z+.17,.51,.095,cMoss);
          }
          // Glowing elemental crystal outcrops on larger rock formations!
          if ((x2 - x) * (y2 - y) >= 12) {
            const mx = (x + x2) * 0.5, mz = (y + y2) * 0.5;
            gb.octa(mx, h + 0.55, mz, 0.45, 0.85, 0.45, cCrys);
            gb.octa(mx + 0.55, h + 0.30, mz - 0.3, 0.26, 0.50, 0.26, cMoss);
          }
        }
      }

      // 6. Scenic Perimeter Trees, Glowing Lantern Posts & Floating Background Cliff Spires!
      for (let i = 0; i < 44; i++) {
        const side = i % 4;
        const r1 = hash(i, 71), r2 = hash(i, 193);
        let tx, tz;
        if (side === 0) { tx = -3.0 - r1 * 4.2; tz = 4 + r2 * (H - 8); }
        else if (side === 1) { tx = W + 3.0 + r1 * 4.2; tz = 4 + r2 * (H - 8); }
        else if (side === 2) { tx = 4 + r2 * (W - 8); tz = -3.0 - r1 * 4.2; }
        else { tx = 4 + r2 * (W - 8); tz = H + 3.0 + r1 * 4.2; }

        if (i % 4 === 0) {
          // Scenic glowing border lantern post
          gb.taperBox(tx-0.25, tx+0.25, -0.4, 2.8, tz-0.25, tz+0.25, 0.8, cWT, cWB);
          gb.octa(tx, 3.35, tz, 0.45, 0.62, 0.45, cCrys);
        } else {
          // Layered voxel cypress / crystal pine tree
          const sc = 1.1 + r1 * 0.9;
          gb.taperBox(tx-0.3*sc, tx+0.3*sc, -0.4, 1.5*sc, tz-0.3*sc, tz+0.3*sc, 0.85, cTrunk, cTrunk);
          const colA = r2 > 0.72 ? cTAcc : cTA, colB = r2 > 0.72 ? cTAcc : cTB;
          gb.taperBox(tx-1.2*sc, tx+1.2*sc, 1.3*sc, 2.8*sc, tz-1.2*sc, tz+1.2*sc, 0.72, colB, colA);
          gb.taperBox(tx-0.85*sc, tx+0.85*sc, 2.6*sc, 4.0*sc, tz-0.85*sc, tz+0.85*sc, 0.52, colB, colA);
          gb.cone(tx, 3.8*sc, 5.1*sc, tz, 0.6*sc, 0.6*sc, colB);
        }
      }
      // Dramatic floating distant rock islets outside the island rim!
      for (let i = 0; i < 12; i++) {
        const a = (i / 12) * Math.PI * 2 + 0.25;
        const rx = W * 0.5 + Math.cos(a) * (W * 0.64 + (i % 3) * 6);
        const rz = H * 0.5 + Math.sin(a) * (H * 0.68 + (i % 2) * 6);
        const ry = -3.0 + (i % 4) * 2.4;
        gb.prism(rx, ry, ry + 2.4, rz, 2.8, 3.6, 6, cMoss, cSkirt);
        gb.cone(rx, ry, ry - 4.8, rz, 2.4, 2.4, cDeep);
        gb.octa(rx, ry + 3.4, rz, 0.65, 1.1, 0.65, cCrys);
      }

      this.arenaMesh = this.createMesh(gb.p, gb.n, gb.c);
      this.arenaKey = key;
      return this.arenaMesh;
    }

    glow(x,y,z,radius,rgb,intensity) {
      const [a,b,c]=this.eye,dx=a-x,dy=b-y,dz=c-z;
      let m=M4.rotY(M4.translate(M4.ident(),x,y,z),Math.atan2(dx,dz));
      m=M4.rotX(m,Math.atan2(Math.hypot(dx,dz),dy));
      const gl=this.gl;
      gl.blendFunc(gl.SRC_ALPHA,gl.ONE);
      this.draw(this.mDisc,M4.scale(m,radius,1,radius),[...rgb,1],-1,intensity);
      gl.blendFunc(gl.SRC_ALPHA,gl.ONE_MINUS_SRC_ALPHA);
    }

    // Core draw call
    draw(mesh, modelMat, tint = [1,1,1,0], emissive = 0.0, alpha = 1.0) {
      if (!mesh || mesh.count === 0 || alpha<=.002) return;
      const gl = this.gl;
      gl.uniformMatrix4fv(this.u.uModel, false, modelMat);
      gl.uniform4fv(this.u.uTint, tint);
      gl.uniform1f(this.u.uEmissive, emissive);
      gl.uniform1f(this.u.uAlpha, alpha);
      gl.bindVertexArray(mesh.vao);
      gl.drawArrays(gl.TRIANGLES, 0, mesh.count);
    }

    beginFrame(vp, camPos, sunDir, fogCol, fogRange = [65, 145], bgRgb = [0.06, 0.12, 0.23]) {
      const gl = this.gl;
      this.eye=camPos;
      gl.viewport(0, 0, this.canvas.width, this.canvas.height);
      gl.depthMask(true);
      gl.clearColor(bgRgb[0], bgRgb[1], bgRgb[2], 1.0);
      gl.clear(gl.COLOR_BUFFER_BIT | gl.DEPTH_BUFFER_BIT);
      gl.enable(gl.DEPTH_TEST);
      gl.depthMask(true);
      gl.enable(gl.BLEND);
      gl.blendFunc(gl.SRC_ALPHA, gl.ONE_MINUS_SRC_ALPHA);
      gl.useProgram(this.prog);
      gl.uniformMatrix4fv(this.u.uVP, false, vp);
      gl.uniform3fv(this.u.uSunDir, sunDir);
      gl.uniform3fv(this.u.uSunCol, [1.02, 0.96, 0.88]);
      gl.uniform3fv(this.u.uAmbCol, [0.49, 0.56, 0.70]);
      gl.uniform3fv(this.u.uFogCol, fogCol);
      gl.uniform3fv(this.u.uCamPos, camPos);
      gl.uniform2fv(this.u.uFogRange, fogRange);
    }

    // ============================================================================
    // Articulated 3D Voxel Contestant + Class Gear + Expressive Combat Poses!
    // ============================================================================
    drawContestant(charName, cls, team, wx, wy, wz, yaw, anim, nowSec, scaleMul = 1.0, opts = {}) {
      const gpu = this.getCharGpu(charName);
      if (!gpu) return;
      const pal = TEAM_RGB[team] || TEAM_RGB[0];
      const withGear = opts.withGear !== false;
      const alpha = opts.alpha !== undefined ? opts.alpha : 1.0;
      const tint = opts.tint || [1, 1, 1, 0];
      const phaseOffset = opts.phaseOffset || 0;
      const t = nowSec + phaseOffset;

      const isRun    = anim === 1 || anim === "run";
      const demoPull=cls===2 && anim==="attack" && (nowSec*.86)%1<.55;
      const isAtk    = (anim === 2 || anim === "attack")&&!demoPull;
      const isCharge = demoPull || anim === 3 || anim === "charge";
      const isDash   = anim === 4 || anim === "dash";
      const isPush   = anim === 5 || anim === "push";
      const isBuild  = anim === 6 || anim === "build";
      const isFrozen = anim === 7 || anim === "frozen";

      const studio=opts.attackPhase===undefined;
      const phase=studio?(cls===2&&isAtk?((nowSec*.86)%1-.55)/.45:(nowSec*1.17)%1):opts.attackPhase;
      const swing=1-Math.pow(1-phase,3);
      const recoil=Math.sin(phase*Math.PI);
      // Expressive kinematics per combat action!
      let bob = isFrozen ? 0 : (isRun ? Math.abs(Math.sin(t * 11.5)) * 0.14 : Math.sin(t * 3.0) * 0.035);
      let lean = isRun ? 0.16 : 0;
      let yawTwist = 0;
      let legA = 0, legB = 0, armAX = 0, armBX = 0, armAZ = 0, armBZ = 0;
      let hairLift = isRun ? 0.18 : 0.03;
      let tailAmp = 0.25, headPitch = 0;
      let expr = "face_open";

      if (isRun) {
        const sw = Math.sin(t * 11.5) * 0.65;
        legA = sw; legB = -sw;
        armAX = -sw * 0.85; armBX = sw * 0.85;
      } else if (isAtk) {
        expr = "face_happy";
        const cyc = 1-2*swing;
        if (cls === 1) { // MELEE powerful halberd cleave!
          yawTwist = cyc * 0.74;
          lean = 0.22;
          armAX = -1.22 - cyc * .58;
          armBX = -0.55;
          legA = 0.35; legB = -0.35;
        } else if (cls === 3) { // ICE overhead double-arm boulder heave!
          armAX = -2.76 + swing * 1.82;
          armBX = armAX;
          lean = -.13 + recoil * .46;
          bob += recoil * .17;
        } else if (cls === 4) { // WATER braced spray recoil!
          lean = -.04 - recoil*.19;
          armAX = -1.25; armBX = -1.15;
        } else { // FIRE / SCOUT shot recoil
          armAX = -1.55 - recoil*.19;
          armBX = -0.95;
          yawTwist = cls===2 ? -.14*recoil : -.07;
          armBX=cls===2?-.68-.64*swing:-1.3;
          lean=-.17*recoil;
        }
      } else if (isCharge) {
        expr = "face_tight";
        lean = -0.16;
        yawTwist = -.14;
        armAX = -1.61; armBX = -.71; armBZ = -.69;
        hairLift = 0.22;
      } else if (isDash) {
        expr = "face_happy";
        lean = 0.52;
        bob = 0.18;
        legA = -0.75; legB = 0.45;
        armAX = 0.85; armBX = 0.85;
        armAZ = -0.35; armBZ = 0.35;
        hairLift = 0.55;
        tailAmp = 0.48;
      } else if (opts.fall) {
        const {reach,wave}=opts.fall;
        const flail=Math.sin(wave);
        bob=0;expr="face_tight";
        armAX=reach*(-1.34+.76*flail);armBX=reach*(-1.51-.76*flail);
        armAZ=reach*(1.04+.24*Math.cos(wave));armBZ=-armAZ;
        legA=reach*(.15+.82*flail);legB=reach*(-.34-.66*flail);
        headPitch=-.32*reach;hairLift=.87*reach;tailAmp=.64;
      } else if (isPush) {
        const thrust=Math.sin(Math.PI*Math.sqrt(phase));
        expr="face_tight";
        lean=.04+.41*thrust;bob=-.11*thrust;
        armAX=-.36-.75*thrust;armBX=-.64-1.12*thrust;
        armAZ=.28*thrust;armBZ=-armAZ;
        legA=.58*thrust;legB=-legA;
        hairLift=.4*thrust;
      } else if (isBuild && cls===4) {
        lean=.29; bob=-.10; armAX=-.68; armBX=-.72; headPitch=.23;
      } else if (isBuild) {
        expr = "face_tight";
        lean = 0.25;
        bob = -0.08;
        armAX = -1.05 + Math.sin(t * 8) * 0.15;
        armBX = -1.05 - Math.sin(t * 8) * 0.15;
        headPitch = 0.22;
      } else if (isFrozen) {
        expr = "face_tight";
        tailAmp = 0;
      }

      const chScale = gpu.scale * (cls === 1 && withGear ? 1.14 : 1.0) * scaleMul;

      // Ground team aura ring & soft shadow (drawn on opaque pass)
      if (!opts.skipRing && alpha > 0.85) {
        let rm = M4.translate(M4.ident(), wx, wy + 0.04, wz);
        rm = M4.scale(rm, 0.49 * chScale, 0.5, 0.49 * chScale);
        this.draw(this.mRing, rm, [pal.glow[0], pal.glow[1], pal.glow[2], 1.0], 0.45, 0.85);
        const shadow = M4.scale(M4.translate(M4.ident(),wx,wy+.026,wz),.47*chScale,1,.43*chScale);
        this.draw(this.mDisc,shadow,[.01,.022,.042,1],0,.48);
        // Gold recast orbit ring for MELEE free 2nd dash!
        if (opts.recast) {
          let gm = M4.translate(M4.ident(), wx, wy + 0.12, wz);
          gm = M4.rotY(gm, nowSec * 4.0);
          gm = M4.scale(gm, .57 * chScale, 1.0, .57 * chScale);
          this.draw(this.mRing, gm, [1.0, 0.84, 0.25, 1.0], 0.85, 0.95);
        }
      }

      let root = M4.translate(M4.ident(), wx, wy + bob, wz);
      // Rotate about the centre of mass in the knockback plane. The
      // character retains its own heading, including for side-on impacts.
      if(opts.fall){
        const {dir,tilt,roll}=opts.fall,hip=.41*chScale;
        root=M4.translate(root,0,hip,0);
        root=M4.rotY(root,dir);
        root=M4.rotX(root,tilt);
        root=M4.rotZ(root,roll);
        root=M4.rotY(root,-dir);
        root=M4.translate(root,0,-hip,0);
      }
      root = M4.rotY(root, yaw + yawTwist);
      root = M4.scale(root, chScale, chScale, chScale);
      root = M4.rotX(root, lean);

      const headPart = gpu.parts.head;
      const headPiv = headPart ? headPart.piv : [0, 0.35, -0.035];
      let headMat = M4.translate(root, headPiv[0], headPiv[1], headPiv[2]);
      headMat = M4.rotY(headMat, isFrozen ? 0 : Math.sin(t * 1.9) * 0.08);
      if (headPitch) headMat = M4.rotX(headMat, headPitch);

      let armAMat = null, armBMat = null;
      for (const [pname, p] of Object.entries(gpu.parts)) {
        if (pname.startsWith("face_") && pname !== expr) continue;
        let m;
        if (pname === "head" || pname.startsWith("face_")) {
          m = headMat;
        } else if (pname === "hairback" || pname === "tailL" || pname === "tailR") {
          m = M4.translate(headMat, p.piv[0] - headPiv[0], p.piv[1] - headPiv[1], p.piv[2] - headPiv[2]);
          m = M4.rotX(m, -hairLift - Math.abs(legA) * 0.14);
        } else {
          m = M4.translate(root, p.piv[0], p.piv[1], p.piv[2]);
          if (pname === "footA") m = M4.rotX(m, legA);
          else if (pname === "footB") m = M4.rotX(m, legB);
          else if (pname === "armA") {
            m = M4.rotX(m, armAX);
            if (armAZ) m = M4.rotZ(m, armAZ);
            armAMat = m;
          } else if (pname === "armB") {
            m = M4.rotX(m, armBX);
            if (armBZ) m = M4.rotZ(m, armBZ);
            armBMat = m;
          } else if (pname === "tail") {
            m = M4.rotY(m, Math.sin(t * 4.0) * tailAmp);
          }
        }
        this.draw(p.mesh, m, tint, pname.startsWith("face_") ? 0.18 : 0.03, alpha);
      }

      // Mount Class-Specific 3D Gear directly onto body/arms!
      if (withGear) {
        const rHand = armAMat ? M4.translate(armAMat, 0.03, -0.09, 0.06) : M4.translate(root, 0.24, 0.24, 0.08);
        const lHand = armBMat ? M4.translate(armBMat, -0.03, -0.09, 0.08) : M4.translate(root, -0.24, 0.24, 0.08);

        if (cls === 1) {
          // MELEE: Thruster Pack + Plasma Halberd + Force Buckler + Action VFX!
          this.draw(this.mGearMeleePack, root, tint, 0.10, alpha);
          // Thruster jet flame cones!
          const jetLen = isDash ? 0.78 : 0.22;
          if (!opts.fall) for (const jx of [-0.14, 0.14]) {
            let jm = M4.translate(root, jx, 0.14, -0.24);
            jm = M4.rotX(jm, -Math.PI * 0.72);
            jm = M4.scale(jm, isDash ? 0.14 : 0.08, jetLen, isDash ? 0.14 : 0.08);
            this.draw(this.mCone, jm, [0.32, 0.92, 1.0, 1.0], 0.95, isDash ? 0.92 : 0.65);
          }
          let hm = M4.translate(rHand, 0.06, 0.0, 0.02);
          hm = M4.rotZ(hm, -0.22);
          hm = M4.rotX(hm, isAtk ? 2.28 + .51*swing : 0.28);
          this.draw(this.mGearHalberd, hm, tint, 0.22, alpha);
          let sm = M4.translate(lHand, -0.04, 0.02, isPush ? .06+.23*recoil : .06);
          this.draw(this.mGearShield, sm, isPush ? [1.0, 0.86, 0.32, 0.85] : [pal.main[0], pal.main[1], pal.main[2], 0.35], isPush ? 0.75 : 0.15, alpha);

          // Live Melee Slash Arc VFX in Studio / Attack!
          if (studio && isAtk && alpha > 0.8) {
            let sl = M4.translate(root, 0, 0.32, 0.18);
            sl = M4.rotY(sl, (1-2*swing)*.55);
            sl = M4.rotZ(sl, 0.25);
            sl = M4.scale(sl, 0.85, 0.85, 0.85);
            this.draw(this.mSlash, sl, [1.0, 0.88, 0.35, 0.9], 0.95, 0.72);
          }
          if (isPush && studio && alpha > 0.8) {
            const p = studio ? (nowSec * 2.2) % 1 : 0.36;
            let pw = M4.translate(root, 0, 0.24, 0.30 + p * 0.95);
            pw = M4.scale(pw, 0.75 + p * 0.85, 0.55, 0.10);
            this.draw(this.mBox, pw, [1.0, 0.84, 0.28, 1.0], 0.95, (1 - p) * 0.62);
          }
        } else if (cls === 0) {
          // SCOUT: Radio Antenna + Crossbow (+ Holo Tower when building!)
          this.draw(this.mGearScoutPack, root, tint, 0.18, alpha);
          const bolt=isAtk?M4.translate(root,.21,.36,.27-.09*recoil):rHand;
          this.draw(this.mGearCrossbow,bolt,tint,.15,alpha);
          if(isAtk){
            const m=M4.translate(bolt,0,0,studio?.46+phase*1.45:.42);
            this.draw(this.mCrystal,M4.scale(m,.092,.092,.38),[.2,1,.62,1],.7,1-phase);
          }
          if (isBuild && alpha > 0.8) {
            const bp = 0.25 + 0.75 * ((nowSec * 0.55) % 1);
            let bm = M4.translate(root, 0, 0.0, 0.65);
            bm = M4.rotY(bm, nowSec * 2.2);
            bm = M4.scale(bm, 0.35, 0.45 * bp, 0.35);
            this.draw(this.mTempTowerBase, bm, [0.36, 0.96, 0.80, 0.85], 0.85, 0.55);
          }
        } else if (cls === 2) {
          if(isCharge||isAtk) {
            const draw=demoPull?((nowSec*.86)%1)/.55:isCharge ? .86+.12*Math.sin(t*5):Math.max(0,1-7*phase);
            global.BattleFX.bow(this,root,draw,isAtk?phase:null,t,studio);
          } else this.draw(this.mGearFireBow,rHand,tint,.18,alpha);
        } else if (cls === 3) {
          // ICE: Shoulder Crystals + Hovering Spinning Ice Boulder!
          this.draw(this.mGearIcePack, root, tint, 0.28, alpha);
          let im = M4.translate(root,0,1.18+Math.sin(t*4.5)*.07+(isAtk ? .44*recoil:0),.18+(isAtk?swing:0));
          im = M4.rotY(im, nowSec * 2.6);
          im = M4.rotX(im, nowSec * 1.4);
          im = M4.scale(im, 0.42, 0.42, 0.42);
          if(!opts.fall)this.draw(this.mCrystal, im, [0.55, 0.92, 1.0, 0.9], 0.65, isAtk?(studio?1-phase:0):.92);
        } else if (cls === 4) {
          // WATER: Twin Hydro Tanks + Spray Cannon (+ live 3D water spray cone!)
          this.draw(this.mGearWaterPack, root, tint, 0.20, alpha);
          const nozzle=isAtk?M4.translate(root,.19,.31,.25-recoil*.1):rHand;
          this.draw(this.mGearWaterNozzle,nozzle,tint,.22,alpha);
          if (studio && isAtk && alpha > 0.8) {
            let wm = M4.translate(nozzle, 0, 0.0, 0.44);
            wm = M4.scale(wm, 0.85, 0.75, 1.35);
            this.draw(this.mWaterFan, wm, [0.35, 0.82, 1.0, 1.0], 0.75, 0.46);
          }
        }
      }

      // Frozen 3D Crystal Block Encasement!
      if (isFrozen && alpha > 0.5) {
        let fm = M4.translate(M4.ident(), wx, wy + 0.58 * chScale, wz);
        fm = M4.rotY(fm, yaw);
        fm = M4.scale(fm, 0.92 * chScale, 1.25 * chScale, 0.92 * chScale);
        this.draw(this.mBox, fm, [0.52, 0.92, 1.0, 0.92], 0.42, 0.25);
      }
    }

    towerY(watch,x,z,t) {
      return (watch?4.94:4.04)+.13*Math.sin(t*2.1+x*.32+z*.58);
    }

    drawBuilding(watch,owner,x,y,z,t,scale=1,capTeam=-1,capTicks=0,fade=1,studio=false) {
      if(!this.mArk){
        const g=new GeoBuilder(), dark=hexRgb('#182a43'), stone=hexRgb('#52678c'),
              brass=hexRgb('#cb8840'), trim=hexRgb('#ffe1a0'), tops=hexRgb('#aec9db');
        g.prism(0,-1.05,-.64,0,.22,1.12,8,brass,dark);
        g.prism(0,-.78,-.7,0,.92,1,8,trim,brass);
        g.prism(0,-.64,-.41,0,1.18,1.18,8,tops,stone);
        g.prism(0,-.41,-.31,0,1.18,.96,8,brass,dark);
        g.prism(0,-.31,-.23,0,.79,.75,8,dark,brass);
        for(let j=0;j<4;j++){
          const a=Math.PI*.5*j,dx=Math.cos(a),dz=Math.sin(a);
          g.prism(dx*1.02,-.58,.17,dz*1.02,.29,.16,4,trim,stone);
          g.octa(dx*1.02,.26,dz*1.02,.16,.36,.16,brass);
          g.octa(dx*.68,-.81,dz*.68,.14,.31,.14,trim);
        }
        this.mArk=this.createMesh(g.p,g.n,g.c);
        const r=new GeoBuilder();
        r.ring(0,0,0,.981,1,.012,64,[1,1,1]);
        this.mFine=this.createMesh(r.p,r.n,r.c);
        const dial=new GeoBuilder();
        for(let i=0;i<32;i++){
          const a=i*Math.PI/16,l=i%4===0?.46:.18;
          const p=(d,w)=>[Math.sin(a)*d+Math.cos(a)*w,0,Math.cos(a)*d-Math.sin(a)*w];
          dial.quad(p(4.42,-.044),p(4.42,.044),p(4.42-l,.044),p(4.42-l,-.044),[0,1,0],[1,1,1]);
        }
        this.mDial=this.createMesh(dial.p,dial.n,dial.c);
      }
      const pal=TEAM_RGB[owner<0?2:owner], glow=[...pal.glow,1], light=[...pal.light,1];
      const ground=M4.translate(M4.ident(),x,y+.055,z);
      const size=(watch?1:.61)*scale;
      const alt=studio?(watch?2.4:1.8)+Math.sin(t*2.1)*.13:this.towerY(watch,x,z,t);
      let base=M4.translate(ground,0,alt-.055,0);
      base=M4.scale(base,size,size,size);
      if(!studio){
        this.draw(this.mFine,M4.scale(ground,.78*size,1,.78*size),glow,.4,.54);
        if(watch){
          this.draw(this.mFine,M4.scale(ground,4.5,1,4.5),glow,.34,.65);
          this.draw(this.mDial,ground,light,.3,.62);
          if(capTicks>0 && capTeam>=0){
            for(let j=0;j<Math.min(30,capTicks);j++){
              let bar=M4.rotY(ground,j*Math.PI/15);
              bar=M4.translate(bar,0,.035,4.18);
              this.draw(this.mBox,M4.scale(bar,.72,.04,.15),[...TEAM_RGB[capTeam].glow,1],.54);
            }
          }
        }
        for(let j=0;j<3;j++){
          const h=(t*.38+j/3)%1;
          const p=M4.translate(ground,.36*Math.cos(t+2*j),h*(alt-1),.36*Math.sin(t+2*j));
          this.draw(this.mCrystal,M4.scale(p,.095,.23,.095),glow,.55,.45);
        }
      }
      // Draw the hovering chassis after soldiers. Where their silhouettes
      // overlap only the outer beacon remains; no opaque foundation at ground level.
      const spin=M4.rotY(base,t*.24+x);
      this.gl.depthMask(fade>.96);
      if(watch){
        if(fade>.35)this.draw(this.mArk,spin,[...pal.main,.12],.05,fade);
      }else{
        const dish=M4.rotY(M4.translate(base,0,-.18,0),t*1.45);
        this.draw(this.mTempTowerHead,M4.scale(dish,1.53,1.15,1.48),[...pal.main,.5],.18,fade);
        this.draw(this.mCone,M4.scale(M4.rotX(M4.translate(base,0,-.31,0),Math.PI),1.27,.66,1.27),[...pal.dark,1],.23,fade);
      }
      const gem=M4.rotY(M4.translate(base,0,.24,0),t*1.55);
      this.draw(this.mCrystal,M4.scale(gem,.88,1.12,.88),glow,.27,fade);
      this.draw(this.mCrystal,M4.scale(M4.translate(base,0,-1.05,0),.43,.51,.43),glow,.52,fade);
      this.gl.depthMask(false);
      this.glow(x,y+alt+.24*size,z,1.68*size,pal.glow,.42*fade);
      for(let i of (watch?[-1,1]:[1])){
        const a=t*(i>0?.87:-.66)+z;
        const orbit=M4.rotX(M4.rotY(M4.translate(base,0,.26,0),a),watch?i*.46:.18);
        const rr=i===1?1.42:1.18;
        this.draw(this.mFine,M4.scale(orbit,rr,3.25,rr),i===1?glow:light,.44,.8*fade);
        this.draw(this.mCrystal,M4.scale(M4.translate(orbit,0,0,rr),.19,.28,.19),glow,.58,fade);
      }
    }


    // Draw Deployed 3D Water Sprayer Device (with pulsing arming ring & secret aim indicator in God-view!)
    drawWaterSprayer(team, wx, wy, wz, dx, dy, fuseTicks, nowSec) {
      const pal = TEAM_RGB[team] || TEAM_RGB[0];
      const yaw = Math.atan2(dx, dy);
      const pulse = 1.0 + Math.sin(nowSec * 18.0) * 0.12;
      let m = M4.translate(M4.ident(), wx, wy, wz);
      m = M4.rotY(m, yaw);
      m = M4.scale(m, 1.35 * pulse, 1.35, 1.35 * pulse);
      this.draw(this.mSprayerDevice, m, [pal.glow[0], pal.glow[1], pal.glow[2], 0.30], 0.38, 1.0);
      // Expanding countdown ring around the sprayer (grows tighter/brighter as fuse nears 0!)
      const prog = Math.max(0.15, Math.min(1.0, (6 - fuseTicks) / 5.0));
      let rm = M4.translate(M4.ident(), wx, wy + 0.08, wz);
      rm = M4.scale(rm, 1.8 * (1.2 - prog * 0.5), 1.0, 1.8 * (1.2 - prog * 0.5));
      this.draw(this.mRing, rm, [pal.glow[0], pal.glow[1], pal.glow[2], 1.0], 0.92, 0.82);
      // A short pointer communicates direction without painting through obstacles.
      const marker=M4.translate(M4.rotY(M4.translate(M4.ident(),wx,wy+.22,wz),yaw),0,0,1.15);
      this.draw(this.mCone,M4.scale(M4.rotX(marker,Math.PI/2),.64,.61,.29),[...pal.glow,1],.42,.85);
    }

    // Draw 3D glowing beam between two 3D points (Tower Relay Links / Dash Trails / Fire Beams!)
    drawBeam(x1, y1, z1, x2, y2, z2, thickness, rgb, alpha = 0.85, emissive = 0.95) {
      const dx = x2 - x1, dy = y2 - y1, dz = z2 - z1;
      const len = Math.hypot(dx, dy, dz);
      if (len < 0.05) return;
      const yaw = Math.atan2(dx, dz);
      const pitch = -Math.asin(Math.max(-1, Math.min(1, dy / len)));
      let m = M4.translate(M4.ident(), (x1 + x2) * 0.5, (y1 + y2) * 0.5, (z1 + z2) * 0.5);
      m = M4.rotY(m, yaw);
      m = M4.rotX(m, pitch);
      m = M4.scale(m, thickness, thickness, len);
      this.draw(this.mBox, m, [rgb[0], rgb[1], rgb[2], 1.0], emissive, alpha);
    }

    // Draw ambient drifting elemental motes across the sky-island!
    drawAmbientParticles(nowSec) {
      const cols = [[0.45, 0.88, 1.0], [1.0, 0.82, 0.35], [0.42, 0.96, 0.80]];
      for (const pt of this.particles) {
        const y = 1.5 + ((pt.y + nowSec * pt.spd) % 14.0);
        const x = pt.x + Math.sin(nowSec * 0.7 + pt.phase) * 0.9;
        const z = pt.z + Math.cos(nowSec * 0.6 + pt.phase) * 0.9;
        let m = M4.translate(M4.ident(), x, y, z);
        m = M4.rotY(m, nowSec * 2.0 + pt.phase);
        m = M4.scale(m, pt.sz, pt.sz, pt.sz);
        const c = cols[pt.kind];
        this.draw(this.mCrystal, m, [c[0], c[1], c[2], 1.0], 0.95, 0.65);
      }
    }
  }

  global.ElemGL3D = { ElemGLRenderer, GeoBuilder, M4, TEAM_RGB, hexRgb };
})(window);
