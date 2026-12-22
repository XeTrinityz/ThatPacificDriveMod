#include "pages/pages.h"

#include <algorithm>
#include <array>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>
#include <windows.h>

#include "core/cvar.h"
#include "core/engine.h"
#include "core/gamethread.h"
#include "game/game.h"
#include "pages/common.h"
#include "tpdm.h"
#include "xt/core/log.h"
#include "xt/core/paths.h"
#include "xt/features/catalog.h"

namespace tpdm::pages
{
    namespace
    {
        // Lower is cheaper for every one of these, so a value the player already has lower is left alone.
        struct Lighter
        {
            const wchar_t* name;
            float value;
        };

        constexpr Lighter Lighters[]{
            {L"r.ViewDistanceScale", 0.6f},
            {L"foliage.DensityScale", 0.4f},
            {L"grass.DensityScale", 0.4f},
            {L"r.Shadow.MaxResolution", 1024},
            {L"r.Shadow.DistanceScale", 0.6f},
            {L"r.Shadow.CSM.MaxCascades", 2},
            {L"r.VolumetricFog", 0},
            {L"r.SSR.Quality", 0},
            {L"r.AmbientOcclusionLevels", 0},
            {L"r.MotionBlurQuality", 0},
            {L"r.DepthOfFieldQuality", 0},
            {L"r.LensFlareQuality", 0},
            {L"r.SceneColorFringeQuality", 0},
            {L"r.BloomQuality", 2},
            {L"r.MaxAnisotropy", 4},
        };

        // The car mirror and the rain on the windows draw the whole scene again every frame. A capture draws from
        // its component tick, so a longer tick interval draws it less often.
        constexpr float CaptureInterval = 0.1f;

        struct Held
        {
            cvar::Variable* variable = nullptr;
            float original = 0;
            float ours = 0;
            bool held = false;
        };

        struct Slowed
        {
            engine::Weak capture;
            float original = 0;
        };

        struct Performance
        {
            std::array<Held, std::size(Lighters)> cvars{};
            std::vector<Slowed> captures;
            ULONGLONG nextHold = 0;
            ULONGLONG nextScan = 0;
        };

        // When the game changes one, like from its graphics menu, its choice becomes the value to go back to and
        // ours goes on again. False when none of them could be found.
        bool HoldCvars(Performance& state)
        {
            bool any = false;
            for (size_t i = 0; i < state.cvars.size(); ++i)
            {
                auto& held = state.cvars[i];
                if (!held.variable)
                    held.variable = cvar::Find(Lighters[i].name);
                if (!held.variable)
                    continue;
                any = true;
                const float now = cvar::Get(held.variable);
                if (held.held && now == held.ours)
                    continue;
                held.original = now;
                // -1 means auto for some of these, which is never the cheap end.
                held.ours = now < 0 || now > Lighters[i].value ? Lighters[i].value : now;
                held.held = true;
                if (held.ours != now)
                    cvar::Set(held.variable, held.ours);
            }
            return any;
        }

        void ReleaseCvars(Performance& state)
        {
            for (auto& held : state.cvars)
            {
                // A value the game changed since is its own choice, so it stays.
                if (held.held && cvar::Get(held.variable) == held.ours && held.ours != held.original)
                    cvar::Set(held.variable, held.original);
                held.held = false;
            }
        }

        // The mirror and rain captures on the car, and the capture on the rain camera actor.
        bool IsCarCapture(const ue::UObject* object)
        {
            const auto name = ue::NameOf(object);
            if (engine::NameEquals(name, "ScenecaptureMirror") || engine::NameEquals(name, "Capture_RainSim"))
                return true;
            const auto owner = ue::OuterOf(object);
            return engine::ClassIs(owner, "rainOcclusionCamera_Blueprint_C");
        }

        bool SetTickInterval(ue::UObject* capture, float interval)
        {
            return game::Call(capture, "SetComponentTickInterval",
                [interval](game::Params& params) { return params.Set("TickInterval", interval); });
        }

        void SlowCaptures(Performance& state)
        {
            std::erase_if(state.captures, [](const Slowed& slowed) { return !slowed.capture.Get(); });
            const auto type = engine::FindClass("SceneCaptureComponent2D");
            if (!type)
                return;
            for (int32_t i = 0; i < engine::ObjectCount(); ++i)
            {
                const auto object = engine::ObjectAt(i);
                // Class defaults and templates never draw.
                if (!object || !IsCarCapture(object) || !engine::IsA(object, type) || engine::IsTemplate(object))
                    continue;
                if (std::ranges::any_of(state.captures, [object](const Slowed& slowed) { return slowed.capture.Get() == object; }))
                    continue;
                std::optional<float> original = game::Return<float>(object, "GetComponentTickInterval");
                if (!original || !SetTickInterval(object, std::max(*original, CaptureInterval)))
                    continue;
                state.captures.push_back({engine::MakeWeak(object), *original});
                log::Info("{} now draws at most 10 times a second", engine::FullName(object));
            }
        }

        void RestoreCaptures(Performance& state)
        {
            for (const auto& slowed : state.captures)
                if (const auto capture = slowed.capture.Get())
                    SetTickInterval(capture, slowed.original);
            state.captures.clear();
        }

        // Players never have the dev loader. It sits beside the release ASI only in the dev setup.
        bool DevSetup()
        {
            std::error_code error;
            return std::filesystem::exists(paths::ExeDir() / "plugins" / "ThatPacificDriveModDev.asi", error);
        }
    }

    void AddSettings(catalog::Page& page)
    {
        using namespace catalog;
        using ui::icons::Icon;
        page.icon = Icon::Settings;
        auto& general = page.tabs.front();

        auto* performance = Make<Toggle>("settings.graphics.performance", "Performance Mode",
            "Lighter graphics for slow PCs.");
        const auto performanceMissing = NewMissing();
        auto performanceState = std::make_shared<Performance>();
        performance->block = [performanceMissing]() -> std::string {
            if (*performanceMissing)
                return "Not available in this version";
            if (!gamethread::Running())
                return NoHook;
            return {};
        };
        performance->tick = [performanceState, performanceMissing] {
            const ULONGLONG now = GetTickCount64();
            if (now >= performanceState->nextHold)
            {
                performanceState->nextHold = now + 1000;
                if (!HoldCvars(*performanceState))
                    *performanceMissing = true;
            }
            if (now >= performanceState->nextScan)
            {
                performanceState->nextScan = now + 5000;
                SlowCaptures(*performanceState);
            }
        };
        performance->restore = [performanceState] {
            ReleaseCvars(*performanceState);
            RestoreCaptures(*performanceState);
            performanceState->nextHold = 0;
            performanceState->nextScan = 0;
        };
        performance->preference = true;
        performance->icon = Icon::Chip;

        Add(general, "Game", {performance}).Look("gauge", "emerald");

        // The logs help find things in the game to mod, so only the dev setup shows them.
        if (!DevSetup())
            return;
        auto& logs = AddTab(page, "Logs");

        auto* world = Make<Button>("settings.debug.world", "Log Current World",
            "Writes the world to the log.", [] {
                gamethread::Post([] {
                    const auto world = engine::World();
                    log::Info("current world: {}", world ? engine::FullName(world) : "none");
                    log::Info("player {}, car manager {}, character manager {}", static_cast<void*>(game::Player()),
                        static_cast<void*>(game::CarManager()), static_cast<void*>(game::CharacterManager()));
                });
            });
        world->block = []() -> std::string {
            if (!engine::Ready())
                return "Couldn't find the game engine";
            if (!gamethread::Running())
                return NoHook;
            return {};
        };
        // Names the game screens that are built right now, so a screen can be found to change it.
        auto* widgets = Make<Button>("settings.debug.widgets", "Log Game Widgets",
            "Writes game screens to the log.",
            [] {
                gamethread::Post([] {
                    const auto userWidget = engine::FindClass("UserWidget");
                    std::map<std::string, int> counts;
                    for (int32_t i = 0; i < engine::ObjectCount(); ++i)
                    {
                        const auto object = engine::ObjectAt(i);
                        if (!object || ue::Read<int32_t>(object, ue::off::ObjectFlags) & ue::off::ClassDefaultObjectFlag)
                            continue;
                        if (userWidget && engine::IsA(object, userWidget))
                            ++counts[engine::Name(reinterpret_cast<const ue::UObject*>(ue::ClassOf(object)))];
                    }
                    log::Info("{} kinds of game widget", counts.size());
                    for (const auto& [name, count] : counts)
                        log::Info("  {} x{}", name, count);
                });
            });
        widgets->block = world->block;

        // Names what the loaded level holds, so things in the world can be found to mark or change them.
        auto* actors = Make<Button>("settings.debug.actors", "Log Level Actors",
            "Writes level actors to the log.", [] {
                gamethread::Post([] {
                    const auto level = engine::FindClass("Level");
                    std::map<std::string, int> counts;
                    for (int32_t i = 0; i < engine::ObjectCount(); ++i)
                    {
                        const auto object = engine::ObjectAt(i);
                        if (!object || !level)
                            continue;
                        const auto outer = ue::OuterOf(object);
                        if (outer && reinterpret_cast<ue::UObject*>(ue::ClassOf(outer)) == level)
                            ++counts[engine::Name(reinterpret_cast<const ue::UObject*>(ue::ClassOf(object)))];
                    }
                    log::Info("{} kinds of level actor", counts.size());
                    for (const auto& [name, count] : counts)
                        log::Info("  {} x{}", name, count);
                });
            });
        actors->block = world->block;
        world->icon = Icon::Disc;
        widgets->icon = Icon::Computer;
        actors->icon = Icon::Book;
        Add(logs, "Logs", {world, widgets, actors}).Look("terminal", "purple");
    }
}
