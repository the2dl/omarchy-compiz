#include "FxRenderer.hpp"

#include <pango/pangocairo.h>
#include "Shaders.hpp"

#include <hyprland/src/render/Renderer.hpp>
#include <hyprland/src/render/Context.hpp>
#include <hyprland/src/render/Shader.hpp>
#include <hyprland/src/render/Texture.hpp>
#include <hyprland/src/render/Framebuffer.hpp>
#include <hyprland/src/render/gl/GLFramebuffer.hpp>
#include <hyprland/src/debug/log/Logger.hpp>

#include <algorithm>
#include <cmath>
#include <functional>
#include <random>

using namespace Render;

// corner(2) center(2) rand(1) edgeD(3) z(1) kind(1) sideN(2) size(1)
static constexpr int MESH_STRIDE = 13;

eEffect parseEffect(const std::string& raw) {
    std::string s = raw;
    std::ranges::transform(s, s.begin(), [](unsigned char c) { return std::tolower(c); });

    if (s == "shatter" || s == "glass")
        return FX_SHATTER;
    if (s == "burn" || s == "fire" || s == "ember")
        return FX_BURN;
    if (s == "lamp" || s == "magic_lamp" || s == "magiclamp" || s == "genie")
        return FX_LAMP;
    if (s == "decode" || s == "digital" || s == "derez")
        return FX_DECODE;
    if (s == "pop" || s == "pop_blur" || s == "popblur" || s == "blur")
        return FX_POP;
    if (s == "glide")
        return FX_GLIDE;
    if (s == "dust" || s == "vaporize" || s == "disintegrate" || s == "snap")
        return FX_DUST;
    if (s == "unfold")
        return FX_UNFOLD;
    return FX_NONE;
}

bool effectNeedsWholeOutput(eEffect effect) {
    return effect == FX_LAMP || effect == FX_SHATTER;
}

double burnFlameHeight(double winH, double scale) {
    // must match H in BURN_FRAG; smoke reaches 2.6 H
    return std::min(0.36 * winH, 210.0 * scale) + 30.0 * scale;
}

CBox effectDestBox(eEffect effect, const CBox& win, const CBox& whole, float scale) {
    switch (effect) {
        case FX_BURN: {
            const double H = burnFlameHeight(win.h, scale);
            CBox         b = win;
            b.x -= 0.1 * win.w;
            b.w += 0.2 * win.w;
            b.y -= 2.6 * H;
            b.h += 2.6 * H;
            return b.intersection(whole);
        }
        case FX_LAMP:
        case FX_SHATTER: return whole;
        case FX_GLIDE: {
            CBox b = win;
            b.h += 48.0 * scale + 2.0;
            return b;
        }
        case FX_DUST: {
            CBox b = win;
            b.w += std::max(0.55 * win.w, 340.0 * scale);
            const double up = std::max(0.24 * win.h, 160.0 * scale);
            b.y -= up;
            b.h += up + 40.0 * scale;
            return b.intersection(whole);
        }
        default: return win;
    }
}

namespace {
    using Poly = std::vector<Vector2D>;

    double polySignedArea(const Poly& p) {
        double a = 0.0;
        const size_t n = p.size();
        for (size_t i = 0; i < n; ++i) {
            const auto& u = p[i];
            const auto& v = p[(i + 1) % n];
            a += u.x * v.y - v.x * u.y;
        }
        return 0.5 * a;
    }

    Poly cleanPoly(const Poly& in) {
        Poly out;
        out.reserve(in.size());
        for (const auto& p : in) {
            if (out.empty() || std::hypot(p.x - out.back().x, p.y - out.back().y) > 1e-5)
                out.push_back(p);
        }
        while (out.size() > 1 && std::hypot(out.front().x - out.back().x, out.front().y - out.back().y) <= 1e-5)
            out.pop_back();
        if (out.size() >= 3 && polySignedArea(out) < 0.0)
            std::reverse(out.begin(), out.end());
        return out;
    }

    // Keep half-plane nx*x + ny*y + c >= 0.
    Poly clipHalfPlane(const Poly& in, double nx, double ny, double c) {
        if (in.empty())
            return {};
        Poly out;
        out.reserve(in.size() + 2);
        const size_t n = in.size();
        for (size_t i = 0; i < n; ++i) {
            const auto&  a  = in[i];
            const auto&  b  = in[(i + 1) % n];
            const double da = nx * a.x + ny * a.y + c;
            const double db = nx * b.x + ny * b.y + c;
            const bool   ia = da >= -1e-9;
            const bool   ib = db >= -1e-9;
            if (ia)
                out.push_back(a);
            if (ia != ib) {
                const double denom = da - db;
                if (std::abs(denom) > 1e-12) {
                    const double t = std::clamp(da / denom, 0.0, 1.0);
                    out.push_back({a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t});
                }
            }
        }
        return cleanPoly(out);
    }

    float glslHash1(float x) {
        const double v = std::sin(sc<double>(x) * 127.1 + 3.7) * 43758.5453;
        return sc<float>(v - std::floor(v));
    }
} // namespace

std::vector<float> makeShatterMesh(float aspect, Vector2D impact, float seed) {
    std::mt19937                          rng(sc<uint32_t>(seed * 1000003.F) ^ 0x9E3779B9U);
    std::uniform_real_distribution<float> U(0.F, 1.F);

    const double   A    = std::clamp(sc<double>(aspect), 0.25, 6.0);
    const Vector2D O    = {std::clamp(impact.x, 0.12, 0.88) * A, std::clamp(impact.y, 0.12, 0.88)};
    const double   Rmax = std::max({
        std::hypot(O.x, O.y),
        std::hypot(A - O.x, O.y),
        std::hypot(A - O.x, 1.0 - O.y),
        std::hypot(O.x, 1.0 - O.y),
    });
    constexpr double TAU = 6.28318530717958647692;

    // 1. Seed organic Voronoi fracture sites (zero dartboard rings or regular grids):
    //    - Tight crystalline cluster around the fracture origin O
    //    - Clusters flanking 6-8 jagged meandering primary stress fault lines
    //    - Stratified jittered organic background sites across the rest of the pane
    std::vector<Vector2D> sites;
    sites.reserve(340);

    auto tryAddSite = [&](Vector2D p, double minDist) {
        if (p.x < 0.004 || p.x > A - 0.004 || p.y < 0.004 || p.y > 0.996)
            return;
        const double md2 = minDist * minDist;
        for (const auto& q : sites) {
            const double dx = p.x - q.x, dy = p.y - q.y;
            if (dx * dx + dy * dy < md2)
                return;
        }
        sites.push_back(p);
    };

    // Crushed core near impact
    tryAddSite(O, 0.001);
    for (int k = 0; k < 38; ++k) {
        const double ang = U(rng) * TAU;
        const double rad = std::pow(U(rng), 1.45) * Rmax * 0.26;
        tryAddSite({O.x + std::cos(ang) * rad, O.y + std::sin(ang) * rad}, 0.016);
    }

    // 7 jagged primary stress fault lines radiating organically from O
    const int    nFaults = 7;
    const double baseAng = U(rng) * TAU;
    for (int f = 0; f < nFaults; ++f) {
        double   ang = baseAng + (f + (U(rng) - 0.5) * 0.55) * (TAU / nFaults);
        Vector2D cur = O;
        for (int step = 1; step <= 11; ++step) {
            const double ds = (0.045 + 0.035 * U(rng)) * Rmax;
            ang += (U(rng) - 0.5) * 0.42;
            cur = {cur.x + std::cos(ang) * ds, cur.y + std::sin(ang) * ds};
            if (cur.x < -0.05 || cur.x > A + 0.05 || cur.y < -0.05 || cur.y > 1.05)
                break;
            // Pairs of sites flanking each fault produce crisp, jagged cleavage cracks
            const Vector2D perp{-std::sin(ang), std::cos(ang)};
            const double   off = (0.016 + 0.022 * U(rng)) * (1.0 + 0.35 * step / 11.0);
            tryAddSite(cur + perp * off, 0.018);
            if (U(rng) < 0.72F)
                tryAddSite(cur - perp * off, 0.018);
        }
    }

    // Organic background sites filling the pane evenly without grid regularity
    const int bgRows = 12;
    const int bgCols = std::clamp(sc<int>(std::round(bgRows * A)), 6, 26);
    for (int j = 0; j < bgRows; ++j) {
        for (int i = 0; i < bgCols; ++i) {
            const double x = (i + 0.1 + 0.8 * U(rng)) * (A / bgCols);
            const double y = (j + 0.1 + 0.8 * U(rng)) * (1.0 / bgRows);
            tryAddSite({x, y}, 0.024);
        }
    }

    // 2. Compute exact clipped 2D Voronoi cells via nearest-neighbor bisector clipping.
    struct SShard {
        Poly     poly; // aspect-space [0..A] x [0..1]
        Vector2D centroid;
        double   area   = 0.0;
        float    size   = 0.F;
        float    rand   = 0.F;
        float    zOrder = 0.F;
    };

    std::vector<SShard> shards;
    shards.reserve(sites.size() * 2);

    auto pushFinal = [&](Poly p) {
        p = cleanPoly(p);
        if (p.size() < 3)
            return;
        const double area = polySignedArea(p);
        if (area < 1.5e-6)
            return;

        Vector2D c{0.0, 0.0};
        for (const auto& v : p)
            c = c + v;
        c = c / sc<double>(p.size());

        const float r     = U(rng);
        const float sz    = sc<float>(std::sqrt(area));
        const float rNorm = sc<float>(std::clamp(std::hypot(c.x - O.x, c.y - O.y) / std::max(Rmax, 1e-4), 0.0, 1.0));
        const float small = std::clamp(1.F - sz / 0.095F, 0.F, 1.F);
        // Must match zFrac ordering in SHATTER_VERT (receding first, closer on top).
        const float core  = std::pow(1.F - rNorm, 1.35F);
        const float zVel  = -0.04F + 0.24F * core + 0.12F * glslHash1(r * 4.4F) + 0.06F * small;

        shards.push_back(SShard{std::move(p), c, area, sz, r, zVel});
    };

    // Occasional sharp diagonal cleavage split on larger cells for realistic glass daggers
    std::function<void(Poly, int)> maybeSplit = [&](Poly p, int depth) {
        p = cleanPoly(p);
        if (p.size() < 3)
            return;
        const double area = polySignedArea(p);
        if (area < 1.5e-6)
            return;

        Vector2D c{0.0, 0.0};
        for (const auto& v : p)
            c = c + v;
        c = c / sc<double>(p.size());

        const double dNorm   = std::clamp(std::hypot(c.x - O.x, c.y - O.y) / std::max(Rmax, 1e-4), 0.0, 1.0);
        const double maxArea = (0.0012 + 0.0046 * std::pow(dNorm, 1.25)) * (0.72 + 0.56 * U(rng));

        if (depth >= 2 || (area <= maxArea && p.size() <= 6)) {
            pushFinal(std::move(p));
            return;
        }

        const double cutAng = U(rng) * TAU;
        const double nx     = -std::sin(cutAng);
        const double ny     = std::cos(cutAng);
        const double off    = (U(rng) - 0.5) * 0.22 * std::sqrt(area);
        const double lineC  = -(nx * c.x + ny * c.y) + off;

        Poly left  = clipHalfPlane(p, nx, ny, lineC);
        Poly right = clipHalfPlane(p, -nx, -ny, -lineC);
        if (left.size() < 3 || right.size() < 3 || polySignedArea(left) < area * 0.14 || polySignedArea(right) < area * 0.14) {
            pushFinal(std::move(p));
            return;
        }
        maybeSplit(std::move(left), depth + 1);
        maybeSplit(std::move(right), depth + 1);
    };

    const size_t                        N = sites.size();
    std::vector<std::pair<double, int>> order;
    order.reserve(N);

    for (size_t i = 0; i < N; ++i) {
        const auto& si = sites[i];
        order.clear();
        for (size_t j = 0; j < N; ++j) {
            if (i == j)
                continue;
            const double dx = sites[j].x - si.x;
            const double dy = sites[j].y - si.y;
            order.emplace_back(dx * dx + dy * dy, sc<int>(j));
        }
        const size_t kNear = std::min<size_t>(order.size(), 36);
        std::nth_element(order.begin(), order.begin() + kNear, order.end());
        std::sort(order.begin(), order.begin() + kNear);

        Poly cell = {{0.0, 0.0}, {A, 0.0}, {A, 1.0}, {0.0, 1.0}};
        for (size_t k = 0; k < kNear && cell.size() >= 3; ++k) {
            // Early out: if neighbor is further than 2x the farthest cell vertex,
            // its bisector cannot intersect the cell.
            double maxR2 = 0.0;
            for (const auto& v : cell) {
                const double vx = v.x - si.x, vy = v.y - si.y;
                maxR2 = std::max(maxR2, vx * vx + vy * vy);
            }
            if (order[k].first > 4.05 * maxR2)
                break;

            const auto&    sj  = sites[order[k].second];
            const Vector2D mid = (si + sj) * 0.5;
            const double   nx  = si.x - sj.x; // points toward si
            const double   ny  = si.y - sj.y;
            const double   c   = -(nx * mid.x + ny * mid.y);
            cell               = clipHalfPlane(cell, nx, ny, c);
        }

        if (cell.size() >= 3)
            maybeSplit(std::move(cell), 0);
    }

    // 3. Back-to-front painter's sort so nearer shards overlap farther ones cleanly.
    std::sort(shards.begin(), shards.end(), [](const SShard& a, const SShard& b) { return a.zOrder < b.zOrder; });

    std::vector<float> out;
    out.reserve(shards.size() * 54 * MESH_STRIDE + 240 * 3 * MESH_STRIDE);

    const auto emitVert = [&](const Vector2D& aspectPos, const Vector2D& aspectCenter, float r, std::array<float, 3> edgeD, float z, float kind, Vector2D n, float sz) {
        out.insert(out.end(), {
                                  sc<float>(aspectPos.x / A),
                                  sc<float>(aspectPos.y),
                                  sc<float>(aspectCenter.x / A),
                                  sc<float>(aspectCenter.y),
                                  r,
                                  edgeD[0],
                                  edgeD[1],
                                  edgeD[2],
                                  z,
                                  kind,
                                  sc<float>(n.x),
                                  sc<float>(n.y),
                                  sz,
                              });
    };

    // 4. Emit each convex Voronoi glass shard as a crisp 3D prism:
    //    - Front & back faces carry exact edge distances AND outward edge normal
    //      in a_sideN so the fragment shader computes real directional 3D bevels!
    //    - Perimeter glass thickness walls around the true polygon boundary.
    for (const auto& sh : shards) {
        const auto&  P = sh.poly;
        const size_t M = P.size();
        const auto&  C = sh.centroid;

        std::vector<Vector2D> inN(M);
        std::vector<Vector2D> outN(M);
        for (size_t i = 0; i < M; ++i) {
            const auto&    a   = P[i];
            const auto&    b   = P[(i + 1) % M];
            const Vector2D e   = b - a;
            const double   len = std::hypot(e.x, e.y);
            Vector2D       in  = len > 1e-9 ? Vector2D{-e.y / len, e.x / len} : Vector2D{0.0, 1.0};
            if ((C.x - a.x) * in.x + (C.y - a.y) * in.y < 0.0)
                in = in * -1.0;
            inN[i]  = in;
            outN[i] = in * -1.0;
        }

        const auto distToEdge = [&](size_t ei, const Vector2D& q) -> float {
            const Vector2D d = q - P[ei];
            return sc<float>(std::max(0.0, d.x * inN[ei].x + d.y * inN[ei].y));
        };

        for (size_t i = 0; i < M; ++i) {
            const size_t   next = (i + 1) % M;
            const size_t   prev = (i + M - 1) % M;
            const Vector2D V[3] = {C, P[i], P[next]};

            auto edgeVec = [&](const Vector2D& q) -> std::array<float, 3> {
                return {distToEdge(i, q), distToEdge(prev, q), distToEdge(next, q)};
            };

            // Front face (kind = 0, z = +1) with true outward edge normal for 3D bevels
            for (int k = 0; k < 3; ++k)
                emitVert(V[k], C, sh.rand, edgeVec(V[k]), 1.F, 0.F, outN[i], sh.size);

            // Back face (kind = 1, z = -1)
            for (int k = 0; k < 3; ++k)
                emitVert(V[k], C, sh.rand, edgeVec(V[k]), -1.F, 1.F, outN[i], sh.size);
        }

        // Perimeter glass edge walls (kind = 2)
        for (size_t i = 0; i < M; ++i) {
            const auto&                P0 = P[i];
            const auto&                P1 = P[(i + 1) % M];
            const auto&                N  = outN[i];
            const std::array<float, 3> Z3 = {0.F, 0.F, 0.F};
            emitVert(P0, C, sh.rand, Z3, 1.F, 2.F, N, sh.size);
            emitVert(P1, C, sh.rand, Z3, 1.F, 2.F, N, sh.size);
            emitVert(P1, C, sh.rand, Z3, -1.F, 2.F, N, sh.size);
            emitVert(P0, C, sh.rand, Z3, 1.F, 2.F, N, sh.size);
            emitVert(P1, C, sh.rand, Z3, -1.F, 2.F, N, sh.size);
            emitVert(P0, C, sh.rand, Z3, -1.F, 2.F, N, sh.size);
        }
    }

    // 5. Ultra-fine specular glass dust slivers (kind = 3), twinkling sharply when
    //    their spinning facet catches the light. Invisible at t=0.
    if (!shards.empty()) {
        constexpr int N_SPLINTERS = 240;
        for (int s = 0; s < N_SPLINTERS; ++s) {
            const auto&  sh  = shards[sc<size_t>(U(rng) * shards.size()) % shards.size()];
            const size_t ei  = sc<size_t>(U(rng) * sh.poly.size()) % sh.poly.size();
            const auto&  a   = sh.poly[ei];
            const auto&  b   = sh.poly[(ei + 1) % sh.poly.size()];
            const Vector2D pos = a + (b - a) * sc<double>(U(rng));

            const float    r   = U(rng);
            const double   len = 0.0018 + 0.0044 * U(rng);
            const double   wid = len * (0.22 + 0.28 * U(rng));
            const double   ang = U(rng) * TAU;
            const Vector2D u{std::cos(ang), std::sin(ang)};
            const Vector2D v{-u.y, u.x};

            const Vector2D q0 = pos + u * (len * 0.65);
            const Vector2D q1 = pos - u * (len * 0.45) + v * (wid * 0.55);
            const Vector2D q2 = pos - u * (len * 0.35) - v * (wid * 0.55);
            const float    sz = sc<float>(len);

            const std::array<float, 3> E0 = {0.F, 0.F, 0.F};
            emitVert(q0, pos, r, E0, 0.F, 3.F, {}, sz);
            emitVert(q1, pos, r, E0, 0.F, 3.F, {}, sz);
            emitVert(q2, pos, r, E0, 0.F, 3.F, {}, sz);
        }
    }

    return out;
}

CFxRenderer::~CFxRenderer() {
    destroy();
}

bool CFxRenderer::build(SProgram& prog, const std::string& vert, const std::string& frag) {
    prog.shader = makeShared<CShader>();
    if (!prog.shader->createProgram(vert, frag, true /* dynamic: don't abort Hyprland on failure */)) {
        prog.shader.reset();
        return false;
    }

    const GLuint P = prog.shader->program();
    prog.win       = glGetUniformLocation(P, "u_win");
    prog.src       = glGetUniformLocation(P, "u_src");
    prog.dest      = glGetUniformLocation(P, "u_dest");
    prog.t         = glGetUniformLocation(P, "u_t");
    prog.seed      = glGetUniformLocation(P, "u_seed");
    prog.time      = glGetUniformLocation(P, "u_time");
    prog.scale     = glGetUniformLocation(P, "u_scale");
    prog.target    = glGetUniformLocation(P, "u_target");
    prog.impact    = glGetUniformLocation(P, "u_impact");
    prog.shadow    = glGetUniformLocation(P, "u_shadow");
    prog.tex2          = glGetUniformLocation(P, "tex2");
    prog.content       = glGetUniformLocation(P, "u_content");
    prog.round         = glGetUniformLocation(P, "u_round");
    prog.roundPow      = glGetUniformLocation(P, "u_roundPow");
    prog.contentOpaque = glGetUniformLocation(P, "u_contentOpaque");
    prog.aCorner   = glGetAttribLocation(P, "a_corner");
    prog.aCenter   = glGetAttribLocation(P, "a_center");
    prog.aRand     = glGetAttribLocation(P, "a_rand");
    prog.aBary     = glGetAttribLocation(P, "a_bary");
    prog.aZ        = glGetAttribLocation(P, "a_z");
    prog.aKind     = glGetAttribLocation(P, "a_kind");
    prog.aSideN    = glGetAttribLocation(P, "a_sideN");
    prog.aSize     = glGetAttribLocation(P, "a_size");
    prog.accent    = glGetUniformLocation(P, "u_accent");
    prog.accent2   = glGetUniformLocation(P, "u_accent2");
    prog.bgc       = glGetUniformLocation(P, "u_bgc");
    prog.opacity   = glGetUniformLocation(P, "u_opacity");
    prog.layers    = glGetUniformLocation(P, "u_layers");
    prog.layer     = glGetUniformLocation(P, "u_layer");
    prog.off       = glGetUniformLocation(P, "u_off");
    prog.density   = glGetUniformLocation(P, "u_density");
    prog.swayT     = glGetUniformLocation(P, "u_swayT");
    prog.cap       = glGetUniformLocation(P, "u_cap");
    prog.capH      = glGetUniformLocation(P, "u_h");
    prog.capRound  = glGetUniformLocation(P, "u_rnd");
    prog.capNs     = glGetUniformLocation(P, "u_ns");
    prog.capPow    = glGetUniformLocation(P, "u_rpow");
    prog.rlayer    = glGetUniformLocation(P, "u_rlayer");
    prog.ralpha    = glGetUniformLocation(P, "u_ralpha");
    prog.roff      = glGetUniformLocation(P, "u_roff");
    prog.slant     = glGetUniformLocation(P, "u_slant");
    prog.flash     = glGetUniformLocation(P, "u_flash");
    prog.mist      = glGetUniformLocation(P, "u_mist");
    prog.area      = glGetUniformLocation(P, "u_area");
    prog.streaks   = glGetUniformLocation(P, "u_streaks");
    prog.mlayer    = glGetUniformLocation(P, "u_mlayer");
    prog.mcolor    = glGetUniformLocation(P, "u_mcolor");
    prog.dim       = glGetUniformLocation(P, "u_dim");
    return true;
}

bool CFxRenderer::ensureInit() {
    if (m_initialized)
        return true;
    if (m_failed)
        return false;

    const std::string COMMON = Shaders::COMMON;
    // effect shaders: rename their main() and fade the result by u_opacity
    const auto WRAP = [&](const char* body) {
        return COMMON + "#define main fx_main\n" + body + "\n#undef main\nuniform float u_opacity;\nvoid main() {\n    fx_main();\n    fragColor *= u_opacity;\n}\n";
    };

    bool              ok = true;
    ok &= build(m_programs[FX_POP], Shaders::QUAD_VERT, WRAP(Shaders::POP_FRAG));
    ok &= build(m_programs[FX_GLIDE], Shaders::QUAD_VERT, WRAP(Shaders::GLIDE_FRAG));
    ok &= build(m_programs[FX_UNFOLD], Shaders::QUAD_VERT, WRAP(Shaders::UNFOLD_FRAG));
    ok &= build(m_programs[FX_DECODE], Shaders::QUAD_VERT, WRAP(Shaders::DECODE_FRAG));
    ok &= build(m_programs[FX_BURN], Shaders::QUAD_VERT, WRAP(Shaders::BURN_FRAG));
    ok &= build(m_programs[FX_LAMP], Shaders::QUAD_VERT, WRAP(Shaders::LAMP_FRAG));
    ok &= build(m_programs[FX_DUST], Shaders::QUAD_VERT, WRAP(Shaders::DUST_FRAG));
    ok &= build(m_programs[FX_SHATTER], Shaders::SHATTER_VERT, WRAP(Shaders::SHATTER_FRAG));
    ok &= build(m_snow, Shaders::QUAD_VERT, COMMON + Shaders::SNOW_FRAG);
    ok &= build(m_cap, Shaders::QUAD_VERT, COMMON + Shaders::CAP_FRAG);
    ok &= build(m_rain, Shaders::QUAD_VERT, COMMON + Shaders::RAIN_FRAG);
    ok &= build(m_splash, Shaders::QUAD_VERT, COMMON + Shaders::SPLASH_FRAG);
    ok &= build(m_matrix, Shaders::QUAD_VERT, COMMON + Shaders::MATRIX_FRAG);
    ok &= build(m_ambient, Shaders::QUAD_VERT, COMMON + Shaders::AMBIENT_FRAG);
    ok &= build(m_sky, Shaders::QUAD_VERT, COMMON + Shaders::SKY_FRAG);
    ok &= build(m_blit, Shaders::QUAD_VERT, COMMON + Shaders::BLIT_FRAG);
    ok &= build(m_sparkle, Shaders::QUAD_VERT, COMMON + Shaders::SPARKLE_FRAG);
    ok &= build(m_ring, Shaders::QUAD_VERT, COMMON + Shaders::RING_FRAG);
    ok &= build(m_firepaint, Shaders::QUAD_VERT, COMMON + Shaders::FIREPAINT_FRAG);
    ok &= build(m_water, Shaders::QUAD_VERT, COMMON + Shaders::WATER_FRAG);

    if (!ok) {
        LOG(Log::ERR, "[omarchy-compiz] shader compilation failed, effects disabled");
        m_failed = true;
        destroy();
        return false;
    }

    // dedicated VAO for the shard mesh
    const auto& SH = m_programs[FX_SHATTER];
    glGenVertexArrays(1, &m_meshVao);
    glGenBuffers(1, &m_meshVbo);
    glBindVertexArray(m_meshVao);
    GL::g_pHyprOpenGL->bindArrayBuffer(m_meshVbo);
    const GLsizei STRIDE = MESH_STRIDE * sizeof(float);
    const auto    attrib = [&](GLint loc, int n, int offset) {
        if (loc < 0)
            return;
        glEnableVertexAttribArray(loc);
        glVertexAttribPointer(loc, n, GL_FLOAT, GL_FALSE, STRIDE, (void*)(uintptr_t)(offset * sizeof(float)));
    };
    attrib(SH.aCorner, 2, 0);
    attrib(SH.aCenter, 2, 2);
    attrib(SH.aRand, 1, 4);
    attrib(SH.aBary, 3, 5);
    attrib(SH.aZ, 1, 8);
    attrib(SH.aKind, 1, 9);
    attrib(SH.aSideN, 2, 10);
    attrib(SH.aSize, 1, 12);
    glBindVertexArray(0);
    GL::g_pHyprOpenGL->bindArrayBuffer(0);

    m_initialized = true;
    return true;
}

void CFxRenderer::destroy() {
    for (auto& p : m_programs) {
        p = SProgram{};
    }
    m_snow = SProgram{};
    m_cap    = SProgram{};
    m_rain   = SProgram{};
    m_splash = SProgram{};
    m_matrix    = SProgram{};
    m_ambient   = SProgram{};
    m_sky       = SProgram{};
    m_blit      = SProgram{};
    m_sparkle   = SProgram{};
    m_ring      = SProgram{};
    m_firepaint = SProgram{};
    m_water     = SProgram{};
    if (m_waterFbo)
        glDeleteFramebuffers(1, &m_waterFbo);
    if (m_waterTex)
        glDeleteTextures(1, &m_waterTex);
    m_waterFbo  = 0;
    m_waterTex  = 0;
    m_waterSize = {};
    if (m_skyFbo)
        glDeleteFramebuffers(1, &m_skyFbo);
    if (m_skyTex)
        glDeleteTextures(1, &m_skyTex);
    m_skyFbo        = 0;
    m_skyTex        = 0;
    m_skySize       = {};
    m_skyLastRender = -1.F;
    if (m_glyphAtlas)
        glDeleteTextures(1, &m_glyphAtlas);
    m_glyphAtlas = 0;
    if (m_meshVbo)
        glDeleteBuffers(1, &m_meshVbo);
    if (m_meshVao)
        glDeleteVertexArrays(1, &m_meshVao);
    m_meshVbo     = 0;
    m_meshVao     = 0;
    m_lastMeshId  = 0;
    m_initialized = false;
}

void CFxRenderer::draw(CRenderContext& ctx, SP<ITexture> tex, const SFxParams& p, float opacity) {
    if (p.effect == FX_NONE || p.effect >= FX_COUNT || !tex || !tex->ok())
        return;
    if (!ensureInit())
        return;

    const auto& PROG = m_programs[p.effect];
    if (!PROG.shader)
        return;

    const bool SHATTER = p.effect == FX_SHATTER;
    if (SHATTER && (!p.mesh || p.mesh->empty()))
        return;

    CBox win = p.win, src = p.src, dest = p.dest;
    ctx.m_data.renderModif.applyToBox(win);
    ctx.m_data.renderModif.applyToBox(src);
    ctx.m_data.renderModif.applyToBox(dest);

    if (win.w < 1 || win.h < 1 || src.w < 1 || src.h < 1)
        return;

    const auto& GL     = GL::g_pHyprOpenGL;
    const auto  MATRIX = g_pHyprRenderer->projectBoxToTarget(ctx, SHATTER ? win : dest, HYPRUTILS_TRANSFORM_NORMAL);

    GL->blend(true);
    GL->blendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA); // everything is premultiplied

    GL->setActiveTexture(GL_TEXTURE0);
    tex->bind();
    tex->setTexParameter(GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    tex->setTexParameter(GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    tex->setTexParameter(GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    tex->setTexParameter(GL_TEXTURE_MIN_FILTER, GL_LINEAR);

    const bool HASCONTENT = p.content && p.content->ok() && p.content->m_type != TEXTURE_EXTERNAL && p.contentBox.w >= 1 && p.contentBox.h >= 1;
    CBox       content    = p.contentBox;
    if (HASCONTENT) {
        ctx.m_data.renderModif.applyToBox(content);
        GL->setActiveTexture(GL_TEXTURE1);
        p.content->bind();
        p.content->setTexParameter(GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        p.content->setTexParameter(GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        p.content->setTexParameter(GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        p.content->setTexParameter(GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        GL->setActiveTexture(GL_TEXTURE0);
    }

    GL->useShader(PROG.shader);
    PROG.shader->setUniformMatrix3fv(SHADER_PROJ, 1, GL_TRUE, MATRIX.getMatrix());
    PROG.shader->setUniformInt(SHADER_TEX, 0);

    glUniform1i(PROG.tex2, 1);
    if (HASCONTENT)
        glUniform4f(PROG.content, content.x, content.y, content.w, content.h);
    else
        glUniform4f(PROG.content, 0.F, 0.F, 0.F, 0.F);
    glUniform1f(PROG.round, p.round);
    glUniform1f(PROG.roundPow, std::max(p.roundPow, 1.F));
    glUniform1f(PROG.contentOpaque, HASCONTENT && p.content->m_type == TEXTURE_RGBX ? 1.F : 0.F);

    glUniform4f(PROG.win, win.x, win.y, win.w, win.h);
    glUniform4f(PROG.src, src.x, src.y, src.w, src.h);
    glUniform4f(PROG.dest, dest.x, dest.y, dest.w, dest.h);
    glUniform1f(PROG.t, std::clamp(p.t, 0.F, 1.F));
    glUniform1f(PROG.seed, p.seed);
    glUniform1f(PROG.time, p.time);
    glUniform1f(PROG.scale, p.scale);
    glUniform2f(PROG.target, p.target.x, p.target.y);
    glUniform2f(PROG.impact, p.impact.x, p.impact.y);
    if (PROG.shadow >= 0)
        glUniform1f(PROG.shadow, 0.F);
    glUniform3f(PROG.accent, p.accent[0], p.accent[1], p.accent[2]);
    glUniform3f(PROG.accent2, p.accent2[0], p.accent2[1], p.accent2[2]);
    glUniform3f(PROG.bgc, p.bg[0], p.bg[1], p.bg[2]);
    glUniform1f(PROG.opacity, std::clamp(opacity, 0.F, 1.F));

    GLsizei count = 4;
    GLenum  mode  = GL_TRIANGLE_STRIP;
    if (SHATTER) {
        glBindVertexArray(m_meshVao);
        GL->bindArrayBuffer(m_meshVbo);
        if (p.meshId == 0 || p.meshId != m_lastMeshId) {
            glBufferData(GL_ARRAY_BUFFER, p.mesh->size() * sizeof(float), p.mesh->data(), GL_STATIC_DRAW);
            m_lastMeshId = p.meshId;
        }
        count = sc<GLsizei>(p.mesh->size() / MESH_STRIDE);
        mode  = GL_TRIANGLES;
    } else
        glBindVertexArray(PROG.shader->getUniformLocation(SHADER_SHADER_VAO));

    ctx.m_data.damage.forEachRect([&](const auto& RECT) {
        GL->scissor(ctx, &RECT, ctx.m_data.transformDamage);
        if (SHATTER && PROG.shadow >= 0 && p.t > 0.01F) {
            glUniform1f(PROG.shadow, 1.F);
            glDrawArrays(mode, 0, count);
            glUniform1f(PROG.shadow, 0.F);
        }
        glDrawArrays(mode, 0, count);
    });

    glBindVertexArray(0);
    GL->bindArrayBuffer(0);
    GL->disableScissor();
    if (HASCONTENT) {
        GL->setActiveTexture(GL_TEXTURE1);
        p.content->unbind();
        GL->setActiveTexture(GL_TEXTURE0);
    }
    tex->unbind();
}

// ── snow ────────────────────────────────────────────────────────────────────

void CFxRenderer::bindQuad(CRenderContext& ctx, const SProgram& prog, const CBox& dest) {
    const auto MATRIX = g_pHyprRenderer->projectBoxToTarget(ctx, dest, HYPRUTILS_TRANSFORM_NORMAL);
    GL::g_pHyprOpenGL->useShader(prog.shader);
    prog.shader->setUniformMatrix3fv(SHADER_PROJ, 1, GL_TRUE, MATRIX.getMatrix());
    glUniform4f(prog.dest, dest.x, dest.y, dest.w, dest.h);
}

void CFxRenderer::drawQuad(CRenderContext& ctx, const SProgram& prog) {
    const auto& GL = GL::g_pHyprOpenGL;
    glBindVertexArray(prog.shader->getUniformLocation(SHADER_SHADER_VAO));
    ctx.m_data.damage.forEachRect([&](const auto& RECT) {
        GL->scissor(ctx, &RECT, ctx.m_data.transformDamage);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    });
    glBindVertexArray(0);
    GL->disableScissor();
}

void CFxRenderer::drawSnow(CRenderContext& ctx, const SSnowParams& p, const std::vector<SSnowCap>& caps, bool flakes, float time) {
    if (!ensureInit() || !m_snow.shader || !m_cap.shader)
        return;

    const auto& GL = GL::g_pHyprOpenGL;
    GL->blend(true);
    GL->blendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);

    // drifts on windows
    for (const auto& c : caps) {
        if (c.height < 0.5F)
            continue;
        CBox win = c.box;
        ctx.m_data.renderModif.applyToBox(win);
        const float MAXH = 30.F * p.scale; // shader stays inside this
        CBox        dest = {win.x - 2.F * p.scale, win.y - MAXH, win.w + 4.F * p.scale, MAXH + c.round + 2.F * p.scale};
        bindQuad(ctx, m_cap, dest);
        glUniform4f(m_cap.cap, win.x, win.y, win.w, 0.F);
        glUniform1f(m_cap.capH, c.height);
        glUniform1f(m_cap.capRound, c.round);
        glUniform1f(m_cap.capNs, 26.F * p.scale);
        glUniform1f(m_cap.capPow, std::max(c.roundPow, 1.F));
        glUniform1f(m_cap.scale, p.scale);
        glUniform1f(m_cap.seed, c.seed);
        glUniform1f(m_cap.time, time);
        drawQuad(ctx, m_cap);
    }

    if (!flakes || p.layers.empty())
        return;

    CBox box = p.box;
    ctx.m_data.renderModif.applyToBox(box);

    // the snowbank along the bottom of the screen, under the falling flakes
    if (p.ground > 0.5F) {
        const float PEAK = p.ground * 1.35F + 4.F * p.scale;
        bindQuad(ctx, m_cap, CBox{box.x, box.y + box.h - PEAK, box.w, PEAK});
        glUniform4f(m_cap.cap, box.x, box.y + box.h, box.w, 0.F);
        glUniform1f(m_cap.capH, p.ground);
        glUniform1f(m_cap.capRound, -1.F);
        glUniform1f(m_cap.capNs, 150.F * p.scale);
        glUniform1f(m_cap.capPow, 2.F);
        glUniform1f(m_cap.scale, p.scale);
        glUniform1f(m_cap.seed, 0.37F);
        glUniform1f(m_cap.time, time);
        drawQuad(ctx, m_cap);
    }

    bindQuad(ctx, m_snow, box);

    std::array<float, 32> layer{};
    std::array<float, 16> off{};
    const int             N = std::min<int>(p.layers.size(), 8);
    for (int i = 0; i < N; ++i) {
        const auto& L = p.layers[i];
        layer[i * 4 + 0] = L.cell;
        layer[i * 4 + 1] = L.radius;
        layer[i * 4 + 2] = L.alpha;
        layer[i * 4 + 3] = L.kind;
        off[i * 2 + 0]   = L.offset.x;
        off[i * 2 + 1]   = L.offset.y;
    }
    glUniform1i(m_snow.layers, N);
    glUniform4fv(m_snow.layer, 8, layer.data());
    glUniform2fv(m_snow.off, 8, off.data());
    glUniform1f(m_snow.density, p.density);
    glUniform1f(m_snow.swayT, p.swayT);
    glUniform1f(m_snow.scale, p.scale);
    glUniform1f(m_snow.time, time);
    drawQuad(ctx, m_snow);
}

// ── rain ────────────────────────────────────────────────────────────────────

void CFxRenderer::drawRain(CRenderContext& ctx, const SRainParams& p) {
    if (!ensureInit() || !m_rain.shader || !m_splash.shader)
        return;

    const auto& GL = GL::g_pHyprOpenGL;
    GL->blend(true);
    GL->blendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);

    CBox box = p.box;
    ctx.m_data.renderModif.applyToBox(box);

    const auto splash = [&](float x, float y, float w, float round, float seed) {
        const float UP = 26.F * p.scale, DOWN = 4.F * p.scale;
        bindQuad(ctx, m_splash, CBox{x, y - UP, w, UP + DOWN});
        glUniform4f(m_splash.cap, x, y, w, 0.F);
        glUniform1f(m_splash.density, p.density);
        glUniform1f(m_splash.capRound, round);
        glUniform1f(m_splash.scale, p.scale);
        glUniform1f(m_splash.seed, seed);
        glUniform1f(m_splash.time, p.time);
        drawQuad(ctx, m_splash);
    };

    for (const auto& c : p.surfaces) {
        CBox win = c.box;
        ctx.m_data.renderModif.applyToBox(win);
        splash(win.x, win.y, win.w, c.round, c.seed);
    }

    if (!p.streaks && p.flash <= 0.F && p.mist <= 0.F && !p.ground)
        return;

    bindQuad(ctx, m_rain, box);
    std::array<float, 24> layer{};
    std::array<float, 6>  alpha{}, off{};
    const int             N = std::min<int>(p.layers.size(), 6);
    for (int i = 0; i < N; ++i) {
        const auto& L    = p.layers[i];
        layer[i * 4 + 0] = L.cellW;
        layer[i * 4 + 1] = L.cellH;
        layer[i * 4 + 2] = L.length;
        layer[i * 4 + 3] = L.width;
        alpha[i]         = L.alpha;
        off[i]           = L.offset;
    }
    glUniform1i(m_rain.layers, N);
    glUniform4fv(m_rain.rlayer, 6, layer.data());
    glUniform1fv(m_rain.ralpha, 6, alpha.data());
    glUniform1fv(m_rain.roff, 6, off.data());
    glUniform1f(m_rain.density, p.density);
    glUniform1f(m_rain.slant, p.slant);
    glUniform1f(m_rain.flash, p.flash);
    glUniform1f(m_rain.mist, p.mist);
    glUniform4f(m_rain.area, box.x, box.y, box.w, box.h);
    glUniform1i(m_rain.streaks, p.streaks ? 1 : 0);
    glUniform1f(m_rain.scale, p.scale);
    glUniform1f(m_rain.time, p.time);
    drawQuad(ctx, m_rain);

    if (p.ground)
        splash(box.x, box.y + box.h, box.w, -1.F, 0.71F);
}

// ── matrix ──────────────────────────────────────────────────────────────────

// 64 glyphs: half-width katakana (mirrored, as in the film) and digits,
// white on transparent, drawn once with Pango into an 8x8 mipmapped atlas.
bool CFxRenderer::buildGlyphAtlas() {
    if (m_glyphAtlas)
        return true;

    constexpr int CW = 64, CH = 80, W = CW * 8, H = CH * 8;
    std::vector<uint32_t> glyphs;
    for (uint32_t c = 0xFF66; c <= 0xFF9D && glyphs.size() < 54; ++c)
        glyphs.push_back(c);
    for (uint32_t c = '0'; c <= '9'; ++c)
        glyphs.push_back(c);

    cairo_surface_t* surf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, W, H);
    cairo_t*         cr   = cairo_create(surf);
    PangoLayout*     lay  = pango_cairo_create_layout(cr);
    auto*            fd   = pango_font_description_from_string("Noto Sans Mono CJK JP, monospace");
    pango_font_description_set_absolute_size(fd, 52 * PANGO_SCALE);
    pango_font_description_set_weight(fd, PANGO_WEIGHT_MEDIUM);
    pango_layout_set_font_description(lay, fd);

    for (size_t i = 0; i < glyphs.size(); ++i) {
        char           utf8[8] = {};
        const uint32_t C       = glyphs[i];
        if (C < 0x80)
            utf8[0] = sc<char>(C);
        else {
            utf8[0] = sc<char>(0xE0 | (C >> 12));
            utf8[1] = sc<char>(0x80 | ((C >> 6) & 0x3F));
            utf8[2] = sc<char>(0x80 | (C & 0x3F));
        }
        pango_layout_set_text(lay, utf8, -1);
        PangoRectangle ink, logical;
        pango_layout_get_pixel_extents(lay, &ink, &logical);

        const double CX = (i % 8) * CW + CW / 2.0, CY = (i / 8) * CH + CH / 2.0;
        cairo_save(cr);
        cairo_translate(cr, CX, CY);
        if (C >= 0xFF66)
            cairo_scale(cr, -1, 1); // mirrored katakana
        cairo_move_to(cr, -(ink.x + ink.width / 2.0), -(ink.y + ink.height / 2.0));
        cairo_set_source_rgba(cr, 1, 1, 1, 1);
        pango_cairo_show_layout(cr, lay);
        cairo_restore(cr);
    }
    pango_font_description_free(fd);
    g_object_unref(lay);
    cairo_destroy(cr);
    cairo_surface_flush(surf);

    glGenTextures(1, &m_glyphAtlas);
    glBindTexture(GL_TEXTURE_2D, m_glyphAtlas);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, cairo_image_surface_get_stride(surf) / 4);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, W, H, 0, GL_RGBA, GL_UNSIGNED_BYTE, cairo_image_surface_get_data(surf));
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    glGenerateMipmap(GL_TEXTURE_2D);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_2D, 0);
    cairo_surface_destroy(surf);
    return m_glyphAtlas != 0;
}

void CFxRenderer::drawMatrix(CRenderContext& ctx, const SMatrixParams& p) {
    if (!ensureInit() || !m_matrix.shader || !buildGlyphAtlas())
        return;

    const auto& GL = GL::g_pHyprOpenGL;
    GL->blend(true);
    GL->blendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);

    CBox box = p.box;
    ctx.m_data.renderModif.applyToBox(box);
    bindQuad(ctx, m_matrix, box);

    GL->setActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, m_glyphAtlas);
    m_matrix.shader->setUniformInt(SHADER_TEX, 0);

    std::array<float, 12> layer{};
    const int             N = std::min<int>(p.layers.size(), 3);
    for (int i = 0; i < N; ++i) {
        layer[i * 4 + 0] = p.layers[i].cellW;
        layer[i * 4 + 1] = p.layers[i].cellH;
        layer[i * 4 + 2] = p.layers[i].alpha;
        layer[i * 4 + 3] = p.layers[i].speed;
    }
    glUniform1i(m_matrix.layers, N);
    glUniform4fv(m_matrix.mlayer, 3, layer.data());
    glUniform1f(m_matrix.density, p.density);
    glUniform3f(m_matrix.mcolor, p.color[0], p.color[1], p.color[2]);
    glUniform1f(m_matrix.dim, p.dim);
    glUniform4f(m_matrix.area, box.x, box.y, box.w, box.h);
    glUniform1f(m_matrix.scale, p.scale);
    glUniform1f(m_matrix.time, p.time);
    glUniform1f(m_matrix.seed, p.seed);
    drawQuad(ctx, m_matrix);

    glBindTexture(GL_TEXTURE_2D, 0);
}

GLint CFxRenderer::loc(const SProgram& prog, const char* name) {
    return glGetUniformLocation(prog.shader->program(), name);
}

void CFxRenderer::drawAmbient(CRenderContext& ctx, const SAmbientParams& p) {
    if (p.mode == AMBIENT_NONE || !ensureInit() || !m_ambient.shader)
        return;

    const auto& GL = GL::g_pHyprOpenGL;
    GL->blend(true);
    GL->blendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);

    CBox box = p.box;
    ctx.m_data.renderModif.applyToBox(box);
    bindQuad(ctx, m_ambient, box);

    std::array<float, 24> layer{};
    std::array<float, 12> off{};
    const int             N = std::min<int>(p.layers.size(), 6);
    for (int i = 0; i < N; ++i) {
        const auto& L    = p.layers[i];
        layer[i * 4 + 0] = L.cell;
        layer[i * 4 + 1] = L.size;
        layer[i * 4 + 2] = L.alpha;
        layer[i * 4 + 3] = L.soft;
        off[i * 2 + 0]   = L.offset.x;
        off[i * 2 + 1]   = L.offset.y;
    }
    glUniform1i(loc(m_ambient, "u_mode"), p.mode);
    glUniform1i(loc(m_ambient, "u_layers"), N);
    glUniform4fv(loc(m_ambient, "u_alayer"), 6, layer.data());
    glUniform2fv(loc(m_ambient, "u_aoff"), 6, off.data());
    glUniform4f(loc(m_ambient, "u_area"), box.x, box.y, box.w, box.h);
    glUniform1f(loc(m_ambient, "u_amount"), p.amount);
    glUniform1f(loc(m_ambient, "u_dim"), p.dim);
    glUniform1i(loc(m_ambient, "u_themed"), p.themed ? 1 : 0);
    glUniform3f(loc(m_ambient, "u_tint"), p.accent[0], p.accent[1], p.accent[2]);
    glUniform3f(loc(m_ambient, "u_tint2"), p.accent2[0], p.accent2[1], p.accent2[2]);
    glUniform1f(m_ambient.scale, p.scale);
    glUniform1f(m_ambient.time, p.time);
    drawQuad(ctx, m_ambient);
}

void CFxRenderer::drawCursorFx(CRenderContext& ctx, const SCursorFxParams& p) {
    if (!ensureInit() || !m_sparkle.shader || !m_ring.shader || !m_firepaint.shader)
        return;

    const auto& GL = GL::g_pHyprOpenGL;
    GL->blend(true);
    GL->blendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);

    // each pass draws over the bounding box of what it shows, not the monitor
    const auto bounds = [&](auto&& each, float pad) -> std::optional<CBox> {
        double x0 = 1e9, y0 = 1e9, x1 = -1e9, y1 = -1e9;
        each([&](const Vector2D& v) {
            x0 = std::min(x0, v.x), y0 = std::min(y0, v.y);
            x1 = std::max(x1, v.x), y1 = std::max(y1, v.y);
        });
        if (x1 < x0)
            return std::nullopt;
        CBox b = {x0 - pad, y0 - pad, x1 - x0 + 2 * pad, y1 - y0 + 2 * pad};
        b      = b.intersection(p.box);
        if (b.w < 1 || b.h < 1)
            return std::nullopt;
        ctx.m_data.renderModif.applyToBox(b);
        return b;
    };

    if (!p.fire.empty()) {
        const int N = std::min<int>(p.fire.size(), 96);
        if (const auto B = bounds([&](auto&& f) { for (int i = 0; i < N; ++i) f(p.fire[i].pos); }, 70.F * p.scale)) {
            std::vector<float> v(N * 4);
            for (int i = 0; i < N; ++i)
                v[i * 4] = p.fire[i].pos.x, v[i * 4 + 1] = p.fire[i].pos.y, v[i * 4 + 2] = p.fire[i].age, v[i * 4 + 3] = p.fire[i].seed;
            bindQuad(ctx, m_firepaint, *B);
            glUniform1i(loc(m_firepaint, "u_n"), N);
            glUniform4fv(loc(m_firepaint, "u_fire"), N, v.data());
            glUniform1f(loc(m_firepaint, "u_life"), p.fireLife);
            glUniform1f(m_firepaint.scale, p.scale);
            glUniform1f(m_firepaint.time, p.time);
            drawQuad(ctx, m_firepaint);
        }
    }

    if (!p.sparkles.empty()) {
        const int N = std::min<int>(p.sparkles.size(), 64);
        if (const auto B = bounds([&](auto&& f) { for (int i = 0; i < N; ++i) f(p.sparkles[i].pos); }, 40.F * p.scale)) {
            std::vector<float> v(N * 4), r(N * 2);
            for (int i = 0; i < N; ++i) {
                const auto& S = p.sparkles[i];
                v[i * 4] = S.pos.x, v[i * 4 + 1] = S.pos.y, v[i * 4 + 2] = S.life, v[i * 4 + 3] = S.size;
                r[i * 2] = S.white, r[i * 2 + 1] = S.rot;
            }
            bindQuad(ctx, m_sparkle, *B);
            glUniform1i(loc(m_sparkle, "u_n"), N);
            glUniform4fv(loc(m_sparkle, "u_pts"), N, v.data());
            glUniform2fv(loc(m_sparkle, "u_ptr"), N, r.data());
            glUniform3f(m_sparkle.accent, p.accent[0], p.accent[1], p.accent[2]);
            drawQuad(ctx, m_sparkle);
        }
    }

    if (p.ring >= 0.F && p.ring < 1.F) {
        const float R = 170.F * p.scale;
        CBox        B = CBox{p.ringAt.x - R, p.ringAt.y - R, 2 * R, 2 * R}.intersection(p.box);
        if (B.w >= 1 && B.h >= 1) {
            ctx.m_data.renderModif.applyToBox(B);
            Vector2D c = p.ringAt;
            bindQuad(ctx, m_ring, B);
            glUniform2f(loc(m_ring, "u_c"), c.x, c.y);
            glUniform1f(m_ring.t, p.ring);
            glUniform1f(m_ring.scale, p.scale);
            glUniform3f(m_ring.accent, p.accent[0], p.accent[1], p.accent[2]);
            drawQuad(ctx, m_ring);
        }
    }
}

void CFxRenderer::drawWater(CRenderContext& ctx, const SWaterParams& p) {
    if (p.ripples.empty() || !ensureInit() || !m_water.shader)
        return;

    auto* glfb = dynamic_cast<GL::CGLFramebuffer*>(ctx.m_data.currentFB.get());
    if (!glfb)
        return;
    const GLuint   SRC  = glfb->getFBID();
    const Vector2D SIZE = ctx.m_data.currentFB->m_size;
    if (SIZE.x < 1 || SIZE.y < 1)
        return;

    // a copy of the framebuffer so far (the wallpaper), to refract
    if (!m_waterTex || m_waterSize != SIZE) {
        if (!m_waterTex)
            glGenTextures(1, &m_waterTex);
        glBindTexture(GL_TEXTURE_2D, m_waterTex);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, SIZE.x, SIZE.y, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        if (!m_waterFbo)
            glGenFramebuffers(1, &m_waterFbo);
        glBindFramebuffer(GL_FRAMEBUFFER, m_waterFbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, m_waterTex, 0);
        m_waterSize = SIZE;
    }

    // the ripples' area, in target px and (maybe y-flipped) framebuffer px
    double x0 = 1e9, y0 = 1e9, x1 = -1e9, y1 = -1e9;
    for (const auto& r : p.ripples) {
        const double R = (r.strength > 0.5F ? 280.0 * r.age + 80.0 : 70.0 * r.age + 16.0) * p.scale;
        x0 = std::min(x0, r.pos.x - R), y0 = std::min(y0, r.pos.y - R);
        x1 = std::max(x1, r.pos.x + R), y1 = std::max(y1, r.pos.y + R);
    }
    CBox area = CBox{x0, y0, x1 - x0, y1 - y0}.intersection(p.box);
    if (area.w < 1 || area.h < 1)
        return;
    ctx.m_data.renderModif.applyToBox(area);

    const auto& GL = GL::g_pHyprOpenGL;
    GL->disableScissor();
    glBindFramebuffer(GL_READ_FRAMEBUFFER, SRC);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, m_waterFbo);
    const auto blitRect = [&](int bx, int by, int bw, int bh) {
        bx = std::clamp(bx, 0, (int)SIZE.x), by = std::clamp(by, 0, (int)SIZE.y);
        bw = std::clamp(bw, 0, (int)SIZE.x - bx), bh = std::clamp(bh, 0, (int)SIZE.y - by);
        if (bw > 0 && bh > 0)
            glBlitFramebuffer(bx, by, bx + bw, by + bh, bx, by, bx + bw, by + bh, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    };
    const int PAD = 20 * p.scale;
    const int AX = area.x - PAD, AY = area.y - PAD, AW = area.w + 2 * PAD, AH = area.h + 2 * PAD;
    blitRect(AX, AY, AW, AH);                 // y-down framebuffer
    blitRect(AX, (int)SIZE.y - AY - AH, AW, AH); // y-up framebuffer
    glBindFramebuffer(GL_FRAMEBUFFER, SRC);

    GL->blend(false);
    bindQuad(ctx, m_water, area);
    GL->setActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, m_waterTex);
    m_water.shader->setUniformInt(SHADER_TEX, 0);

    const int          N = std::min<int>(p.ripples.size(), 24);
    std::vector<float> v(N * 4);
    for (int i = 0; i < N; ++i) {
        CBox c = {p.ripples[i].pos.x, p.ripples[i].pos.y, 0, 0};
        ctx.m_data.renderModif.applyToBox(c);
        v[i * 4] = c.x, v[i * 4 + 1] = c.y, v[i * 4 + 2] = p.ripples[i].age, v[i * 4 + 3] = p.ripples[i].strength;
    }
    glUniform1i(loc(m_water, "u_n"), N);
    glUniform4fv(loc(m_water, "u_rip"), N, v.data());
    glUniform2f(loc(m_water, "u_fbSize"), SIZE.x, SIZE.y);
    glUniform1f(m_water.scale, p.scale);
    drawQuad(ctx, m_water);
    glBindTexture(GL_TEXTURE_2D, 0);
    GL->blend(true);
}

void CFxRenderer::drawSky(CRenderContext& ctx, const SSkyParams& p) {
    if (!ensureInit() || !m_sky.shader || !m_blit.shader)
        return;

    CBox box = p.box;
    ctx.m_data.renderModif.applyToBox(box);
    if (box.w < 1 || box.h < 1)
        return;

    // Render the sky into a full-resolution offscreen texture at ~20 FPS and
    // composite it every frame. (A 1/4-scale buffer was 16x cheaper but
    // visibly blurry once stretched: stars, the moon's rim and cloud edges.)
    const int      SW     = std::max(64, sc<int>(box.w));
    const int      SH     = std::max(64, sc<int>(box.h));
    const Vector2D TARGET = {sc<double>(SW), sc<double>(SH)};
    const auto&    GL     = GL::g_pHyprOpenGL;

    bool dirty = !m_skyTex || m_skySize != TARGET || m_skyLastRender < 0.F || std::abs(p.time - m_skyLastRender) >= 0.05F || p.flash > 0.01F;
    if (dirty) {
        GLint prevFb = 0;
        GLint prevVp[4]{0, 0, 0, 0};
        glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prevFb);
        glGetIntegerv(GL_VIEWPORT, prevVp);

        if (!m_skyTex || m_skySize != TARGET) {
            if (!m_skyTex)
                glGenTextures(1, &m_skyTex);
            glBindTexture(GL_TEXTURE_2D, m_skyTex);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, SW, SH, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            if (!m_skyFbo)
                glGenFramebuffers(1, &m_skyFbo);
            glBindFramebuffer(GL_FRAMEBUFFER, m_skyFbo);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, m_skyTex, 0);
            m_skySize = TARGET;
        }

        glBindFramebuffer(GL_FRAMEBUFFER, m_skyFbo);
        glViewport(0, 0, SW, SH);
        GL->disableScissor();
        GL->blend(false);

        // Map pos (0,0)..(1,1) -> NDC (-1,+1)..(+1,-1) so texture v=1 is sky top
        static constexpr std::array<GLfloat, 9> NDC_MAT = {
            2.F,  0.F, -1.F,
            0.F, -2.F,  1.F,
            0.F,  0.F,  1.F,
        };
        GL->useShader(m_sky.shader);
        m_sky.shader->setUniformMatrix3fv(SHADER_PROJ, 1, GL_TRUE, NDC_MAT);
        glUniform4f(m_sky.dest, 0.F, 0.F, sc<float>(SW), sc<float>(SH));
        glUniform4f(m_sky.area, 0.F, 0.F, sc<float>(SW), sc<float>(SH));
        glUniform4f(loc(m_sky, "u_sun"), p.sunX, p.sunY, p.sunElev, 0.F);
        glUniform4f(loc(m_sky, "u_moon"), p.moonX, p.moonY, p.moonElev, p.moonPhase);
        glUniform4f(loc(m_sky, "u_weather"), p.clouds, p.fog, p.storm, p.flash);
        glUniform1f(loc(m_sky, "u_cloudOff"), p.cloudOff);
        glUniform3f(m_sky.bgc, p.bg[0], p.bg[1], p.bg[2]);
        glUniform3f(m_sky.accent, p.accent[0], p.accent[1], p.accent[2]);
        glUniform1f(m_sky.scale, std::max(p.scale * 1.4F, 3.F)); // same star spacing as the old 1/4-scale buffer
        glUniform1f(m_sky.time, p.time);

        glBindVertexArray(m_sky.shader->getUniformLocation(SHADER_SHADER_VAO));
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        glBindVertexArray(0);

        glBindFramebuffer(GL_FRAMEBUFFER, prevFb);
        glViewport(prevVp[0], prevVp[1], prevVp[2], prevVp[3]);
        m_skyLastRender = p.time;
    }

    GL->blend(true);
    GL->blendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    bindQuad(ctx, m_blit, box);
    GL->setActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, m_skyTex);
    m_blit.shader->setUniformInt(SHADER_TEX, 0);
    glUniform4f(m_blit.area, box.x, box.y, box.w, box.h);
    drawQuad(ctx, m_blit);
    glBindTexture(GL_TEXTURE_2D, 0);
}
