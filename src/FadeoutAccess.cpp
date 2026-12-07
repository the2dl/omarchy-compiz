// This translation unit needs the private members of CFadingOutState and
// CWindowFadeout. Pull in the standard library first so the access override
// below never touches libstdc++, then expose the two Hyprland headers.
#include <algorithm>
#include <any>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <expected>
#include <format>
#include <functional>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <ranges>
#include <set>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <variant>
#include <vector>

#define private public
#include <hyprland/src/desktop/state/FadingOutState.hpp>
#include <hyprland/src/desktop/state/WindowFadeout.hpp>
#undef private

#include "FadeoutAccess.hpp"

std::vector<SClaimedFadeout> claimWindowFadeouts(const std::function<bool(const SClaimedFadeout&)>& want) {
    std::vector<SClaimedFadeout> claimed;

    auto& state = Desktop::fadingOutState();
    if (!state)
        return claimed;

    std::erase_if(state->m_fadeouts, [&](const SP<Desktop::IFadeout>& fadeout) {
        const auto WF = dynamic_cast<Desktop::CWindowFadeout*>(fadeout.get());
        if (!WF)
            return false;

        SClaimedFadeout c{
            .snapshot   = WF->framebuffer(),
            .monitor    = WF->m_monitor,
            .workspace  = WF->workspace(),
            .sourcePos  = WF->m_sourcePos,
            .sourceSize = WF->m_sourceSize,
        };

        if (!c.snapshot || !want(c))
            return false;

        claimed.emplace_back(std::move(c));
        return true;
    });

    return claimed;
}
