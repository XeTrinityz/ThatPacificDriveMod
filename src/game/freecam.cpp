#include "game/freecam.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <numbers>
#include <windows.h>

#include "core/engine.h"
#include "game/game.h"
#include "game/world.h"
#include "tpdm.h"
#include "xt/core/log.h"
#include "xt/input/camera.h"

namespace tpdm::freecam
{
    namespace
    {
        // Unreal units are centimetres.
        constexpr float BaseSpeed = 1200.0f;
        constexpr float StickDegrees = 120.0f;
        constexpr ULONGLONG MinStepMicroseconds = 4000;

        engine::Weak camera;
        // What the view was on before the camera, to give it back to.
        engine::Weak previous;
        ue::FVector location;
        float yaw = 0;
        float pitch = 0;
        // Read by the overlay on the render thread.
        std::atomic<bool> on = false;
        std::atomic<float> speed = 1;
        LARGE_INTEGER frequency{};
        LARGE_INTEGER last{};
        bool spawnFailed = false;

        ue::UObject* ViewTarget(ue::UObject* controller)
        {
            ue::UObject* view = game::Return<ue::UObject*>(controller, "GetViewTarget").value_or(nullptr);
            return view;
        }

        void SetView(ue::UObject* controller, ue::UObject* target)
        {
            game::Call(controller, "SetViewTargetWithBlend",
                [target](game::Params& params) { return params.Set<ue::UObject*>("NewViewTarget", target); });
        }

        void Place(ue::UObject* actor)
        {
            game::Call(actor, "K2_SetActorLocationAndRotation", [](game::Params& params) {
                return params.Set("NewLocation", location) && params.Set("NewRotation", ue::FRotator{pitch, yaw, 0}) &&
                       params.Set("bTeleport", true);
            });
        }

        ue::UObject* Spawn(ue::UObject* controller)
        {
            ue::FTransform transform;
            transform.Translation = location;
            return game::Spawn(controller, "CameraActor", transform);
        }

        float Seconds()
        {
            LARGE_INTEGER now;
            QueryPerformanceCounter(&now);
            const float seconds = static_cast<float>(now.QuadPart - last.QuadPart) / static_cast<float>(frequency.QuadPart);
            last = now;
            // A hitch or a loading screen shouldn't throw the camera across the map.
            return std::min(seconds, 0.1f);
        }
    }

    bool Start()
    {
        const auto controller = game::Controller();
        if (!controller || camera.Get())
            return true;

        const auto manager = game::Read<ue::UObject*>(controller, "PlayerController", "PlayerCameraManager");
        if (!manager)
            return false;
        if (!*manager)
            return true;

        const auto view = world::Camera();
        if (!view)
            return true;
        location = view->location;
        const float fov = view->fov;
        yaw = view->rotation.Yaw;
        pitch = std::clamp(view->rotation.Pitch > 180.0f ? view->rotation.Pitch - 360.0f : view->rotation.Pitch, -89.0f, 89.0f);

        const auto actor = Spawn(controller);
        if (!actor)
        {
            // CameraActor is always there, so this is a world on its way out. Tried again next tick.
            if (on)
            {
                on = false;
                input::camera::SetCaptured(false);
            }
            if (!spawnFailed)
                log::Warn("free camera couldn't be spawned, trying again");
            spawnFailed = true;
            return true;
        }
        spawnFailed = false;
        if (const auto component = game::Read<ue::UObject*>(actor, "CameraActor", "CameraComponent"); component && *component)
            game::Call(*component, "SetFieldOfView",
                [fov](game::Params& params) { return params.Set("InFieldOfView", fov); });

        previous = engine::MakeWeak(ViewTarget(controller));
        camera = engine::MakeWeak(actor);
        Place(actor);
        SetView(controller, actor);
        QueryPerformanceFrequency(&frequency);
        QueryPerformanceCounter(&last);
        input::camera::SetCaptured(true);
        on = true;
        log::Info("free camera on, view was {}", previous.Get() ? engine::FullName(previous.Get()) : "none");
        return true;
    }

    void Stop()
    {
        on = false;
        input::camera::SetCaptured(false);
        const auto actor = camera.Get();
        const auto controller = game::Controller();
        if (actor && controller && ViewTarget(controller) == actor)
        {
            const auto back = previous.Get() ? previous.Get() : game::Player();
            if (back)
                SetView(controller, back);
        }
        if (actor)
            game::Call(actor, "K2_DestroyActor");
        camera = {};
        previous = {};
        log::Info("free camera off");
    }

    void Frame()
    {
        if (!on)
            return;
        LARGE_INTEGER now;
        QueryPerformanceCounter(&now);
        if (static_cast<ULONGLONG>(now.QuadPart - last.QuadPart) * 1000000 / static_cast<ULONGLONG>(frequency.QuadPart) <
            MinStepMicroseconds)
            return;

        const auto actor = camera.Get();
        const auto controller = game::Controller();
        if (!actor || !controller)
            return;

        const float seconds = Seconds();
        const auto motion = input::camera::Take();
        yaw += motion.yaw + motion.yawRate * StickDegrees * seconds;
        pitch = std::clamp(pitch + motion.pitch + motion.pitchRate * StickDegrees * seconds, -89.0f, 89.0f);

        constexpr float Radians = std::numbers::pi_v<float> / 180.0f;
        const float cy = std::cos(yaw * Radians), sy = std::sin(yaw * Radians);
        const float cp = std::cos(pitch * Radians), sp = std::sin(pitch * Radians);
        const float step = BaseSpeed * motion.speed * seconds;
        location.X += (cp * cy * motion.forward - sy * motion.right) * step;
        location.Y += (cp * sy * motion.forward + cy * motion.right) * step;
        location.Z += (sp * motion.forward + motion.up) * step;
        speed = motion.speed;
        Place(actor);

        // The game sets its own view targets, like when you get in the car. The camera takes the view back and
        // remembers the new one to return to.
        if (const auto view = ViewTarget(controller); view != actor)
        {
            if (view)
                previous = engine::MakeWeak(view);
            SetView(controller, actor);
        }
    }

    std::optional<ue::FVector> Location()
    {
        if (!on || !camera.Get())
            return std::nullopt;
        return location;
    }

    bool TakeTeleport()
    {
        return input::camera::TakeTeleport();
    }

    bool Active()
    {
        return on;
    }

    float Speed()
    {
        return speed;
    }
}
