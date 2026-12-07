#pragma once

// GLSL ES 3.0 sources for every effect.
//
// Conventions shared by all effects (everything is in *target pixels*, i.e.
// the framebuffer currently being drawn into, y pointing down):
//
//   u_win   effect box (the window, incl. its shadow/border)       x, y, w, h
//   u_src   box the whole bound texture is stretched across        x, y, w, h
//   u_dest  box the quad covers (quad effects only)                x, y, w, h
//   u_t     progress, 0 = window fully intact, 1 = window gone.
//           Open effects run the same shader with t going 1 -> 0.
//
// Textures are premultiplied alpha, so every effect scales the whole vec4.

namespace Shaders {

    inline constexpr const char* QUAD_VERT = R"GLSL(#version 300 es
precision highp float;
uniform mat3 proj;
uniform vec4 u_dest;
in vec2 pos;
out vec2 v_px;
void main() {
    gl_Position = vec4(proj * vec3(pos, 1.0), 1.0);
    v_px = u_dest.xy + pos * u_dest.zw;
}
)GLSL";

    inline constexpr const char* COMMON = R"GLSL(#version 300 es
precision highp float;
uniform sampler2D tex;
uniform vec4  u_win;
uniform vec4  u_src;
uniform float u_t;
uniform float u_seed;
uniform float u_time;
uniform float u_scale;
uniform vec2  u_target;

// Theme palette (linear-ish 0..1 RGB), from the current Omarchy theme.
uniform vec3  u_accent;
uniform vec3  u_accent2;
uniform vec3  u_bgc;

// Optional second layer: the window's last surface texture, for clients
// (foot!) that drop their buffer before Hyprland snapshots them on close.
// It is laid under the snapshot (which still has border + shadow).
uniform sampler2D tex2;
uniform vec4  u_content;       // target px box; z == 0 -> unused
uniform float u_round;         // px
uniform float u_roundPow;
uniform float u_contentOpaque; // 1 for RGBX textures

layout(location = 0) out vec4 fragColor;

float roundMask(vec2 q, vec2 size) {
    float r = min(u_round, 0.5 * min(size.x, size.y));
    if (r < 0.5)
        return 1.0;
    vec2 d = abs(q - 0.5 * size) - (0.5 * size - r);
    if (d.x <= 0.0 || d.y <= 0.0)
        return 1.0;
    float l = pow(pow(d.x, u_roundPow) + pow(d.y, u_roundPow), 1.0 / u_roundPow);
    return clamp(r - l + 0.5, 0.0, 1.0);
}

vec4 sampleWin(vec2 wuv) {
    if (wuv.x < 0.0 || wuv.y < 0.0 || wuv.x > 1.0 || wuv.y > 1.0)
        return vec4(0.0);
    vec2 px = u_win.xy + wuv * u_win.zw;
    vec4 c  = texture(tex, (px - u_src.xy) / u_src.zw);
    if (u_content.z > 0.0) {
        vec2 q = px - u_content.xy;
        if (q.x >= 0.0 && q.y >= 0.0 && q.x <= u_content.z && q.y <= u_content.w) {
            vec4 s = texture(tex2, q / u_content.zw);
            if (u_contentOpaque > 0.5)
                s.a = 1.0;
            s *= roundMask(q, u_content.zw);
            c = c + s * (1.0 - c.a);
        }
    }
    return c;
}

float hash12(vec2 p) {
    vec3 p3 = fract(vec3(p.xyx) * 0.1031);
    p3 += dot(p3, p3.yzx + 33.33);
    return fract((p3.x + p3.y) * p3.z);
}

float vnoise(vec2 p) {
    vec2 i = floor(p);
    vec2 f = fract(p);
    vec2 u = f * f * (3.0 - 2.0 * f);
    return mix(mix(hash12(i), hash12(i + vec2(1.0, 0.0)), u.x),
               mix(hash12(i + vec2(0.0, 1.0)), hash12(i + vec2(1.0, 1.0)), u.x), u.y);
}

float fbm(vec2 p) {
    float v = 0.0;
    float a = 0.5;
    for (int i = 0; i < 5; i++) {
        v += a * vnoise(p);
        p = p * 2.03 + 17.1;
        a *= 0.5;
    }
    return v;
}
)GLSL";

    // ── pop: shrink + defocus + fade ───────────────────────────────────────
    inline constexpr const char* POP_FRAG = R"GLSL(
in vec2 v_px;
const vec2 POISSON[12] = vec2[12](
    vec2(-0.326, -0.406), vec2(-0.840, -0.074), vec2(-0.696,  0.457), vec2(-0.203,  0.621),
    vec2( 0.962, -0.195), vec2( 0.473, -0.480), vec2( 0.519,  0.767), vec2( 0.185, -0.893),
    vec2( 0.507,  0.064), vec2( 0.896,  0.412), vec2(-0.322, -0.933), vec2(-0.792, -0.598));
void main() {
    float t = clamp(u_t, 0.0, 1.0);
    float e = t * t * (3.0 - 2.0 * t);
    float s = mix(1.0, 0.88, e);
    vec2  c = u_win.xy + 0.5 * u_win.zw;
    vec2  wuv = ((v_px - c) / s + c - u_win.xy) / u_win.zw;
    vec2  r = vec2(e * 14.0 * u_scale) / u_win.zw;
    // rotate the tap pattern per pixel: ghost copies become fine grain
    float a   = hash12(v_px) * 6.2831853;
    mat2  rot = mat2(cos(a), sin(a), -sin(a), cos(a));
    vec4  acc = sampleWin(wuv);
    for (int i = 0; i < 12; i++)
        acc += sampleWin(wuv + (rot * POISSON[i]) * r);
    fragColor = (acc / 13.0) * (1.0 - e);
}
)GLSL";

    // ── glide: sink downward, slight shrink, fade ──────────────────────────
    inline constexpr const char* GLIDE_FRAG = R"GLSL(
in vec2 v_px;
void main() {
    float t = clamp(u_t, 0.0, 1.0);
    float e = t * t * (3.0 - 2.0 * t);
    float s = mix(1.0, 0.95, e);
    vec2  center = u_win.xy + 0.5 * u_win.zw;
    vec2  moved  = center + vec2(0.0, e * 48.0 * u_scale);
    vec2  wuv    = ((v_px - moved) / s + center - u_win.xy) / u_win.zw;
    float a      = 1.0 - e;
    fragColor = sampleWin(wuv) * (a * a);
}
)GLSL";

    // ── decode: themed digital de-rez ───────────────────────────────────
    // A scan bar in the theme accent sweeps top → bottom. Ahead of it the
    // window is intact; at the bar it breaks into accent-tinted pixel blocks
    // with grid lines and color fringing; behind it a few blocks of
    // flickering "data" linger and fade.
    inline constexpr const char* DECODE_FRAG = R"GLSL(
in vec2 v_px;
void main() {
    float t     = clamp(u_t, 0.0, 1.0);
    float s     = u_scale;
    vec2  local = v_px - u_win.xy;
    float tick  = floor(u_time * 24.0);

    // horizontal scanline tearing, strongest around the middle of the effect
    float rowH = max(2.0, 3.0 * s);
    float row  = floor(local.y / rowH);
    float tear = step(1.0 - 0.35 * sin(3.14159 * t), hash12(vec2(row, tick) + u_seed));
    local.x += tear * (hash12(vec2(row * 1.37, tick + 7.0)) - 0.5) * 70.0 * s * t;

    float cell = 12.0 * s;
    vec2  cid  = floor(local / cell);
    float h    = hash12(cid + u_seed * 13.0);

    // mostly a top-down sweep, a little per-block raggedness
    float yN   = local.y / u_win.w;
    float key  = 0.78 * yN + 0.22 * h;
    float thr  = t * 1.32 - 0.16;
    float d    = key - thr;
    float barY = (thr - 0.11) / 0.78; // where the sweep sits, window-normalized

    vec4 c = vec4(0.0);

    if (d < 0.0) {
        // behind the bar: sparse flickering data blocks that fade out
        float r    = hash12(cid + vec2(tick * 0.37, u_seed));
        float fade = 1.0 - smoothstep(0.0, 0.22, -d);
        if (r > 0.80 && fade > 0.0) {
            vec4  under = sampleWin(vec2(clamp(local.x / u_win.z, 0.0, 1.0), clamp(yN, 0.0, 1.0)));
            float bits  = step(0.45, hash12(floor(local / (3.0 * s)) + tick));
            vec3  col   = mix(u_accent, u_accent2, step(0.93, r));
            float a     = bits * fade * 0.75 * under.a;
            c = vec4(col * a, a);
        }
    } else {
        float front = 1.0 - smoothstep(0.0, 0.16, d);

        // pixelation: big blocks at the bar, sharp further ahead
        float bs  = max(1.0, floor((1.0 + 14.0 * front * front + 3.0 * t) * s));
        vec2  blk = floor(local / bs);
        vec2  wuv = (bs > 1.0 ? (blk + 0.5) * bs : local) / u_win.zw;

        // color fringing in the two theme colors
        float split = (1.0 + 7.0 * front) * t * s / u_win.z;
        vec4  base  = sampleWin(wuv);
        vec4  sL    = sampleWin(wuv - vec2(split, 0.0));
        vec4  sR    = sampleWin(wuv + vec2(split, 0.0));
        c = base;
        float fr = clamp(front * 1.4, 0.0, 1.0) * t;
        c.rgb += (sR.rgb * u_accent - base.rgb * 0.5) * 0.6 * fr + (sL.rgb * u_accent2 - base.rgb * 0.5) * 0.6 * fr;

        // accent wash at the front
        float luma = dot(c.rgb, vec3(0.299, 0.587, 0.114));
        c.rgb = mix(c.rgb, u_accent * (0.25 + 1.1 * luma) * c.a, front * 0.8);

        // block grid lines
        vec2  m    = mod(local, cell);
        float grid = max(step(cell - max(1.0, s), m.x), step(cell - max(1.0, s), m.y));
        c.rgb += u_accent * grid * front * 0.45 * c.a;

        // blocks at the very edge flicker out
        if (d < 0.035 && hash12(blk + tick) > 0.55)
            c = vec4(u_accent * 0.9, 0.9) * base.a * step(0.7, hash12(blk * 1.3 + tick));

        // scanlines tinted toward the theme background
        float sl = mod(floor(v_px.y / max(1.0, 2.0 * s)), 2.0);
        c.rgb = mix(c.rgb, u_bgc * c.a, 0.25 * t * sl);
    }

    // the scan bar: a hot core line and a soft glow, only over the window
    if (t > 0.01 && t < 0.99) {
        float dy   = abs(local.y - barY * u_win.w);
        float core = exp(-dy / (1.2 * s));
        float glow = exp(-dy / (22.0 * s)) * 0.35;
        float on   = sampleWin(vec2(clamp(local.x / u_win.z, 0.0, 1.0), clamp(barY, 0.0, 1.0))).a;
        float a    = (core + glow) * on * (0.6 + 0.4 * hash12(vec2(floor(local.x / (4.0 * s)), tick)));
        c.rgb += mix(u_accent, vec3(1.0), core * 0.6) * a;
        c.a    = max(c.a, clamp(a, 0.0, 1.0) * 0.6);
    }

    fragColor = c;
}
)GLSL";

    // ── burn: a Compiz-style fire that climbs the window ───────────────────
    // A ragged burn line rises from the bottom edge. Above it the window
    // scorches and chars with a glowing rim; real turbulent flames rise off
    // the line (and past the top of the window), shedding sparks and smoke;
    // below it only a few dying embers remain.
    inline constexpr const char* BURN_FRAG = R"GLSL(
in vec2 v_px;

vec3 fireRamp(float i) {
    // black-body-ish: deep red -> orange -> yellow -> white core
    return clamp(vec3(1.9 * i, 1.75 * pow(i, 2.0), 1.4 * pow(i, 4.5)), 0.0, 1.6);
}

void main() {
    float t  = clamp(u_t, 0.0, 1.0);
    float s  = u_scale;
    float T  = u_time + u_seed * 37.0;
    float H  = min(0.36 * u_win.w, 210.0 * s) + 30.0 * s;   // flame height, px
    float xr = v_px.x - u_win.x;                            // px from left edge
    float wx = xr / u_win.z;

    // ragged burn line, window-normalized y, climbing from below the bottom
    float jag    = (fbm(vec2(xr / (170.0 * s), t * 1.5 + u_seed * 9.0)) - 0.5) * 0.16
                 + (vnoise(vec2(xr / (28.0 * s), T * 0.8)) - 0.5) * 0.03;
    float frontY = 1.06 - t * 1.22 + jag;
    float above  = (u_win.y + frontY * u_win.w) - v_px.y;   // px above the line

    float inX = smoothstep(-0.01, 0.03, wx) * smoothstep(-0.01, 0.03, 1.0 - wx);
    float env = smoothstep(0.0, 0.05, t) * (1.0 - smoothstep(0.9, 1.0, t));

    vec4 c = vec4(0.0);

    // ── the window itself ──
    if (above > -24.0 * s) {
        // heat shimmer just above the flames' base
        float heat = 1.0 - smoothstep(0.0, 1.4 * H, above);
        vec2  sh   = (vec2(vnoise(v_px / (22.0 * s) + vec2(0.0, T * 3.0)), vnoise(v_px / (22.0 * s) - vec2(T * 2.0, 0.0))) - 0.5) * 5.0 * s * heat * env;
        vec2  wuv  = (v_px + sh - u_win.xy) / u_win.zw;
        vec4  w    = sampleWin(wuv);

        if (above >= 0.0) {
            float n      = fbm(v_px / (38.0 * s) + u_seed * 3.0);
            float scorch = 1.0 - smoothstep(0.0, 150.0 * s, above + (n - 0.5) * 120.0 * s);
            float charZ  = 1.0 - smoothstep(0.0, 26.0 * s, above + (vnoise(v_px / (9.0 * s)) - 0.5) * 22.0 * s);
            w.rgb = mix(w.rgb, w.rgb * vec3(0.78, 0.52, 0.30), scorch * 0.85);   // browning
            w.rgb = mix(w.rgb, vec3(0.035, 0.02, 0.012) * w.a, charZ);           // char
            float rim = 1.0 - smoothstep(0.0, 5.0 * s, above);
            w.rgb += vec3(1.0, 0.45, 0.08) * rim * (0.9 + 0.6 * vnoise(v_px / (5.0 * s) + T * 6.0)) * w.a;
            c = w;
        } else {
            // just below the line: crumbling embers
            float crumb = step(0.58, vnoise(v_px / (4.5 * s) + u_seed));
            float life  = 1.0 - (-above) / (24.0 * s);
            float glow  = crumb * life * life * (0.6 + 0.4 * vnoise(v_px / (3.0 * s) + T * 9.0));
            c = vec4(vec3(1.0, 0.38, 0.06) * glow, glow * 0.9) * w.a;
        }
    }

    // ── flames ──
    float hN = above / H;
    if (env > 0.0 && hN > -0.08 && hN < 1.6 && inX > 0.0) {
        vec2  fp   = vec2(xr, above) / (58.0 * s);               // flame space, y up
        vec2  q    = vec2(fp.x, fp.y - T * 2.4);
        float n1   = fbm(q + u_seed * 5.0);
        float n2   = fbm(q * 2.1 + vec2(n1 * 1.6, -T * 1.4));
        // separate tongues: narrow columns of very different heights
        float tg   = fbm(vec2(fp.x * 1.25 + u_seed, T * 0.6));
        float tall = 0.18 + 1.5 * tg * tg;
        float f    = 1.0 - hN / tall + (n2 - 0.5) * 1.25;
        f -= (1.0 - smoothstep(0.0, 0.5, n1)) * 0.25;             // dark gaps between licks
        f *= smoothstep(-0.08, 0.04, hN);                         // rooted at the line
        float I    = smoothstep(0.0, 1.0, f);
        I = pow(I, 1.7) * inX * env;
        vec3  col  = fireRamp(I * 0.92);
        float a    = clamp(I * 0.7, 0.0, 1.0);
        c = vec4(col + c.rgb * (1.0 - a), a + c.a * (1.0 - a));

        // ── sparks ──
        for (int k = 0; k < 2; k++) {
            float fk   = float(k);
            float sz   = (16.0 + 10.0 * fk) * s;
            vec2  sp   = vec2(xr + sin(T * 2.0 + above / (30.0 * s) + fk) * 6.0 * s, above - T * (110.0 + 60.0 * fk) * s) / sz;
            vec2  cid  = floor(sp);
            float r    = hash12(cid + fk * 17.0 + u_seed);
            if (r > 0.90) {
                vec2  ctr  = vec2(hash12(cid + 3.1), hash12(cid + 7.7)) * 0.6 + 0.2;
                float dd   = length(fract(sp) - ctr) * sz / s;
                float life = 1.0 - smoothstep(0.1, 1.5, hN);
                float sp1  = smoothstep(1.8, 0.0, dd) * life * env * inX;
                c.rgb += vec3(1.0, 0.75, 0.35) * sp1 * 1.4;
                c.a    = max(c.a, sp1 * 0.8);
            }
        }
    }

    // ── smoke off the flame tips ──
    if (env > 0.0 && hN > 0.3 && hN < 2.6) {
        vec2  sp    = vec2(xr, above - T * 55.0 * s) / (110.0 * s);
        float sm    = fbm(sp + vec2(fbm(sp * 0.7 + T * 0.15), 0.0));
        float wide  = smoothstep(-0.08, 0.1, wx) * smoothstep(-0.08, 0.1, 1.0 - wx);
        float smoke = smoothstep(0.42, 0.8, sm) * smoothstep(0.3, 1.0, hN) * (1.0 - smoothstep(1.4, 2.6, hN)) * wide * env * 0.45;
        c = vec4(vec3(0.09, 0.085, 0.08) * smoke + c.rgb * (1.0 - smoke), smoke + c.a * (1.0 - smoke));
    }

    fragColor = c;
}
)GLSL";

    // ── lamp: magic-lamp / genie into a point ──────────────────────────────
    inline constexpr const char* LAMP_FRAG = R"GLSL(
in vec2 v_px;
void main() {
    float t = clamp(u_t, 0.0, 1.0);
    vec2  P = (v_px - u_win.xy) / u_win.zw;
    vec2  T = (u_target - u_win.xy) / u_win.zw;

    // always funnel "downward" in a local frame; mirror when the target is above
    bool up = T.y < 0.5;
    if (up) {
        P.y = 1.0 - P.y;
        T.y = 1.0 - T.y;
    }
    float TY = max(T.y, 1.0);
    if (P.y > TY) {
        fragColor = vec4(0.0);
        return;
    }

    float bend  = smoothstep(0.0, 0.5, t);
    float slide = smoothstep(0.25, 1.0, t);

    float k     = smoothstep(0.0, 1.0, clamp(P.y / TY, 0.0, 1.0));
    float f     = bend * k;
    float tw    = 15.0 * u_scale / u_win.z; // half-width of the funnel mouth
    float left  = mix(0.0, T.x - tw, f);
    float right = mix(1.0, T.x + tw, f);

    float u = (P.x - left) / max(right - left, 1e-4);
    float v = P.y - slide * TY;
    if (up)
        v = 1.0 - v;

    fragColor = sampleWin(vec2(u, v)) * (1.0 - smoothstep(0.8, 1.0, t));
}
)GLSL";

    // ── shatter: 3D glass shards ────────────────────────────────────────────
    // Every shard is a thin glass prism (front, back, edge walls). After the
    // pane cracks, a shockwave from the impact point sends the shards
    // tumbling around random 3D axes, toward the viewer in perspective and
    // down under gravity. Faces are lit (diffuse + specular glint + fresnel
    // sheen); back faces read as tinted glass, edges as bright glass rims.
    inline constexpr const char* SHATTER_VERT = R"GLSL(#version 300 es
precision highp float;
uniform mat3  proj;     // maps window-normalized 0..1 onto u_win
uniform vec4  u_win;
uniform float u_t;
uniform float u_scale;
uniform vec2  u_impact; // window-normalized
in vec2  a_corner;
in vec2  a_center;
in float a_rand;
in vec3  a_bary;
in float a_z;     // +1 front face, -1 back face
in float a_kind;  // 0 front, 1 back, 2 edge wall
in vec2  a_sideN; // outward normal of an edge wall (px space)
out vec2  v_wuv;
out float v_alpha;
out vec3  v_bary;
out vec3  v_n;
out vec3  v_view;
out float v_kind;
out float v_vis;

float h1(float x) {
    return fract(sin(x * 127.1 + 3.7) * 43758.5453);
}

vec3 rot(vec3 p, vec3 ax, float a) {
    float c = cos(a), s = sin(a);
    return p * c + cross(ax, p) * s + ax * dot(ax, p) * (1.0 - c);
}

void main() {
    vec2  sz   = u_win.zw;
    float s    = u_scale;
    vec2  cpx  = a_center * sz;
    vec2  dir  = cpx - u_impact * sz;
    float dist = length(dir);
    dir = dist > 0.001 ? dir / dist : vec2(0.0, -1.0);

    // shockwave: shards near the impact let go first
    float delay = clamp(dist / length(sz), 0.0, 1.0) * 0.35;
    float lt    = clamp((u_t - delay) / (1.0 - delay), 0.0, 1.0);

    vec3  ax   = normalize(vec3(h1(a_rand * 3.1) - 0.5, h1(a_rand * 7.3) - 0.5, (h1(a_rand * 11.7) - 0.5) * 0.5) + 1e-4);
    float spin = (2.5 + 6.0 * h1(a_rand * 5.9)) * (h1(a_rand * 2.3) > 0.5 ? 1.0 : -1.0);

    float thick = 4.5 * s;
    vec3  P = vec3((a_corner - a_center) * sz, a_z * thick * 0.5);
    vec3  N = a_kind < 0.5 ? vec3(0.0, 0.0, 1.0) : (a_kind < 1.5 ? vec3(0.0, 0.0, -1.0) : vec3(a_sideN, 0.0));
    P = rot(P, ax, spin * lt);
    N = rot(N, ax, spin * lt);

    float speed = (0.25 + 0.6 * a_rand) * length(sz) * 0.9;
    vec3  C = vec3(cpx + dir * speed * lt + vec2(0.0, 1500.0 * s) * lt * lt,
                   (120.0 + 520.0 * h1(a_rand * 4.4)) * s * lt);
    vec3  W = C + P; // px, z toward the viewer

    // perspective, vanishing point at the window center
    float D   = max(length(sz) * 1.2, 900.0 * s);
    vec2  vp  = 0.5 * sz;
    float k   = D / max(D - W.z, 0.2 * D);
    vec2  scr = vp + (W.xy - vp) * k;
    gl_Position = vec4(proj * vec3(scr / sz, 1.0), 1.0);

    vec3 cam = vec3(vp, D);
    v_vis   = dot(N, cam - W);
    v_n     = N;
    v_view  = normalize(cam - W);
    v_wuv   = a_corner;
    v_bary  = a_bary;
    v_kind  = a_kind;
    v_alpha = 1.0 - smoothstep(0.6, 1.0, lt);
}
)GLSL";

    inline constexpr const char* SHATTER_FRAG = R"GLSL(
in vec2  v_wuv;
in float v_alpha;
in vec3  v_bary;
in vec3  v_n;
in vec3  v_view;
in float v_kind;
in float v_vis;
void main() {
    if (v_vis <= 0.0)
        discard; // facing away: the prism's other side draws instead

    vec3  n    = normalize(v_n);
    vec3  V    = normalize(v_view);
    vec3  L    = normalize(vec3(-0.45, -0.65, 0.6)); // light from the upper left
    float diff = max(dot(n, L), 0.0);
    float spec = pow(max(dot(n, normalize(L + V)), 0.0), 48.0);
    float fres = pow(1.0 - max(dot(n, V), 0.0), 3.0);

    vec4 c = sampleWin(v_wuv);

    if (v_kind < 0.5) {
        float edgeD = min(min(v_bary.x, v_bary.y), v_bary.z);
        float crack = (1.0 - smoothstep(0.0, 0.03, edgeD)) * smoothstep(0.0, 0.02, u_t) * (1.0 - smoothstep(0.12, 0.3, u_t));
        float bevel = (1.0 - smoothstep(0.0, 0.07, edgeD)) * smoothstep(0.02, 0.1, u_t);
        c.rgb = c.rgb * (0.72 + 0.4 * diff) + vec3(0.9, 0.95, 1.0) * (spec * 1.3 + fres * 0.35 + crack * 0.85 + bevel * 0.2) * c.a;
    } else if (v_kind < 1.5) {
        c.rgb = c.rgb * 0.35 + vec3(0.55, 0.7, 0.75) * (0.12 + spec) * c.a;
    } else {
        float a = c.a * 0.8;
        c = vec4(mix(vec3(0.55, 0.7, 0.74), vec3(1.0), clamp(spec * 1.5 + diff * 0.35, 0.0, 1.0)) * a, a);
    }

    fragColor = c * v_alpha;
}
)GLSL";

    // ── snow ────────────────────────────────────────────────────────────────
    // Layers far -> near. Per layer: cell size, flake radius, alpha, kind
    // (0 soft disc, -1 six-armed crystal, 1 out-of-focus bokeh) and its own
    // accumulated drift (fall + wind), computed on the CPU so it never jumps.
    inline constexpr const char* SNOW_FRAG = R"GLSL(
in vec2 v_px;
uniform int   u_layers;
uniform vec4  u_layer[8];
uniform vec2  u_off[8];
uniform float u_density;
uniform float u_swayT;
void main() {
    vec4 acc = vec4(0.0);
    for (int i = 0; i < 8; i++) {
        if (i >= u_layers)
            break;
        vec4  L    = u_layer[i];
        float cell = L.x;
        vec2  q    = v_px - u_off[i];
        vec2  cid  = floor(q / cell);
        vec2  key  = mod(cid, 1000.0);              // drift wraps every 1000 cells
        float fi   = float(i);
        float r    = hash12(key + fi * 31.7);
        if (r > u_density)
            continue;

        vec2  j  = vec2(hash12(key + 5.3 + fi), hash12(key + 9.1 + fi));
        vec2  c  = (0.18 + 0.64 * j) * cell;
        float ph = r * 43.98;
        c.x += sin(u_swayT * (0.5 + 0.8 * j.y) + ph) * cell * 0.11;
        c.y += sin(u_swayT * (0.8 + 0.6 * j.x) + ph * 1.3) * cell * 0.03;

        vec2  d    = (q - cid * cell) - c;
        float dist = length(d);
        float size = L.y * (0.65 + 0.7 * j.x);
        float a;
        if (L.w > 0.5) {
            // out-of-focus flake right in front of the "lens"
            a = (1.0 - smoothstep(size * 0.25, size, dist)) * 0.8;
        } else if (L.w < -0.5) {
            // slowly turning six-armed crystal with side branches and a core
            float ang  = atan(d.y, d.x) + u_swayT * (j.y - 0.5) * 0.9 + r * 6.28;
            float arms = pow(abs(cos(3.0 * ang)), 12.0);
            float twig = pow(abs(cos(9.0 * ang)), 10.0) * smoothstep(size * 0.25, size * 0.55, dist) * (1.0 - smoothstep(size * 0.55, size * 0.8, dist));
            float rr   = size * (0.22 + 0.78 * max(arms, twig * 0.6));
            a = smoothstep(rr + 0.9 * u_scale, rr - 0.3 * u_scale, dist);
            a = max(a, 1.0 - smoothstep(size * 0.12, size * 0.28, dist));
        } else {
            a = 1.0 - smoothstep(size * 0.45, size, dist);
        }
        a *= L.z;
        acc = vec4(vec3(0.93, 0.96, 1.0) * a, a) + acc * (1.0 - a);
    }
    fragColor = acc;
}
)GLSL";

    // Snow settling on a window's top edge (or, with u_rnd < 0, the ground).
    // u_cap: x, top y, width, - (outer edge of the border); px. The snow sits
    // on the window's real outline, rounded corners included (Hyprland's
    // corners are superellipses of power u_rpow), and thins out where that
    // outline gets steep, as snow slides off a slope.
    inline constexpr const char* CAP_FRAG = R"GLSL(
in vec2 v_px;
uniform vec4  u_cap;
uniform float u_h;      // drift height on the flat, px
uniform float u_rnd;    // outer corner radius, px; < 0: flat ground
uniform float u_rpow;   // corner rounding power
uniform float u_ns;     // drift noise scale, px

// how far below the top edge the outline is at x (0 on the flat top)
float drop(float x) {
    if (u_rnd <= 0.0)
        return 0.0;
    float r  = u_rnd;
    float dx = max(max(r - x, x - (u_cap.z - r)), 0.0);
    if (dx <= 0.0)
        return 0.0;
    dx = min(dx, r);
    return r - r * pow(max(1.0 - pow(dx / r, u_rpow), 0.0), 1.0 / u_rpow);
}

void main() {
    float s = u_scale;
    float x = v_px.x - u_cap.x;
    float w = u_cap.z;
    if (u_rnd >= 0.0 && (x < 0.0 || x > w)) {
        fragColor = vec4(0.0);
        return;
    }

    float d0    = drop(x);
    float slope = abs(drop(x + 1.0) - drop(x - 1.0)) * 0.5;
    float level = 1.0 / sqrt(1.0 + slope * slope);         // 1 on top, 0 on a wall
    float stick = u_rnd < 0.0 ? 1.0 : smoothstep(0.74, 0.995, level);

    float n     = fbm(vec2(x / u_ns + u_seed * 10.0, 0.0));
    float n2    = vnoise(vec2(x / (7.0 * s) + u_seed * 3.0, 1.0));
    float h     = u_h * (0.5 + 0.65 * n + 0.12 * n2) * stick;
    // on the shoulder the drift rounds over the corner a little
    h += u_h * 0.08 * stick * (1.0 - stick) * 4.0;

    float above = (u_cap.y + d0) - v_px.y;                  // px above the outline
    if (h < 0.6 * s || above < -1.2 * s) {
        fragColor = vec4(0.0);
        return;
    }
    float inside = smoothstep(h + 0.8 * s, h - 0.6 * s, above) * smoothstep(-1.2 * s, 0.0, above);
    float k      = clamp(above / h, 0.0, 1.0);
    vec3  col    = mix(vec3(0.70, 0.77, 0.88), vec3(0.97, 0.985, 1.0), smoothstep(0.0, 0.85, k));
    float glint  = step(0.988, hash12(floor(v_px / (2.0 * s)) + floor(u_time * 2.5))) * smoothstep(0.3, 1.0, k);
    col += glint * 0.7;
    fragColor = vec4(col, 1.0) * inside * 0.97;
}
)GLSL";

    // ── rain ────────────────────────────────────────────────────────────────
    // Streaks in layers far -> near. Drops fall along the slant, so in
    // sheared space (x - slant*y) they only move down: one offset per layer.
    // u_rlayer: cell w, cell h, streak length, width (px); u_ralpha: alpha.
    inline constexpr const char* RAIN_FRAG = R"GLSL(
in vec2 v_px;
uniform int   u_layers;
uniform vec4  u_rlayer[6];
uniform float u_ralpha[6];
uniform float u_roff[6];
uniform float u_density;
uniform float u_slant;
uniform float u_flash;  // lightning, 0..1
uniform float u_mist;   // low haze, 0..1
uniform vec4  u_area;   // monitor box, px
uniform int   u_streaks;
void main() {
    vec4 acc = vec4(0.0);
    vec2 sp  = vec2(v_px.x - u_slant * v_px.y, v_px.y);
    float slantLen = sqrt(1.0 + u_slant * u_slant);

    if (u_streaks == 1) {
        for (int i = 0; i < 6; i++) {
            if (i >= u_layers)
                break;
            vec4  L   = u_rlayer[i];
            vec2  q   = vec2(sp.x, sp.y - u_roff[i]);
            vec2  cid = floor(q / L.xy);
            vec2  key = mod(cid, 1000.0);
            float fi  = float(i);
            float r   = hash12(key + fi * 17.3);
            if (r > u_density)
                continue;
            vec2  j    = vec2(hash12(key + 3.7 + fi), hash12(key + 8.9 + fi));
            vec2  loc  = q - cid * L.xy;
            float cx   = (0.15 + 0.7 * j.x) * L.x;
            float y0   = j.y * (L.y - L.z);
            float dx   = abs(loc.x - cx) / slantLen;
            float along = (loc.y - y0) / L.z;                  // 0 tail .. 1 head
            if (along < 0.0 || along > 1.0)
                continue;
            float w    = L.w * (0.6 + 0.5 * along);
            float a    = (1.0 - smoothstep(w * 0.35, w, dx)) * smoothstep(0.0, 0.7, along) * u_ralpha[i];
            a *= 0.75 + 0.5 * hash12(key + 1.3);
            acc = vec4(vec3(0.78, 0.84, 0.93) * a, a) + acc * (1.0 - a);
        }
    }

    // low haze where the rain hits the ground
    float fromBottom = (u_area.y + u_area.w) - v_px.y;
    float haze = u_mist * (1.0 - smoothstep(0.0, 160.0 * u_scale, fromBottom)) * (0.75 + 0.25 * vnoise(vec2(v_px.x / (90.0 * u_scale) - u_time * 0.4, u_time * 0.2)));
    acc = vec4(vec3(0.62, 0.68, 0.76) * haze, haze) + acc * (1.0 - haze);

    // lightning: a cold flash with a brighter sky
    float sky = 1.0 - smoothstep(0.0, u_area.w, v_px.y - u_area.y) * 0.6;
    float fl  = u_flash * sky * 0.45;
    acc = vec4(vec3(0.82, 0.87, 1.0) * fl, fl) + acc * (1.0 - fl);

    fragColor = acc;
}
)GLSL";

    // Rain splashes along a surface: the ground (u_rnd < 0) or a window top.
    // u_cap: x, surface y, width; each lane has its own rhythm: a flattened
    // crown ring plus two droplets thrown up on little arcs.
    inline constexpr const char* SPLASH_FRAG = R"GLSL(
in vec2 v_px;
uniform vec4  u_cap;
uniform float u_density;
uniform float u_rnd;
void main() {
    float s    = u_scale;
    float x    = v_px.x - u_cap.x;
    float lane = 26.0 * s;
    vec4  acc  = vec4(0.0);
    if (x < 0.0 || x > u_cap.z) {
        fragColor = acc;
        return;
    }
    // keep splashes off the rounded corners of windows
    float edge = u_rnd < 0.0 ? 1.0 : smoothstep(u_rnd * 0.6, u_rnd * 0.6 + 4.0 * s, min(x, u_cap.z - x));

    for (int k = -1; k <= 1; k++) {
        float id = floor(x / lane) + float(k);
        float h  = hash12(vec2(id, u_seed * 7.0));
        if (h > u_density * 1.1)
            continue;
        float period = 0.45 + 0.9 * hash12(vec2(id, 3.1));
        float cyc    = u_time / period + hash12(vec2(id, 9.4));
        float t      = fract(cyc);
        float n      = floor(cyc);
        float cx     = (id + 0.2 + 0.6 * hash12(vec2(id, n))) * lane;
        vec2  d      = vec2(x - cx, v_px.y - u_cap.y);
        float big    = 0.7 + 0.6 * hash12(vec2(id, n + 0.5));

        // a flat ripple lying on the surface
        float R    = (1.5 + 8.0 * t) * s * big;
        float e    = length(vec2(d.x, (d.y + 1.0 * s) * 5.0));
        float ring = (1.0 - smoothstep(0.3 * s, 1.1 * s, abs(e - R))) * pow(1.0 - t, 2.0) * step(d.y, 0.5 * s);
        float a    = ring * 0.35;

        // two droplets on arcs
        for (int m = 0; m < 2; m++) {
            float side = m == 0 ? -1.0 : 1.0;
            float vx   = side * (40.0 + 40.0 * hash12(vec2(id + float(m), n))) * s * big;
            float vy   = (55.0 + 30.0 * hash12(vec2(id, n + float(m) * 2.0))) * s * big;
            float tt   = t * 0.35;
            vec2  pp   = vec2(cx + vx * tt, u_cap.y - 1.0 * s - (vy * tt - 420.0 * s * tt * tt));
            float dd   = length(vec2(x, v_px.y) - pp);
            float live = step(0.04, t) * (1.0 - smoothstep(0.35, 0.6, t));
            a = max(a, (1.0 - smoothstep(0.2 * s, 0.9 * s, dd)) * live * 0.55);
        }
        acc = max(acc, vec4(vec3(0.85, 0.9, 0.97) * a, a));
    }
    fragColor = acc * edge;
}
)GLSL";

    // ── matrix digital rain ─────────────────────────────────────────────────
    // `tex` is an 8x8 glyph atlas (white, alpha = coverage, mipmapped).
    // Layers far -> near: u_mlayer = cell w, cell h (px), alpha, speed (rows/s).
    // Each column carries two independent streams: a bright head and a
    // fading trail whose glyphs keep changing; mip-biased samples give glow.
    inline constexpr const char* MATRIX_FRAG = R"GLSL(
in vec2 v_px;
uniform int   u_layers;
uniform vec4  u_mlayer[3];
uniform float u_density;
uniform vec3  u_mcolor;
uniform float u_dim;
uniform vec4  u_area;

float glyphAt(vec2 luv, float idx, float bias) {
    vec2 cell = vec2(mod(idx, 8.0), floor(idx / 8.0));
    vec2 uv   = (cell + clamp(luv, 0.02, 0.98)) / 8.0;
    return texture(tex, uv, bias).a;
}

void main() {
    vec4 acc = vec4(0.0, 0.0, 0.0, u_dim);
    vec3 headCol = mix(u_mcolor, vec3(1.0), 0.78);

    for (int i = 0; i < 3; i++) {
        if (i >= u_layers)
            break;
        vec4  L     = u_mlayer[i];
        vec2  p     = v_px - u_area.xy;
        float col   = floor(p.x / L.x);
        float row   = floor(p.y / L.y);
        vec2  luv   = vec2(fract(p.x / L.x), fract(p.y / L.y));
        float rows  = u_area.w / L.y;
        float fi    = float(i) * 13.7;

        float bright = 0.0, head = 0.0;
        for (int k = 0; k < 2; k++) {
            float fk = float(k) * 5.3 + fi;
            if (hash12(vec2(col, fk + u_seed)) > u_density)
                continue;
            float speed  = L.w * (0.55 + 0.9 * hash12(vec2(col, fk + 1.1)));
            float len    = 6.0 + 26.0 * hash12(vec2(col, fk + 2.2));
            float period = rows + len + 10.0 + 50.0 * hash12(vec2(col, fk + 3.3));
            float hd     = mod(u_time * speed + hash12(vec2(col, fk + 4.4)) * period, period);
            float d      = floor(hd) - row;   // rows behind the head
            if (d < 0.0 || d >= len)
                continue;
            float b = pow(1.0 - d / len, 1.6);
            if (b > bright) {
                bright = b;
                head   = d < 1.0 ? 1.0 : 0.0;
            }
        }
        if (bright <= 0.0)
            continue;

        // glyphs: the head changes fast, the trail now and then
        float rate  = head > 0.5 ? 18.0 : 0.4 + 3.0 * pow(hash12(vec2(col, row) + fi), 3.0);
        float idx   = floor(hash12(vec2(col * 1.3 + fi, row + floor(u_time * rate + hash12(vec2(row, col))) * 7.1)) * 64.0);
        float g     = glyphAt(luv, idx, 0.0);
        float glow  = glyphAt(luv, idx, 2.5);

        vec3  c     = mix(u_mcolor * (0.35 + 0.65 * bright), headCol, head);
        float a     = clamp(g * (0.25 + 0.75 * bright) + glow * 0.35 * (bright + head), 0.0, 1.0) * L.z;
        acc = vec4(c * a, a) + acc * (1.0 - a);
    }
    fragColor = acc;
}
)GLSL";

    // ── unfold: a panel slides out from under the bar ───────────────────────
    // u_target.x: the bar edge (target px, y), u_target.y: +1 when the panel
    // opens downward from a top bar, -1 upward from a bottom bar. Nothing
    // shows on the bar's side of the edge; the content travels out with a
    // small overshoot, narrows slightly as if tilted back, and fades in.
    inline constexpr const char* UNFOLD_FRAG = R"GLSL(
in vec2 v_px;

float easeOutBack(float x) {
    const float c1 = 0.7;
    const float c3 = c1 + 1.0;
    return 1.0 + c3 * pow(x - 1.0, 3.0) + c1 * pow(x - 1.0, 2.0);
}

void main() {
    float t    = clamp(u_t, 0.0, 1.0);
    float p    = easeOutBack(1.0 - t);          // 0 hidden .. 1 in place (overshoots)
    float dir  = u_target.y;
    float edge = u_target.x;
    float side = (v_px.y - edge) * dir;         // px on the panel's side of the bar
    if (side < 0.0) {
        fragColor = vec4(0.0);
        return;
    }

    float travel = min(u_win.w * 0.6, 170.0 * u_scale);
    vec2  sp     = v_px;
    sp.y += (1.0 - p) * travel * dir;           // content still tucked toward the bar

    float cx      = u_win.x + u_win.z * 0.5;
    float squeeze = mix(0.9, 1.0, clamp(p, 0.0, 1.0));
    sp.x          = cx + (sp.x - cx) / squeeze;

    vec4  c    = sampleWin((sp - u_win.xy) / u_win.zw);
    float a    = smoothstep(0.0, 0.45, clamp(p, 0.0, 1.0));
    float lip  = smoothstep(0.0, 5.0 * u_scale, side);   // soft edge at the bar
    fragColor  = c * a * lip;
}
)GLSL";

    // ── ambient scenes ──────────────────────────────────────────────────────
    // u_mode: 1 autumn leaves, 2 cherry blossoms, 3 fireflies, 4 starfield,
    // 5 aurora (with faint stars). Layers go far -> near; u_alayer[i] is
    // (cell px, item radius px, alpha, edge softness px) and u_aoff[i] the
    // layer's accumulated drift, wrapped on the CPU at AWRAP cells so cell
    // ids (hashed mod AWRAP) stay seamless.
    inline constexpr const char* AMBIENT_FRAG = R"GLSL(
in vec2 v_px;
uniform int   u_mode;
uniform int   u_layers;
uniform vec4  u_alayer[6];
uniform vec2  u_aoff[6];
uniform vec4  u_area;
uniform float u_amount;
uniform float u_dim;

const float AWRAP = 512.0;

vec2 rot2(vec2 p, float a) {
    float c = cos(a), s = sin(a);
    return vec2(c * p.x - s * p.y, s * p.x + c * p.y);
}

// pointed oval along y, tips at y = +-1, half width w
float leafSdf(vec2 q) {
    const float w = 0.56;
    float r = 0.5 * (w + 1.0 / w);
    float o = 0.5 * (1.0 / w - w);
    return length(vec2(abs(q.x) + o, q.y)) - r;
}

// a rounded petal with the notch at its tip
float petalSdf(vec2 q) {
    float d     = (length(q / vec2(0.62, 1.0)) - 1.0) * 0.62;
    float notch = length(q - vec2(0.0, 1.08)) - 0.17;
    return max(d, -notch);
}

vec4 fallItem(vec2 px, int i, bool blossom) {
    vec4  L    = u_alayer[i];
    float cell = L.x, size = L.y;
    vec2  p    = px - u_aoff[i];
    vec2  id   = floor(p / cell);
    vec2  idw  = mod(id, AWRAP);
    float h    = hash12(idw + float(i) * 17.31);
    if (h > u_amount)
        return vec4(0.0);
    float h2 = hash12(idw * 1.7 + 3.1 + float(i));
    float h3 = hash12(idw * 2.3 + 7.7);
    float h4 = hash12(idw * 0.7 + 11.0);
    float t  = u_time;

    vec2  c    = (id + 0.5) * cell + (vec2(h3, h4) - 0.5) * cell * 0.16;
    float sway = sin(t * (0.5 + h2 * 0.6) + h3 * 6.2832);
    c.x += sway * cell * 0.17;

    vec2  q    = (p - c) / size;
    float spin = (0.3 + h2 * 1.1) * (h4 < 0.5 ? -1.0 : 1.0);
    q          = rot2(q, t * spin + h * 40.0 + sway * 0.7);
    float flip = cos(t * (0.7 + h3 * 1.4) + h2 * 6.2832); // tumbling in 3D
    float fx   = max(abs(flip), 0.1);
    q.x /= fx;

    float d;
    vec3  col;
    if (!blossom) {
        float wavy = step(0.55, h4) * 0.08 * abs(sin(atan(q.y, q.x) * 4.0 + h * 9.0));
        d          = leafSdf(q) + wavy;
        int   k    = int(h2 * 3.999);
        col        = k == 0 ? vec3(0.80, 0.17, 0.07) : k == 1 ? vec3(0.94, 0.43, 0.09) : k == 2 ? vec3(0.95, 0.70, 0.18) : vec3(0.56, 0.29, 0.10);
        col *= 0.8 + 0.3 * (0.5 - 0.5 * q.y);                                  // lighter toward the tip
        col  = mix(col, col * 0.55, smoothstep(0.07, 0.0, abs(q.x) * fx) * 0.7); // midrib
        float vein = smoothstep(0.08, 0.0, abs(fract(q.y * 2.6 + abs(q.x) * 1.6) - 0.5) - 0.42);
        col *= 1.0 - vein * 0.12;
        float stem = max(abs(q.x * fx) - 0.05, abs(q.y + 1.18) - 0.22);
        d          = min(d, stem);
    } else {
        d   = petalSdf(q);
        col = mix(vec3(1.0, 0.70, 0.80), vec3(1.0, 0.93, 0.96), h2);
        col = mix(col, vec3(0.93, 0.45, 0.60), smoothstep(0.1, -1.0, q.y) * 0.45);
    }
    col *= flip < 0.0 ? 0.72 : 1.0; // the back is darker
    col *= 0.82 + 0.18 * fx;

    float aa = (1.0 + L.w) / size;
    float a  = smoothstep(aa, -aa, d) * L.z;
    return vec4(col * a, a);
}

vec4 firefly(vec2 px, int i) {
    vec4  L    = u_alayer[i];
    float cell = L.x, size = L.y;
    vec2  p    = px - u_aoff[i];
    vec2  id0  = floor(p / cell);
    vec4  acc  = vec4(0.0);
    float t    = u_time;
    for (int dy = -1; dy <= 1; dy++) {
        for (int dx = -1; dx <= 1; dx++) {
            vec2  id  = id0 + vec2(float(dx), float(dy));
            vec2  idw = mod(id, AWRAP);
            float h   = hash12(idw + float(i) * 9.1);
            if (h > u_amount)
                continue;
            float h2 = hash12(idw * 1.3 + 2.0), h3 = hash12(idw * 2.1 + 5.0);
            vec2  w  = vec2(sin(t * (0.21 + h2 * 0.2) + h3 * 6.28) + 0.5 * sin(t * (0.53 + h3 * 0.3) + h * 9.0),
                            cos(t * (0.17 + h3 * 0.2) + h2 * 6.28) + 0.5 * cos(t * (0.41 + h2 * 0.3) + h * 7.0));
            vec2  c  = (id + 0.5) * cell + w * cell * 0.28;
            vec2  d  = p - c;
            float r2 = dot(d, d);
            float ph    = fract(t * (0.16 + h2 * 0.12) + h3);
            float blink = smoothstep(0.0, 0.1, ph) * smoothstep(0.55, 0.2, ph);
            blink       = max(blink, 0.08);
            float core  = exp(-r2 / (size * size * 0.5));
            float halo  = exp(-r2 / (size * size * 14.0)) * 0.55;
            float a     = (core * 1.6 + halo) * blink * L.z;
            acc.rgb += vec3(0.78, 1.0, 0.30) * a + vec3(1.0, 1.0, 0.85) * core * blink * 0.8 * L.z;
            acc.a += a * 0.3;
        }
    }
    return acc;
}

vec3 starfield(vec2 px) {
    vec3  acc = vec3(0.0);
    float t   = u_time;
    for (int i = 0; i < 6; i++) {
        if (i >= u_layers)
            break;
        vec4  L    = u_alayer[i];
        float cell = L.x;
        vec2  p    = px - u_aoff[i];
        vec2  id   = floor(p / cell);
        vec2  idw  = mod(id, AWRAP);
        float h    = hash12(idw + float(i) * 5.3);
        if (h > u_amount)
            continue;
        float h2 = hash12(idw * 1.9 + 1.0), h3 = hash12(idw * 3.1 + 4.0);
        vec2  c  = (id + 0.3 + 0.4 * vec2(h2, h3)) * cell;
        vec2  d  = p - c;
        float b  = pow(hash12(idw * 3.7 + 1.0), 3.0);
        float tw = 0.7 + 0.3 * sin(t * (1.0 + h2 * 3.0) + h3 * 20.0);
        float r  = L.y * (0.6 + b);
        float core = exp(-dot(d, d) / (r * r));
        vec2  ad   = abs(d);
        float spikes = b > 0.55 ? (exp(-ad.x / (r * 0.35)) * exp(-ad.y / (r * 5.0)) + exp(-ad.y / (r * 0.35)) * exp(-ad.x / (r * 5.0))) * 0.45 : 0.0;
        vec3  tint   = mix(vec3(0.70, 0.80, 1.0), vec3(1.0, 0.90, 0.75), h2);
        acc += tint * (core + spikes) * (0.35 + b) * tw * L.z;
    }

    // a shooting star now and then
    const float W   = 9.0;
    float       k   = floor(t / W);
    float       hk  = hash12(vec2(k, 3.7));
    float       ts  = t - k * W;
    float       DUR = 0.9;
    if (hk < 0.55 && ts < DUR) {
        vec2  start = u_area.xy + u_area.zw * vec2(0.15 + 0.7 * hash12(vec2(k, 1.1)), 0.05 + 0.3 * hash12(vec2(k, 2.2)));
        vec2  dir   = normalize(vec2(hash12(vec2(k, 4.4)) < 0.5 ? -1.0 : 1.0, 0.45));
        float len   = 220.0 * u_scale;
        vec2  head  = start + dir * ts * 950.0 * u_scale;
        vec2  rel   = px - head;
        float along = -dot(rel, dir);
        float perp  = abs(dot(rel, vec2(-dir.y, dir.x)));
        if (along > -3.0 * u_scale && along < len) {
            float fade = 1.0 - ts / DUR;
            float tail = pow(1.0 - clamp(along / len, 0.0, 1.0), 2.0);
            acc += vec3(0.9, 0.95, 1.0) * exp(-perp * perp / (2.0 * u_scale * u_scale)) * tail * fade * 1.4;
        }
    }
    return acc;
}

vec3 aurora(vec2 px) {
    vec2  uv  = (px - u_area.xy) / u_area.w; // in screen heights, y down
    vec3  acc = vec3(0.0);
    float t   = u_time;
    for (int k = 0; k < 3; k++) {
        float fk    = float(k);
        float x     = uv.x * (1.1 + fk * 0.35) + fk * 3.7;
        float base  = 0.30 + fk * 0.07 + 0.2 * (fbm(vec2(x * 1.2 + t * 0.02, fk * 5.0)) - 0.5) + 0.05 * sin(x * 3.0 + t * 0.12 + fk);
        float above = base - uv.y; // > 0 above the curtain's lower edge
        if (above < -0.03)
            continue;
        float edge  = smoothstep(-0.02, 0.012, above);
        float vert  = exp(-max(above, 0.0) / (0.24 + 0.1 * fk) * 2.2);
        float rays  = 0.5 + 0.5 * fbm(vec2(x * 26.0 + t * 0.22, fk * 3.0 + t * 0.05));
        rays *= 0.72 + 0.28 * sin(x * 85.0 + fbm(vec2(x * 6.0, t * 0.1)) * 6.0);
        float shimmer = 0.75 + 0.25 * sin(t * 0.6 + x * 5.0 + fk * 2.0);
        float I       = edge * vert * rays * shimmer * (0.9 - fk * 0.22);
        vec3  col     = mix(vec3(0.15, 1.0, 0.55), vec3(0.2, 0.75, 1.0), smoothstep(0.0, 0.18, above));
        col           = mix(col, vec3(0.72, 0.3, 1.0), smoothstep(0.12, 0.36, above));
        col += vec3(0.6, 1.0, 0.7) * exp(-max(above, 0.0) * 55.0) * 0.35;
        acc += col * I;
    }
    return acc * (0.45 + 0.75 * u_amount);
}

void main() {
    vec2 px = v_px;
    if (u_mode == 1 || u_mode == 2) {
        vec4 c = vec4(0.0);
        for (int i = 0; i < 6; i++) {
            if (i >= u_layers)
                break;
            vec4 it = fallItem(px, i, u_mode == 2);
            c       = it + c * (1.0 - it.a);
        }
        fragColor = c;
        return;
    }
    if (u_mode == 3) {
        vec4 c = vec4(0.0);
        for (int i = 0; i < 6; i++) {
            if (i >= u_layers)
                break;
            c += firefly(px, i);
        }
        fragColor = vec4(c.rgb, clamp(c.a, 0.0, 1.0));
        return;
    }
    float yN  = clamp((px.y - u_area.y) / u_area.w, 0.0, 1.0);
    float dim = u_dim * (1.0 - 0.6 * yN); // a darker sky up top
    vec3  c   = starfield(px) * (u_mode == 5 ? 0.55 : 1.0);
    if (u_mode == 5)
        c += aurora(px);
    fragColor = vec4(c, dim);
}
)GLSL";

    // ── cursor: sparkle trail ───────────────────────────────────────────────
    inline constexpr const char* SPARKLE_FRAG = R"GLSL(
in vec2 v_px;
uniform int  u_n;
uniform vec4 u_pts[64]; // x, y target px, life 1 -> 0, size px
uniform vec2 u_ptr[64]; // white mix, rotation
void main() {
    vec3 acc = vec3(0.0);
    for (int i = 0; i < 64; i++) {
        if (i >= u_n)
            break;
        vec4  P = u_pts[i];
        vec2  d = v_px - P.xy;
        float r = P.w * (0.35 + 0.65 * P.z);
        if (abs(d.x) > r * 5.0 || abs(d.y) > r * 5.0)
            continue;
        float c = cos(u_ptr[i].y), s = sin(u_ptr[i].y);
        d       = vec2(c * d.x - s * d.y, s * d.x + c * d.y);
        float core = exp(-dot(d, d) / (r * r * 0.12));
        vec2  a    = abs(d);
        float ray  = exp(-a.x / (r * 0.10)) * exp(-a.y / (r * 1.3)) + exp(-a.y / (r * 0.10)) * exp(-a.x / (r * 1.3));
        float life = P.z * P.z;
        vec3  col  = mix(u_accent, vec3(1.0, 0.96, 0.85), u_ptr[i].x);
        acc += (col * ray * 0.9 + vec3(1.0) * core) * life;
    }
    fragColor = vec4(acc, 0.0); // additive
}
)GLSL";

    // ── cursor: find-my-pointer rings, shrinking onto the pointer ───────────
    inline constexpr const char* RING_FRAG = R"GLSL(
in vec2 v_px;
uniform vec2 u_c;
void main() {
    float r   = length(v_px - u_c);
    vec3  acc = vec3(0.0);
    for (int j = 0; j < 3; j++) {
        float k = clamp(u_t * 1.3 - float(j) * 0.15, 0.0, 1.0);
        if (k <= 0.0 || k >= 1.0)
            continue;
        float e = 1.0 - pow(1.0 - k, 3.0);
        float R = mix(150.0, 16.0, e) * u_scale;
        float w = mix(4.0, 2.0, e) * u_scale;
        float a = smoothstep(0.0, 0.12, k) * (1.0 - k * k);
        acc += mix(u_accent, vec3(1.0), 0.3) * exp(-pow((r - R) / w, 2.0)) * a;
    }
    acc += u_accent * exp(-r * r / (900.0 * u_scale * u_scale)) * 0.25 * (1.0 - u_t);
    fragColor = vec4(acc, 0.0);
}
)GLSL";

    // ── cursor: firepaint ───────────────────────────────────────────────────
    inline constexpr const char* FIREPAINT_FRAG = R"GLSL(
in vec2 v_px;
uniform int   u_n;
uniform vec4  u_fire[96]; // x, y target px, age s, seed
uniform float u_life;
vec3 fireRamp(float i) {
    return clamp(vec3(1.9 * i, 1.75 * pow(i, 2.0), 1.4 * pow(i, 4.5)), 0.0, 1.6);
}
void main() {
    float s    = u_scale;
    vec2  q    = v_px / (24.0 * s);
    vec2  warp = vec2(fbm(q * 1.3 + vec2(0.0, u_time * 1.7)), fbm(q * 1.3 + vec2(5.2, u_time * 2.1))) - 0.5;
    vec2  pw   = v_px + warp * vec2(12.0, 24.0) * s;
    float I    = 0.0;
    for (int i = 0; i < 96; i++) {
        if (i >= u_n)
            break;
        vec4  F    = u_fire[i];
        float life = clamp(1.0 - F.z / u_life, 0.0, 1.0);
        if (life <= 0.0)
            continue;
        vec2  d = pw - F.xy;
        float h = (18.0 + 40.0 * life) * s * (0.7 + 0.6 * F.w);
        float w = (7.0 + 6.0 * life) * s;
        float e = d.x * d.x / (w * w) + (d.y < 0.0 ? d.y * d.y / (h * h) : d.y * d.y / (w * w * 0.35));
        I += exp(-e * 1.5) * life * (0.5 + 0.5 * life) * 0.38;
    }
    I *= 0.55 + 0.9 * fbm(q * 2.2 + vec2(0.0, u_time * 3.2));
    float k = clamp(I, 0.0, 1.25);
    float a = smoothstep(0.06, 0.45, k);
    fragColor = vec4(fireRamp(k) * a, a * 0.8);
}
)GLSL";

    // ── water ripples on the wallpaper ──────────────────────────────────────
    // tex is a copy of what was drawn so far (the wallpaper); each ripple is
    // (x, y target px, age s, strength: 1 a click, ~0.15 a raindrop).
    // Displacement is mapped to framebuffer space via the derivative signs,
    // so a flipped framebuffer samples the right way round.
    inline constexpr const char* WATER_FRAG = R"GLSL(
in vec2 v_px;
uniform int  u_n;
uniform vec4 u_rip[24];
uniform vec2 u_fbSize;
void main() {
    vec2  disp = vec2(0.0);
    float spec = 0.0;
    for (int i = 0; i < 24; i++) {
        if (i >= u_n)
            break;
        vec4  R     = u_rip[i];
        vec2  d     = v_px - R.xy;
        float r     = length(d);
        bool  big   = R.w > 0.5; // a click; otherwise a raindrop
        float speed = (big ? 280.0 : 70.0) * u_scale;
        float front = R.z * speed;
        float wl    = (big ? 24.0 : 4.5) * u_scale;
        float env   = exp(-pow((r - front) / (wl * (big ? 2.0 : 1.4)), 2.0)) * exp(-R.z * (big ? 1.2 : 3.2));
        env *= smoothstep(0.0, wl, r + wl * 0.4);
        float ph    = (r - front) / wl * 6.2832;
        float slope = cos(ph) * env;
        vec2  dir   = r > 0.001 ? d / r : vec2(0.0);
        disp += dir * slope * (big ? 11.0 : 2.4 * R.w / 0.2) * u_scale;
        spec += max(slope, 0.0) * env * (big ? 1.0 : 0.6);
    }
    vec2 fdisp = vec2(disp.x * sign(dFdx(v_px.x)), disp.y * sign(dFdy(v_px.y)));
    vec3 c     = texture(tex, (gl_FragCoord.xy + fdisp) / u_fbSize).rgb;
    c += vec3(0.9, 0.95, 1.0) * spec * 0.16;
    fragColor = vec4(c, 1.0);
}
)GLSL";
}
