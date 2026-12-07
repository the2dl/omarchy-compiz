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

    // ── dust: Thanos-style vaporize into wind-swept colored particles ────────
    // A ragged FBM dissolution front sweeps across the window from upper-right
    // toward lower-left. Pixels along the front crumble into powdery grains;
    // behind it, three layered particle fields sample their true origin color
    // from the window and swirl away on a turbulent breeze.
    inline constexpr const char* DUST_FRAG = R"GLSL(
in vec2 v_px;

void main() {
    float t     = clamp(u_t, 0.0, 1.0);
    float s     = u_scale;
    vec2  sz    = max(u_win.zw, vec2(1.0));
    vec2  local = v_px - u_win.xy;
    vec2  wuv   = local / sz;

    // Dissolution front key: 0 at upper-right (crumbles first), 1 at lower-left (last)
    float nLg = fbm(local / (115.0 * s) + u_seed * 13.0);
    float nSm = vnoise(local / (18.0 * s) + u_seed * 5.0);
    float key = 0.62 * (1.0 - wuv.x) + 0.16 * wuv.y + 0.22 * nLg + 0.05 * nSm;
    float thr = t * 1.48 - 0.14;
    float d   = key - thr;

    vec4 acc = vec4(0.0);

    // ── 1. Intact + crumbling edge of the window ──
    if (wuv.x >= 0.0 && wuv.x <= 1.0 && wuv.y >= 0.0 && wuv.y <= 1.0 && d > -0.04) {
        vec4 w = sampleWin(wuv);
        if (w.a > 0.001) {
            float grain = hash12(floor(local / (2.4 * s)) + u_seed * 19.0);
            float fine  = hash12(floor(local / (1.3 * s)) + u_seed * 31.0);
            float edge  = smoothstep(-0.02, 0.085, d + (grain - 0.5) * 0.075 + (fine - 0.5) * 0.03);
            float rim   = smoothstep(0.09, 0.0, abs(d)) * (0.4 + 0.6 * grain) * smoothstep(0.0, 0.04, t);
            w.rgb       = mix(w.rgb, mix(w.rgb, vec3(0.90, 0.86, 0.80) * w.a, 0.35), rim * 0.65);
            w.rgb      += vec3(0.22, 0.20, 0.18) * rim * 0.35 * w.a;
            acc         = w * edge;
        }
    }

    // ── 2. Three layers of wind-swept dust particles carrying exact window colors ──
    if (t > 0.005 && t < 0.999) {
        float bornHere = (0.62 * (1.0 - wuv.x) + 0.16 * wuv.y + 0.12 + 0.14) / 1.48;

        for (int layer = 0; layer < 3; layer++) {
            float fl   = float(layer);
            float cell = (layer == 0 ? 5.5 : (layer == 1 ? 9.5 : 15.5)) * s;
            // Layer-specific wind velocity (slow fine dust -> medium grains -> fast wisps)
            vec2  vel  = (layer == 0 ? vec2(210.0, -75.0) : (layer == 1 ? vec2(340.0, -135.0) : vec2(490.0, -205.0))) * s;
            float slp  = (0.62 * vel.x / sz.x - 0.16 * vel.y / sz.y) / 1.48;
            float eAge = clamp((t - bornHere) / max(1.0 + slp, 0.35), 0.0, 0.85);
            if (eAge <= 0.002)
                continue;

            vec2 turb = vec2(vnoise(local / (70.0 * s) + vec2(fl * 7.0, t * 2.2)) - 0.5,
                             vnoise(local / (70.0 * s) + vec2(t * 1.9, fl * 11.0)) - 0.5) * 28.0 * s * eAge;
            vec2 back = local - vel * eAge + turb;
            vec2 cid0 = floor(back / cell);

            for (int oy = -1; oy <= 1; oy++) {
                for (int ox = -1; ox <= 1; ox++) {
                    vec2  cid = cid0 + vec2(float(ox), float(oy));
                    float h1  = hash12(cid + fl * 17.3 + u_seed * 23.0);
                    float h2  = hash12(cid * 1.7 + fl * 9.1 + 4.3);
                    float h3  = hash12(cid * 2.3 + fl * 5.7 + 11.1);

                    vec2 origLocal = (cid + 0.18 + 0.64 * vec2(h2, h3)) * cell;
                    vec2 origUv    = origLocal / sz;
                    if (origUv.x < 0.0 || origUv.x > 1.0 || origUv.y < 0.0 || origUv.y > 1.0)
                        continue;

                    float oKey = 0.62 * (1.0 - origUv.x) + 0.16 * origUv.y
                               + 0.22 * vnoise(origLocal / (115.0 * s) + u_seed * 13.0) + 0.05 * h1;
                    float born = (oKey + 0.14) / 1.48;
                    float age  = t - born;
                    if (age <= 0.004)
                        continue;

                    float life = 0.36 + 0.30 * h1 + 0.08 * fl;
                    float p    = age / life;
                    if (p >= 1.0)
                        continue;

                    // Forward-project particle with gentle swirl + per-speck variation
                    float sw     = sin(age * (7.0 + 4.0 * h2) + h3 * 25.0) * (cell * 0.42) * p;
                    vec2  curPos = origLocal + vel * age + vec2((h1 - 0.5) * cell * 0.55 * p, sw) - turb * (0.4 + 0.6 * p);
                    float dist   = length(local - curPos);
                    float rad    = (layer == 0 ? 1.6 : (layer == 1 ? 2.7 : 4.5)) * s * (0.55 + 0.75 * h2) * (1.0 - 0.55 * p);
                    if (dist > rad * 1.5)
                        continue;

                    vec4 src = sampleWin(origUv);
                    if (src.a <= 0.02)
                        continue;

                    float speck = 1.0 - smoothstep(rad * 0.22, rad, dist);
                    float fade  = smoothstep(0.0, 0.08, p) * pow(1.0 - p, 1.45);
                    vec3  rgb   = mix(src.rgb, vec3(dot(src.rgb, vec3(0.32, 0.55, 0.13))) * vec3(1.06, 1.0, 0.94), p * 0.42);
                    float a     = speck * fade * src.a * (layer == 2 ? 0.32 : (layer == 1 ? 0.66 : 0.90));
                    acc = vec4(rgb * a, a) + acc * (1.0 - a);
                }
            }
        }
    }

    fragColor = acc;
}
)GLSL";

    // ── shatter: photorealistic 3D Voronoi glass shatter with shadows & floor ─
    // Organic Voronoi shards clustered along jagged stress faults, rendered in
    // two passes (soft 3D drop shadows + anti-aliased HD glass). Uses true
    // directional 3D beveled normals, a high-contrast HDR studio reflection
    // map, heavy top-down collapse, stiff glass floor clatter, and twinkling dust.
    inline constexpr const char* SHATTER_VERT = R"GLSL(#version 300 es
precision highp float;
uniform mat3  proj;     // maps window-normalized 0..1 onto u_win
uniform vec4  u_win;
uniform vec4  u_dest;   // full monitor framebuffer box (target px)
uniform float u_t;
uniform float u_scale;
uniform vec2  u_impact; // window-normalized
uniform float u_shadow; // 1.0 = soft drop-shadow pass, 0.0 = glass pass
in vec2  a_corner;
in vec2  a_center;
in float a_rand;
in vec3  a_bary;  // exact aspect-space distances to 3 nearest polygon edges
in float a_z;     // +1 front face, -1 back face, 0 micro-splinter
in float a_kind;  // 0 front, 1 back, 2 edge wall, 3 micro-splinter
in vec2  a_sideN; // outward normal of edge wall / wedge bevel (px space)
in float a_size;  // characteristic shard size in aspect-space
out vec2  v_wuv;
out float v_alpha;
out vec3  v_edgePx;
out vec3  v_n;
out vec3  v_edgeN;
out vec3  v_view;
out float v_kind;
out float v_vis;
out float v_crack;
out float v_lt;
out float v_rNorm;
out float v_zCoord;
out float v_shadowA;

float h1(float x) {
    return fract(sin(x * 127.1 + 3.7) * 43758.5453);
}

vec3 rot(vec3 p, vec3 ax, float a) {
    float c = cos(a), s = sin(a);
    return p * c + cross(ax, p) * s + ax * dot(ax, p) * (1.0 - c);
}

void main() {
    // Shadow pass only uses the front-face shard silhouettes (no back/wall/dust double-darkening)
    if (u_shadow > 0.5 && a_kind > 0.5) {
        gl_Position = vec4(-2.0, -2.0, 0.0, 1.0);
        v_alpha     = 0.0;
        v_vis       = 0.0;
        v_kind      = a_kind;
        v_wuv       = a_corner;
        v_edgePx    = vec3(0.0);
        v_n         = vec3(0.0, 0.0, 1.0);
        v_edgeN     = vec3(0.0, 0.0, 1.0);
        v_view      = vec3(0.0, 0.0, 1.0);
        v_crack     = 0.0;
        v_lt        = 0.0;
        v_rNorm     = 0.0;
        v_zCoord    = 0.0;
        v_shadowA   = 0.0;
        return;
    }

    vec2  sz    = u_win.zw;
    float diag  = length(sz);
    float s     = u_scale;
    float monH  = max(u_dest.w, sz.y);
    vec2  cpx   = a_center * sz;
    vec2  impPx = u_impact * sz;
    vec2  dir   = cpx - impPx;
    float dist  = length(dir);
    dir = dist > 0.001 ? dir / dist : vec2(0.0, -1.0);

    float maxDist = max(
        max(length(impPx), length(sz - impPx)),
        max(length(vec2(sz.x - impPx.x, impPx.y)), length(vec2(impPx.x, sz.y - impPx.y)))
    );
    float rNorm = clamp(dist / max(maxDist, 1.0), 0.0, 1.0);
    float yNorm = clamp(a_center.y, 0.0, 1.0);
    float small = clamp(1.0 - a_size / 0.095, 0.0, 1.0);
    float core  = pow(1.0 - rNorm, 1.35);

    // Top-down fracture cascade with slight organic cluster jitter
    float wave = 0.68 * yNorm + 0.32 * rNorm;

    // Phase 1: crisp jagged cracks snap top-down through the pane
    float crackT = wave * 0.14;
    float crack  = smoothstep(crackT, crackT + 0.025, u_t) * smoothstep(0.0, 0.006, u_t);

    // Phase 2: heavy top-down collapse (top shards let go first so they fall onto the floor)
    float delay      = 0.065 + 0.22 * wave + h1(a_rand * 9.1) * 0.045;
    bool  isSplinter = a_kind > 2.5;
    float startT     = isSplinter ? (0.045 + crackT) : delay;
    float tau        = max(u_t - startT, 0.0);
    float flt        = clamp(tau / max(1.0 - startT, 0.01), 0.0, 1.0);

    float D  = max(max(diag * 1.3, monH * 1.2), 980.0 * s);
    vec2  vp = 0.5 * sz;

    // Subtle natural release drift (NO goofy upward popcorn hop — real heavy glass collapses!)
    float speed = (0.06 + 0.18 * core + 0.09 * small + 0.09 * h1(a_rand * 1.7)) * diag;
    if (isSplinter)
        speed *= 1.55 + 0.55 * h1(a_rand * 8.3);

    vec2  perp = vec2(-dir.y, dir.x);
    vec2  vXY  = dir * speed + perp * ((h1(a_rand * 6.3) - 0.5) * (isSplinter ? 0.85 : 0.28) * speed);
    float vx0  = vXY.x * 0.72;
    float vy0  = max(vXY.y * 0.18, 0.0) - (isSplinter ? 0.12 : 0.03) * monH * h1(a_rand * 2.9);

    // Subtle 3D depth separation so shards peel forward naturally without zooming wildly
    // Ordering matches zOrder in makeShatterMesh.
    float zFrac = -0.04 + 0.24 * core + 0.12 * h1(a_rand * 4.4) + 0.06 * small;
    if (isSplinter)
        zFrac += 0.10;
    float vz0 = zFrac * D * 0.75;

    // Heavy glass gravity + stiff low clatter bounce on the bottom edge of the monitor
    float g = (isSplinter ? 6.8 : (7.8 + 1.8 * (1.0 - small))) * monH;

    // Natural scattered landing depth along the bottom strip of the screen
    float shardRad     = isSplinter ? (2.0 * s) : (a_size * sz.y * 0.34);
    float floorScreenY = (u_dest.y + u_dest.w) - u_win.y - (shardRad + (3.0 + 30.0 * pow(h1(a_rand * 8.1), 1.3)) * s);

    float H0       = max(floorScreenY - cpx.y, 4.0 * s);
    float tEst     = (-vy0 + sqrt(max(vy0 * vy0 + 2.0 * g * H0, 0.0))) / g;
    float zEst     = vz0 * tEst;
    float kEst     = D / max(D - zEst, 0.25 * D);
    float floorY3D = vp.y + (floorScreenY - vp.y) / kEst;
    float H        = max(floorY3D - cpx.y, 2.0 * s);

    float vHit = sqrt(max(vy0 * vy0 + 2.0 * g * H, 0.0));
    float t1   = max((-vy0 + vHit) / g, 0.001);

    // Low, stiff glass restitution (real glass clatters & skitters, doesn't bounce like rubber)
    float e1  = isSplinter ? (0.18 + 0.14 * h1(a_rand * 3.7)) : (0.08 + 0.12 * h1(a_rand * 3.7));
    float v1  = vHit * e1;
    float dt1 = 2.0 * v1 / g;
    float t2  = t1 + dt1;

    float v2  = v1 * (e1 * 0.55);
    float dt2 = 2.0 * v2 / g;
    float t3  = t2 + dt2;

    float yPos, xPos, zPos, spinTime;
    float preBow = isSplinter ? 0.0 : crack * (1.0 - smoothstep(0.0, 0.05, tau)) * (0.2 + 0.8 * core);
    float kickX  = (h1(a_rand * 13.7) - 0.5) * 0.18 * monH;

    if (tau <= 0.0) {
        xPos     = cpx.x;
        yPos     = cpx.y;
        zPos     = preBow * 6.0 * s;
        spinTime = 0.0;
    } else if (tau < t1) {
        xPos     = cpx.x + vx0 * tau;
        yPos     = cpx.y + vy0 * tau + 0.5 * g * tau * tau;
        zPos     = vz0 * tau + preBow * 6.0 * s;
        spinTime = tau;
    } else if (tau < t2) {
        float u  = tau - t1;
        float x1 = cpx.x + vx0 * t1;
        float z1 = vz0 * t1;
        xPos     = x1 + (vx0 * 0.50 + kickX) * u;
        yPos     = floorY3D - v1 * u + 0.5 * g * u * u;
        zPos     = z1 + vz0 * 0.35 * u;
        spinTime = t1 + u * 0.42;
    } else if (tau < t3) {
        float u  = tau - t2;
        float x2 = cpx.x + vx0 * t1 + (vx0 * 0.50 + kickX) * dt1;
        float z2 = vz0 * t1 + vz0 * 0.35 * dt1;
        xPos     = x2 + (vx0 * 0.18 + kickX * 0.30) * u;
        yPos     = floorY3D - v2 * u + 0.5 * g * u * u;
        zPos     = z2 + vz0 * 0.12 * u;
        spinTime = t1 + dt1 * 0.42 + u * 0.15;
    } else {
        xPos     = cpx.x + vx0 * t1 + (vx0 * 0.50 + kickX) * dt1 + (vx0 * 0.18 + kickX * 0.30) * dt2;
        yPos     = floorY3D;
        zPos     = vz0 * t1 + vz0 * 0.35 * dt1 + vz0 * 0.12 * dt2;
        spinTime = t1 + dt1 * 0.42 + dt2 * 0.15;
    }

    // Natural weighted 3D tumble: mostly tips forward and twists gently as it falls
    vec3  tang   = vec3(-dir.y, dir.x, 0.0);
    vec3  randAx = vec3(h1(a_rand * 3.1) - 0.5, h1(a_rand * 7.3) - 0.5, (h1(a_rand * 11.7) - 0.5) * 0.55);
    vec3  ax     = normalize(tang * (isSplinter ? 0.25 : 0.55) + randAx * 0.85 + 1e-4);

    float spinSign = h1(a_rand * 2.3) > 0.35 ? 1.0 : -1.0;
    float spin     = isSplinter
        ? (10.0 + 16.0 * h1(a_rand * 5.9)) * spinSign
        : (2.2 + 3.2 * small + 2.2 * h1(a_rand * 5.9)) * spinSign;
    float ang      = spin * spinTime + preBow * 0.04;

    float thick = clamp(a_size * sz.y * 0.065, 1.1 * s, 2.3 * s) * smoothstep(0.0, 0.025, u_t);
    float zOff  = isSplinter ? 0.0 : ((a_z - 1.0) * 0.5 * thick);
    vec3  P     = vec3((a_corner - a_center) * sz, zOff);
    vec3  N     = a_kind < 0.5 ? vec3(0.0, 0.0, 1.0)
                : (a_kind < 1.5 ? vec3(0.0, 0.0, -1.0)
                : (a_kind < 2.5 ? vec3(a_sideN, 0.0) : vec3(0.0, 0.0, 1.0)));
    vec3  EN    = vec3(a_sideN, 0.0);

    P  = rot(P, ax, ang);
    N  = rot(N, ax, ang);
    EN = rot(EN, ax, ang);

    vec3  C   = vec3(xPos, yPos, zPos);
    vec3  W   = C + P;
    float k   = D / max(D - W.z, 0.20 * D);
    vec2  scr = vp + (W.xy - vp) * k;

    // Drop shadow offset tightens into a crisp contact shadow when landed on the floor
    float heightFrac = clamp((floorY3D - yPos) / max(monH * 0.35, 1.0), 0.0, 1.0);
    if (u_shadow > 0.5) {
        float lift = 0.28 + 0.72 * heightFrac + clamp(zPos / (0.35 * D), 0.0, 0.6);
        scr += vec2(5.5, 12.0) * s * lift;
    }

    gl_Position = vec4(proj * vec3(scr / sz, 1.0), 1.0);

    vec3 cam  = vec3(vp, D);
    v_vis     = u_shadow > 0.5 ? 1.0 : dot(N, cam - W);
    v_n       = N;
    v_edgeN   = EN;
    v_view    = normalize(cam - W);
    v_wuv     = a_corner;
    v_edgePx  = a_bary * sz.y;
    v_kind    = a_kind;
    v_crack   = crack;
    v_lt      = flt;
    v_rNorm   = rNorm;
    v_zCoord  = a_z;
    v_shadowA = smoothstep(0.0, 0.055, tau) * (0.30 - 0.10 * heightFrac);

    // Stay 100% solid through shatter, fall, and floor clatter; dissolve smoothly
    // after landing (smaller shards fade slightly earlier, larger pieces last).
    float fadeStart = 0.77 + 0.08 * (1.0 - small) + 0.04 * h1(a_rand * 15.3);
    float fadeEnd   = min(fadeStart + 0.15, 1.0);
    float endFade   = 1.0 - smoothstep(fadeStart, fadeEnd, u_t);
    v_alpha = isSplinter
        ? smoothstep(0.0, 0.025, tau) * endFade
        : endFade;
}
)GLSL";

    inline constexpr const char* SHATTER_FRAG = R"GLSL(
uniform float u_shadow;
in vec2  v_wuv;
in float v_alpha;
in vec3  v_edgePx;
in vec3  v_n;
in vec3  v_edgeN;
in vec3  v_view;
in float v_kind;
in float v_vis;
in float v_crack;
in float v_lt;
in float v_rNorm;
in float v_zCoord;
in float v_shadowA;

// High-contrast procedural studio/sky environment reflection map.
// Pixel-space convention: -Y is up (skylight), +Y is down (dark room floor), +Z is toward viewer.
vec3 envReflect(vec3 R) {
    float up = -R.y;
    // Deep dark lower room vs crisp cool sky above the horizon
    vec3 col = mix(vec3(0.025, 0.032, 0.045), vec3(0.18, 0.25, 0.34), smoothstep(-0.08, 0.45, up));
    // Sharp bright overhead studio skylight band that sweeps cleanly across tilting glass
    float skyBand = smoothstep(0.28, 0.52, up) * smoothstep(0.95, 0.62, up) * smoothstep(-0.75, -0.1, R.x) * smoothstep(0.85, 0.15, R.x);
    col += vec3(1.15, 1.22, 1.30) * skyBand;
    // Crisp secondary window reflection to the upper-left
    vec3  L1   = normalize(vec3(-0.48, -0.58, 0.65));
    vec3  L2   = normalize(vec3( 0.62, -0.28, 0.73));
    col += vec3(2.4, 2.5, 2.65) * pow(max(dot(R, L1), 0.0), 64.0);
    col += vec3(1.4, 1.55, 1.70) * pow(max(dot(R, L2), 0.0), 42.0);
    return col;
}

void main() {
    if (v_alpha <= 0.001)
        discard;

    float s      = u_scale;
    float edgePx = min(min(v_edgePx.x, v_edgePx.y), v_edgePx.z);

    // ── Pass 1: Soft 3D cast drop shadow ──
    if (u_shadow > 0.5) {
        if (v_shadowA <= 0.001)
            discard;
        float srcA = sampleWin(v_wuv).a;
        float soft = smoothstep(0.0, 4.5 * s, edgePx);
        float a    = srcA * soft * v_shadowA * v_alpha;
        fragColor  = vec4(0.0, 0.0, 0.0, a);
        return;
    }

    if (v_kind < 2.5 && v_vis <= 0.0)
        discard;

    vec3 n = normalize(v_n);
    if (v_kind >= 2.5 && v_vis < 0.0)
        n = -n;
    vec3 V = normalize(v_view);

    // Analytic sub-pixel anti-aliasing on detached shard silhouettes (eliminates non-MSAA jaggedness!)
    float aa = v_kind < 1.5 ? mix(1.0, smoothstep(0.0, 1.25, edgePx), smoothstep(0.0, 0.02, v_lt)) : 1.0;

    vec4 c;

    if (v_kind < 0.5) {
        // ── front face: optical glass with directional 3D beveled normal & HDR reflection ──
        float tilt = clamp(1.0 - max(n.z, 0.0), 0.0, 1.0);

        // True 3D chamfered glass bevel along the shard's perimeter:
        // edges facing the light flash crisp bright; shadow edges go dark (no cartoon white outline!)
        float bevel = (1.0 - smoothstep(0.0, 2.6 * s, edgePx)) * v_crack;
        vec3  eN    = length(v_edgeN) > 0.001 ? normalize(v_edgeN) : vec3(0.0, 0.0, 1.0);
        vec3  bn    = normalize(mix(n, eN, bevel * 0.62));

        vec2 refractOff = bn.xy * (4.5 * s * (tilt + bevel * 0.25)) / u_win.zw;
        c = sampleWin(v_wuv + refractOff);
        if (tilt > 0.03 || bevel > 0.15) {
            vec2 ca = bn.xy * (1.25 * s * (tilt + bevel * 0.45)) / u_win.zw;
            c.r = mix(c.r, sampleWin(v_wuv + refractOff + ca).r, 0.65);
            c.b = mix(c.b, sampleWin(v_wuv + refractOff - ca).b, 0.65);
        }

        // Physical glass Fresnel (IOR 1.52 -> F0 = 0.04) + HDR studio reflection
        float ndv      = max(dot(bn, V), 0.0);
        float fres     = 0.04 + 0.96 * pow(1.0 - ndv, 4.5);
        vec3  R        = reflect(-V, bn);
        vec3  env      = envReflect(R);
        float shadeMix = clamp(v_crack * 0.22 + tilt * 1.55 + v_lt * 0.55, 0.0, 1.0);

        // Directional crack seam while pane is cracking: bright silver TIR on lit seams,
        // razor-sharp dark refraction line on shadow seams (looks etched into real glass!)
        vec3  L1        = normalize(vec3(-0.48, -0.58, 0.65));
        float edgeLit   = dot(eN, L1);
        float crackCore = exp(-edgePx / (0.68 * s));
        float crackDark = exp(-abs(edgePx - 1.25 * s) / (0.85 * s));
        float preDetach = 1.0 - smoothstep(0.02, 0.24, v_lt);

        // Darken surface naturally as grazing Fresnel takes over (energy conservation!)
        c.rgb *= mix(1.0, 0.86 + 0.18 * max(dot(bn, L1), 0.0), shadeMix);
        c.rgb *= 1.0 - (fres * 0.42 * shadeMix);
        c.rgb *= 1.0 - crackDark * v_crack * (0.28 + 0.48 * preDetach) * (0.55 + 0.45 * clamp(-edgeLit, 0.0, 1.0));

        // Add sweeping glossy glass reflection + directional silver bevel glint
        float tirFlash = smoothstep(-0.15, 0.65, edgeLit) * crackCore * v_crack * (0.28 + 0.95 * preDetach);
        c.rgb += (env * fres * shadeMix + vec3(0.92, 0.97, 1.0) * tirFlash) * c.a;

        // Subtle prismatic dispersion only on intense specular bevel glints
        float hotBevel = bevel * clamp(dot(env, vec3(0.33)) - 0.55, 0.0, 1.0);
        c.rgb += vec3(0.16, 0.03, -0.14) * hotBevel * c.a;
    } else if (v_kind < 1.5) {
        // ── back face: dark smoked reflective glass with bright HDR sky reflections ──
        c = sampleWin(v_wuv);
        float bevel = 1.0 - smoothstep(0.0, 2.5 * s, edgePx);
        vec3  eN    = length(v_edgeN) > 0.001 ? normalize(v_edgeN) : vec3(0.0, 0.0, -1.0);
        vec3  bn    = normalize(mix(n, eN, bevel * 0.55));
        float ndv   = max(dot(bn, V), 0.0);
        float fres  = 0.06 + 0.94 * pow(1.0 - ndv, 3.8);
        vec3  env   = envReflect(reflect(-V, bn));
        // Real reverse-side glass reads dark & glossy with sharp reflections, not flat paint
        c.rgb = c.rgb * 0.22 + (vec3(0.04, 0.08, 0.09) + env * (0.22 + fres * 0.95)) * c.a;
    } else if (v_kind < 2.5) {
        // ── edge walls: authentic dark-to-bright soda-lime fractured glass thickness ──
        c = sampleWin(v_wuv);
        float ndv  = max(dot(n, V), 0.0);
        float fres = 0.06 + 0.94 * pow(1.0 - ndv, 3.5);
        vec3  env  = envReflect(reflect(-V, n));
        float rim  = smoothstep(0.60, 1.0, abs(v_zCoord));
        float a    = c.a * (0.68 + 0.26 * fres);
        // Deep bottle-green glass core with crisp reflective edges
        vec3  col  = vec3(0.09, 0.20, 0.19) + env * (0.45 + 0.65 * fres) + vec3(0.75, 0.92, 0.90) * rim * 0.32;
        c = vec4(col * a, a);
    } else {
        // ── microscopic glass dust: subtle except when catching a razor-sharp glint! ──
        vec4  src   = sampleWin(v_wuv);
        vec3  env   = envReflect(reflect(-V, n));
        float glint = clamp(dot(env, vec3(0.33)), 0.0, 2.5);
        float a     = src.a * clamp(0.10 + glint * 0.55, 0.0, 0.95);
        vec3  col   = vec3(0.86, 0.95, 1.0) * (0.35 + glint * 1.15);
        c = vec4(col * a, a);
    }

    fragColor = c * (v_alpha * aa);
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
uniform int   u_themed; // 1: recolor with the Omarchy theme accents
uniform vec3  u_tint;   // theme accent
uniform vec3  u_tint2;  // a second theme color, apart in hue

const float AWRAP = 512.0;

// theme colors brought up to a glowing brightness, so dark accents still read
vec3 vivid(vec3 c) {
    float m = max(max(c.r, c.g), c.b);
    return m < 0.01 ? vec3(0.85) : c * max(1.0, 0.9 / m);
}

// 3-octave fbm for the aurora's fine ray detail (5 octaves cost twice as much)
float fbm3(vec2 p) {
    float v = 0.0, a = 0.5;
    mat2  m = mat2(1.62, 1.18, -1.18, 1.62);
    for (int i = 0; i < 3; i++) {
        v += a * vnoise(p);
        p  = m * p + vec2(11.3, 7.1);
        a *= 0.5;
    }
    return v;
}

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
        if (u_themed == 1) {
            vec3 a1 = vivid(u_tint), a2 = vivid(u_tint2);
            col     = k == 0 ? a1 * 0.85 : k == 1 ? mix(a1, a2, 0.4) : k == 2 ? mix(a1, vec3(1.0), 0.25) : a2 * 0.6;
        } else
            col = k == 0 ? vec3(0.80, 0.17, 0.07) : k == 1 ? vec3(0.94, 0.43, 0.09) : k == 2 ? vec3(0.95, 0.70, 0.18) : vec3(0.56, 0.29, 0.10);
        col *= 0.8 + 0.3 * (0.5 - 0.5 * q.y);                                  // lighter toward the tip
        col  = mix(col, col * 0.55, smoothstep(0.07, 0.0, abs(q.x) * fx) * 0.7); // midrib
        float vein = smoothstep(0.08, 0.0, abs(fract(q.y * 2.6 + abs(q.x) * 1.6) - 0.5) - 0.42);
        col *= 1.0 - vein * 0.12;
        float stem = max(abs(q.x * fx) - 0.05, abs(q.y + 1.18) - 0.22);
        d          = min(d, stem);
    } else {
        d   = petalSdf(q);
        vec3 base = u_themed == 1 ? vivid(u_tint) : vec3(0.93, 0.45, 0.60);
        col       = u_themed == 1 ? mix(mix(base, vec3(1.0), 0.45), mix(base, vec3(1.0), 0.85), h2) : mix(vec3(1.0, 0.70, 0.80), vec3(1.0, 0.93, 0.96), h2);
        col       = mix(col, base, smoothstep(0.1, -1.0, q.y) * 0.45);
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
    // a firefly strays at most 0.42 cell from its cell's center and its halo
    // fades out within 0.23 cell, so only the 2x2 nearest cells can light p
    vec2  id0  = floor(p / cell - 0.5);
    vec4  acc  = vec4(0.0);
    float t    = u_time;
    vec3  glow = u_themed == 1 ? vivid(u_tint) : vec3(0.78, 1.0, 0.30);
    vec3  hot  = u_themed == 1 ? mix(glow, vec3(1.0), 0.75) : vec3(1.0, 1.0, 0.85);
    for (int dy = 0; dy <= 1; dy++) {
        for (int dx = 0; dx <= 1; dx++) {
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
            if (r2 > size * size * 84.0) // past the halo: exp(-6) and fainter
                continue;
            float ph    = fract(t * (0.16 + h2 * 0.12) + h3);
            float blink = smoothstep(0.0, 0.1, ph) * smoothstep(0.55, 0.2, ph);
            blink       = max(blink, 0.08);
            float core  = exp(-r2 / (size * size * 0.5));
            float halo  = exp(-r2 / (size * size * 14.0)) * 0.55;
            float a     = (core * 1.6 + halo) * blink * L.z;
            acc.rgb += glow * a + hot * core * blink * 0.8 * L.z;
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
        vec3  tint   = u_themed == 1 ? mix(mix(vivid(u_tint), vec3(1.0), 0.45), mix(vivid(u_tint2), vec3(1.0), 0.45), h2)
                                     : mix(vec3(0.70, 0.80, 1.0), vec3(1.0, 0.90, 0.75), h2);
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
            acc += (u_themed == 1 ? mix(vivid(u_tint), vec3(1.0), 0.6) : vec3(0.9, 0.95, 1.0)) * exp(-perp * perp / (2.0 * u_scale * u_scale)) * tail * fade * 1.4;
        }
    }
    return acc;
}

vec3 aurora(vec2 px) {
    vec2  uv  = (px - u_area.xy) / u_area.w; // in screen heights, y down
    vec3  acc = vec3(0.0);
    if (uv.y > 0.62) // below the lowest a curtain's edge can sit (0.30 + 0.14 + 0.1 + 0.05)
        return acc;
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
        float rays  = 0.5 + 0.5 * fbm3(vec2(x * 26.0 + t * 0.22, fk * 3.0 + t * 0.05));
        rays *= 0.72 + 0.28 * sin(x * 85.0 + fbm3(vec2(x * 6.0, t * 0.1)) * 6.0);
        float shimmer = 0.75 + 0.25 * sin(t * 0.6 + x * 5.0 + fk * 2.0);
        float I       = edge * vert * rays * shimmer * (0.9 - fk * 0.22);
        vec3  c0      = u_themed == 1 ? vivid(u_tint) : vec3(0.15, 1.0, 0.55);
        vec3  c1      = u_themed == 1 ? mix(vivid(u_tint), vivid(u_tint2), 0.5) : vec3(0.2, 0.75, 1.0);
        vec3  c2      = u_themed == 1 ? vivid(u_tint2) : vec3(0.72, 0.3, 1.0);
        vec3  col     = mix(c0, c1, smoothstep(0.0, 0.18, above));
        col           = mix(col, c2, smoothstep(0.12, 0.36, above));
        col += mix(c0, vec3(1.0), 0.5) * exp(-max(above, 0.0) * 55.0) * 0.35;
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

    inline constexpr const char* BLIT_FRAG = R"GLSL(
in vec2 v_px;
uniform vec4 u_area;
void main() {
    vec2 uv = clamp((v_px - u_area.xy) / max(u_area.zw, vec2(1.0)), 0.0, 1.0);
    fragColor = texture(tex, vec2(uv.x, 1.0 - uv.y));
}
)GLSL";

    // ── live weather sky: dynamic sun, moon (real phase), stars, clouds, fog ─
    // Driven by real local time + today's sunrise/sunset and live Open-Meteo
    // conditions. Adapts its palette and opacity to the active Omarchy theme
    // (moody dark-slate clouds on dark themes, airy sunlit clouds on light themes)
    // so it harmonizes with the user's wallpaper instead of replacing it.
    inline constexpr const char* SKY_FRAG = R"GLSL(
in vec2 v_px;
uniform vec4  u_area;     // monitor box, target px
uniform vec4  u_sun;      // xy: normalized screen pos, z: elevation (-1..1), w: unused
uniform vec4  u_moon;     // xy: normalized screen pos, z: elevation (-1..1), w: lunar phase (0..1)
uniform vec4  u_weather;  // x: cloud_cover (0..1), y: fog (0..1), z: storm (0..1), w: lightning flash (0..1)
uniform float u_cloudOff; // accumulated wind-driven drift

float fbm3(vec2 p) {
    float v = 0.0, a = 0.5;
    mat2  m = mat2(1.62, 1.18, -1.18, 1.62);
    for (int i = 0; i < 3; i++) {
        v += a * vnoise(p);
        p  = m * p + vec2(11.3, 7.1);
        a *= 0.5;
    }
    return v;
}

float cloudDensity(vec2 p, float cover) {
    // Lightweight domain-warped FBM with wispy breaks even at high cloud cover
    float w1 = vnoise(p * 0.75 + vec2(3.1, 1.7));
    float n  = fbm3(p + vec2(w1 * 0.85, -w1 * 0.50));
    float lo = mix(0.70, 0.26, cover);
    float hi = mix(0.92, 0.72, cover);
    return smoothstep(lo, hi, n);
}

void main() {
    vec2  uv     = clamp((v_px - u_area.xy) / max(u_area.zw, vec2(1.0)), 0.0, 1.0);
    float aspect = u_area.z / max(u_area.w, 1.0);
    vec2  pAsp   = vec2(uv.x * aspect, uv.y);

    float sunElev   = u_sun.z;
    float moonElev  = u_moon.z;
    float clouds    = clamp(u_weather.x, 0.0, 1.0);
    float fog       = clamp(u_weather.y, 0.0, 1.0);
    float storm     = clamp(u_weather.z, 0.0, 1.0);
    float flash     = clamp(u_weather.w, 0.0, 1.0);

    // Theme luminance: 0.0 = dark theme, 1.0 = light theme
    float bgLuma     = dot(u_bgc, vec3(0.299, 0.587, 0.114));
    float themeLight = smoothstep(0.18, 0.62, bgLuma);

    // Day / Golden-hour twilight / Night blend weights
    float dayness   = smoothstep(-0.08, 0.24, sunElev);
    float nightness = smoothstep(0.08, -0.22, sunElev);
    float golden    = exp(-pow((sunElev - 0.02) / 0.17, 2.0)) * (1.0 - storm * 0.65);

    // ── 1. Subtle theme-harmonized atmospheric sky wash ──
    vec3 darkDayTop  = mix(u_bgc, vec3(0.08, 0.15, 0.26), 0.55);
    vec3 darkDayBot  = mix(u_bgc, vec3(0.14, 0.21, 0.30), 0.45);
    vec3 lightDayTop = vec3(0.32, 0.58, 0.88);
    vec3 lightDayBot = vec3(0.72, 0.85, 0.96);

    vec3 darkNightTop  = mix(u_bgc * 0.55, vec3(0.02, 0.03, 0.07), 0.65);
    vec3 darkNightBot  = mix(u_bgc * 0.75, vec3(0.05, 0.07, 0.13), 0.55);
    vec3 lightNightTop = vec3(0.10, 0.14, 0.26);
    vec3 lightNightBot = vec3(0.22, 0.26, 0.38);

    vec3 dayTop   = mix(darkDayTop, lightDayTop, themeLight);
    vec3 dayBot   = mix(darkDayBot, lightDayBot, themeLight);
    vec3 nightTop = mix(darkNightTop, lightNightTop, themeLight);
    vec3 nightBot = mix(darkNightBot, lightNightBot, themeLight);

    vec3 twiTop   = mix(vec3(0.09, 0.11, 0.20), vec3(0.30, 0.38, 0.58), themeLight);
    vec3 twiBot   = mix(vec3(0.42, 0.22, 0.15), vec3(0.90, 0.58, 0.38), themeLight);

    vec3 topCol = mix(nightTop, dayTop, dayness);
    vec3 botCol = mix(nightBot, dayBot, dayness);
    topCol = mix(topCol, twiTop, golden * 0.60);
    botCol = mix(botCol, twiBot, golden * 0.78);

    // Overcast & storm mood
    float greyMix = clamp(clouds * 0.58 + storm * 0.35 + fog * 0.35, 0.0, 0.88);
    vec3  ovDark  = mix(u_bgc * 0.75, vec3(0.09, 0.11, 0.15), 0.55) * (1.0 - storm * 0.35);
    vec3  ovLight = mix(vec3(0.28, 0.33, 0.40), vec3(0.68, 0.72, 0.77), dayness) * (1.0 - storm * 0.32);
    vec3  ovCol   = mix(ovDark, ovLight, themeLight);
    topCol = mix(topCol, ovCol, greyMix);
    botCol = mix(botCol, ovCol * 1.12, greyMix);

    vec3  skyCol = mix(topCol, botCol, pow(uv.y, 0.75));
    // Gentle vertical veil: stronger in the upper sky, fading softly so wallpaper stays crisp
    float veilA  = mix(mix(0.34, 0.46, themeLight), mix(0.08, 0.16, themeLight), smoothstep(0.15, 0.95, uv.y));
    veilA *= 0.80 + 0.25 * (nightness + storm * 0.6);

    vec4 acc = vec4(skyCol * veilA, veilA);

    // ── 2. Twinkling night stars ──
    if (nightness > 0.01) {
        float starFade = nightness * (1.0 - clouds * 0.82) * (1.0 - fog * 0.82) * (1.0 - smoothstep(0.50, 0.92, uv.y));
        if (starFade > 0.01) {
            vec3 stars = vec3(0.0);
            for (int k = 0; k < 2; k++) {
                float cell = (k == 0 ? 36.0 : 64.0) * u_scale;
                vec2  p    = v_px - u_area.xy;
                vec2  id   = floor(p / cell);
                float h    = hash12(id + float(k) * 19.7);
                if (h > (k == 0 ? 0.16 : 0.24))
                    continue;
                float h2 = hash12(id * 2.1 + 3.7);
                float h3 = hash12(id * 3.3 + 7.1);
                vec2  c  = (id + 0.22 + 0.56 * vec2(h2, h3)) * cell;
                float d  = length(p - c);
                float r  = (k == 0 ? 0.42 : 0.62) * u_scale * (0.65 + 0.7 * h3); // pinpoint at full res
                float tw = 0.65 + 0.35 * sin(u_time * (1.2 + h2 * 2.8) + h3 * 25.0);
                vec3  st = mix(vec3(0.75, 0.84, 1.0), vec3(1.0, 0.92, 0.78), h2);
                stars += st * exp(-d * d / (r * r)) * tw * starFade * (k == 0 ? 0.55 : 0.95);
            }
            // Occasional shooting star on clear nights
            if (clouds < 0.48) {
                const float W  = 11.0;
                float       k  = floor(u_time / W);
                float       hk = hash12(vec2(k, 5.7));
                float       ts = u_time - k * W;
                const float D  = 0.85;
                if (hk < 0.45 && ts < D) {
                    vec2  start = u_area.xy + u_area.zw * vec2(0.16 + 0.68 * hash12(vec2(k, 1.3)), 0.06 + 0.28 * hash12(vec2(k, 2.9)));
                    vec2  dir   = normalize(vec2(hash12(vec2(k, 4.1)) < 0.5 ? -1.0 : 1.0, 0.42));
                    float len   = 180.0 * u_scale;
                    vec2  head  = start + dir * ts * 780.0 * u_scale;
                    vec2  rel   = v_px - head;
                    float along = -dot(rel, dir);
                    float perp  = abs(dot(rel, vec2(-dir.y, dir.x)));
                    if (along > -2.0 * u_scale && along < len) {
                        float fade = (1.0 - ts / D) * starFade;
                        float tail = pow(1.0 - clamp(along / len, 0.0, 1.0), 2.0);
                        stars += vec3(0.92, 0.96, 1.0) * exp(-perp * perp / (2.2 * u_scale * u_scale)) * tail * fade * 1.25;
                    }
                }
            }
            acc.rgb += stars;
            acc.a    = clamp(acc.a + dot(stars, vec3(0.33)) * 0.4, 0.0, 1.0);
        }
    }

    // ── 3. Moving Sun (glow + disc + subtle sunbeams) ──
    vec2  sunAsp = vec2(u_sun.x * aspect, u_sun.y);
    float dSun   = length(pAsp - sunAsp);
    float sunVis = smoothstep(-0.18, 0.08, sunElev);
    vec3  sunCol = mix(vec3(1.0, 0.50, 0.24), vec3(1.0, 0.94, 0.82), smoothstep(0.0, 0.34, sunElev));

    if (sunVis > 0.001) {
        float clearK  = 1.0 - clouds * 0.76;
        float glowK   = mix(0.62, 1.0, themeLight);
        float scatter = exp(-dSun * 2.3) * (0.18 + 0.34 * golden) * (0.28 + 0.72 * clearK) * glowK;
        float halo    = exp(-dSun * 9.0) * 0.42 * (0.18 + 0.82 * clearK) * glowK;
        float disc    = smoothstep(0.034, 0.029, dSun) * (1.0 - clouds * 0.86);

        vec3 sunGlow = sunCol * (scatter + halo) * sunVis;
        acc.rgb += sunGlow;
        acc.a    = clamp(acc.a + clamp(scatter + halo * 0.6, 0.0, 0.45) * sunVis, 0.0, 1.0);

        if (disc > 0.001) {
            vec3  dCol = mix(sunCol, vec3(1.0, 0.99, 0.95), 0.65);
            float dA   = disc * sunVis * mix(0.75, 0.95, themeLight);
            acc = vec4(dCol * dA + acc.rgb * (1.0 - dA), dA + acc.a * (1.0 - dA));
        }

        // Subtle crepuscular sunbeams when partly cloudy
        float beamBand = smoothstep(0.14, 0.42, clouds) * (1.0 - smoothstep(0.76, 0.96, clouds));
        if (beamBand > 0.01) {
            vec2  sd   = pAsp - sunAsp;
            float ang  = atan(sd.y, sd.x);
            float rays = 0.5 + 0.5 * sin(ang * 14.0 + u_time * 0.06) * cos(ang * 23.0 - u_time * 0.04);
            rays = pow(clamp(rays, 0.0, 1.0), 3.0) * exp(-dSun * 1.8) * smoothstep(0.03, 0.14, dSun);
            acc.rgb += sunCol * rays * beamBand * sunVis * mix(0.12, 0.20, themeLight);
        }
    }

    // ── 4. Moving Moon with real lunar phase ──
    float moonVis = smoothstep(-0.12, 0.10, moonElev) * smoothstep(0.30, -0.05, sunElev);
    vec2  moonAsp = vec2(u_moon.x * aspect, u_moon.y);
    float dMoon   = length(pAsp - moonAsp);
    if (moonVis > 0.001) {
        float clearK = 1.0 - clouds * 0.70;
        float mRad   = 0.034;
        float mHalo  = exp(-dMoon * 7.8) * 0.24 * moonVis * (0.25 + 0.75 * clearK);
        acc.rgb += vec3(0.60, 0.72, 0.95) * mHalo;
        if (dMoon < mRad * 1.15) {
            vec2  q    = (pAsp - moonAsp) / mRad;
            float r2   = dot(q, q);
            float edge = smoothstep(1.03, 0.94, sqrt(r2));
            if (edge > 0.0) {
                float nz    = sqrt(max(1.0 - r2, 0.0));
                vec3  N     = vec3(q.x, -q.y, nz);
                float phA   = u_moon.w * 6.2831853;
                vec3  sDir  = normalize(vec3(sin(phA), 0.12, -cos(phA)));
                float lit   = smoothstep(-0.06, 0.16, dot(N, sDir));
                float maria = fbm3(q * 3.8 + vec2(4.2, 1.9));
                vec3  surf  = mix(vec3(0.68, 0.72, 0.78), vec3(0.95, 0.94, 0.90), smoothstep(0.30, 0.70, maria));
                vec3  dark  = mix(u_bgc, vec3(0.10, 0.13, 0.20), 0.5) * (0.65 + 0.35 * maria);
                vec3  mCol  = mix(dark, surf, lit);
                float mA    = edge * moonVis * (1.0 - clouds * 0.72);
                acc = vec4(mCol * mA + acc.rgb * (1.0 - mA), mA + acc.a * (1.0 - mA));
            }
        }
    }

    // ── 5. Theme-adapted multi-layer drifting clouds ──
    if (clouds > 0.02) {
        vec2 lightAsp = dayness > 0.15 || golden > 0.15 ? sunAsp : moonAsp;
        vec2 lightDir = normalize(lightAsp - pAsp + vec2(1e-4));

        // Dark theme: moody charcoal-slate bellies with soft silver/amber rims
        vec3 darkLit  = mix(vec3(0.17, 0.21, 0.30), vec3(0.28, 0.33, 0.41), dayness);
        darkLit       = mix(darkLit, vec3(0.56, 0.36, 0.26), golden * 0.75);
        darkLit       = mix(darkLit, vec3(0.20, 0.23, 0.29), storm * 0.60);
        vec3 darkShd  = mix(u_bgc * 0.65, vec3(0.05, 0.07, 0.11), 0.60) * (1.0 - storm * 0.30);

        // Light theme: airy sunlit white tops with soft dove-grey undersides
        vec3 lightLit = mix(vec3(0.48, 0.54, 0.66), vec3(0.95, 0.97, 0.99), dayness);
        lightLit      = mix(lightLit, vec3(0.98, 0.76, 0.58), golden * 0.75);
        lightLit      = mix(lightLit, vec3(0.64, 0.68, 0.73), storm * 0.60);
        vec3 lightShd = mix(vec3(0.24, 0.28, 0.38), vec3(0.68, 0.73, 0.80), dayness);
        lightShd      = mix(lightShd, vec3(0.40, 0.44, 0.50), storm * 0.65);

        vec3 cloudLit = mix(darkLit, lightLit, themeLight);
        vec3 cloudShd = mix(darkShd, lightShd, themeLight);
        vec3 flashCol = vec3(0.75, 0.84, 1.0) * flash * mix(0.55, 0.85, themeLight);

        // Clouds concentrate in the upper 75% of the screen and fade softly downward
        float skyBand = 1.0 - smoothstep(0.32, 0.92, uv.y);

        for (int i = 0; i < 2; i++) {
            float fi     = float(i);
            float scaleX = i == 0 ? 1.9 : 3.0;
            float scaleY = i == 0 ? 4.4 : 5.6;
            float speedK = i == 0 ? 0.48 : 1.05;
            vec2  cp     = vec2(pAsp.x * scaleX - u_cloudOff * speedK + fi * 13.7, uv.y * scaleY + fi * 4.3);

            float cov = i == 0 ? clouds * 0.82 : clamp(clouds * 1.02 - 0.12, 0.0, 1.0);
            float d   = cloudDensity(cp, clamp(cov, 0.0, 1.0));
            if (d <= 0.002)
                continue;

            // Free directional cloud shading via screen-space derivative (no second FBM pass!)
            vec2  grad  = vec2(dFdx(d), dFdy(d)) * 18.0;
            float shade = clamp(0.56 - dot(grad, lightDir) - uv.y * 0.20, 0.0, 1.0);

            float dSrc   = length(pAsp - lightAsp);
            float silver = exp(-dSrc * 4.0) * (1.0 - d * 0.65) * (dayness * 0.7 + golden * 1.1 + moonVis * 0.35);

            vec3 cCol = mix(cloudShd, cloudLit, shade);
            cCol += sunCol * silver * mix(0.28, 0.48, themeLight) + flashCol * (0.35 + 0.65 * d);

            // Restrained, atmospheric alpha so clouds look layered and never overwhelm the desktop
            float baseA  = i == 0 ? 0.22 : 0.28;
            float layerA = d * skyBand * baseA * (0.60 + 0.40 * clouds) * mix(0.88, 1.05, themeLight);
            acc = vec4(cCol * layerA + acc.rgb * (1.0 - layerA), layerA + acc.a * (1.0 - layerA));
        }
    }

    // ── 6. Subtle theme-adapted atmospheric fog / mist ──
    if (fog > 0.01) {
        float fn   = fbm3(vec2(pAsp.x * 2.1 - u_cloudOff * 0.38, uv.y * 3.4 + u_time * 0.02));
        float low  = smoothstep(0.20, 0.96, uv.y);
        float mist = fog * (0.35 + 0.65 * low) * (0.65 + 0.35 * fn) * mix(0.32, 0.46, themeLight);
        vec3  fCol = mix(mix(u_bgc, vec3(0.18, 0.22, 0.29), 0.55), vec3(0.76, 0.80, 0.85), themeLight);
        fCol       = mix(fCol, mix(vec3(0.40, 0.30, 0.24), vec3(0.86, 0.72, 0.60), themeLight), golden * 0.45);
        acc = vec4(fCol * mist + acc.rgb * (1.0 - mist), mist + acc.a * (1.0 - mist));
    }

    // Subtle lightning sky brighten
    float fl = flash * mix(0.18, 0.28, themeLight) * (1.0 - uv.y * 0.5);
    acc.rgb += vec3(0.70, 0.78, 0.96) * fl;
    acc.a    = clamp(acc.a + fl * 0.35, 0.0, 1.0);

    fragColor = acc;
}
)GLSL";
}
