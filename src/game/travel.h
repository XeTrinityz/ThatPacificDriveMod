#pragma once

#include <optional>
#include <vector>

#include "core/ue.h"
#include "tpdm.h"

// Moving you and your car about the world. Game thread. The bools are false when the game lacks a function.
namespace tpdm::travel
{
    // How far above and below a spot the ground is looked for, in centimetres.
    inline constexpr float GroundReach = 200000.0f;

    // How far above the ground a moved car starts. A short drop is kinder to it than starting with its wheels in
    // the ground.
    inline constexpr float CarDrop = 100.0f;

    // The first thing on a line that blocks the Visibility channel, which the landscape does. Passes through `self`
    // and `ignore`.
    std::optional<ue::FVector> Trace(ue::UObject* self, const ue::FVector& from, const ue::FVector& to,
        ue::UObject* ignore = nullptr);

    // What a line hit first: where, and the actor when the engine says.
    struct Hit
    {
        ue::FVector location;
        ue::UObject* actor = nullptr;
    };
    std::optional<Hit> FirstHit(ue::UObject* self, const ue::FVector& from, const ue::FVector& to,
        const std::vector<ue::UObject*>& ignore = {});

    // The first thing under a spot, searched from `above` it.
    std::optional<ue::FVector> GroundUnder(ue::UObject* self, const ue::FVector& at, float above = GroundReach,
        ue::UObject* ignore = nullptr);

    // TeleportTo looks for room around the spot, so a spot inside a wall doesn't leave you stuck in it. Whether you
    // moved, false when there was no room, or nothing when the game's function is gone.
    std::optional<bool> Teleport(ue::UObject* player, const ue::FVector& to);

    // You on your feet on a spot of ground. Answers like Teleport.
    std::optional<bool> StandOn(ue::UObject* player, const ue::FVector& ground);

    // The game's own car teleport, which keeps the doors from breaking off. It only uses the yaw, so the car lands
    // upright, facing `yaw` or else the way it was.
    bool MoveCar(const ue::FVector& to, std::optional<float> yaw = std::nullopt);

    // Turned `yaw` degrees about Z and nothing else.
    ue::FTransform Turned(float yaw, const ue::FVector& at);

    ue::FRotator RotationOf(ue::UObject* actor);
    std::optional<ue::FVector> LocationOf(ue::UObject* actor);

    // How far apart two points are along the ground, in centimetres.
    float Along(const ue::FVector& a, const ue::FVector& b);

    // The unit vector a rotation looks along. Roll doesn't change it.
    ue::FVector Forward(const ue::FRotator& rotation);

    // Spots of ground beside a thing, the ones in the open apart from those with the level's own walls between them
    // and it, like behind the wall a board hangs on.
    struct Spots
    {
        std::vector<ue::FVector> open;
        std::vector<ue::FVector> walledOff;
    };

    // The spots `gap` from a thing at `at`, the one toward `away` radians first, then further round and twice as far
    // out, since a wall or a desk can fill one. The ground is looked for through `thing`, first from just over its root
    // and then from `above`. `oneSpot` gives only the first and doesn't sort it, `firstOpen` stops at the first open one.
    Spots SpotsAround(ue::UObject* self, const ue::FVector& at, ue::UObject* thing, float gap, float away, bool oneSpot,
        float above, bool firstOpen = false);
}
