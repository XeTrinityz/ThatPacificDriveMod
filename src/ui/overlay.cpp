#include "ui/overlay.h"

#include <format>

#include <imgui.h>

#include "game/freecam.h"
#include "xt/features/catalog.h"
#include "xt/novus/prompts.h"

namespace tpdm::ui::overlay
{
    namespace
    {
        // The Player page's own row, so a new id there has to change here too.
        bool ControlsShown()
        {
            static const auto toggle = dynamic_cast<const Toggle*>(catalog::Find("player.camera.controls"));
            return toggle && toggle->On();
        }
    }

    void Frame(ImDrawList* drawList, const ImVec2& screen)
    {
        const auto speed = std::format("Speed x{:.1f}", freecam::Speed());
        xt::novus::prompts::DrawCameraPanel(drawList, screen, "Free Camera", speed.c_str(), freecam::Active() && ControlsShown());
    }
}
