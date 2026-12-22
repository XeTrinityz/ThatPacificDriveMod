#pragma once

#include "tpdm.h"

struct ImDrawList;
struct ImVec2;

// What's drawn over the game outside the menu: markers on things in the world and the free camera's controls.
namespace tpdm::ui::overlay
{
    // Every frame on the render thread, after the menu, on a layer under it.
    void Frame(ImDrawList* drawList, const ImVec2& screen);
}
