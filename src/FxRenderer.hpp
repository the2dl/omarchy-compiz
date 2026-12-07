#pragma once

#include <array>
#include <string>
#include <vector>

#include <hyprland/src/render/OpenGL.hpp>

namespace Render {
    class CRenderContext;
    class ITexture;
}

enum eEffect : uint8_t {
    FX_NONE = 0,
    FX_SHATTER,
    FX_BURN,
    FX_LAMP,
    FX_DECODE,
    FX_POP,
    FX_GLIDE,
    FX_DUST,
    FX_UNFOLD, // panels and popups: slides out of the bar edge
    FX_COUNT,
};

eEffect parseEffect(const std::string& name);

// Everything is in target-framebuffer pixels (see Shaders.hpp).
struct SFxParams {
    eEffect                   effect = FX_NONE;
    float                     t      = 0.F; // 0 = intact, 1 = gone
    float                     seed   = 0.F;
    float                     time   = 0.F; // seconds since the effect started
    float                     scale  = 1.F; // monitor scale
    CBox                      win;          // effect box
    CBox                      src;          // box the texture spans
    CBox                      dest;         // quad box (quad effects)
    Vector2D                  target;       // lamp target
    Vector2D                  impact;       // shatter impact, window-normalized
    const std::vector<float>* mesh   = nullptr;
    uint64_t                  meshId = 0;

    // optional content layer (see Shaders.hpp)
    SP<Render::ITexture>      content;
    CBox                      contentBox;
    float                     round    = 0.F; // px
    float                     roundPow = 2.F;

    // theme palette, 0..1 RGB
    std::array<float, 3>      accent  = {0.35F, 1.F, 0.85F};
    std::array<float, 3>      accent2 = {1.F, 0.35F, 0.75F};
    std::array<float, 3>      bg      = {0.05F, 0.05F, 0.07F};
};

// Burn flames rise this far above the burn line (and so above the window).
double burnFlameHeight(double winH, double scale);

// How much the effect draws outside the window box, as a function of the
// window box, the whole target, and the monitor scale.
CBox               effectDestBox(eEffect effect, const CBox& win, const CBox& whole, float scale);
bool               effectNeedsWholeOutput(eEffect effect);

std::vector<float> makeShatterMesh(float aspect, Vector2D impact, float seed);

// Falling snow over a whole monitor. Layers go far -> near.
struct SSnowLayer {
    float    cell = 0, radius = 0, alpha = 0, kind = 0; // kind: 0 disc, -1 crystal, 1 bokeh
    Vector2D offset;                                    // accumulated fall + wind, px
};

struct SSnowParams {
    CBox                    box;   // monitor, target px
    float                   scale   = 1.F;
    float                   density = 0.5F;
    float                   swayT   = 0.F;
    float                   ground  = 0.F; // snowbank height along the bottom, px
    std::vector<SSnowLayer> layers;
};

// Snow lying on a window's top edge.
struct SSnowCap {
    CBox  box;          // window box, target px
    float height = 0.F; // px
    float round  = 0.F; // outer corner radius, px
    float roundPow = 2.F;
    float seed   = 0.F;
};

struct SRainLayer {
    float cellW = 0, cellH = 0, length = 0, width = 0, alpha = 0, offset = 0; // px
};

struct SRainParams {
    CBox                    box; // monitor, target px
    float                   scale   = 1.F;
    float                   density = 0.3F;
    float                   slant   = 0.1F;
    float                   flash   = 0.F;
    float                   mist    = 0.F;
    float                   time    = 0.F;
    bool                    streaks = true;
    bool                    ground  = true; // splashes along the bottom
    std::vector<SRainLayer> layers;
    std::vector<SSnowCap>   surfaces; // window tops that get splashes
};

struct SMatrixLayer {
    float cellW = 0, cellH = 0, alpha = 0, speed = 0; // px, rows/s
};

struct SMatrixParams {
    CBox                      box; // monitor, target px
    float                     scale   = 1.F;
    float                     density = 0.45F;
    float                     dim     = 0.F;
    float                     time    = 0.F;
    float                     seed    = 0.F;
    std::array<float, 3>      color   = {0.2F, 1.F, 0.4F};
    std::vector<SMatrixLayer> layers;
};

// Ambient scenes: leaves, blossoms, fireflies, stars, aurora.
enum eAmbient : uint8_t {
    AMBIENT_NONE = 0,
    AMBIENT_LEAVES,
    AMBIENT_BLOSSOMS,
    AMBIENT_FIREFLIES,
    AMBIENT_STARS,
    AMBIENT_AURORA,
};

struct SAmbientLayer {
    float    cell = 0, size = 0, alpha = 0, soft = 0; // px
    Vector2D offset;                                  // drift, px, wrapped
};

struct SAmbientParams {
    eAmbient                   mode = AMBIENT_NONE;
    CBox                       box; // monitor, target px
    float                      scale  = 1.F;
    float                      amount = 0.5F;
    float                      dim    = 0.F;
    float                      time   = 0.F;
    bool                       themed = false; // recolor with the Omarchy theme accents
    std::array<float, 3>       accent = {0.35F, 1.F, 0.85F}, accent2 = {1.F, 0.35F, 0.75F};
    std::vector<SAmbientLayer> layers;
};

// Cursor effects, all in target px.
struct SSparkle {
    Vector2D pos;
    float    life = 1.F, size = 6.F, white = 0.F, rot = 0.F;
};

struct SFirePoint {
    Vector2D pos;
    float    age = 0.F, seed = 0.F;
};

struct SCursorFxParams {
    CBox                    box; // monitor, target px
    float                   scale = 1.F;
    float                   time  = 0.F;
    std::array<float, 3>    accent{1.F, 1.F, 1.F};
    std::vector<SSparkle>   sparkles;
    float                   ring = -1.F; // 0..1 while a find-my-pointer ring runs
    Vector2D                ringAt;
    std::vector<SFirePoint> fire;
    float                   fireLife = 3.F;
};

struct SRipple {
    Vector2D pos; // target px
    float    age = 0.F, strength = 1.F;
};

struct SWaterParams {
    CBox                 box; // monitor, target px
    float                scale = 1.F;
    std::vector<SRipple> ripples;
};

struct SSkyParams {
    CBox  box; // monitor, target px
    float scale     = 1.F;
    float time      = 0.F;
    float sunX      = 0.5F;
    float sunY      = 0.25F;
    float sunElev   = 0.5F;
    float moonX     = 0.5F;
    float moonY     = 0.85F;
    float moonElev  = -0.5F;
    float moonPhase = 0.5F;
    float clouds    = 0.35F;
    float fog       = 0.F;
    float storm     = 0.F;
    float                flash     = 0.F;
    float                cloudOff  = 0.F;
    std::array<float, 3> bg        = {0.06F, 0.07F, 0.10F};
    std::array<float, 3> accent    = {0.45F, 0.65F, 0.95F};
};

class CFxRenderer {
  public:
    ~CFxRenderer();

    void drawAmbient(Render::CRenderContext& ctx, const SAmbientParams& params);
    void drawSky(Render::CRenderContext& ctx, const SSkyParams& params);
    void drawCursorFx(Render::CRenderContext& ctx, const SCursorFxParams& params);
    void drawWater(Render::CRenderContext& ctx, const SWaterParams& params);

    void drawMatrix(Render::CRenderContext& ctx, const SMatrixParams& params);

    void drawRain(Render::CRenderContext& ctx, const SRainParams& params);

    void drawSnow(Render::CRenderContext& ctx, const SSnowParams& params, const std::vector<SSnowCap>& caps, bool flakes, float time);

    void draw(Render::CRenderContext& ctx, SP<Render::ITexture> tex, const SFxParams& params, float opacity = 1.F);
    void destroy();

  private:
    struct SProgram {
        SP<CShader> shader;
        GLint       win = -1, src = -1, dest = -1, t = -1, seed = -1, time = -1, scale = -1, target = -1, impact = -1, shadow = -1;
        GLint       tex2 = -1, content = -1, round = -1, roundPow = -1, contentOpaque = -1;
        GLint       aCorner = -1, aCenter = -1, aRand = -1, aBary = -1, aZ = -1, aKind = -1, aSideN = -1, aSize = -1;
        GLint       accent = -1, accent2 = -1, bgc = -1, opacity = -1;
        // snow
        GLint       layers = -1, layer = -1, off = -1, density = -1, swayT = -1, cap = -1, capH = -1, capRound = -1, capNs = -1, capPow = -1;
        GLint       rlayer = -1, ralpha = -1, roff = -1, slant = -1, flash = -1, mist = -1, area = -1, streaks = -1;
        GLint       mlayer = -1, mcolor = -1, dim = -1;
    };

    void                            bindQuad(Render::CRenderContext& ctx, const SProgram& prog, const CBox& dest);
    void                            drawQuad(Render::CRenderContext& ctx, const SProgram& prog);

    bool                            ensureInit();
    bool                            build(SProgram& prog, const std::string& vert, const std::string& frag);

    bool                            m_initialized = false;
    bool                            m_failed      = false;
    std::array<SProgram, FX_COUNT>  m_programs;
    SProgram                        m_snow, m_cap, m_rain, m_splash, m_matrix, m_ambient, m_sky, m_blit, m_sparkle, m_ring, m_firepaint, m_water;
    GLuint                          m_waterTex = 0, m_waterFbo = 0;
    Vector2D                        m_waterSize;
    GLuint                          m_skyTex = 0, m_skyFbo = 0;
    Vector2D                        m_skySize;
    float                           m_skyLastRender = -1.F;
    GLint                           loc(const SProgram& prog, const char* name);
    GLuint                          m_glyphAtlas = 0;
    bool                            buildGlyphAtlas();
    GLuint                          m_meshVao = 0, m_meshVbo = 0;
    uint64_t                        m_lastMeshId = 0;
};

inline UP<CFxRenderer> g_pFxRenderer;
