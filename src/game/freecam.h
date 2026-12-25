#pragma once

#include <optional>

#include "core/ue.h"
#include "tpdm.h"

// A camera of our own that flies free of the player. It's a plain CameraActor set as the view target, so the
// game's own cameras are never touched. Game thread only.
namespace tpdm::freecam
{
    // Puts the camera where the view is now and takes over the view. Safe to call every tick, and spawns it again
    // after a load. False when the engine is missing something the camera needs.
    bool Start();

    // Gives the view back and removes the camera.
    void Stop();

    // Moves the camera. Called on every ProcessEvent and does nothing while the camera is off.
    void Frame();

    // Where the camera is. Empty while it's off.
    std::optional<ue::FVector> Location();

    // True once for each press of the camera's teleport key since the last call.
    bool TakeTeleport();

    // From any thread, for the overlay.
    bool Active();
    // The speed multiplier from Shift and the mouse wheel.
    float Speed();
}
