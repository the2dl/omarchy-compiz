#pragma once

#include <functional>
#include <vector>

#include <hyprland/src/desktop/DesktopTypes.hpp>
#include <hyprland/src/helpers/memory/Memory.hpp>
#include <hyprutils/math/Vector2D.hpp>

namespace Render {
    class IFramebuffer;
}

// A window fadeout taken over from Hyprland: the last-frame snapshot of a
// closing window, plus where the window was.
struct SClaimedFadeout {
    SP<Render::IFramebuffer> snapshot;   // monitor-sized, window drawn at its place
    PHLMONITORREF            monitor;
    PHLWORKSPACEREF          workspace;
    Hyprutils::Math::Vector2D sourcePos; // monitor-local, logical
    Hyprutils::Math::Vector2D sourceSize;
};

// Walks Hyprland's live fadeout list. Every window fadeout for which `want`
// returns true is removed from Hyprland (so it no longer draws it) and
// handed back to the caller.
//
// Function hooks are x86_64-only in Hyprland, so on aarch64 this is how the
// plugin gets at the snapshot without patching code.
std::vector<SClaimedFadeout> claimWindowFadeouts(const std::function<bool(const SClaimedFadeout&)>& want);
