#include "game/world.h"

#include <algorithm>
#include <cmath>
#include <mutex>
#include <numbers>
#include <windows.h>

#include "core/engine.h"
#include "core/reflect.h"
#include "game/game.h"
#include "tpdm.h"

namespace tpdm::world
{
    namespace
    {
        constexpr LONGLONG StepMicroseconds = 4000;

        struct Source
        {
            std::function<bool()> wanted;
            std::function<void(std::vector<Marker>&)> fill;
        };

        // Filled before the first frame and only read after.
        std::vector<Source> sources;

        std::mutex lock;
        Snapshot latest;
        // The camera manager and where its cached view sits, so Latest can read the view as it is when drawing.
        engine::Weak cameraManager;
        struct PovOffsets
        {
            int32_t location = -1;
            int32_t rotation = -1;
            int32_t fov = -1;
        } pov;
        bool published = false;
        LONGLONG stepTicks = 0;
        LARGE_INTEGER last{};

        // In counter ticks, since microseconds times the whole counter overflows after about 11 days of uptime.
        bool Due()
        {
            if (!stepTicks)
            {
                LARGE_INTEGER frequency;
                QueryPerformanceFrequency(&frequency);
                stepTicks = frequency.QuadPart * StepMicroseconds / 1000000;
            }
            LARGE_INTEGER now;
            QueryPerformanceCounter(&now);
            if (now.QuadPart - last.QuadPart < stepTicks)
                return false;
            last = now;
            return true;
        }

        std::optional<View> ReadView(engine::Weak& managerOut)
        {
            const auto controller = game::Controller();
            if (!controller)
                return std::nullopt;
            const auto manager = game::Read<ue::UObject*>(controller, "PlayerController", "PlayerCameraManager");
            if (!manager || !*manager)
                return std::nullopt;
            managerOut = engine::MakeWeak(*manager);
            View view;
            game::Call(*manager, "GetCameraLocation", {},
                [&view](game::Params& params) { view.location = params.Get<ue::FVector>("ReturnValue").value_or(ue::FVector{}); });
            game::Call(*manager, "GetCameraRotation", {},
                [&view](game::Params& params) { view.rotation = params.Get<ue::FRotator>("ReturnValue").value_or(ue::FRotator{}); });
            game::Call(*manager, "GetFOVAngle", {},
                [&view](game::Params& params) { view.fov = params.Get<float>("ReturnValue").value_or(90.0f); });
            return view;
        }

        void Clear()
        {
            std::scoped_lock guard(lock);
            latest.markers.clear();
            cameraManager = {};
            published = false;
        }
    }

    void AddSource(std::function<bool()> wanted, std::function<void(std::vector<Marker>&)> fill)
    {
        sources.push_back({std::move(wanted), std::move(fill)});
    }

    void Update()
    {
        if (!Due())
            return;

        std::vector<Marker> markers;
        bool any = false;
        for (const auto& source : sources)
            if (source.wanted())
            {
                any = true;
                source.fill(markers);
            }

        if (!any)
        {
            if (published)
                Clear();
            return;
        }

        static bool povLooked = false;
        if (!povLooked)
        {
            povLooked = true;
            const auto at = [](std::string_view field) {
                return reflect::NestedOffset("PlayerCameraManager", {"CameraCachePrivate", "POV", field}).value_or(-1);
            };
            const PovOffsets found{at("Location"), at("Rotation"), at("FOV")};
            std::scoped_lock guard(lock);
            if (found.location >= 0 && found.rotation >= 0 && found.fov >= 0)
                pov = found;
        }

        engine::Weak manager;
        if (const auto view = ReadView(manager))
        {
            std::scoped_lock guard(lock);
            latest = {*view, std::move(markers)};
            cameraManager = manager;
            published = true;
        }
    }

    Snapshot Latest()
    {
        std::scoped_lock guard(lock);
        Snapshot snapshot = latest;
        // Read now rather than taken from the last update, which lands at a different point in each frame and
        // makes the markers shake as the camera moves. The one game read on the render thread, and only while markers
        // show.
        if (snapshot.markers.empty())
            return snapshot;
        if (const auto manager = cameraManager.Get(); manager && pov.location >= 0)
        {
            snapshot.view.location = ue::Read<ue::FVector>(manager, static_cast<size_t>(pov.location));
            snapshot.view.rotation = ue::Read<ue::FRotator>(manager, static_cast<size_t>(pov.rotation));
            snapshot.view.fov = ue::Read<float>(manager, static_cast<size_t>(pov.fov));
        }
        return snapshot;
    }

    std::optional<View> Camera()
    {
        engine::Weak manager;
        return ReadView(manager);
    }

    std::optional<ImVec2> Project(const View& view, const ue::FVector& point, ImVec2 screen)
    {
        constexpr float Radians = std::numbers::pi_v<float> / 180.0f;
        const float cp = std::cos(view.rotation.Pitch * Radians), sp = std::sin(view.rotation.Pitch * Radians);
        const float cy = std::cos(view.rotation.Yaw * Radians), sy = std::sin(view.rotation.Yaw * Radians);
        const float cr = std::cos(view.rotation.Roll * Radians), sr = std::sin(view.rotation.Roll * Radians);

        // The engine's rotation matrix axes: forward, right and up.
        const ue::FVector forward{cp * cy, cp * sy, sp};
        const ue::FVector right{sr * sp * cy - cr * sy, sr * sp * sy + cr * cy, -sr * cp};
        const ue::FVector up{-(cr * sp * cy + sr * sy), cy * sr - cr * sp * sy, cr * cp};

        const ue::FVector d{point.X - view.location.X, point.Y - view.location.Y, point.Z - view.location.Z};
        const auto dot = [&d](const ue::FVector& axis) { return d.X * axis.X + d.Y * axis.Y + d.Z * axis.Z; };
        const float depth = dot(forward);
        if (depth < 1.0f)
            return std::nullopt;

        const float focal = (screen.x / 2) / std::tan(view.fov * Radians / 2);
        return ImVec2(screen.x / 2 + dot(right) / depth * focal, screen.y / 2 - dot(up) / depth * focal);
    }

    float Distance(const View& view, const ue::FVector& point)
    {
        const float x = point.X - view.location.X, y = point.Y - view.location.Y, z = point.Z - view.location.Z;
        return std::sqrt(x * x + y * y + z * z) / 100.0f;
    }
}
