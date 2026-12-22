#include "game/travel.h"

#include <cmath>
#include <numbers>

#include "core/engine.h"
#include "core/reflect.h"
#include "game/game.h"
#include "tpdm.h"
#include "xt/core/log.h"

namespace tpdm::travel
{
    namespace
    {
        // The start of the engine's FHitResult, the same in every 4.27 game.
        struct HitStart
        {
            int32_t faceIndex;
            float time;
            float distance;
            ue::FVector location;
        };
    }

    std::optional<Hit> FirstHit(ue::UObject* self, const ue::FVector& from, const ue::FVector& to,
        const std::vector<ue::UObject*>& ignore)
    {
        const auto library = game::Defaults("KismetSystemLibrary");
        static const auto hitType = engine::FindObject("ScriptStruct /Script/Engine.HitResult");
        static const auto actorField = hitType ? reflect::FieldOffset(hitType, "Actor") : std::nullopt;
        if (!library)
            return std::nullopt;
        const auto function = engine::FindFunction(library, "LineTraceSingle");
        const auto outHit = function && actorField ? reflect::FieldOffset(function, "OutHit") : std::nullopt;
        // Only read during the call, so it can point at our own copy.
        const auto count = static_cast<int32_t>(ignore.size());
        const ue::TArray<ue::UObject*> ignored{const_cast<ue::UObject**>(ignore.data()), count, count};
        std::optional<Hit> found;
        game::Call(
            library, "LineTraceSingle",
            [&](game::Params& params) {
                return params.Set<ue::UObject*>("WorldContextObject", self) && params.Set("Start", from) &&
                       params.Set("End", to) && params.Set("ActorsToIgnore", ignored) &&
                       params.Set<bool>("bIgnoreSelf", true);
            },
            [&found, outHit](game::Params& params) {
                const auto hit = params.Get<HitStart>("OutHit");
                if (!hit || !params.Get<bool>("ReturnValue").value_or(false))
                    return;
                found = Hit{hit->location};
                // The actor is a weak pointer, its object index first.
                if (outHit)
                    found->actor = engine::ObjectAt(ue::Read<int32_t>(params.Data(), static_cast<size_t>(*outHit + *actorField)));
            });
        return found;
    }

    std::optional<ue::FVector> Trace(ue::UObject* self, const ue::FVector& from, const ue::FVector& to, ue::UObject* ignore)
    {
        const auto hit = FirstHit(self, from, to, ignore ? std::vector{ignore} : std::vector<ue::UObject*>{});
        return hit ? std::optional{hit->location} : std::nullopt;
    }

    std::optional<ue::FVector> GroundUnder(ue::UObject* self, const ue::FVector& at, float above, ue::UObject* ignore)
    {
        return Trace(self, {at.X, at.Y, at.Z + above}, {at.X, at.Y, at.Z - GroundReach}, ignore);
    }

    std::optional<bool> Teleport(ue::UObject* player, const ue::FVector& to)
    {
        const auto facing = RotationOf(player);
        bool moved = false;
        if (!game::Call(
                player, "K2_TeleportTo",
                [&](game::Params& params) { return params.Set("DestLocation", to) && params.Set("DestRotation", facing); },
                [&moved](game::Params& params) { moved = params.Get<bool>("ReturnValue").value_or(false); }))
            return std::nullopt;
        return moved;
    }

    std::optional<bool> StandOn(ue::UObject* player, const ue::FVector& ground)
    {
        // The pawn's location is the middle of its capsule.
        const auto capsule = game::Read<ue::UObject*>(player, "Character", "CapsuleComponent");
        const auto half =
            capsule && *capsule ? game::Read<float>(*capsule, "CapsuleComponent", "CapsuleHalfHeight") : std::nullopt;
        return Teleport(player, {ground.X, ground.Y, ground.Z + half.value_or(100.0f) + 5.0f});
    }

    bool MoveCar(const ue::FVector& to, std::optional<float> yaw)
    {
        const auto car = game::Car();
        if (!car)
            return true;
        const auto transform = Turned(yaw.value_or(RotationOf(car).Yaw), to);
        return game::Call(car, "TeleportCarWithTransform",
            [&transform](game::Params& params) { return params.Set("Transform", transform); });
    }

    ue::FTransform Turned(float yaw, const ue::FVector& at)
    {
        const float half = yaw * std::numbers::pi_v<float> / 360.0f;
        ue::FTransform transform;
        transform.Rotation[2] = std::sin(half);
        transform.Rotation[3] = std::cos(half);
        transform.Translation = at;
        return transform;
    }

    ue::FRotator RotationOf(ue::UObject* actor)
    {
        return game::Return<ue::FRotator>(actor, "K2_GetActorRotation").value_or(ue::FRotator{});
    }

    std::optional<ue::FVector> LocationOf(ue::UObject* actor)
    {
        return game::Return<ue::FVector>(actor, "K2_GetActorLocation");
    }

    float Along(const ue::FVector& a, const ue::FVector& b)
    {
        return std::hypot(a.X - b.X, a.Y - b.Y);
    }

    namespace
    {
        // From chest height at a spot to the thing. The level's own walls and floors hit on the way are between them.
        constexpr float SightHeight = 120.0f;
        // How far over a thing's root the ground beside it is looked for first. Indoors the usual height can be up in
        // the rafters, and a thing's bounds can reach far past it, like the lights the battery charger has.
        constexpr float OverRoot = 100.0f;

        // Props on the way, like the spawner box behind a board on a wall, are looked through.
        bool WalledOff(ue::UObject* self, const ue::FVector& from, const ue::FVector& to, ue::UObject* thing)
        {
            std::vector<ue::UObject*> through;
            for (int tries = 0; tries < 4; ++tries)
            {
                const auto hit = FirstHit(self, from, to, through);
                if (!hit || !hit->actor || hit->actor == thing)
                    return false;
                if (engine::ClassIs(hit->actor, "StaticMeshActor"))
                    return true;
                through.push_back(hit->actor);
            }
            return false;
        }
    }

    Spots SpotsAround(ue::UObject* self, const ue::FVector& at, ue::UObject* thing, float gap, float away, bool oneSpot,
        float above, bool firstOpen)
    {
        // Its middle, since its root is often on the floor. Only the solid parts, as a light's reach counts too.
        ue::FVector middle = at;
        if (thing && !oneSpot)
            game::Call(
                thing, "GetActorBounds", [](game::Params& params) { return params.Set("bOnlyCollidingComponents", true); },
                [&middle](game::Params& params) { middle = params.Get<ue::FVector>("Origin").value_or(middle); });
        Spots spots;
        for (const float reach : {gap, gap * 2})
            for (const int turn : {0, 1, -1, 2, -2, 3, -3, 4})
            {
                if ((oneSpot || firstOpen) && !spots.open.empty())
                    return spots;
                const float angle = away + static_cast<float>(turn) * std::numbers::pi_v<float> / 4;
                const ue::FVector spot{at.X + std::cos(angle) * reach, at.Y + std::sin(angle) * reach, at.Z};
                auto ground = GroundUnder(self, spot, OverRoot, thing);
                if (!ground)
                    ground = GroundUnder(self, spot, above, thing);
                const auto landing = ground.value_or(spot);
                (!oneSpot && WalledOff(self, {landing.X, landing.Y, landing.Z + SightHeight}, middle, thing) ? spots.walledOff
                                                                                                             : spots.open)
                    .push_back(landing);
            }
        return spots;
    }

    ue::FVector Forward(const ue::FRotator& rotation)
    {
        constexpr float Radians = std::numbers::pi_v<float> / 180.0f;
        const float pitch = rotation.Pitch * Radians, yaw = rotation.Yaw * Radians;
        return {std::cos(pitch) * std::cos(yaw), std::cos(pitch) * std::sin(yaw), std::sin(pitch)};
    }
}
