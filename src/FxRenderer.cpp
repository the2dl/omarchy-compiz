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
#include <random>

using namespace Render;

// corner(2) center(2) rand(1) bary(3) z(1) kind(1) sideN(2)
static constexpr int MESH_STRIDE = 12;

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
        default: return win;
    }
}

std::vector<float> makeShatterMesh(float aspect, float seed) {
    std::mt19937                          rng(sc<uint32_t>(seed * 1000003.F) ^ 0x9E3779B9U);
    std::uniform_real_distribution<float> U(0.F, 1.F);

    const int rows = 7;
    const int cols = std::clamp(sc<int>(std::round(rows * aspect)), 4, 18);

    // jittered lattice; the border stays straight so the window edge is intact
    std::vector<Vector2D> pts((cols + 1) * (rows + 1));
    for (int j = 0; j <= rows; ++j) {
        for (int i = 0; i <= cols; ++i) {
            double x = sc<double>(i) / cols;
            double y = sc<double>(j) / rows;
            if (i > 0 && i < cols)
                x += (U(rng) - 0.5) * 0.76 / cols;
            if (j > 0 && j < rows)
                y += (U(rng) - 0.5) * 0.76 / rows;
            pts[j * (cols + 1) + i] = {x, y};
        }
    }

    std::vector<float> out;
    out.reserve(sc<size_t>(cols * rows * 6 * 24 * MESH_STRIDE));

    // Each shard is a prism: front face, back face, and three edge walls.
    const auto emitTri = [&](const Vector2D& a, const Vector2D& b, const Vector2D& c) {
        const Vector2D center = (a + b + c) / 3.0;
        const float    r      = U(rng);
        const auto     vert   = [&](const Vector2D& p, std::array<float, 3> bary, float z, float kind, Vector2D n) {
            out.insert(out.end(), {sc<float>(p.x), sc<float>(p.y), sc<float>(center.x), sc<float>(center.y), r, bary[0], bary[1], bary[2], z, kind, sc<float>(n.x),
                                   sc<float>(n.y)});
        };

        const Vector2D V[3] = {a, b, c};
        for (int k = 0; k < 3; ++k)
            vert(V[k], {k == 0 ? 1.F : 0.F, k == 1 ? 1.F : 0.F, k == 2 ? 1.F : 0.F}, 1.F, 0.F, {});
        for (int k = 0; k < 3; ++k)
            vert(V[k], {k == 0 ? 1.F : 0.F, k == 1 ? 1.F : 0.F, k == 2 ? 1.F : 0.F}, -1.F, 1.F, {});

        for (int k = 0; k < 3; ++k) {
            const Vector2D P0 = V[k], P1 = V[(k + 1) % 3];
            // outward normal in pixel-proportional space
            Vector2D e = {(P1.x - P0.x) * aspect, P1.y - P0.y};
            Vector2D n = {e.y, -e.x};
            const Vector2D mid = {((P0.x + P1.x) / 2.0 - center.x) * aspect, (P0.y + P1.y) / 2.0 - center.y};
            if (n.x * mid.x + n.y * mid.y < 0)
                n = n * -1.0;
            const double len = std::sqrt(n.x * n.x + n.y * n.y);
            n                = len > 1e-9 ? n / len : Vector2D{0, 1};
            const std::array<float, 3> ONE = {1.F, 1.F, 1.F};
            vert(P0, ONE, 1.F, 2.F, n);
            vert(P1, ONE, 1.F, 2.F, n);
            vert(P1, ONE, -1.F, 2.F, n);
            vert(P0, ONE, 1.F, 2.F, n);
            vert(P1, ONE, -1.F, 2.F, n);
            vert(P0, ONE, -1.F, 2.F, n);
        }
    };

    // half the triangles get split again around a random interior point,
    // so the shards come out irregular instead of a visible grid
    const auto emitShard = [&](const Vector2D& a, const Vector2D& b, const Vector2D& c) {
        if (U(rng) < 0.5F) {
            emitTri(a, b, c);
            return;
        }
        float u = U(rng) * 0.6F + 0.2F, v = U(rng) * (1.F - u) * 0.8F + 0.1F;
        const Vector2D p = a + (b - a) * u + (c - a) * v;
        emitTri(a, b, p);
        emitTri(b, c, p);
        emitTri(c, a, p);
    };

    for (int j = 0; j < rows; ++j) {
        for (int i = 0; i < cols; ++i) {
            const auto& p00 = pts[j * (cols + 1) + i];
            const auto& p10 = pts[j * (cols + 1) + i + 1];
            const auto& p01 = pts[(j + 1) * (cols + 1) + i];
            const auto& p11 = pts[(j + 1) * (cols + 1) + i + 1];
            if (U(rng) < 0.5F) {
                emitShard(p00, p10, p11);
                emitShard(p00, p11, p01);
            } else {
                emitShard(p00, p10, p01);
                emitShard(p10, p11, p01);
            }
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
    ok &= build(m_programs[FX_SHATTER], Shaders::SHATTER_VERT, WRAP(Shaders::SHATTER_FRAG));
    ok &= build(m_snow, Shaders::QUAD_VERT, COMMON + Shaders::SNOW_FRAG);
    ok &= build(m_cap, Shaders::QUAD_VERT, COMMON + Shaders::CAP_FRAG);
    ok &= build(m_rain, Shaders::QUAD_VERT, COMMON + Shaders::RAIN_FRAG);
    ok &= build(m_splash, Shaders::QUAD_VERT, COMMON + Shaders::SPLASH_FRAG);
    ok &= build(m_matrix, Shaders::QUAD_VERT, COMMON + Shaders::MATRIX_FRAG);
    ok &= build(m_ambient, Shaders::QUAD_VERT, COMMON + Shaders::AMBIENT_FRAG);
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
    if (m_glyphAtlas)
        glDeleteTextures(1, &m_glyphAtlas);
    m_glyphAtlas = 0;
    if (m_meshVbo)
        glDeleteBuffers(1, &m_meshVbo);
    if (m_meshVao)
        glDeleteVertexArrays(1, &m_meshVao);
    m_meshVbo     = 0;
    m_meshVao     = 0;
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
    glUniform3f(PROG.accent, p.accent[0], p.accent[1], p.accent[2]);
    glUniform3f(PROG.accent2, p.accent2[0], p.accent2[1], p.accent2[2]);
    glUniform3f(PROG.bgc, p.bg[0], p.bg[1], p.bg[2]);
    glUniform1f(PROG.opacity, std::clamp(opacity, 0.F, 1.F));

    GLsizei count = 4;
    GLenum  mode  = GL_TRIANGLE_STRIP;
    if (SHATTER) {
        glBindVertexArray(m_meshVao);
        GL->bindArrayBuffer(m_meshVbo);
        glBufferData(GL_ARRAY_BUFFER, p.mesh->size() * sizeof(float), p.mesh->data(), GL_STREAM_DRAW);
        count = sc<GLsizei>(p.mesh->size() / MESH_STRIDE);
        mode  = GL_TRIANGLES;
    } else
        glBindVertexArray(PROG.shader->getUniformLocation(SHADER_SHADER_VAO));

    ctx.m_data.damage.forEachRect([&](const auto& RECT) {
        GL->scissor(ctx, &RECT, ctx.m_data.transformDamage);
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
