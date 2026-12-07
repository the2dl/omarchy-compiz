// omarchy-compiz — Compiz-style GLSL open/close window effects for Hyprland.
//
//   close: shatter · burn · lamp (magic lamp / genie) · decode · pop · glide
//   open:  the same effects played in reverse (decode / pop / glide read best)
//
// How it hooks in (no function hooks — those are x86_64-only in Hyprland):
//   • open  — a window transformer is attached on map; Hyprland renders the
//             window into an offscreen buffer and hands it to us every frame.
//   • close — Hyprland snapshots the window's last frame into a fadeout. We
//             take that fadeout out of Hyprland's list, keep the snapshot
//             alive, and draw it through our shader from a custom pass element.

#include <hyprland/src/includes.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <ctime>
#include <random>
#include <filesystem>
#include <fstream>
#include <spawn.h>
#include <sys/wait.h>
#include <unordered_map>

extern char** environ;

#include <hyprland/src/plugins/PluginAPI.hpp>
#include <hyprland/src/Compositor.hpp>
#include <hyprland/src/animation/AnimationManager.hpp>
#include <hyprland/src/config/values/types/BoolValue.hpp>
#include <hyprland/src/config/values/types/IntValue.hpp>
#include <hyprland/src/config/values/types/StringValue.hpp>
#include <hyprland/src/config/shared/animation/AnimationTree.hpp>
#include <hyprland/src/desktop/state/WindowState.hpp>
#include <hyprland/src/desktop/view/window/Window.hpp>
#include <hyprland/src/desktop/view/WLSurface.hpp>
#include <hyprland/src/protocols/core/Compositor.hpp>
#include <hyprland/src/desktop/view/window/WindowBackend.hpp>
#include <hyprland/src/desktop/view/window/WindowEffectsController.hpp>
#include <hyprland/src/desktop/view/window/WindowPresentation.hpp>
#include <hyprland/src/desktop/rule/windowRule/WindowRuleApplicator.hpp>
#include <hyprland/src/event/EventBus.hpp>
#include <hyprland/src/managers/input/InputManager.hpp>
#include <hyprland/src/output/Monitor.hpp>
#include <hyprland/src/render/Renderer.hpp>
#include <hyprland/src/render/pass/ClearPassElement.hpp>
#include <hyprland/src/render/transformer/Transformer.hpp>
#include <hyprland/src/render/transformer/TransformerList.hpp>
#include <hyprland/src/state/MonitorState.hpp>
#include <hyprland/src/managers/fullscreen/FullscreenController.hpp>
#include <hyprland/src/managers/eventLoop/EventLoopManager.hpp>
#include <hyprland/src/managers/SessionLockManager.hpp>
#include <hyprland/src/desktop/view/Popup.hpp>
#include <hyprland/src/desktop/view/LayerSurface.hpp>
#include <hyprland/src/desktop/state/ViewState.hpp>
#include <hyprland/src/desktop/state/ViewHitTester.hpp>
#include <hyprland/src/devices/IPointer.hpp>
#include <deque>

#include "FadeoutAccess.hpp"
#include "FxRenderer.hpp"

using namespace Render;
using Clock = std::chrono::steady_clock;

inline HANDLE PHANDLE = nullptr;

// ── config ──────────────────────────────────────────────────────────────────

static struct {
    SP<Config::Values::CBoolValue>   enabled;
    SP<Config::Values::CStringValue> openEffect;
    SP<Config::Values::CStringValue> closeEffect;
    SP<Config::Values::CIntValue>    durationMs;
    SP<Config::Values::CIntValue>    openDurationMs;
    SP<Config::Values::CIntValue>    closeDurationMs;
    SP<Config::Values::CStringValue> lampTarget;
    SP<Config::Values::CBoolValue>   replaceOpenAnim;
    SP<Config::Values::CIntValue>    burnDurationMs;
    SP<Config::Values::CBoolValue>   decodeTheme;
    SP<Config::Values::CBoolValue>   snow;
    SP<Config::Values::CStringValue> snowLayer;
    SP<Config::Values::CStringValue> snowAmount;
    SP<Config::Values::CStringValue> snowWind;
    SP<Config::Values::CBoolValue>   snowSettle;
    SP<Config::Values::CBoolValue>   rain;
    SP<Config::Values::CStringValue> rainAmount;
    SP<Config::Values::CStringValue> rainLayer;
    SP<Config::Values::CBoolValue>   wobbly;
    SP<Config::Values::CStringValue> wobblyStyle;
    SP<Config::Values::CStringValue> workspaceMotion;
    SP<Config::Values::CBoolValue>   matrix;
    SP<Config::Values::CStringValue> matrixColor;
    SP<Config::Values::CStringValue> matrixAmount;
    SP<Config::Values::CStringValue> matrixLayer;
    SP<Config::Values::CStringValue> panelEffect;
    SP<Config::Values::CStringValue> ambient;
    SP<Config::Values::CStringValue> ambientAmount;
    SP<Config::Values::CStringValue> ambientLayer;
    SP<Config::Values::CStringValue> ambientColor;
    SP<Config::Values::CStringValue> cursorTrail;
    SP<Config::Values::CBoolValue>   cursorFind;
    SP<Config::Values::CBoolValue>   firepaint;
    SP<Config::Values::CBoolValue>   water;
    SP<Config::Values::CBoolValue>   followWeather;
    SP<Config::Values::CIntValue>    panelDurationMs;
} cfg;

static bool g_unloading = false;

static float openDuration() {
    const auto V = cfg.openDurationMs->value();
    return sc<float>(V > 0 ? V : cfg.durationMs->value());
}

// Fire, shatter and vaporize need more breathing room than pop/glide.
static float durationFor(eEffect effect, float base) {
    if (effect == FX_BURN && cfg.burnDurationMs->value() > 0)
        return sc<float>(cfg.burnDurationMs->value());
    if (effect == FX_SHATTER)
        return base * 1.9F;
    if (effect == FX_DUST)
        return base * 2.5F; // the dust needs time to drift away
    return base;
}

// ── Omarchy theme palette ───────────────────────────────────────────────────

struct STheme {
    std::array<float, 3> accent  = {0.35F, 1.F, 0.85F}; // classic phosphor
    std::array<float, 3> accent2 = {1.F, 0.35F, 0.75F};
    std::array<float, 3> bg      = {0.05F, 0.05F, 0.07F};
};

static std::optional<std::array<float, 3>> parseHex(std::string v) {
    if (!v.empty() && v[0] == '#')
        v = v.substr(1);
    if (v.size() < 6)
        return std::nullopt;
    try {
        const unsigned long RGB = std::stoul(v.substr(0, 6), nullptr, 16);
        return std::array<float, 3>{((RGB >> 16) & 0xFF) / 255.F, ((RGB >> 8) & 0xFF) / 255.F, (RGB & 0xFF) / 255.F};
    } catch (...) { return std::nullopt; }
}

static float hueOf(const std::array<float, 3>& c) {
    const float MX = std::max({c[0], c[1], c[2]}), MN = std::min({c[0], c[1], c[2]}), D = MX - MN;
    if (D < 1e-4F)
        return 0.F;
    float h = MX == c[0] ? std::fmod((c[1] - c[2]) / D, 6.F) : MX == c[1] ? (c[2] - c[0]) / D + 2.F : (c[0] - c[1]) / D + 4.F;
    h *= 60.F;
    return h < 0 ? h + 360.F : h;
}

// Reads the applied theme's colors.toml; re-parses only when it changes, so
// effects follow `omarchy theme set` without any hook.
static STheme currentTheme(bool respectDecodeFlag = true) {
    static STheme                          cached;
    static std::filesystem::file_time_type lastWrite{};
    static std::filesystem::path           lastPath;
    static bool                            loaded = false;
    static Clock::time_point               lastCheck{};

    if (respectDecodeFlag && !cfg.decodeTheme->value())
        return STheme{};

    // this runs per frame (matrix), so only look at the disk every 2 s
    if (loaded && Clock::now() - lastCheck < std::chrono::seconds(2))
        return cached;
    lastCheck = Clock::now();

    const char* HOME = getenv("HOME");
    if (!HOME)
        return STheme{};
    const std::filesystem::path PATH = std::filesystem::path(HOME) / ".local/state/omarchy/current/theme/colors.toml";

    // `current/theme` is a symlink: two stock themes can share an mtime, so
    // the resolved path is part of the key
    std::error_code ec;
    const auto      REAL  = std::filesystem::canonical(PATH, ec);
    const auto      WRITE = ec ? std::filesystem::file_time_type{} : std::filesystem::last_write_time(REAL, ec);
    if (ec)
        return loaded ? cached : STheme{};
    if (loaded && WRITE == lastWrite && REAL == lastPath)
        return cached;

    std::unordered_map<std::string, std::array<float, 3>> colors;
    std::ifstream                                         in(PATH);
    for (std::string line; std::getline(in, line);) {
        const auto EQ = line.find('=');
        if (EQ == std::string::npos || line.starts_with('#'))
            continue;
        std::string key = line.substr(0, EQ), val = line.substr(EQ + 1);
        std::erase_if(key, [](unsigned char c) { return std::isspace(c); });
        const auto Q1 = val.find('"'), Q2 = val.rfind('"');
        if (Q1 == std::string::npos || Q2 <= Q1)
            continue;
        if (const auto C = parseHex(val.substr(Q1 + 1, Q2 - Q1 - 1)))
            colors[key] = *C;
    }

    STheme theme;
    if (colors.contains("accent"))
        theme.accent = colors["accent"];
    if (colors.contains("darker_background"))
        theme.bg = colors["darker_background"];
    else if (colors.contains("background"))
        theme.bg = colors["background"];

    // second color: the first palette color clearly apart in hue from the accent
    const float AH = hueOf(theme.accent);
    for (const char* name : {"magenta", "red", "cyan", "yellow", "green", "orange"}) {
        if (!colors.contains(name))
            continue;
        float d = std::abs(hueOf(colors[name]) - AH);
        d       = std::min(d, 360.F - d);
        if (d > 50.F) {
            theme.accent2 = colors[name];
            break;
        }
    }

    cached    = theme;
    lastWrite = WRITE;
    lastPath  = REAL;
    loaded    = true;
    return theme;
}

static void applyTheme(SFxParams& p) {
    if (p.effect != FX_DECODE)
        return;
    const auto T = currentTheme();
    p.accent     = T.accent;
    p.accent2    = T.accent2;
    p.bg         = T.bg;
}

static float closeDuration() {
    const auto V = cfg.closeDurationMs->value();
    return sc<float>(V > 0 ? V : cfg.durationMs->value());
}

static float randomSeed() {
    static std::mt19937                   rng{std::random_device{}()};
    std::uniform_real_distribution<float> U(0.F, 1.F);
    return U(rng);
}

static uint64_t nextMeshId() {
    static uint64_t id = 0;
    return ++id;
}

static bool skipWindow(PHLWINDOW w) {
    return !w || w->backend().traits().suggestsNoBorder || w->m_ruleApplicator->noAnim().valueOrDefault();
}

// Lamp target, monitor-local logical coordinates.
static Vector2D lampTarget(PHLMONITOR mon) {
    if (cfg.lampTarget->value() == "cursor")
        return g_pInputManager->getMouseCoordsInternal() - mon->m_position;
    // "dock": the middle of the bottom edge, where the Omarchy dock lives
    return {mon->m_size.x / 2.0, mon->m_size.y};
}

static float progressOf(Clock::time_point start, float durMs) {
    const float MS = std::chrono::duration<float, std::milli>(Clock::now() - start).count();
    return durMs <= 0.F ? 1.F : std::clamp(MS / durMs, 0.F, 1.F);
}

// ── open: window transformer ────────────────────────────────────────────────

class CFxOpenTransformer : public IWindowTransformer {
  public:
    CFxOpenTransformer(PHLWINDOWREF window) : m_window(window) {}

    void start(eEffect effect, float durMs) {
        m_effect = effect;
        m_durMs  = durMs;
        m_start  = Clock::now();
        m_seed   = randomSeed();
        m_done   = false;

        if (const auto W = m_window.lock(); W && effect == FX_SHATTER) {
            const auto BOX = W->getFullWindowBoundingBox();
            m_mesh         = makeShatterMesh(sc<float>(BOX.w / std::max(1.0, BOX.h)), {0.5, 0.5}, m_seed);
            m_meshId       = nextMeshId();
        }
    }

    float progress() const {
        return progressOf(m_start, m_durMs);
    }

    eEffect effect() const {
        return m_effect;
    }

    virtual bool active() const override {
        return !g_unloading && !m_done && m_effect != FX_NONE && progress() < 1.F;
    }

    void finish() {
        m_done = true;
    }

    virtual int priority() const override {
        return 50; // after wobble (10): we see the final wobbled window
    }

    virtual bool blocksDirectScanout() const override {
        return active();
    }

    virtual CBox transformedExtents(const CBox& currentBox) const override {
        if (!active())
            return currentBox;

        const auto W = m_window.lock();
        const auto M = W ? W->m_monitor.lock() : nullptr;
        if (effectNeedsWholeOutput(m_effect) && M)
            return CBox{{}, M->m_size};

        if (m_effect == FX_BURN) {
            const double H = burnFlameHeight(currentBox.h, 1.0);
            CBox         b = currentBox;
            b.x -= 0.1 * currentBox.w;
            b.w += 0.2 * currentBox.w;
            b.y -= 2.6 * H;
            b.h += 2.6 * H;
            return M ? b.intersection(CBox{{}, M->m_size}) : b;
        }

        if (m_effect == FX_GLIDE) {
            CBox b = currentBox;
            b.h += 50.0;
            return b;
        }

        if (m_effect == FX_DUST) {
            CBox b = currentBox;
            b.w += std::max(0.55 * currentBox.w, 340.0);
            const double up = std::max(0.24 * currentBox.h, 160.0);
            b.y -= up;
            b.h += up + 40.0;
            return M ? b.intersection(CBox{{}, M->m_size}) : b;
        }

        return currentBox;
    }

    virtual CBox sourceBoxForOutput(const CBox&, const CBox& inputBox) const override {
        return inputBox; // every effect may sample anywhere in the window
    }

    virtual SWindowTransformBuffer transform(CRenderContext& ctx, const SWindowTransformBuffer& in, const SWindowTransformContext& context) override {
        if (!active() || context.standalone || context.renderingSnapshot || !in.framebuffer || !in.framebuffer->getTexture() || !g_pFxRenderer)
            return in;

        const auto MON = context.monitor.lock();
        if (!MON)
            return in;

        const double SCALE  = MON->m_scale;
        const CBox   CANVAS = pixelBoxForLogical(context.outputBox.copy().expand(1.0 / SCALE), SCALE);
        if (CANVAS.empty())
            return in;

        const auto OUT = g_pHyprRenderer->getWorkBuffer(ctx, CANVAS.size());
        if (!OUT)
            return {.framebuffer = in.framebuffer, .box = in.box, .success = false};

        GL::CFramebufferBindingGuard bindings{g_pHyprRenderer->glBackend()};
        auto                         state = ctx.saveDrawState();
        auto&                        data  = ctx.m_data;
        g_pHyprRenderer->bindFB(ctx, OUT);
        data.damage      = CRegion{0, 0, CANVAS.w, CANVAS.h};
        data.fbSize      = CANVAS.size();
        data.renderModif = {};
        g_pHyprRenderer->setProjectionType(ctx, RPT_EXPORT);
        g_pHyprRenderer->draw(ctx, CClearPassElement::SClearData{CHyprColor(0, 0, 0, 0)});

        const CBox WIN   = context.currentBox.copy().scale(SCALE).translate(-CANVAS.pos());
        const CBox WHOLE = {0, 0, CANVAS.w, CANVAS.h};

        SFxParams  p;
        p.effect = m_effect;
        p.t      = 1.F - progress(); // open = close played backwards
        p.seed   = m_seed;
        p.time   = std::chrono::duration<float>(Clock::now() - m_start).count();
        p.scale  = sc<float>(SCALE);
        p.win    = WIN;
        p.src    = CBox{in.box.pos() - CANVAS.pos(), in.framebuffer->getTexture()->m_size};
        p.dest   = effectDestBox(m_effect, WIN, WHOLE, p.scale);
        p.target = lampTarget(MON) * SCALE - CANVAS.pos();
        p.impact = {0.5, 0.5};
        p.mesh   = &m_mesh;
        p.meshId = m_meshId;
        applyTheme(p);

        g_pFxRenderer->draw(ctx, in.framebuffer->getTexture(), p);

        return {.framebuffer = OUT, .box = CANVAS};
    }

  private:
    PHLWINDOWREF       m_window;
    eEffect            m_effect = FX_NONE;
    float              m_durMs  = 400.F;
    float              m_seed   = 0.F;
    bool               m_done   = false;
    Clock::time_point  m_start;
    std::vector<float> m_mesh;
    uint64_t           m_meshId = 0;
};

static std::vector<PHLWINDOWREF> g_openWindows;

static CFxOpenTransformer*       openTransformerFor(PHLWINDOW w) {
    if (!w || !w->effects().transformers())
        return nullptr;
    return w->effects().transformers()->get<CFxOpenTransformer>();
}

static void onWindowOpen(PHLWINDOW w) {
    if (!cfg.enabled->value() || skipWindow(w))
        return;

    const auto EFFECT = parseEffect(cfg.openEffect->value());
    if (EFFECT == FX_NONE)
        return;

    auto* tr = openTransformerFor(w);
    if (!tr)
        tr = w->effects().transformers()->emplace<CFxOpenTransformer>(PHLWINDOWREF{w});
    tr->start(EFFECT, durationFor(EFFECT, openDuration()));

    if (cfg.replaceOpenAnim->value()) {
        // Our effect *is* the open animation: skip Hyprland's slide/fade-in so
        // the two don't fight. warp() fires the end callbacks, which hand the
        // window back to the windowsMove animation config.
        w->positionAnimation()->warp();
        w->sizeAnimation()->warp();
        w->presentation().alpha(Desktop::View::WINDOW_ALPHA_FADE)->warp();
    }

    std::erase_if(g_openWindows, [&](const auto& ref) { return ref.expired() || ref == w; });
    g_openWindows.emplace_back(w);

    g_pHyprRenderer->damageWindow(w);
    if (Animation::mgr())
        Animation::mgr()->requestTick();
}

// ── close: claimed snapshot + custom pass element ───────────────────────────

// Some clients (foot, notably) unmap by committing a null buffer, so the
// snapshot Hyprland takes on close has the border and shadow but no content.
// Keep a reference to every window's latest surface texture (no copy) so the
// close effect can put the content back.
struct SRetained {
    PHLWINDOWREF window;
    SP<ITexture> texture;
};
static std::unordered_map<Desktop::View::CWindow*, SRetained> g_retained;

static SP<ITexture>                                           surfaceTexture(PHLWINDOW w) {
    const auto S = w ? w->wlSurface() : nullptr;
    const auto R = S ? S->resource() : nullptr;
    return R ? R->m_current.texture : nullptr;
}

static void retainSurfaceTextures() {
    std::erase_if(g_retained, [](const auto& kv) { return kv.second.window.expired(); });

    if (!cfg.enabled->value() || parseEffect(cfg.closeEffect->value()) == FX_NONE) {
        g_retained.clear();
        return;
    }

    for (const auto& w : Desktop::windowState()->windows()) {
        if (!w || !w->mapped())
            continue;
        const auto TEX = surfaceTexture(w);
        if (TEX && TEX->ok() && TEX->m_type != TEXTURE_EXTERNAL)
            g_retained[w.get()] = SRetained{.window = w, .texture = TEX};
    }
}

struct SPendingClose {
    PHLMONITORREF     monitor;
    PHLWORKSPACEREF   workspace;
    Vector2D          pos, size; // window main box, global logical
    CBox              fullBox;   // incl. decorations, global logical
    Vector2D          cursor;    // global logical
    Clock::time_point when;
    SP<ITexture>      content;   // set when the surface had already dropped its buffer
    float             round = 0.F, roundPow = 2.F;
};

struct SCloseFx {
    SP<IFramebuffer>   snapshot;
    PHLMONITORREF      monitor;
    PHLWORKSPACEREF    workspace;
    CBox               box;    // full window box, monitor-local logical
    Vector2D           target; // lamp target, monitor-local logical
    Vector2D           impact; // window-normalized
    eEffect            effect = FX_NONE;
    Clock::time_point  start;
    float              durMs = 500.F;
    float              seed  = 0.F;
    std::vector<float> mesh;
    uint64_t           meshId = 0;
    SP<ITexture>       content;
    CBox               contentBox; // main window box, monitor-local logical
    float              round = 0.F, roundPow = 2.F;
};

struct SHeldSibling {
    PHLWINDOWREF      window;
    Vector2D          holdPos, holdSize;
    Clock::time_point started, releaseAt;
};

static std::vector<SPendingClose> g_pendingClose;
static std::vector<SCloseFx>      g_closeFx;
static std::vector<SHeldSibling>  g_heldSiblings;

static bool holdSiblingsStep() {
    if (g_heldSiblings.empty())
        return false;

    const auto NOW = Clock::now();
    std::erase_if(g_heldSiblings, [&](const SHeldSibling& h) {
        const auto W = h.window.lock();
        if (!W || !W->mapped() || W->isHidden() || W->isFloating() || NOW >= h.releaseAt)
            return true;
        auto& PA = W->positionAnimation();
        auto& SA = W->sizeAnimation();
        if (!PA || !SA)
            return true;
        const bool MOVED = (PA->goal() - h.holdPos).size() > 1.0 || (SA->goal() - h.holdSize).size() > 1.0;
        if (!MOVED)
            return NOW - h.started > std::chrono::milliseconds(80);
        PA->setValue(h.holdPos);
        SA->setValue(h.holdSize);
        if (const auto M = W->m_monitor.lock())
            g_pHyprRenderer->damageMonitor(M);
        return false;
    });
    return !g_heldSiblings.empty();
}

static void                       onWindowClose(PHLWINDOW w) {
    if (!cfg.enabled->value() || skipWindow(w))
        return;
    const auto EFFECT = parseEffect(cfg.closeEffect->value());
    if (EFFECT == FX_NONE)
        return;

    const auto MON = w->m_monitor.lock();
    if (!MON)
        return;

    // Briefly hold tiled siblings on the same workspace at their pre-close
    // geometry so they don't immediately expand across the closing window
    // and visually bury the close effect.
    if (!w->isFloating() && w->m_workspace) {
        const auto  NOW    = Clock::now();
        const float DUR_MS = durationFor(EFFECT, closeDuration());
        const int   HOLD   = sc<int>(std::clamp(DUR_MS * 0.45F, 260.F, 520.F));
        for (const auto& sib : Desktop::windowState()->windows()) {
            if (!sib || sib == w || !sib->mapped() || sib->isHidden() || sib->isFloating() || sib->m_workspace != w->m_workspace)
                continue;
            const auto POS  = sib->position(Desktop::View::IGeometric::GEOMETRIC_CURRENT);
            const auto SIZE = sib->size(Desktop::View::IGeometric::GEOMETRIC_CURRENT);
            std::erase_if(g_heldSiblings, [&](const SHeldSibling& h) { return h.window.lock() == sib; });
            g_heldSiblings.push_back(SHeldSibling{
                .window    = sib,
                .holdPos   = POS,
                .holdSize  = SIZE,
                .started   = NOW,
                .releaseAt = NOW + std::chrono::milliseconds(HOLD),
            });
        }
    }

    SP<ITexture> content;
    if (!surfaceTexture(w)) {
        if (const auto IT = g_retained.find(w.get()); IT != g_retained.end())
            content = IT->second.texture;
    }

    g_pendingClose.push_back(SPendingClose{
                              .monitor   = MON,
                              .workspace = w->m_workspace,
                              .pos       = w->position(Desktop::View::IGeometric::GEOMETRIC_CURRENT),
                              .size      = w->size(Desktop::View::IGeometric::GEOMETRIC_CURRENT),
                              .fullBox   = w->getFullWindowBoundingBox(),
                              .cursor    = g_pInputManager->getMouseCoordsInternal(),
                              .when      = Clock::now(),
                              .content   = content,
                              .round     = w->presentation().rounding(),
                              .roundPow  = w->presentation().roundingPower(),
    });
}

// Hyprland creates the fadeout right after emitting window.close; on the next
// frame (or tick) we take it over before anything has drawn it.
static void claimPendingCloses() {
    if (g_pendingClose.empty())
        return;

    std::erase_if(g_pendingClose, [](const auto& p) { return p.monitor.expired() || Clock::now() - p.when > std::chrono::seconds(2); });
    if (g_pendingClose.empty())
        return;

    const auto matchIndex = [](const SClaimedFadeout& c) -> int {
        for (size_t i = 0; i < g_pendingClose.size(); ++i) {
            const auto& P   = g_pendingClose[i];
            const auto  MON = P.monitor.lock();
            if (!MON || P.monitor != c.monitor)
                continue;
            const Vector2D LOCAL = P.pos - MON->m_position;
            if (std::abs(LOCAL.x - c.sourcePos.x) < 2.0 && std::abs(LOCAL.y - c.sourcePos.y) < 2.0 && std::abs(P.size.x - c.sourceSize.x) < 2.0 &&
                std::abs(P.size.y - c.sourceSize.y) < 2.0)
                return sc<int>(i);
        }
        return -1;
    };

    const auto EFFECT = parseEffect(cfg.closeEffect->value());
    if (EFFECT == FX_NONE) {
        g_pendingClose.clear();
        return;
    }

    auto claimed = claimWindowFadeouts([&](const SClaimedFadeout& c) { return matchIndex(c) >= 0; });

    for (auto& c : claimed) {
        const int IDX = matchIndex(c);
        if (IDX < 0)
            continue;

        const auto P   = g_pendingClose[IDX];
        const auto MON = P.monitor.lock();
        g_pendingClose.erase(g_pendingClose.begin() + IDX);
        if (!MON)
            continue;

        SCloseFx fx;
        fx.snapshot  = c.snapshot;
        fx.monitor   = MON;
        fx.workspace = P.workspace;
        fx.box       = P.fullBox.copy().translate(-MON->m_position);
        fx.target    = lampTarget(MON);
        fx.effect    = EFFECT;
        fx.start     = Clock::now();
        fx.durMs     = durationFor(EFFECT, closeDuration());
        fx.seed      = randomSeed();
        fx.content   = P.content;
        fx.contentBox = CBox{P.pos - MON->m_position, P.size};
        fx.round     = P.round;
        fx.roundPow  = P.roundPow;

        // shatter top-down from the upper-middle of the window
        fx.impact = {0.5 + (fx.seed - 0.5) * 0.14, 0.24 + (randomSeed() - 0.5) * 0.10};

        if (EFFECT == FX_SHATTER) {
            fx.mesh   = makeShatterMesh(sc<float>(fx.box.w / std::max(1.0, fx.box.h)), fx.impact, fx.seed);
            fx.meshId = nextMeshId();
        }

        g_closeFx.emplace_back(std::move(fx));
        g_pHyprRenderer->damageMonitor(MON);
    }

    if (!claimed.empty() && Animation::mgr())
        Animation::mgr()->requestTick();
}

static bool closeFxVisible(const SCloseFx& fx, PHLMONITOR mon) {
    if (fx.monitor != mon)
        return false;
    const auto WS = fx.workspace.lock();
    if (!WS)
        return true;
    return WS == mon->m_activeWorkspace || WS == mon->m_activeSpecialWorkspace;
}

class CFxCloseElement : public IPassElement {
  public:
    CFxCloseElement(PHLMONITORREF monitor) : m_monitor(monitor) {}
    virtual ~CFxCloseElement() = default;

    virtual std::vector<UP<IPassElement>> draw(CRenderContext& ctx) override {
        const auto MON = m_monitor.lock();
        if (!MON || !g_pFxRenderer || g_unloading)
            return {};

        const float SCALE = MON->m_scale;
        const CBox  WHOLE = {0, 0, MON->m_transformedSize.x, MON->m_transformedSize.y};

        for (const auto& fx : g_closeFx) {
            if (!closeFxVisible(fx, MON) || !fx.snapshot || !fx.snapshot->getTexture())
                continue;

            const auto TEX = fx.snapshot->getTexture();
            const CBox WIN = fx.box.copy().scale(SCALE);

            SFxParams  p;
            p.effect = fx.effect;
            p.t      = progressOf(fx.start, fx.durMs);
            p.seed   = fx.seed;
            p.time   = std::chrono::duration<float>(Clock::now() - fx.start).count();
            p.scale  = SCALE;
            p.win    = WIN;
            p.src    = CBox{{0, 0}, TEX->m_size};
            p.dest   = effectDestBox(fx.effect, WIN, WHOLE, SCALE);
            p.target = fx.target * SCALE;
            p.impact = fx.impact;
            p.mesh   = &fx.mesh;
            p.meshId = fx.meshId;
            applyTheme(p);

            if (fx.content) {
                p.content    = fx.content;
                p.contentBox = fx.contentBox.copy().scale(SCALE);
                p.round      = fx.round * SCALE;
                p.roundPow   = fx.roundPow;
            }

            g_pFxRenderer->draw(ctx, TEX, p);
        }

        return {};
    }

    virtual bool needsLiveBlur(CRenderContext&) override {
        return false;
    }
    virtual bool needsPrecomputeBlur(CRenderContext&) override {
        return false;
    }
    virtual bool disableSimplification(CRenderContext&) override {
        return true;
    }
    virtual bool undiscardable(CRenderContext&) override {
        return true;
    }
    virtual const char* passName() override {
        return "CFxCloseElement";
    }
    virtual ePassElementType type() override {
        return EK_CUSTOM;
    }

  private:
    PHLMONITORREF m_monitor;
};

// ── desktop snow ────────────────────────────────────────────────────────────
//
// Eight layers of flakes, far -> near: tiny, faint and slow at the back; big,
// turning six-armed crystals near the front; one sparse layer of large,
// out-of-focus flakes right "at the lens". Each layer's offset is integrated
// here every frame (fall speed + gusting wind), so changing the wind never
// makes the flakes jump. Snow slowly settles on window tops and falls off
// when a window is moved or resized.

struct SSnowLayerDef {
    float cell, radius, alpha, kind, fall, windK; // logical px, px/s
};

static constexpr std::array<SSnowLayerDef, 8> SNOW_LAYERS = {{
    {26, 0.9F, 0.35F, 0, 14, 0.3F},
    {38, 1.3F, 0.45F, 0, 20, 0.4F},
    {56, 1.8F, 0.55F, 0, 28, 0.5F},
    {80, 2.6F, 0.70F, 0, 38, 0.65F},
    {110, 4.5F, 0.85F, -1, 52, 0.8F},
    {160, 6.5F, 0.90F, -1, 70, 1.0F},
    {240, 9.5F, 0.92F, -1, 95, 1.2F},
    {480, 22.F, 0.16F, 1, 150, 1.5F},
}};

struct SSnowMon {
    std::array<Vector2D, 8> offset;     // logical px
    float                   ground = 0; // snowbank height, logical px
};

static constexpr float GROUND_MAX = 24.F; // logical px

struct SSnowCapState {
    PHLWINDOWREF window;
    float        height = 0.F; // logical px
    Vector2D     lastPos, lastSize;
    float        seed    = 0.F;
    bool         visible = false;
};

static std::unordered_map<Desktop::View::CWindow*, SSnowCapState> g_snowCaps;
static std::unordered_map<std::string, SSnowMon>                  g_snowMons; // by monitor name
static Clock::time_point                                          g_snowStart = Clock::now(), g_snowLast = Clock::now();
static float                                                      g_snowSway    = 0.F;
static bool                                                       g_snowRunning = false;
static Clock::time_point                                          g_rainLast    = Clock::now();

static constexpr float CAP_MAX = 11.F; // logical px of snow on a window top

// The master switch: off means everything, scenes and motion included.
static bool fxEnabled() {
    return cfg.enabled && cfg.enabled->value();
}

static bool        followWeatherOn();
static std::string liveSnowKind();
static std::string liveRainKind();
static std::string liveSnowWind();
static float       liveWindSign();

static bool snowOn() {
    return (fxEnabled() && cfg.snow && cfg.snow->value()) || (followWeatherOn() && !liveSnowKind().empty());
}

static std::string effectiveSnowAmount() {
    if (followWeatherOn()) {
        const auto K = liveSnowKind();
        if (!K.empty())
            return K;
    }
    return cfg.snowAmount->value();
}

static float snowDensity() {
    const auto A = effectiveSnowAmount();
    return A == "light" ? 0.22F : A == "heavy" ? 0.62F : A == "blizzard" ? 0.88F : 0.40F;
}

static float snowSpeedK() {
    return effectiveSnowAmount() == "blizzard" ? 1.55F : 1.F;
}

// px/s, gusting
static float snowWindAt(float t) {
    const std::string W = followWeatherOn() ? liveSnowWind() : cfg.snowWind->value();
    float             base = 6.F, gust = 10.F;
    if (W == "calm")
        base = 0.F, gust = 4.F;
    else if (W == "windy")
        base = 45.F, gust = 55.F;
    if (effectiveSnowAmount() == "blizzard")
        base *= 2.F, gust *= 1.6F;
    const float G = 0.55F * std::sin(t * 0.11F) + 0.3F * std::sin(t * 0.29F + 1.7F) + 0.15F * std::sin(t * 0.83F + 4.1F);
    const float S = followWeatherOn() ? liveWindSign() : 1.F;
    return (base + gust * G) * S;
}

static bool snowMonitorPaused(PHLMONITOR m) {
    const auto& FS = Fullscreen::controller();
    return FS && FS->hasFullscreen(m, true);
}

static bool sessionLocked() {
    return g_pSessionLockManager && g_pSessionLockManager->isSessionLocked();
}

// Weather is drawn (and ticks) only on monitors that are on, unlocked and
// not showing a fullscreen window; with none, everything stops until the
// 1 s sync timer sees one again.
static bool weatherVisibleOn(PHLMONITOR m) {
    return m && !m->m_isUnsafeFallback && m->m_enabled && m->m_dpmsStatus && !sessionLocked() && !snowMonitorPaused(m);
}

static bool snowWindowEligible(PHLWINDOW w, PHLMONITOR m) {
    if (!w || !w->mapped() || w->isHidden() || !w->m_workspace || skipWindow(w))
        return false;
    if (w->m_monitor.lock() != m)
        return false;
    if (w->m_workspace != m->m_activeWorkspace && w->m_workspace != m->m_activeSpecialWorkspace)
        return false;
    return !w->m_workspace->m_renderOffset->isBeingAnimated();
}

static void snowStep() {
    const auto  NOW = Clock::now();
    const float DT  = std::clamp(std::chrono::duration<float>(NOW - g_snowLast).count(), 0.F, 0.1F);
    const float T   = std::chrono::duration<float>(NOW - g_snowStart).count();
    g_snowLast      = NOW;
    g_snowSway += DT;

    const float WIND = snowWindAt(T), SPEED = snowSpeedK();
    for (const auto& m : State::monitorState()->monitors()) {
        if (!m)
            continue;
        auto& S = g_snowMons[m->m_name];
        for (size_t i = 0; i < SNOW_LAYERS.size(); ++i) {
            const auto& L = SNOW_LAYERS[i];
            S.offset[i].x += WIND * L.windK * DT;
            S.offset[i].y += L.fall * SPEED * DT;
            const double WRAP = L.cell * 1000.0; // the shader's cell pattern repeats here
            S.offset[i].x     = std::fmod(S.offset[i].x, WRAP);
            S.offset[i].y     = std::fmod(S.offset[i].y, WRAP);
        }
        if (!snowMonitorPaused(m))
            S.ground = std::min(GROUND_MAX, S.ground + DT * GROUND_MAX * snowDensity() / 36.F);
    }

    // settling snow
    const bool SETTLE = cfg.snowSettle->value();
    for (auto& [k, c] : g_snowCaps)
        c.visible = false;
    for (const auto& w : Desktop::windowState()->windows()) {
        const auto M = w ? w->m_monitor.lock() : nullptr;
        if (!M || !snowWindowEligible(w, M) || snowMonitorPaused(M))
            continue;
        auto&      C    = g_snowCaps[w.get()];
        const auto POS  = w->position(Desktop::View::IGeometric::GEOMETRIC_CURRENT);
        const auto SIZE = w->size(Desktop::View::IGeometric::GEOMETRIC_CURRENT);
        if (C.window.expired() || C.window.get() != w.get()) {
            C          = SSnowCapState{};
            C.window   = w;
            C.lastPos  = POS;
            C.lastSize = SIZE;
            C.seed     = std::fmod(sc<float>(reinterpret_cast<uintptr_t>(w.get()) % 9973) * 0.6180339F, 1.F);
        }
        const bool MOVED = (POS - C.lastPos).size() > 0.5 || (SIZE - C.lastSize).size() > 0.5;
        C.lastPos        = POS;
        C.lastSize       = SIZE;
        if (MOVED)
            C.height = std::max(0.F, C.height - DT * CAP_MAX * 6.F); // knocked off
        else if (SETTLE)
            C.height = std::min(CAP_MAX, C.height + DT * CAP_MAX * snowDensity() / 45.F);
        C.visible = SETTLE;
    }
    std::erase_if(g_snowCaps, [](const auto& kv) { return kv.second.window.expired(); });
}

static std::vector<SSnowCap> snowCapsFor(PHLMONITOR m) {
    std::vector<SSnowCap> out;
    if (!cfg.snowSettle->value())
        return out;

    std::vector<PHLWINDOW> floating;
    for (const auto& w : Desktop::windowState()->windows())
        if (snowWindowEligible(w, m) && w->isFloating())
            floating.push_back(w);

    const float SCALE = m->m_scale;
    for (const auto& [ptr, c] : g_snowCaps) {
        const auto W = c.window.lock();
        if (!W || !c.visible || c.height < 0.3F || !snowWindowEligible(W, m))
            continue;
        const auto POS     = W->position(Desktop::View::IGeometric::GEOMETRIC_CURRENT) - m->m_position;
        const auto SIZE    = W->size(Desktop::View::IGeometric::GEOMETRIC_CURRENT);
        const CBox CAPZONE = {POS.x, POS.y - CAP_MAX * 1.6, SIZE.x, CAP_MAX * 1.6};
        // something floating over the window's top edge would be snowed on: skip it
        const bool COVERED = std::ranges::any_of(floating, [&](const PHLWINDOW& f) {
            if (f == W)
                return false;
            CBox fb = {f->position(Desktop::View::IGeometric::GEOMETRIC_CURRENT) - m->m_position, f->size(Desktop::View::IGeometric::GEOMETRIC_CURRENT)};
            return !fb.intersection(CAPZONE).empty();
        });
        if (COVERED)
            continue;
        // sit on the outside of the border: its outer radius is rounding + border
        const double BS    = W->presentation().borderSize();
        const double R     = W->presentation().rounding();
        const CBox   OUTER = CBox{POS, SIZE}.expand(BS);
        out.push_back({.box      = OUTER.copy().scale(SCALE),
                       .height   = c.height * SCALE,
                       .round    = sc<float>(R > 0 ? R + BS : 0) * SCALE,
                       .roundPow = W->presentation().roundingPower(),
                       .seed     = c.seed});
    }
    return out;
}

class CSnowElement : public IPassElement {
  public:
    CSnowElement(PHLMONITORREF monitor, bool flakes, bool caps) : m_monitor(monitor), m_flakes(flakes), m_caps(caps) {}
    virtual ~CSnowElement() = default;

    virtual std::vector<UP<IPassElement>> draw(CRenderContext& ctx) override {
        const auto MON = m_monitor.lock();
        if (!MON || !g_pFxRenderer || g_unloading)
            return {};
        const float SCALE = MON->m_scale;

        SSnowParams p;
        p.box         = {0, 0, MON->m_transformedSize.x, MON->m_transformedSize.y};
        p.scale       = SCALE;
        p.density     = snowDensity();
        p.swayT       = g_snowSway;
        const auto& S = g_snowMons[MON->m_name];
        p.ground      = S.ground * SCALE;
        for (size_t i = 0; i < SNOW_LAYERS.size(); ++i) {
            const auto& L = SNOW_LAYERS[i];
            p.layers.push_back({.cell = L.cell * SCALE, .radius = L.radius * SCALE, .alpha = L.alpha, .kind = L.kind, .offset = S.offset[i] * SCALE});
        }

        g_pFxRenderer->drawSnow(ctx, p, m_caps ? snowCapsFor(MON) : std::vector<SSnowCap>{}, m_flakes,
                                std::chrono::duration<float>(Clock::now() - g_snowStart).count());
        return {};
    }

    virtual bool needsLiveBlur(CRenderContext&) override {
        return false;
    }
    virtual bool needsPrecomputeBlur(CRenderContext&) override {
        return false;
    }
    virtual bool disableSimplification(CRenderContext&) override {
        return true;
    }
    virtual bool undiscardable(CRenderContext&) override {
        return true;
    }
    virtual const char* passName() override {
        return "CSnowElement";
    }
    virtual ePassElementType type() override {
        return EK_CUSTOM;
    }

  private:
    PHLMONITORREF m_monitor;
    bool          m_flakes = true, m_caps = true;
};

// The tick only comes while someone asks for one: (re)start it.
static bool weatherOn();
static bool weatherVisibleAnywhere() {
    if (!weatherOn() || sessionLocked())
        return false;
    return std::ranges::any_of(State::monitorState()->monitors(), [](const auto& m) { return weatherVisibleOn(m); });
}

static void snowKick() {
    if (g_unloading || !weatherVisibleAnywhere())
        return;
    if (!g_snowRunning) {
        g_snowLast = Clock::now();
        g_rainLast = g_snowLast;
    }
    g_snowRunning = true;
    if (Animation::mgr())
        Animation::mgr()->requestTick();
}

// ── desktop rain ────────────────────────────────────────────────────────────
//
// Five layers of streaks (far: short, faint, slow; near: long, soft, fast),
// all slanting with the wind. Drops splash on the ground and on window tops;
// heavier rain adds low haze, and a storm adds lightning.

struct SRainLayerDef {
    float cellW, cellH, length, width, alpha, speed; // logical px, px/s
};

static constexpr std::array<SRainLayerDef, 5> RAIN_LAYERS = {{
    {14, 90, 14, 0.7F, 0.16F, 700},
    {22, 130, 22, 0.9F, 0.22F, 950},
    {34, 180, 34, 1.1F, 0.30F, 1250},
    {52, 260, 52, 1.5F, 0.38F, 1600},
    {90, 420, 85, 2.4F, 0.30F, 2100},
}};

struct SRainAmount {
    float density, speed, length, slant, mist;
    bool  storm;
};

static SRainAmount rainAmount() {
    std::string A = cfg.rainAmount->value();
    if (followWeatherOn()) {
        const auto K = liveRainKind();
        if (!K.empty())
            A = K;
    }
    const float S = followWeatherOn() ? liveWindSign() : 1.F;
    if (A == "drizzle")
        return {0.18F, 0.75F, 0.6F, 0.04F * S, 0.F, false};
    if (A == "downpour")
        return {0.60F, 1.15F, 1.15F, 0.16F * S, 0.10F, false};
    if (A == "storm")
        return {0.72F, 1.25F, 1.2F, 0.26F * S, 0.14F, true};
    return {0.35F, 1.F, 1.F, 0.10F * S, 0.05F, false};
}

static bool rainOn() {
    return (fxEnabled() && cfg.rain && cfg.rain->value()) || (followWeatherOn() && !liveRainKind().empty());
}

static bool matrixOn();
static bool ambientOn();
static bool waterOn();
static bool weatherOn() {
    return snowOn() || rainOn() || matrixOn() || ambientOn() || followWeatherOn();
}

struct SRainMon {
    std::array<double, 5> offset{}; // logical px, along the fall
};

static std::unordered_map<std::string, SRainMon> g_rainMons;
static float                                     g_rainFlash = 0.F;
static Clock::time_point                         g_nextBolt  = Clock::now() + std::chrono::seconds(4), g_boltAt{};

static float boltEnvelope(float t) {
    const auto pulse = [&](float at, float len, float k) { return t < at ? 0.F : k * std::exp(-(t - at) / len); };
    return std::clamp(std::max({pulse(0.F, 0.06F, 1.F), pulse(0.14F, 0.05F, 0.55F), pulse(0.30F, 0.12F, 0.85F)}), 0.F, 1.F);
}

static void rainStep() {
    const auto  NOW = Clock::now();
    const float DT  = std::clamp(std::chrono::duration<float>(NOW - g_rainLast).count(), 0.F, 0.1F);
    g_rainLast      = NOW;

    const auto A = rainAmount();
    for (const auto& m : State::monitorState()->monitors()) {
        if (!m)
            continue;
        auto& R = g_rainMons[m->m_name];
        for (size_t i = 0; i < RAIN_LAYERS.size(); ++i) {
            R.offset[i] += RAIN_LAYERS[i].speed * A.speed * DT;
            R.offset[i] = std::fmod(R.offset[i], RAIN_LAYERS[i].cellH * 1000.0);
        }
    }

    g_rainFlash = 0.F;
    if (A.storm) {
        if (NOW >= g_nextBolt) {
            g_boltAt   = NOW;
            g_nextBolt = NOW + std::chrono::milliseconds(6000 + (std::rand() % 14000));
        }
        const float SINCE = std::chrono::duration<float>(NOW - g_boltAt).count();
        if (SINCE < 1.5F)
            g_rainFlash = boltEnvelope(SINCE);
    }
}

// Window tops that rain can splash on.
static std::vector<SSnowCap> rainSurfacesFor(PHLMONITOR m) {
    std::vector<SSnowCap>  out;
    std::vector<PHLWINDOW> floating, all;
    for (const auto& w : Desktop::windowState()->windows()) {
        if (!snowWindowEligible(w, m))
            continue;
        all.push_back(w);
        if (w->isFloating())
            floating.push_back(w);
    }
    const float SCALE = m->m_scale;
    for (const auto& W : all) {
        const auto POS  = W->position(Desktop::View::IGeometric::GEOMETRIC_CURRENT) - m->m_position;
        const auto SIZE = W->size(Desktop::View::IGeometric::GEOMETRIC_CURRENT);
        const CBox ZONE = {POS.x, POS.y - 20.0, SIZE.x, 20.0};
        if (std::ranges::any_of(floating, [&](const PHLWINDOW& f) {
                return f != W &&
                    !CBox{f->position(Desktop::View::IGeometric::GEOMETRIC_CURRENT) - m->m_position, f->size(Desktop::View::IGeometric::GEOMETRIC_CURRENT)}.intersection(ZONE).empty();
            }))
            continue;
        const double BS = W->presentation().borderSize();
        const double R  = W->presentation().rounding();
        out.push_back({.box   = CBox{POS, SIZE}.expand(BS).scale(SCALE),
                       .round = sc<float>(R > 0 ? R + BS : 0) * SCALE,
                       .seed  = std::fmod(sc<float>(reinterpret_cast<uintptr_t>(W.get()) % 7919) * 0.618034F, 1.F)});
    }
    return out;
}

class CRainElement : public IPassElement {
  public:
    CRainElement(PHLMONITORREF monitor, bool streaks, bool ground, bool surfaces, bool flash) :
        m_monitor(monitor), m_streaks(streaks), m_ground(ground), m_surfaces(surfaces), m_flash(flash) {}
    virtual ~CRainElement() = default;

    virtual std::vector<UP<IPassElement>> draw(CRenderContext& ctx) override {
        const auto MON = m_monitor.lock();
        if (!MON || !g_pFxRenderer || g_unloading)
            return {};
        const float SCALE = MON->m_scale;
        const auto  A     = rainAmount();

        SRainParams p;
        p.box     = {0, 0, MON->m_transformedSize.x, MON->m_transformedSize.y};
        p.scale   = SCALE;
        p.density = A.density;
        p.slant   = A.slant;
        p.flash   = m_flash ? g_rainFlash : 0.F;
        p.mist    = m_streaks ? A.mist : 0.F;
        p.time    = std::chrono::duration<float>(Clock::now() - g_snowStart).count();
        p.streaks = m_streaks;
        p.ground  = m_ground;
        const auto& R = g_rainMons[MON->m_name];
        for (size_t i = 0; i < RAIN_LAYERS.size(); ++i) {
            const auto& L = RAIN_LAYERS[i];
            p.layers.push_back({.cellW  = L.cellW * SCALE,
                                .cellH  = L.cellH * SCALE,
                                .length = L.length * A.length * SCALE,
                                .width  = L.width * SCALE,
                                .alpha  = L.alpha,
                                .offset = sc<float>(R.offset[i] * SCALE)});
        }
        if (m_surfaces)
            p.surfaces = rainSurfacesFor(MON);

        g_pFxRenderer->drawRain(ctx, p);
        return {};
    }

    virtual bool needsLiveBlur(CRenderContext&) override {
        return false;
    }
    virtual bool needsPrecomputeBlur(CRenderContext&) override {
        return false;
    }
    virtual bool disableSimplification(CRenderContext&) override {
        return true;
    }
    virtual bool undiscardable(CRenderContext&) override {
        return true;
    }
    virtual const char* passName() override {
        return "CRainElement";
    }
    virtual ePassElementType type() override {
        return EK_CUSTOM;
    }

  private:
    PHLMONITORREF m_monitor;
    bool          m_streaks, m_ground, m_surfaces, m_flash;
};

// ── matrix digital rain ─────────────────────────────────────────────────────

static bool matrixOn() {
    return fxEnabled() && cfg.matrix && cfg.matrix->value();
}

struct SMatrixLayerDef {
    float cellW, cellH, alpha, speed; // logical px, rows/s
};

static constexpr std::array<SMatrixLayerDef, 3> MATRIX_LAYERS = {{
    {10, 13, 0.32F, 7.F},
    {15, 19, 0.62F, 9.F},
    {22, 28, 0.95F, 11.F},
}};

class CMatrixElement : public IPassElement {
  public:
    CMatrixElement(PHLMONITORREF monitor, bool behind) : m_monitor(monitor), m_behind(behind) {}
    virtual ~CMatrixElement() = default;

    virtual std::vector<UP<IPassElement>> draw(CRenderContext& ctx) override {
        const auto MON = m_monitor.lock();
        if (!MON || !g_pFxRenderer || g_unloading)
            return {};
        const float SCALE = MON->m_scale;
        const auto& A     = cfg.matrixAmount->value();

        SMatrixParams p;
        p.box     = {0, 0, MON->m_transformedSize.x, MON->m_transformedSize.y};
        p.scale   = SCALE;
        p.density = A == "sparse" ? 0.28F : A == "dense" ? 0.78F : 0.55F;
        p.dim     = m_behind ? 0.35F : 0.F;
        p.time    = sc<float>(std::fmod(std::chrono::duration<double>(Clock::now() - g_snowStart).count(), 86400.0));
        p.seed    = sc<float>(std::hash<std::string>{}(MON->m_name) % 97);
        if (cfg.matrixColor->value() == "theme")
            p.color = currentTheme(false).accent;
        for (const auto& L : MATRIX_LAYERS)
            p.layers.push_back({.cellW = L.cellW * SCALE, .cellH = L.cellH * SCALE, .alpha = L.alpha, .speed = L.speed});

        g_pFxRenderer->drawMatrix(ctx, p);
        return {};
    }

    virtual bool needsLiveBlur(CRenderContext&) override {
        return false;
    }
    virtual bool needsPrecomputeBlur(CRenderContext&) override {
        return false;
    }
    virtual bool disableSimplification(CRenderContext&) override {
        return true;
    }
    virtual bool undiscardable(CRenderContext&) override {
        return true;
    }
    virtual const char* passName() override {
        return "CMatrixElement";
    }
    virtual ePassElementType type() override {
        return EK_CUSTOM;
    }

  private:
    PHLMONITORREF m_monitor;
    bool          m_behind = true;
};

// ── ambient scenes ──────────────────────────────────────────────────────────
//
// Leaves, blossoms and fireflies drift through layered cells like the snow;
// stars and the aurora sit behind the windows on a slightly darkened sky.
// Everything is a function of time, so there is no per-frame state: each
// layer's drift is computed in double precision and wrapped at AWRAP cells,
// which the shader hashes modulo, so the wrap is seamless.

static eAmbient ambientMode() {
    if (!cfg.ambient || !fxEnabled())
        return AMBIENT_NONE;
    const auto& A = cfg.ambient->value();
    return A == "leaves" ? AMBIENT_LEAVES
        : A == "blossoms" ? AMBIENT_BLOSSOMS
        : A == "fireflies" ? AMBIENT_FIREFLIES
        : A == "stars" ? AMBIENT_STARS
        : A == "aurora" ? AMBIENT_AURORA : AMBIENT_NONE;
}

static bool ambientOn() {
    return ambientMode() != AMBIENT_NONE;
}

// stars and the aurora belong to the sky
static bool ambientBehind() {
    const auto M = ambientMode();
    return M == AMBIENT_STARS || M == AMBIENT_AURORA || cfg.ambientLayer->value() != "front";
}

struct SAmbientLayerDef {
    float cell, size, alpha, soft, fall, drift; // logical px, px/s
};

static constexpr double AWRAP = 512.0;

static const std::vector<SAmbientLayerDef>& ambientLayers(eAmbient m) {
    static const std::vector<SAmbientLayerDef> LEAVES = {
        {120, 10, 0.55F, 1.5F, 24, 12}, {160, 14, 0.75F, 0.8F, 34, 18}, {210, 19, 0.92F, 0.5F, 46, 26}, {340, 34, 0.95F, 6.F, 72, 40}};
    static const std::vector<SAmbientLayerDef> BLOSSOMS = {
        {90, 5, 0.5F, 1.F, 16, 14}, {120, 7, 0.7F, 0.6F, 22, 20}, {160, 9, 0.85F, 0.4F, 30, 28}, {220, 13, 0.95F, 0.5F, 40, 36}, {330, 22, 0.9F, 5.F, 60, 52}};
    static const std::vector<SAmbientLayerDef> FIREFLIES = {{140, 3.5F, 0.65F, 0, -3, 2}, {200, 5.F, 0.9F, 0, -4, 3}, {300, 7.5F, 1.F, 0, -6, 4}};
    static const std::vector<SAmbientLayerDef> STARS = {{26, 1.0F, 0.55F, 0, 0, 0.6F}, {48, 1.4F, 0.8F, 0, 0, 1.F}, {90, 1.8F, 1.F, 0, 0, 1.6F}};
    switch (m) {
        case AMBIENT_LEAVES: return LEAVES;
        case AMBIENT_BLOSSOMS: return BLOSSOMS;
        case AMBIENT_FIREFLIES: return FIREFLIES;
        default: return STARS;
    }
}

static float ambientAmount(eAmbient m) {
    const auto& A = cfg.ambientAmount->value();
    const int   K = A == "light" ? 0 : A == "heavy" ? 2 : 1;
    switch (m) {
        case AMBIENT_LEAVES: return std::array{0.28F, 0.45F, 0.7F}[K];
        case AMBIENT_BLOSSOMS: return std::array{0.25F, 0.42F, 0.68F}[K];
        case AMBIENT_FIREFLIES: return std::array{0.3F, 0.5F, 0.75F}[K];
        case AMBIENT_STARS: return std::array{0.35F, 0.55F, 0.8F}[K];
        default: return std::array{0.3F, 0.55F, 0.9F}[K]; // aurora: brightness
    }
}

class CAmbientElement : public IPassElement {
  public:
    CAmbientElement(PHLMONITORREF monitor, bool behind) : m_monitor(monitor), m_behind(behind) {}
    virtual ~CAmbientElement() = default;

    virtual std::vector<UP<IPassElement>> draw(CRenderContext& ctx) override {
        const auto MON = m_monitor.lock();
        if (!MON || !g_pFxRenderer || g_unloading)
            return {};
        const float  SCALE = MON->m_scale;
        const auto   MODE  = ambientMode();
        const double T     = std::chrono::duration<double>(Clock::now() - g_snowStart).count();

        SAmbientParams p;
        p.mode   = MODE;
        p.box    = {0, 0, MON->m_transformedSize.x, MON->m_transformedSize.y};
        p.scale  = SCALE;
        p.amount = ambientAmount(MODE);
        p.time   = sc<float>(std::fmod(T, 86400.0));
        p.dim    = !m_behind ? 0.F : MODE == AMBIENT_STARS ? 0.45F : MODE == AMBIENT_AURORA ? 0.4F : MODE == AMBIENT_FIREFLIES ? 0.22F : 0.F;
        const double MS = std::hash<std::string>{}(MON->m_name) % 997; // monitors don't mirror each other
        for (const auto& L : ambientLayers(MODE)) {
            const double CELL = L.cell * SCALE, WRAP = AWRAP * CELL;
            p.layers.push_back({.cell   = sc<float>(CELL),
                                .size   = L.size * SCALE,
                                .alpha  = L.alpha,
                                .soft   = L.soft * SCALE,
                                .offset = {std::fmod(MS * CELL + T * L.drift * SCALE, WRAP), std::fmod(MS * CELL + T * L.fall * SCALE + WRAP * 64.0, WRAP)}});
        }
        if (cfg.ambientColor->value() == "theme") {
            const auto TH = currentTheme(false);
            p.themed      = true;
            p.accent      = TH.accent;
            p.accent2     = TH.accent2;
        }
        g_pFxRenderer->drawAmbient(ctx, p);
        return {};
    }

    virtual bool needsLiveBlur(CRenderContext&) override {
        return false;
    }
    virtual bool needsPrecomputeBlur(CRenderContext&) override {
        return false;
    }
    virtual bool disableSimplification(CRenderContext&) override {
        return true;
    }
    virtual bool undiscardable(CRenderContext&) override {
        return true;
    }
    virtual const char* passName() override {
        return "CAmbientElement";
    }
    virtual ePassElementType type() override {
        return EK_CUSTOM;
    }

  private:
    PHLMONITORREF m_monitor;
    bool          m_behind = true;
};

// ── live weather ("follow_weather") ─────────────────────────────────────────
//
// Reads cached Open-Meteo conditions from ~/.cache/omarchy-compiz/weather.state
// (refreshed asynchronously via ~/.local/bin/omarchy-compiz-weather every 10 min)
// and computes real-time sun/moon arcs and lunar phase from the local clock.

struct SLiveWeather {
    int     weatherCode = 0;
    float   cloudCover  = 0.25F; // 0..1
    float   windKmh     = 10.F;
    float   windDirDeg  = 270.F; // meteorological degrees (270 = west -> blows right)
    int     sunriseMin  = 390;   // minutes from local midnight
    int     sunsetMin   = 1110;
    int     demoMin     = -1;    // >= 0 overrides local clock for --demo presets
    int64_t fetchedAt   = 0;
    bool    loaded      = false;
};

static SLiveWeather                    g_liveWeather;
static std::filesystem::file_time_type g_weatherMtime{}, g_locMtime{};
static bool                            g_locChecked = false, g_locExisted = false;
static Clock::time_point               g_lastWeatherCheck{}, g_lastWeatherSpawn{}, g_skyLast = Clock::now();
static double                          g_cloudOff   = 0.0;
static pid_t                           g_weatherPid = -1;

static bool followWeatherOn() {
    return fxEnabled() && cfg.followWeather && cfg.followWeather->value();
}

// Meteorological wind_direction_10m is where wind comes FROM (270° = west -> blows +X right).
static float liveWindSign() {
    const float X = -std::sin(g_liveWeather.windDirDeg * 0.0174532925F);
    return X < -0.15F ? -1.F : 1.F;
}

static std::string liveRainKind() {
    const int C = g_liveWeather.weatherCode;
    if (C >= 95 && C <= 99)
        return "storm";
    if (C == 65 || C == 67 || C == 82)
        return "downpour";
    if (C == 61 || C == 63 || C == 66 || C == 80 || C == 81)
        return "rain";
    if (C >= 51 && C <= 57)
        return "drizzle";
    return "";
}

static std::string liveSnowKind() {
    const int C = g_liveWeather.weatherCode;
    if (C == 75 || C == 86)
        return g_liveWeather.windKmh >= 32.F ? "blizzard" : "heavy";
    if (C == 73 || C == 85)
        return "normal";
    if (C == 71 || C == 77)
        return "light";
    return "";
}

static std::string liveSnowWind() {
    if (g_liveWeather.windKmh >= 28.F)
        return "windy";
    if (g_liveWeather.windKmh >= 10.F)
        return "breezy";
    return "calm";
}

static float liveFog() {
    const int C = g_liveWeather.weatherCode;
    if (C == 45 || C == 48)
        return 0.78F;
    if (!liveRainKind().empty())
        return liveRainKind() == "storm" ? 0.22F : 0.14F;
    if (!liveSnowKind().empty())
        return 0.18F;
    return 0.F;
}

static float liveStorm() {
    const int C = g_liveWeather.weatherCode;
    if (C >= 95 && C <= 99)
        return 0.95F;
    if (C == 65 || C == 67 || C == 82)
        return 0.55F;
    if (C == 61 || C == 63 || C == 66 || C == 80 || C == 81 || C == 75 || C == 86)
        return 0.35F;
    if ((C >= 51 && C <= 57) || C == 71 || C == 73 || C == 77 || C == 85)
        return 0.22F;
    return 0.F;
}

static float liveClouds() {
    float     c = std::clamp(g_liveWeather.cloudCover, 0.F, 1.F);
    const int W = g_liveWeather.weatherCode;
    if (W >= 95 && W <= 99)
        c = std::max(c, 0.96F);
    else if (!liveRainKind().empty())
        c = std::max(c, liveRainKind() == "drizzle" ? 0.72F : 0.85F);
    else if (!liveSnowKind().empty())
        c = std::max(c, 0.78F);
    else if (W == 3)
        c = std::max(c, 0.82F);
    else if (W == 2)
        c = std::max(c, 0.40F);
    return c;
}

static void spawnWeatherRefresh() {
    if (g_weatherPid > 0)
        return;
    const char* HOME = getenv("HOME");
    if (!HOME)
        return;
    const std::string BIN = std::string(HOME) + "/.local/bin/omarchy-compiz-weather";
    if (!std::filesystem::exists(BIN))
        return;

    std::string binCopy = BIN;
    char*       argv[]  = {binCopy.data(), nullptr};
    pid_t       pid     = -1;
    if (posix_spawn(&pid, BIN.c_str(), nullptr, nullptr, argv, environ) == 0) {
        g_weatherPid       = pid;
        g_lastWeatherSpawn = Clock::now();
    }
}

static void liveWeatherPoll() {
    if (g_weatherPid > 0) {
        int status = 0;
        if (waitpid(g_weatherPid, &status, WNOHANG) != 0)
            g_weatherPid = -1;
    }

    if (!followWeatherOn())
        return;

    const auto NOW = Clock::now();
    if (g_liveWeather.loaded && NOW - g_lastWeatherCheck < std::chrono::seconds(2))
        return;
    g_lastWeatherCheck = NOW;

    const char* HOME = getenv("HOME");
    if (!HOME)
        return;
    const std::filesystem::path PATH = std::filesystem::path(HOME) / ".cache/omarchy-compiz/weather.state";

    std::error_code ec;
    const auto      WRITE = std::filesystem::last_write_time(PATH, ec);
    if (!ec && (!g_liveWeather.loaded || WRITE != g_weatherMtime)) {
        std::ifstream in(PATH);
        SLiveWeather  w;
        for (std::string line; std::getline(in, line);) {
            const auto EQ = line.find('=');
            if (EQ == std::string::npos || line.starts_with('#'))
                continue;
            const std::string K = line.substr(0, EQ);
            const std::string V = line.substr(EQ + 1);
            try {
                if (K == "weather_code")
                    w.weatherCode = std::stoi(V);
                else if (K == "cloud_cover")
                    w.cloudCover = std::clamp(std::stof(V) / 100.F, 0.F, 1.F);
                else if (K == "wind_kmh")
                    w.windKmh = std::clamp(std::stof(V), 0.F, 120.F);
                else if (K == "wind_dir")
                    w.windDirDeg = std::stof(V);
                else if (K == "sunrise_min")
                    w.sunriseMin = std::stoi(V);
                else if (K == "sunset_min")
                    w.sunsetMin = std::stoi(V);
                else if (K == "demo_min")
                    w.demoMin = std::stoi(V);
                else if (K == "fetched_at")
                    w.fetchedAt = std::stoll(V);
            } catch (...) {}
        }
        w.loaded       = true;
        g_liveWeather  = w;
        g_weatherMtime = WRITE;
    }

    // Watch Omarchy's location setting: if the user switches cities in the
    // Weather panel, refresh immediately instead of waiting 10 minutes.
    bool locChanged = false;
    {
        const std::filesystem::path LOC = std::filesystem::path(HOME) / ".local/state/omarchy/settings/weather.json";
        std::error_code             lec;
        const bool                  EX  = std::filesystem::exists(LOC, lec);
        const auto                  LMT = EX ? std::filesystem::last_write_time(LOC, lec) : std::filesystem::file_time_type{};
        if (!g_locChecked) {
            g_locChecked = true;
            g_locExisted = EX;
            g_locMtime   = LMT;
        } else if (EX != g_locExisted || (EX && LMT != g_locMtime)) {
            g_locExisted = EX;
            g_locMtime   = LMT;
            locChanged   = true;
        }
    }

    const int64_t NOW_EPOCH = sc<int64_t>(std::time(nullptr));
    const bool    STALE     = locChanged || !g_liveWeather.loaded || (NOW_EPOCH - g_liveWeather.fetchedAt) > 600;
    if (STALE && g_weatherPid <= 0 && (locChanged || g_lastWeatherSpawn == Clock::time_point{} || NOW - g_lastWeatherSpawn > std::chrono::seconds(30)))
        spawnWeatherRefresh();
}

static void skyStep() {
    const auto  NOW = Clock::now();
    const float DT  = std::clamp(std::chrono::duration<float>(NOW - g_skyLast).count(), 0.F, 0.1F);
    g_skyLast       = NOW;
    const float DIR = liveWindSign();
    g_cloudOff      = std::fmod(g_cloudOff + DIR * (0.010 + g_liveWeather.windKmh * 0.0016) * DT, 10000.0);
}

static SSkyParams buildSkyParams(PHLMONITOR m) {
    SSkyParams p;
    p.box      = {0, 0, m->m_transformedSize.x, m->m_transformedSize.y};
    p.scale    = m->m_scale;
    p.time     = std::chrono::duration<float>(Clock::now() - g_snowStart).count();
    p.clouds   = liveClouds();
    p.fog      = liveFog();
    p.storm    = liveStorm();
    p.flash    = g_rainFlash;
    p.cloudOff = sc<float>(g_cloudOff);
    const auto T = currentTheme(false);
    p.bg         = T.bg;
    p.accent     = T.accent;

    const std::time_t NOW_T = std::time(nullptr);
    std::tm           lt{};
    localtime_r(&NOW_T, &lt);

    const double NOW_MIN = g_liveWeather.demoMin >= 0 ? sc<double>(g_liveWeather.demoMin) : (lt.tm_hour * 60.0 + lt.tm_min + lt.tm_sec / 60.0);
    const double SR      = std::clamp(sc<double>(g_liveWeather.sunriseMin), 180.0, 660.0);
    const double SS      = std::clamp(sc<double>(g_liveWeather.sunsetMin), SR + 180.0, 1380.0);
    const double DAY_LEN = SS - SR;

    constexpr double PI = 3.14159265358979323846;

    // Sun position & smooth elevation across dawn -> day -> golden hour -> night
    const double DAY_FRAC = (NOW_MIN - SR) / DAY_LEN;
    double       sunElev  = -0.6;
    if (DAY_FRAC >= 0.0 && DAY_FRAC <= 1.0) {
        sunElev = std::sin(DAY_FRAC * PI);
    } else {
        const double dBefore = SR - NOW_MIN; // positive before sunrise
        const double dAfter  = NOW_MIN - SS; // positive after sunset
        const double distMin = DAY_FRAC < 0.0 ? dBefore : dAfter;
        sunElev              = -std::clamp(distMin / 90.0, 0.0, 1.0) * 0.65;
    }
    p.sunX    = sc<float>(std::clamp(0.10 + 0.80 * DAY_FRAC, 0.05, 0.95));
    p.sunY    = sc<float>(std::clamp(0.74 - 0.58 * sunElev, 0.12, 1.08));
    p.sunElev = sc<float>(sunElev);

    // Moon arc across the night sky (sunset -> midnight -> sunrise)
    const double NIGHT_LEN = 1440.0 - DAY_LEN;
    double       moonElev  = -0.6;
    double       moonX     = 0.5;
    if (NOW_MIN < SR || NOW_MIN > SS) {
        const double SINCE_SS   = NOW_MIN >= SS ? (NOW_MIN - SS) : (NOW_MIN + 1440.0 - SS);
        const double NIGHT_FRAC = std::clamp(SINCE_SS / std::max(NIGHT_LEN, 60.0), 0.0, 1.0);
        moonElev                = std::sin(NIGHT_FRAC * PI);
        moonX                   = 0.14 + 0.72 * NIGHT_FRAC;
    }
    p.moonX    = sc<float>(moonX);
    p.moonY    = sc<float>(std::clamp(0.68 - 0.52 * moonElev, 0.14, 1.05));
    p.moonElev = sc<float>(moonElev);

    // Real current lunar phase (0 = new, 0.5 = full), referenced to 2000-01-06 18:14 UTC
    constexpr double SYNODIC = 2551442.861;
    double           phase   = std::fmod(sc<double>(NOW_T) - 947182440.0, SYNODIC) / SYNODIC;
    if (phase < 0.0)
        phase += 1.0;
    p.moonPhase = sc<float>(phase);
    return p;
}

class CSkyElement : public IPassElement {
  public:
    CSkyElement(PHLMONITORREF monitor) : m_monitor(monitor) {}
    virtual ~CSkyElement() = default;

    virtual std::vector<UP<IPassElement>> draw(CRenderContext& ctx) override {
        const auto MON = m_monitor.lock();
        if (!MON || !g_pFxRenderer || g_unloading)
            return {};
        g_pFxRenderer->drawSky(ctx, buildSkyParams(MON));
        return {};
    }

    virtual bool needsLiveBlur(CRenderContext&) override {
        return false;
    }
    virtual bool needsPrecomputeBlur(CRenderContext&) override {
        return false;
    }
    virtual bool disableSimplification(CRenderContext&) override {
        return true;
    }
    virtual bool undiscardable(CRenderContext&) override {
        return true;
    }
    virtual const char* passName() override {
        return "CSkyElement";
    }
    virtual ePassElementType type() override {
        return EK_CUSTOM;
    }

  private:
    PHLMONITORREF m_monitor;
};

// ── water ripples ───────────────────────────────────────────────────────────
//
// A click on the bare desktop sends a ripple across the wallpaper, refracting
// it (the element copies the wallpaper just drawn and redraws it displaced).
// In the rain, raindrops ripple the desktop too.

static bool waterOn() {
    return cfg.water && cfg.water->value() && cfg.enabled->value();
}

struct SRippleG {
    Vector2D          pos; // global logical
    Clock::time_point born;
    float             strength = 1.F;
};

static std::vector<SRippleG> g_ripples;
static Clock::time_point     g_lastDrop = Clock::now();
static std::mt19937          g_waterRng{std::random_device{}()};

static float rippleLife(const SRippleG& r) {
    return r.strength > 0.5F ? 2.6F : 1.0F;
}

static double rippleRadius(const SRippleG& r, float age) {
    return r.strength > 0.5F ? 280.0 * age + 80.0 : 70.0 * age + 16.0;
}

static PHLMONITOR monitorAt(const Vector2D& pos) {
    for (const auto& m : State::monitorState()->monitors())
        if (m && !m->m_isUnsafeFallback && CBox{m->m_position, m->m_size}.containsPoint(pos))
            return m;
    return nullptr;
}

// nothing but wallpaper under the pointer: no window, bar, dock or notification
static bool desktopAt(const Vector2D& pos) {
    using namespace Desktop::View;
    if (Desktop::viewState()->hitTest().windowAt(pos, RESERVED_EXTENTS | INPUT_EXTENTS | ALLOW_FLOATING))
        return false;
    const auto MON = monitorAt(pos);
    if (!MON)
        return false;
    // a layer counts only where it takes input: the notification area, for
    // one, is a transparent strip down the whole side that clicks pass through
    const auto HIT = Desktop::viewState()->hitTest();
    for (size_t l = 1; l < MON->m_layerSurfaceLayers.size(); ++l) { // all but the background layer
        Vector2D coords;
        PHLLS    found;
        if (HIT.layerSurfaceAt(pos, &MON->m_layerSurfaceLayers[l], &coords, &found) && found) {
            const CBox G = found->m_geometry;
            if (!(G.w >= MON->m_size.x - 1 && G.h >= MON->m_size.y - 1)) // full-screen panels close on the click
                return false;
        }
    }
    return true;
}

static void addRipple(const Vector2D& pos, float strength) {
    g_ripples.push_back({pos, Clock::now(), strength});
    if (g_ripples.size() > 24)
        g_ripples.erase(g_ripples.begin());
    if (Animation::mgr())
        Animation::mgr()->requestTick();
}

// per tick: raindrops, expiry, damage. Returns whether anything is moving.
static bool waterStep() {
    const auto NOW = Clock::now();
    if (!waterOn()) {
        g_ripples.clear();
        return false;
    }
    if (rainOn()) {
        const float RATE = std::max(rainAmount().density, 0.1F) * 10.F; // drops/s per monitor
        const float DT   = std::clamp(std::chrono::duration<float>(NOW - g_lastDrop).count(), 0.F, 0.25F);
        g_lastDrop       = NOW;
        std::uniform_real_distribution<float> U(0.F, 1.F);
        for (const auto& m : State::monitorState()->monitors()) {
            if (!weatherVisibleOn(m))
                continue;
            for (float k = RATE * DT; k > 0.F; k -= 1.F)
                if (U(g_waterRng) < std::min(k, 1.F))
                    g_ripples.push_back({m->m_position + Vector2D{U(g_waterRng) * m->m_size.x, U(g_waterRng) * m->m_size.y}, NOW, 0.12F + 0.12F * U(g_waterRng)});
        }
        while (g_ripples.size() > 24)
            g_ripples.erase(g_ripples.begin());
    }
    for (const auto& r : g_ripples) {
        const float  AGE = std::chrono::duration<float>(NOW - r.born).count();
        const double R   = rippleRadius(r, AGE) + 30.0;
        g_pHyprRenderer->damageBox(CBox{r.pos.x - R, r.pos.y - R, 2 * R, 2 * R});
    }
    std::erase_if(g_ripples, [&](const auto& r) { return std::chrono::duration<float>(NOW - r.born).count() > rippleLife(r); });
    return !g_ripples.empty();
}

class CWaterElement : public IPassElement {
  public:
    CWaterElement(PHLMONITORREF monitor) : m_monitor(monitor) {}
    virtual ~CWaterElement() = default;

    virtual std::vector<UP<IPassElement>> draw(CRenderContext& ctx) override {
        const auto MON = m_monitor.lock();
        if (!MON || MON->m_isUnsafeFallback || !g_pFxRenderer || g_unloading)
            return {};
        const auto   NOW   = Clock::now();
        const float  SCALE = MON->m_scale;
        SWaterParams p;
        p.box   = {0, 0, MON->m_transformedSize.x, MON->m_transformedSize.y};
        p.scale = SCALE;
        for (const auto& r : g_ripples) {
            const float AGE = std::chrono::duration<float>(NOW - r.born).count();
            if (AGE > rippleLife(r) || !CBox{MON->m_position, MON->m_size}.expand(rippleRadius(r, AGE)).containsPoint(r.pos))
                continue;
            p.ripples.push_back({.pos = (r.pos - MON->m_position) * SCALE, .age = AGE, .strength = r.strength});
        }
        g_pFxRenderer->drawWater(ctx, p);
        return {};
    }

    virtual bool needsLiveBlur(CRenderContext&) override {
        return false;
    }
    virtual bool needsPrecomputeBlur(CRenderContext&) override {
        return false;
    }
    virtual bool disableSimplification(CRenderContext&) override {
        return true;
    }
    virtual bool undiscardable(CRenderContext&) override {
        return true;
    }
    virtual const char* passName() override {
        return "CWaterElement";
    }
    virtual ePassElementType type() override {
        return EK_CUSTOM;
    }

  private:
    PHLMONITORREF m_monitor;
};

// ── cursor effects ──────────────────────────────────────────────────────────
//
// sparkle trail, a find-my-pointer ring when the mouse is shaken, and
// firepaint: hold Super+Shift and move the mouse to draw fire, which burns out.

static constexpr float FIRE_LIFE = 3.2F;

struct SSparkleG {
    Vector2D pos, vel; // global logical, px/s
    float    life = 1.F, size = 6.F, white = 0.F, rot = 0.F, spin = 0.F;
};

struct SFireG {
    Vector2D          pos;
    Clock::time_point born;
    float             seed = 0.F;
};

static struct {
    bool                          have = false;
    Vector2D                      last;
    Clock::time_point             lastT = Clock::now();
    std::vector<SSparkleG>        sparkles;
    std::vector<SFireG>           fire;
    std::deque<Clock::time_point> flips;
    int                           lastDir = 0;
    bool                          ring    = false;
    Clock::time_point             ringStart;
    Vector2D                      ringAt;
    CBox                          lastDamage;
    std::mt19937                  rng{std::random_device{}()};
} g_cur;

static constexpr float RING_SECONDS = 1.1F;

static bool cursorFxOn() {
    return cfg.enabled->value() && (cfg.cursorTrail->value() == "sparkles" || cfg.cursorFind->value() || cfg.firepaint->value());
}

static bool cursorFxActive() {
    return !g_cur.sparkles.empty() || !g_cur.fire.empty() || g_cur.ring;
}

static bool cursorStep() {
    const auto NOW = Clock::now();
    if (!cursorFxOn() || sessionLocked()) {
        if (cursorFxActive() && g_cur.lastDamage.w > 0)
            g_pHyprRenderer->damageBox(g_cur.lastDamage);
        g_cur.sparkles.clear(), g_cur.fire.clear(), g_cur.ring = false, g_cur.have = false;
        g_cur.lastDamage = {};
        return false;
    }

    const Vector2D POS   = g_pInputManager->getMouseCoordsInternal();
    const float    DT    = std::clamp(std::chrono::duration<float>(NOW - g_cur.lastT).count(), 0.F, 0.1F);
    const Vector2D MOVED = g_cur.have ? POS - g_cur.last : Vector2D{};
    const double   DIST  = std::hypot(MOVED.x, MOVED.y);
    std::uniform_real_distribution<float> U(0.F, 1.F);

    // sparkles along the path
    if (cfg.cursorTrail->value() == "sparkles" && DIST > 1.5) {
        const int N = std::min(4, sc<int>(DIST / 14.0) + 1);
        for (int i = 0; i < N; ++i) {
            const float F = (i + U(g_cur.rng)) / N;
            g_cur.sparkles.push_back({.pos   = g_cur.last + MOVED * F + Vector2D{(U(g_cur.rng) - 0.5) * 8.0, (U(g_cur.rng) - 0.5) * 8.0},
                                      .vel   = {(U(g_cur.rng) - 0.5) * 30.0, 10.0 + U(g_cur.rng) * 25.0},
                                      .life  = 1.F,
                                      .size  = 4.F + U(g_cur.rng) * 6.F,
                                      .white = U(g_cur.rng),
                                      .rot   = U(g_cur.rng) * 0.8F,
                                      .spin  = (U(g_cur.rng) - 0.5F) * 3.F});
        }
        while (g_cur.sparkles.size() > 64)
            g_cur.sparkles.erase(g_cur.sparkles.begin());
    }
    for (auto& s : g_cur.sparkles) {
        s.life -= DT / 0.75F;
        s.pos = s.pos + s.vel * DT;
        s.rot += s.spin * DT;
    }
    std::erase_if(g_cur.sparkles, [](const auto& s) { return s.life <= 0.F; });

    // shake to find: four quick left/right reversals
    if (cfg.cursorFind->value() && std::abs(MOVED.x) > 5.0) {
        const int DIR = MOVED.x > 0 ? 1 : -1;
        if (g_cur.lastDir != 0 && DIR != g_cur.lastDir)
            g_cur.flips.push_back(NOW);
        g_cur.lastDir = DIR;
    }
    while (!g_cur.flips.empty() && NOW - g_cur.flips.front() > std::chrono::milliseconds(650))
        g_cur.flips.pop_front();
    if (g_cur.flips.size() >= 4) {
        g_cur.flips.clear();
        if (!g_cur.ring || std::chrono::duration<float>(NOW - g_cur.ringStart).count() > 0.5F)
            g_cur.ring = true, g_cur.ringStart = NOW;
    }
    if (g_cur.ring && std::chrono::duration<float>(NOW - g_cur.ringStart).count() >= RING_SECONDS)
        g_cur.ring = false;
    g_cur.ringAt = POS;

    // firepaint while Super+Shift is held
    if (cfg.firepaint->value() && g_cur.have) {
        const auto MODS = g_pInputManager->getModsFromAllKBs();
        if ((MODS & Input::HL_MODIFIER_META) && (MODS & Input::HL_MODIFIER_SHIFT)) {
            const Vector2D FROM = g_cur.fire.empty() ? g_cur.last : g_cur.fire.back().pos;
            const Vector2D D    = POS - FROM;
            const double   L    = std::hypot(D.x, D.y);
            const int      N    = g_cur.fire.empty() ? 1 : sc<int>(L / 9.0);
            for (int i = 1; i <= N; ++i)
                g_cur.fire.push_back({FROM + D * (g_cur.fire.empty() ? 1.0 : double(i) / N), NOW, U(g_cur.rng)});
            while (g_cur.fire.size() > 96)
                g_cur.fire.erase(g_cur.fire.begin());
        }
    }
    std::erase_if(g_cur.fire, [&](const auto& f) { return std::chrono::duration<float>(NOW - f.born).count() > FIRE_LIFE; });

    g_cur.have  = true;
    g_cur.last  = POS;
    g_cur.lastT = NOW;

    // repaint what changed: last frame's area and this one's
    double x0 = 1e9, y0 = 1e9, x1 = -1e9, y1 = -1e9;
    const auto grow = [&](const Vector2D& v, double pad) {
        x0 = std::min(x0, v.x - pad), y0 = std::min(y0, v.y - pad);
        x1 = std::max(x1, v.x + pad), y1 = std::max(y1, v.y + pad);
    };
    for (const auto& s : g_cur.sparkles)
        grow(s.pos, 40);
    for (const auto& f : g_cur.fire)
        grow(f.pos, 70);
    if (g_cur.ring)
        grow(g_cur.ringAt, 175);
    const CBox NOWBOX = x1 > x0 ? CBox{x0, y0, x1 - x0, y1 - y0} : CBox{};
    if (g_cur.lastDamage.w > 0)
        g_pHyprRenderer->damageBox(g_cur.lastDamage);
    if (NOWBOX.w > 0)
        g_pHyprRenderer->damageBox(NOWBOX);
    g_cur.lastDamage = NOWBOX;
    return cursorFxActive();
}

class CCursorFxElement : public IPassElement {
  public:
    CCursorFxElement(PHLMONITORREF monitor) : m_monitor(monitor) {}
    virtual ~CCursorFxElement() = default;

    virtual std::vector<UP<IPassElement>> draw(CRenderContext& ctx) override {
        const auto MON = m_monitor.lock();
        if (!MON || !g_pFxRenderer || g_unloading)
            return {};
        const auto      NOW   = Clock::now();
        const float     SCALE = MON->m_scale;
        const auto      TO    = [&](const Vector2D& v) { return (v - MON->m_position) * SCALE; };
        SCursorFxParams p;
        p.box      = {0, 0, MON->m_transformedSize.x, MON->m_transformedSize.y};
        p.scale    = SCALE;
        p.time     = sc<float>(std::fmod(std::chrono::duration<double>(NOW - g_snowStart).count(), 86400.0));
        p.accent   = currentTheme(false).accent;
        p.fireLife = FIRE_LIFE;
        for (const auto& s : g_cur.sparkles)
            p.sparkles.push_back({.pos = TO(s.pos), .life = s.life, .size = s.size * SCALE, .white = s.white, .rot = s.rot});
        for (const auto& f : g_cur.fire)
            p.fire.push_back({.pos = TO(f.pos), .age = std::chrono::duration<float>(NOW - f.born).count(), .seed = f.seed});
        if (g_cur.ring) {
            p.ring   = std::chrono::duration<float>(NOW - g_cur.ringStart).count() / RING_SECONDS;
            p.ringAt = TO(g_cur.ringAt);
        }
        g_pFxRenderer->drawCursorFx(ctx, p);
        return {};
    }

    virtual bool needsLiveBlur(CRenderContext&) override {
        return false;
    }
    virtual bool needsPrecomputeBlur(CRenderContext&) override {
        return false;
    }
    virtual bool disableSimplification(CRenderContext&) override {
        return true;
    }
    virtual bool undiscardable(CRenderContext&) override {
        return true;
    }
    virtual const char* passName() override {
        return "CCursorFxElement";
    }
    virtual ePassElementType type() override {
        return EK_CUSTOM;
    }

  private:
    PHLMONITORREF m_monitor;
};

// ── wobbly windows & workspace motion ───────────────────────────────────────
//
// Hyprland 0.57 has spring-mesh wobble (decoration:wobble) and spring
// animation curves built in. The plugin owns their settings as Compiz-style
// presets and applies them to Hyprland (again after every config reload).
// workspace_motion = "jelly" also feeds the workspace slide into each
// window's wobble, so windows jiggle as the workspace lands.

static std::string                 g_coreApplied;        // last Lua applied
static bool                        g_coreOwnsWobble = false, g_coreOwnsWorkspace = false, g_coreApplying = false;
static UP<SEventLoopDoLaterLock>   g_coreLater;
static bool                        g_coreLaterFired = false;

static bool wobblyActive() {
    return fxEnabled() && cfg.wobbly->value();
}

static std::string workspaceMotion() {
    return fxEnabled() ? cfg.workspaceMotion->value() : std::string{"off"};
}

static std::string coreLua() {
    std::string lua;
    if (wobblyActive()) {
        const auto& S = cfg.wobblyStyle->value();
        const char* P = S == "subtle" ? "stiffness = 260, damping = 16, mass = 1, intensity = 0.15" :
            S == "jelly"              ? "stiffness = 120, damping = 6, mass = 1, intensity = 0.5" :
                                        "stiffness = 180, damping = 10, mass = 1, intensity = 0.3";
        lua += std::format("hl.config({{ decoration = {{ wobble = {{ enabled = true, {} }} }} }}) ", P);
    } else if (g_coreOwnsWobble)
        lua += "hl.config({ decoration = { wobble = { enabled = false } } }) ";

    const auto M = workspaceMotion();
    if (M != "off") {
        const char* SP = M == "glide" ? "stiffness = 220, damping = 30, mass = 1" : M == "jelly" ? "stiffness = 170, damping = 15, mass = 1" :
                                                                                                    "stiffness = 180, damping = 17, mass = 1";
        lua += std::format("hl.curve(\"omarchy_compiz_ws\", {{ type = \"spring\", {} }}) ", SP);
        for (const char* leaf : {"workspaces", "workspacesIn", "workspacesOut"})
            lua += std::format("hl.animation({{ leaf = \"{}\", enabled = true, speed = 3, spring = \"omarchy_compiz_ws\", style = \"slide\" }}) ", leaf);
    }
    return lua;
}

static void applyCoreNow() {
    const std::string LUA = coreLua();
    const bool        WS  = workspaceMotion() != "off";
    if (LUA == g_coreApplied && WS == g_coreOwnsWorkspace)
        return;

    g_coreApplying = true;
    if (!WS && g_coreOwnsWorkspace) {
        // hand the workspace animations back to the config file
        g_coreOwnsWorkspace = false;
        HyprlandAPI::reloadConfig();
    }
    if (!LUA.empty())
        HyprlandAPI::invokeHyprctlCommand("eval", LUA);
    g_coreApplying      = false;
    g_coreApplied       = LUA;
    g_coreOwnsWobble    = wobblyActive();
    g_coreOwnsWorkspace = WS;
}

// cheap; called from the render loop and ticks, applies outside of them
static void syncCore() {
    if (g_unloading || !g_pEventLoopManager)
        return;
    if (coreLua() == g_coreApplied && (workspaceMotion() != "off") == g_coreOwnsWorkspace)
        return;
    if (g_coreLater && g_coreLaterFired)
        g_coreLater.reset();
    if (g_coreLater)
        return;
    g_coreLaterFired = false;
    g_coreLater      = g_pEventLoopManager->doLaterLock([] {
        g_coreLaterFired = true;
        if (!g_unloading)
            applyCoreNow();
    });
}

static std::unordered_map<void*, Vector2D> g_wsOffsets;

static void feedWorkspaceWobble() {
    if (workspaceMotion() != "jelly" || !wobblyActive()) {
        g_wsOffsets.clear();
        return;
    }
    std::unordered_map<void*, Vector2D> now;
    for (const auto& w : Desktop::windowState()->windows()) {
        if (!w || !w->mapped() || !w->m_workspace || skipWindow(w))
            continue;
        const auto& WS        = w->m_workspace;
        const bool  ANIMATING = WS->m_renderOffset->isBeingAnimated();
        const auto  IT        = g_wsOffsets.find(WS.get());
        if (!ANIMATING && IT == g_wsOffsets.end())
            continue;
        const Vector2D OFF  = WS->m_renderOffset->value();
        const Vector2D PREV = IT != g_wsOffsets.end() ? IT->second : OFF;
        if (ANIMATING)
            now[WS.get()] = OFF;
        if ((OFF - PREV).size() < 0.01)
            continue;
        const auto POS  = w->position(Desktop::View::IGeometric::GEOMETRIC_CURRENT);
        const auto SIZE = w->size(Desktop::View::IGeometric::GEOMETRIC_CURRENT);
        w->effects().onPositionUpdate(CBox{POS + PREV, SIZE}, CBox{POS + OFF, SIZE}, Desktop::View::WINDOW_UPDATE_ANIMATION);
    }
    g_wsOffsets = std::move(now);
}

// ── bar panels and popups ───────────────────────────────────────────────────
//
// The Omarchy bar's panels (clock, audio, network, …) are one full-screen
// overlay layer ("omarchy-keyboard-panel") with the card drawn inside it, and
// tray/media menus are xdg popups of the bar. Neither has window transformers,
// so for the length of the effect we hold the real surface at alpha 0 and draw
// its live buffer through the effect shader at the very end of the frame,
// cross-fading back to the real surface (with its blur) at the end.
// Open only: the shell fades a card out itself before unmapping it.

struct SPanelFx {
    PHLLSREF                  layer;
    WP<Desktop::View::CPopup> popup;
    PHLMONITORREF             monitor;
    eEffect                   effect = FX_NONE;
    Clock::time_point         start;
    float                     durMs = 280.F;
    float                     seed  = 0.F;
};

static std::vector<SPanelFx>                  g_panelFx;
static std::vector<WP<Desktop::View::CPopup>> g_newPopups;
static std::vector<Clock::time_point>         g_newPopupsWhen;

static eEffect panelEffect() {
    return cfg.enabled->value() ? parseEffect(cfg.panelEffect->value()) : FX_NONE;
}

static SP<ITexture> viewTexture(const SP<Desktop::View::IView>& v) {
    const auto S = v ? v->wlSurface() : nullptr;
    const auto R = S ? S->resource() : nullptr;
    const auto T = R ? R->m_current.texture : nullptr;
    return T && T->ok() && T->m_type != TEXTURE_EXTERNAL ? T : nullptr;
}

// The bar's inner edge (global logical y) and which way panels open from it.
static std::pair<double, float> barEdge(PHLMONITOR m, const CBox& fallback) {
    for (const auto& layer : m->m_layerSurfaceLayers) {
        for (const auto& ref : layer) {
            const auto LS = ref.lock();
            if (!LS || !LS->mapped() || LS->m_namespace != "omarchy-bar")
                continue;
            const CBox B = LS->m_geometry;
            if (B.w < B.h)
                break; // a side bar: just open from the panel's own top
            const bool TOP = B.y + B.h / 2.0 < m->m_position.y + m->m_size.y / 2.0;
            return TOP ? std::pair{B.y + B.h, 1.F} : std::pair{B.y, -1.F};
        }
    }
    return {fallback.y, 1.F};
}

static void setPanelAlpha(const SPanelFx& fx, float a) {
    if (const auto L = fx.layer.lock())
        L->alpha().get(Desktop::View::LS_ALPHA_FADE)->setValueAndWarp(a);
    else if (const auto P = fx.popup.lock())
        P->alpha().get(Desktop::View::POPUP_ALPHA_FADE)->setValueAndWarp(a);
}

static void startPanelFx(SPanelFx fx) {
    fx.effect = panelEffect();
    if (fx.effect == FX_NONE)
        return;
    fx.start = Clock::now();
    fx.durMs = sc<float>(cfg.panelDurationMs->value());
    fx.seed  = randomSeed();
    setPanelAlpha(fx, 0.F);
    if (const auto M = fx.monitor.lock())
        g_pHyprRenderer->damageMonitor(M);
    g_panelFx.push_back(fx);
    if (Animation::mgr())
        Animation::mgr()->requestTick();
}

static void onLayerOpened(PHLLS ls) {
    if (!ls || ls->m_namespace != "omarchy-keyboard-panel" || panelEffect() == FX_NONE || !viewTexture(ls))
        return;
    std::erase_if(g_panelFx, [&](const auto& fx) { return fx.layer.lock() == ls; });
    startPanelFx({.layer = ls, .monitor = ls->m_monitor});
}

static void onViewCreated(PHLVIEW v) {
    const auto P = Desktop::View::CPopup::fromView(v);
    if (!P || panelEffect() == FX_NONE)
        return;
    g_newPopups.emplace_back(P);
    g_newPopupsWhen.emplace_back(Clock::now());
}

// popups have no map event: start their effect on the first frame they are mapped
static void checkNewPopups() {
    for (size_t i = 0; i < g_newPopups.size();) {
        const auto P    = g_newPopups[i].lock();
        bool       drop = !P || Clock::now() - g_newPopupsWhen[i] > std::chrono::seconds(5);
        if (P && P->mapped()) {
            drop           = true;
            const auto OWN = P->layerOwner();
            const auto MON = P->getMonitor();
            if (OWN && MON && OWN->m_namespace.starts_with("omarchy-") && P->size().x > 1 && viewTexture(P))
                startPanelFx({.popup = P, .monitor = MON});
        }
        if (drop) {
            g_newPopups.erase(g_newPopups.begin() + i);
            g_newPopupsWhen.erase(g_newPopupsWhen.begin() + i);
        } else
            ++i;
    }
}

// per frame: keep the real surfaces hidden, cross-fade at the end, retire
static void updatePanelFx() {
    std::erase_if(g_panelFx, [](const SPanelFx& fx) {
        const auto L = fx.layer.lock();
        const auto P = fx.popup.lock();
        if ((!L && !P) || (L && !L->mapped()) || (P && !P->mapped()) || fx.monitor.expired())
            return true;
        const float T = progressOf(fx.start, fx.durMs);
        if (T >= 1.F) {
            setPanelAlpha(fx, 1.F);
            return true;
        }
        setPanelAlpha(fx, std::clamp((T - 0.8F) / 0.2F, 0.F, 1.F));
        return false;
    });
}

class CPanelFxElement : public IPassElement {
  public:
    CPanelFxElement(PHLMONITORREF monitor) : m_monitor(monitor) {}
    virtual ~CPanelFxElement() = default;

    virtual std::vector<UP<IPassElement>> draw(CRenderContext& ctx) override {
        const auto MON = m_monitor.lock();
        if (!MON || !g_pFxRenderer || g_unloading)
            return {};
        const float SCALE = MON->m_scale;
        const CBox  WHOLE = {0, 0, MON->m_transformedSize.x, MON->m_transformedSize.y};

        for (const auto& fx : g_panelFx) {
            if (fx.monitor != MON)
                continue;
            const auto          L = fx.layer.lock();
            const auto          P = fx.popup.lock();
            SP<ITexture>        tex;
            CBox                box;
            if (L) {
                tex = viewTexture(L);
                box = L->m_geometry;
            } else if (P) {
                tex = viewTexture(P);
                box = CBox{P->coordsGlobal(), P->size()};
            }
            if (!tex || box.w < 1 || box.h < 1)
                continue;

            const float T             = progressOf(fx.start, fx.durMs);
            const auto [EDGE, DIR]    = barEdge(MON, box);
            const CBox  WIN           = box.copy().translate(-MON->m_position).scale(SCALE);

            SFxParams   p;
            p.effect = fx.effect;
            p.t      = 1.F - T; // open: the effect played backwards
            p.seed   = fx.seed;
            p.time   = std::chrono::duration<float>(Clock::now() - fx.start).count();
            p.scale  = SCALE;
            p.win    = WIN;
            p.src    = WIN;
            p.dest   = effectDestBox(fx.effect, WIN, WHOLE, SCALE);
            p.target = {(EDGE - MON->m_position.y) * SCALE, DIR};
            p.impact = {0.5, 0.5};
            applyTheme(p);
            // cross-fade with the real surface over the last 20%
            const float FADE = 1.F - std::clamp((T - 0.8F) / 0.2F, 0.F, 1.F);
            if (FADE <= 0.F)
                continue;
            g_pFxRenderer->draw(ctx, tex, p, FADE);
        }
        return {};
    }

    virtual bool needsLiveBlur(CRenderContext&) override {
        return false;
    }
    virtual bool needsPrecomputeBlur(CRenderContext&) override {
        return false;
    }
    virtual bool disableSimplification(CRenderContext&) override {
        return true;
    }
    virtual bool undiscardable(CRenderContext&) override {
        return true;
    }
    virtual const char* passName() override {
        return "CPanelFxElement";
    }
    virtual ePassElementType type() override {
        return EK_CUSTOM;
    }

  private:
    PHLMONITORREF m_monitor;
};

// ── per-frame bookkeeping ───────────────────────────────────────────────────

static void onRenderStage(const Event::SRenderStageEvent& e) {
    if (g_unloading)
        return;

    if (e.stage == RENDER_PRE) {
        retainSurfaceTextures();
        holdSiblingsStep();
        claimPendingCloses();
        checkNewPopups();
        updatePanelFx();
        return;
    }

    if (e.stage == RENDER_LAST_MOMENT && e.context && e.monitor) {
        auto& ctx = e.context->get();
        if (ctx.m_renderingSnapshot || ctx.m_renderingCapture)
            return;
        if (std::ranges::any_of(g_panelFx, [&](const auto& fx) { return fx.monitor == e.monitor; }))
            IHyprRenderer::addPassElement(ctx, makeUnique<CPanelFxElement>(e.monitor));
        if (cursorFxActive())
            IHyprRenderer::addPassElement(ctx, makeUnique<CCursorFxElement>(e.monitor));
        return;
    }

    if ((e.stage != RENDER_POST_WINDOWS && e.stage != RENDER_POST_WALLPAPER) || !e.context || !e.monitor)
        return;

    auto& ctx = e.context->get();
    if (ctx.m_renderingSnapshot || ctx.m_renderingCapture)
        return;

    // live weather sky sits right over the wallpaper (before ripples, rain and snow)
    if (e.stage == RENDER_POST_WALLPAPER && followWeatherOn() && weatherVisibleOn(e.monitor))
        IHyprRenderer::addPassElement(ctx, makeUnique<CSkyElement>(e.monitor));

    // ripples bend the wallpaper (and living sky), so they go next
    if (e.stage == RENDER_POST_WALLPAPER && !g_ripples.empty() && waterOn())
        IHyprRenderer::addPassElement(ctx, makeUnique<CWaterElement>(e.monitor));

    if (ambientOn() && weatherVisibleOn(e.monitor)) {
        const bool BEHIND = ambientBehind();
        if ((e.stage == RENDER_POST_WALLPAPER) == BEHIND)
            IHyprRenderer::addPassElement(ctx, makeUnique<CAmbientElement>(e.monitor, BEHIND));
    }

    if (matrixOn() && weatherVisibleOn(e.monitor)) {
        const bool BEHIND = cfg.matrixLayer->value() != "front";
        if ((e.stage == RENDER_POST_WALLPAPER) == BEHIND)
            IHyprRenderer::addPassElement(ctx, makeUnique<CMatrixElement>(e.monitor, BEHIND));
    }

    if (rainOn() && weatherVisibleOn(e.monitor)) {
        const bool BEHIND = cfg.rainLayer->value() != "front";
        // streaks, ground splashes, haze; lightning always lights the wallpaper only
        if (e.stage == RENDER_POST_WALLPAPER)
            IHyprRenderer::addPassElement(ctx, makeUnique<CRainElement>(e.monitor, BEHIND, BEHIND, false, true));
        else if (e.stage == RENDER_POST_WINDOWS)
            IHyprRenderer::addPassElement(ctx, makeUnique<CRainElement>(e.monitor, !BEHIND, !BEHIND, true, false));
    }

    if (snowOn() && weatherVisibleOn(e.monitor)) {
        const bool BEHIND = cfg.snowLayer->value() == "behind";
        if (e.stage == RENDER_POST_WALLPAPER && BEHIND)
            IHyprRenderer::addPassElement(ctx, makeUnique<CSnowElement>(e.monitor, true, false));
        else if (e.stage == RENDER_POST_WINDOWS)
            IHyprRenderer::addPassElement(ctx, makeUnique<CSnowElement>(e.monitor, !BEHIND, true));
    }

    if (e.stage != RENDER_POST_WINDOWS)
        return;

    claimPendingCloses();

    const bool ANY = std::ranges::any_of(g_closeFx, [&](const auto& fx) { return closeFxVisible(fx, e.monitor); });
    if (ANY)
        IHyprRenderer::addPassElement(ctx, makeUnique<CFxCloseElement>(e.monitor));
}

static void onTick() {
    if (g_unloading)
        return;

    claimPendingCloses();

    bool any = holdSiblingsStep();

    // close effects: repaint the whole monitor (shards and lamps go anywhere)
    for (const auto& fx : g_closeFx) {
        if (const auto MON = fx.monitor.lock())
            g_pHyprRenderer->damageMonitor(MON);
    }
    std::erase_if(g_closeFx, [](const auto& fx) { return fx.monitor.expired() || progressOf(fx.start, fx.durMs) >= 1.F; });
    any = any || !g_closeFx.empty();

    // open effects
    std::erase_if(g_openWindows, [&](const PHLWINDOWREF& ref) {
        const auto W = ref.lock();
        if (!W)
            return true;
        auto* tr = openTransformerFor(W);
        if (!tr)
            return true;

        g_pHyprRenderer->damageWindow(W, true);
        if (effectNeedsWholeOutput(tr->effect()))
            if (const auto MON = W->m_monitor.lock())
                g_pHyprRenderer->damageMonitor(MON);

        if (!tr->active()) {
            W->effects().transformers()->removeInactive();
            return true; // one last damage above repaints the settled window
        }

        any = true;
        return false;
    });

    feedWorkspaceWobble();

    checkNewPopups();
    updatePanelFx();
    for (const auto& fx : g_panelFx)
        if (const auto M = fx.monitor.lock())
            g_pHyprRenderer->damageMonitor(M);
    if (!g_panelFx.empty() || !g_newPopups.empty())
        any = true;

    if (waterStep())
        any = true;
    if (cursorStep())
        any = true;

    static Clock::time_point lastSkyDamage{};
    if (weatherVisibleAnywhere()) {
        if (followWeatherOn()) {
            liveWeatherPoll();
            skyStep();
        }
        if (snowOn())
            snowStep();
        if (rainOn())
            rainStep();

        // Every repaint redraws the whole monitor, so slow scenes don't need the
        // display's full rate: the drifting sky, stars and aurora get ~20 FPS,
        // fireflies, leaves, blossoms and matrix ~30. Snow, rain and lightning
        // move fast and stay at full rate.
        const auto MODE     = ambientMode();
        const bool FAST     = snowOn() || rainOn() || g_rainFlash > 0.01F;
        const bool MEDIUM   = matrixOn() || MODE == AMBIENT_FIREFLIES || MODE == AMBIENT_LEAVES || MODE == AMBIENT_BLOSSOMS;
        const auto INTERVAL = FAST ? std::chrono::milliseconds(0) : MEDIUM ? std::chrono::milliseconds(32) : std::chrono::milliseconds(48);
        const auto NOW_DMG  = Clock::now();
        if (NOW_DMG - lastSkyDamage >= INTERVAL) {
            for (const auto& m : State::monitorState()->monitors())
                if (weatherVisibleOn(m))
                    g_pHyprRenderer->damageMonitor(m);
            lastSkyDamage = NOW_DMG;
        }
        g_snowRunning = true;
        any           = true;
    } else if (weatherOn()) {
        // locked, asleep or all fullscreen: stop ticking; the sync timer restarts us
        g_snowRunning = false;
    } else if (g_snowRunning) {
        g_snowRunning = false; // one last repaint clears the flakes
        g_snowCaps.clear();
        for (const auto& m : State::monitorState()->monitors())
            if (m)
                g_pHyprRenderer->damageMonitor(m);
    }

    if (any && Animation::mgr())
        Animation::mgr()->requestTick();
}

// ── plugin entry points ─────────────────────────────────────────────────────

static CHyprSignalListener g_openListener, g_closeListener, g_stageListener, g_tickListener, g_configListener, g_layerListener, g_viewListener, g_moveListener, g_buttonListener;
static SP<CEventLoopTimer>  g_syncTimer;

static std::expected<void, std::string> validateEffect(const Config::STRING& s) {
    if (s == "none" || s == "off" || (parseEffect(s) != FX_NONE && parseEffect(s) != FX_UNFOLD))
        return {};
    return std::unexpected("omarchy_compiz: unknown effect '" + s + "' (use none, shatter, burn, dust, lamp, decode, pop, glide)");
}

APICALL EXPORT std::string PLUGIN_API_VERSION() {
    return HYPRLAND_API_VERSION;
}

APICALL EXPORT PLUGIN_DESCRIPTION_INFO PLUGIN_INIT(HANDLE handle) {
    PHANDLE = handle;

    const std::string HASH        = __hyprland_api_get_hash();
    const std::string CLIENT_HASH = __hyprland_api_get_client_hash();
    if (HASH != CLIENT_HASH) {
        HyprlandAPI::addNotification(PHANDLE, "[omarchy-compiz] Built against different Hyprland headers than the running Hyprland. Rebuild the plugin.",
                                     CHyprColor{1.0, 0.2, 0.2, 1.0}, 8000);
        throw std::runtime_error("[omarchy-compiz] version mismatch");
    }

    using namespace Config::Values;
    cfg.enabled     = makeShared<CBoolValue>("plugin:omarchy_compiz:enabled", "enable omarchy-compiz window effects", true);
    cfg.openEffect  = makeShared<CStringValue>("plugin:omarchy_compiz:open_effect", "open effect: none, decode, pop, glide, burn, dust, shatter, lamp", "pop",
                                              SStringValueOptions{.validator = validateEffect});
    cfg.closeEffect = makeShared<CStringValue>("plugin:omarchy_compiz:close_effect", "close effect: none, shatter, burn, dust, lamp, decode, pop, glide", "shatter",
                                               SStringValueOptions{.validator = validateEffect});
    cfg.durationMs  = makeShared<CIntValue>("plugin:omarchy_compiz:duration_ms", "default effect duration in ms", 550, SIntValueOptions{.min = 50, .max = 5000});
    cfg.openDurationMs =
        makeShared<CIntValue>("plugin:omarchy_compiz:open_duration_ms", "open effect duration in ms (0 = duration_ms)", 0, SIntValueOptions{.min = 0, .max = 5000});
    cfg.closeDurationMs =
        makeShared<CIntValue>("plugin:omarchy_compiz:close_duration_ms", "close effect duration in ms (0 = duration_ms)", 0, SIntValueOptions{.min = 0, .max = 5000});
    cfg.lampTarget = makeShared<CStringValue>("plugin:omarchy_compiz:lamp_target", "magic lamp target: dock (bottom center) or cursor", "dock",
                                              SStringValueOptions{.validator = [](const Config::STRING& s) -> std::expected<void, std::string> {
                                                  if (s == "dock" || s == "cursor")
                                                      return {};
                                                  return std::unexpected("omarchy_compiz: lamp_target must be dock or cursor");
                                              }});
    cfg.burnDurationMs = makeShared<CIntValue>("plugin:omarchy_compiz:burn_duration_ms", "burn effect duration in ms (0 = duration_ms); fire wants to be slow", 2000,
                                               SIntValueOptions{.min = 0, .max = 10000});
    cfg.decodeTheme    = makeShared<CBoolValue>("plugin:omarchy_compiz:decode_theme_colors", "decode uses the current Omarchy theme colors", true);
    const auto oneOf = [](std::initializer_list<const char*> ok, std::string what) {
        return [ok = std::vector<std::string>(ok.begin(), ok.end()), what](const Config::STRING& s) -> std::expected<void, std::string> {
            if (std::ranges::find(ok, s) != ok.end())
                return {};
            return std::unexpected("omarchy_compiz: " + what);
        };
    };
    cfg.snow       = makeShared<CBoolValue>("plugin:omarchy_compiz:snow", "let it snow on the desktop", false);
    cfg.snowLayer  = makeShared<CStringValue>("plugin:omarchy_compiz:snow_layer", "snow falls in front of windows or behind them", "front",
                                             SStringValueOptions{.validator = oneOf({"front", "behind"}, "snow_layer must be front or behind")});
    cfg.snowAmount = makeShared<CStringValue>("plugin:omarchy_compiz:snow_amount", "light, normal, heavy or blizzard", "normal",
                                              SStringValueOptions{.validator = oneOf({"light", "normal", "heavy", "blizzard"}, "snow_amount must be light, normal, heavy or blizzard")});
    cfg.snowWind   = makeShared<CStringValue>("plugin:omarchy_compiz:snow_wind", "calm, breezy or windy", "breezy",
                                            SStringValueOptions{.validator = oneOf({"calm", "breezy", "windy"}, "snow_wind must be calm, breezy or windy")});
    cfg.snowSettle = makeShared<CBoolValue>("plugin:omarchy_compiz:snow_settle", "snow builds up on top of windows", true);
    cfg.rain       = makeShared<CBoolValue>("plugin:omarchy_compiz:rain", "rain on the desktop", false);
    cfg.rainAmount = makeShared<CStringValue>("plugin:omarchy_compiz:rain_amount", "drizzle, rain, downpour or storm (with lightning)", "rain",
                                              SStringValueOptions{.validator = oneOf({"drizzle", "rain", "downpour", "storm"}, "rain_amount must be drizzle, rain, downpour or storm")});
    cfg.rainLayer  = makeShared<CStringValue>("plugin:omarchy_compiz:rain_layer", "rain falls behind windows or in front of them", "behind",
                                             SStringValueOptions{.validator = oneOf({"front", "behind"}, "rain_layer must be front or behind")});
    cfg.wobbly      = makeShared<CBoolValue>("plugin:omarchy_compiz:wobbly", "wobbly windows (drives Hyprland's decoration:wobble)", false);
    cfg.wobblyStyle = makeShared<CStringValue>("plugin:omarchy_compiz:wobbly_style", "subtle, classic or jelly", "classic",
                                               SStringValueOptions{.validator = oneOf({"subtle", "classic", "jelly"}, "wobbly_style must be subtle, classic or jelly")});
    cfg.workspaceMotion = makeShared<CStringValue>("plugin:omarchy_compiz:workspace_motion", "workspace switch: off (leave to config), glide, bounce or jelly", "off",
                                                   SStringValueOptions{.validator = oneOf({"off", "glide", "bounce", "jelly"}, "workspace_motion must be off, glide, bounce or jelly")});
    cfg.matrix       = makeShared<CBoolValue>("plugin:omarchy_compiz:matrix", "matrix digital rain on the desktop", false);
    cfg.matrixColor  = makeShared<CStringValue>("plugin:omarchy_compiz:matrix_color", "green, or theme (the Omarchy accent)", "green",
                                               SStringValueOptions{.validator = oneOf({"green", "theme"}, "matrix_color must be green or theme")});
    cfg.matrixAmount = makeShared<CStringValue>("plugin:omarchy_compiz:matrix_amount", "sparse, normal or dense", "normal",
                                                SStringValueOptions{.validator = oneOf({"sparse", "normal", "dense"}, "matrix_amount must be sparse, normal or dense")});
    cfg.matrixLayer  = makeShared<CStringValue>("plugin:omarchy_compiz:matrix_layer", "behind windows or in front of them", "behind",
                                               SStringValueOptions{.validator = oneOf({"front", "behind"}, "matrix_layer must be front or behind")});
    cfg.panelEffect     = makeShared<CStringValue>("plugin:omarchy_compiz:panel_effect", "bar panels and popups: none, unfold, decode, pop, glide", "unfold",
                                               SStringValueOptions{.validator = oneOf({"none", "unfold", "decode", "pop", "glide"}, "panel_effect must be none, unfold, decode, pop or glide")});
    cfg.ambient       = makeShared<CStringValue>("plugin:omarchy_compiz:ambient", "desktop scene: none, leaves, blossoms, fireflies, stars, aurora", "none",
                                               SStringValueOptions{.validator = oneOf({"none", "leaves", "blossoms", "fireflies", "stars", "aurora"},
                                                                                      "ambient must be none, leaves, blossoms, fireflies, stars or aurora")});
    cfg.ambientAmount = makeShared<CStringValue>("plugin:omarchy_compiz:ambient_amount", "light, normal or heavy", "normal",
                                                 SStringValueOptions{.validator = oneOf({"light", "normal", "heavy"}, "ambient_amount must be light, normal or heavy")});
    cfg.ambientLayer  = makeShared<CStringValue>("plugin:omarchy_compiz:ambient_layer", "leaves, blossoms and fireflies behind windows or in front", "behind",
                                                SStringValueOptions{.validator = oneOf({"front", "behind"}, "ambient_layer must be front or behind")});
    cfg.ambientColor  = makeShared<CStringValue>("plugin:omarchy_compiz:ambient_color", "scene colors: natural, or theme (the Omarchy accents)", "natural",
                                                SStringValueOptions{.validator = oneOf({"natural", "theme"}, "ambient_color must be natural or theme")});
    cfg.cursorTrail   = makeShared<CStringValue>("plugin:omarchy_compiz:cursor_trail", "none or sparkles", "none",
                                               SStringValueOptions{.validator = oneOf({"none", "sparkles"}, "cursor_trail must be none or sparkles")});
    cfg.cursorFind    = makeShared<CBoolValue>("plugin:omarchy_compiz:cursor_find", "shake the mouse to show where the pointer is", false);
    cfg.firepaint     = makeShared<CBoolValue>("plugin:omarchy_compiz:firepaint", "hold Super+Shift and move the mouse to draw fire", false);
    cfg.water         = makeShared<CBoolValue>("plugin:omarchy_compiz:water", "clicking the desktop ripples the wallpaper (raindrops too, in the rain)", false);
    cfg.followWeather = makeShared<CBoolValue>("plugin:omarchy_compiz:follow_weather", "match desktop sky, sun, moon, clouds, rain and snow to live local weather", false);
    cfg.panelDurationMs = makeShared<CIntValue>("plugin:omarchy_compiz:panel_duration_ms", "bar panel/popup effect duration in ms", 300, SIntValueOptions{.min = 80, .max = 2000});
    cfg.replaceOpenAnim =
        makeShared<CBoolValue>("plugin:omarchy_compiz:replace_open_animation", "skip Hyprland's own windowsIn/fadeIn animation when an open effect plays", true);

    for (const auto& v : std::initializer_list<SP<IValue>>{cfg.enabled, cfg.openEffect, cfg.closeEffect, cfg.durationMs, cfg.openDurationMs, cfg.closeDurationMs,
                                                           cfg.lampTarget, cfg.replaceOpenAnim, cfg.burnDurationMs, cfg.decodeTheme, cfg.snow,
                                                           cfg.snowLayer, cfg.snowAmount, cfg.snowWind, cfg.snowSettle, cfg.rain, cfg.rainAmount, cfg.rainLayer,
                                                           cfg.wobbly, cfg.wobblyStyle, cfg.workspaceMotion, cfg.matrix, cfg.matrixColor,
                                                           cfg.matrixAmount, cfg.matrixLayer, cfg.panelEffect, cfg.panelDurationMs, cfg.ambient, cfg.ambientAmount,
                                                           cfg.ambientLayer, cfg.ambientColor, cfg.cursorTrail, cfg.cursorFind, cfg.firepaint, cfg.water, cfg.followWeather}) {
        HyprlandAPI::addConfigValueV2(PHANDLE, v);
    }

    g_unloading    = false;
    g_pFxRenderer  = makeUnique<CFxRenderer>();

    g_openListener  = Event::bus()->m_events.window.openLate.listen([](PHLWINDOW w) { onWindowOpen(w); });
    g_closeListener = Event::bus()->m_events.window.close.listen([](PHLWINDOW w) { onWindowClose(w); });
    g_stageListener = Event::bus()->m_events.render.stage.listen([](const Event::SRenderStageEvent& e) { onRenderStage(e); });
    g_tickListener  = Event::bus()->m_events.tick.listen([] { onTick(); });
    g_layerListener = Event::bus()->m_events.layer.opened.listen([](PHLLS ls) { onLayerOpened(ls); });
    g_viewListener  = Event::bus()->m_events.view.create.listen([](PHLVIEW v) { onViewCreated(v); });
    // pointer motion only wakes the tick when a cursor effect is on
    g_moveListener = Event::bus()->m_events.input.mouse.move.listen([](Vector2D, Event::SCallbackInfo&) {
        if (!g_unloading && cursorFxOn() && Animation::mgr())
            Animation::mgr()->requestTick();
    });
    g_buttonListener = Event::bus()->m_events.input.mouse.button.listen([](IPointer::SButtonEvent e, Event::SCallbackInfo&) {
        if (g_unloading || !waterOn() || e.state != WL_POINTER_BUTTON_STATE_PRESSED || e.button != 272 /* BTN_LEFT */)
            return;
        const Vector2D POS = g_pInputManager->getMouseCoordsInternal();
        if (!sessionLocked() && desktopAt(POS))
            addRipple(POS, 1.F);
    });
    g_configListener = Event::bus()->m_events.config.reloaded.listen([] {
        if (!g_coreApplying)
            g_coreApplied = "\x01"; // the reload reset Hyprland's values: apply again
        snowKick();
        syncCore();
    });
    snowKick();

    // Option changes from `hyprctl eval` fire no event: look once a second.
    g_syncTimer = makeShared<CEventLoopTimer>(
        std::chrono::seconds(1),
        [](SP<CEventLoopTimer> self, void*) {
            if (g_unloading)
                return;
            syncCore();
            liveWeatherPoll();
            if (!g_snowRunning)
                snowKick(); // no-op unless weather is on and visible somewhere
            self->updateTimeout(std::chrono::seconds(1));
        },
        nullptr);
    g_pEventLoopManager->addTimer(g_syncTimer);

    return {"omarchy-compiz", "Compiz-style window effects, desktop scenes and pointer effects", "the2dl", "1.2.0"};
}

APICALL EXPORT void PLUGIN_EXIT() {
    g_unloading = true;

    g_openListener.reset();
    g_closeListener.reset();
    g_stageListener.reset();
    g_tickListener.reset();
    g_configListener.reset();
    g_layerListener.reset();
    g_viewListener.reset();
    g_moveListener.reset();
    g_buttonListener.reset();
    g_coreLater.reset();

    // never leave a panel invisible
    for (const auto& fx : g_panelFx)
        setPanelAlpha(fx, 1.F);
    g_panelFx.clear();
    g_newPopups.clear();
    g_newPopupsWhen.clear();
    if (g_syncTimer) {
        g_syncTimer->cancel();
        g_pEventLoopManager->removeTimer(g_syncTimer);
        g_syncTimer.reset();
    }

    // Our transformers' vtables live in this .so: get them out of every
    // window before it is unmapped. active() is false now, so this drops them.
    for (const auto& w : Desktop::windowState()->windows()) {
        if (w && w->effects().transformers())
            w->effects().transformers()->removeInactive();
    }

    if (GL::g_pHyprOpenGL)
        GL::g_pHyprOpenGL->makeEGLCurrent(); // snapshots below hold GL framebuffers

    g_openWindows.clear();
    g_pendingClose.clear();
    g_closeFx.clear();
    g_heldSiblings.clear();
    g_retained.clear();
    g_snowCaps.clear();
    g_snowMons.clear();
    g_rainMons.clear();
    g_wsOffsets.clear();
    g_snowRunning = false;
    if (g_weatherPid > 0) {
        waitpid(g_weatherPid, nullptr, WNOHANG);
        g_weatherPid = -1;
    }

    if (GL::g_pHyprOpenGL)
        GL::g_pHyprOpenGL->makeEGLCurrent();
    g_pFxRenderer.reset();

    for (const auto& m : State::monitorState()->monitors()) {
        if (m)
            g_pHyprRenderer->damageMonitor(m);
    }
}
