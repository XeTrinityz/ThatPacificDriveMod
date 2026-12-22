#pragma once

#include <cstddef>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include <imgui.h>

#include "core/ue.h"
#include "tpdm.h"

namespace tpdm::ui::icons
{
    enum class Icon : int;
}

// Points in the world drawn on screen. Features add sources at start. While any source is wanted, the game
// thread reads the camera and asks the sources for their markers, and hands them to the kit, which draws them where
// the camera puts them as each frame is drawn.
namespace tpdm::world
{
    struct View
    {
        ue::FVector location;
        ue::FRotator rotation;
        // Horizontal, as the engine gives it.
        float fov = 90;
    };

    struct Marker
    {
        ue::FVector position;
        std::string label;
        // Drawn at the point, or the kit's own mark when there's none or the game's icons aren't read.
        ui::icons::Icon icon{};
    };

    // Before the first frame. `wanted` is asked on the game thread every frame, so it must be cheap. `fill` adds this
    // source's markers and may call into the game.
    void AddSource(std::function<bool()> wanted, std::function<void(std::vector<Marker>&)> fill);

    // Game thread, every frame. Does nothing while no source is wanted.
    void Update();

    // Where the camera is and where it looks. Game thread.
    std::optional<View> Camera();

    // Where a point lands on a screen of this size, or nothing when it's behind the camera.
    std::optional<ImVec2> Project(const View& view, const ue::FVector& point, ImVec2 screen);

    // In metres.
    float Distance(const View& view, const ue::FVector& point);
}
