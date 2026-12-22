#include "pages/handling.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "core/engine.h"
#include "core/reflect.h"
#include "features/track.h"
#include "game/game.h"
#include "pages/common.h"
#include "tpdm.h"
#include "xt/core/log.h"

namespace tpdm::pages::handling
{
    namespace
    {
        using Icon = ui::icons::Icon;

        // Game thread. The tuning graph the car drives with. One asset, shared by every car.
        ue::UObject* TuningGraph()
        {
            const auto manager = game::CarManager();
            const auto controller = manager ? game::Return<ue::UObject*>(manager, "GetVehicleController").value_or(nullptr) : nullptr;
            const auto graph = controller ? game::Read<ue::UObject*>(controller, "VehicleControllerComponent", "Profile") : std::nullopt;
            return graph && *graph && engine::ClassIs(*graph, "IWTuningGraph") ? *graph : nullptr;
        }

        // Game thread. The game's own Engine Power setting reaches the car as these two graph values, each 0 to 1 away
        // from normal, the way AC_CarHandling's UpdateBaseCarGameplayOptions sets them. Setting them here leaves the saved
        // setting alone, and with it the achievements it can block. `scale` is 1 for normal and goes from 0 to 5.
        std::optional<float> GraphValue(ue::UObject* graph, ue::FName name)
        {
            return game::Return<float>(graph, "GetParameter", [name](game::Params& params) { return params.Set("Param", name); });
        }

        std::optional<std::pair<ue::FName, ue::FName>> PowerNames()
        {
            static const auto less = game::MakeName(L"EnginePower_Less");
            static const auto more = game::MakeName(L"EnginePower_More");
            if (!less || !more)
                return std::nullopt;
            return std::pair{*less, *more};
        }

        bool SetPower(ue::UObject* graph, float scale)
        {
            const auto names = PowerNames();
            if (!names)
                return false;
            const std::pair<ue::FName, float> values[] = {
                {names->first, std::clamp(1.0f - scale, 0.0f, 1.0f)},
                {names->second, std::clamp((scale - 1.0f) / 4.0f, 0.0f, 1.0f)},
            };
            for (const auto& [name, value] : values)
            {
                const auto now = GraphValue(graph, name);
                if (!now)
                    return false;
                if (std::fabs(*now - value) > 1e-4f &&
                    !game::Call(graph, "SetParameter", [name, value](game::Params& params) {
                        return params.Set("Param", name) && params.Set("Value", value);
                    }))
                    return false;
            }
            return true;
        }

        // Game thread. The power scale the player's own settings ask for.
        float SettingsPower()
        {
            const auto library = game::Defaults("BlueprintGameUtilities");
            const auto settings = library ? game::Return<ue::UObject*>(library, "GetDrivingGameUserSettings").value_or(nullptr) : nullptr;
            return settings ? game::Read<float>(settings, "DrivingGameUserSettings", "CarEnginePowerScale").value_or(1.0f) : 1.0f;
        }

        // Every branch of the car's tuning graph starts from this one profile. On the way up, its nodes multiply a value
        // or blend it toward a number of their own, for the ground, the weather, flats and the game's settings. So the
        // profile's value and every node's own number for that value are scaled together, and what the car drives with
        // is then scaled by the same on any ground. Both are assets shared by every car.
        constexpr const char* Profile = "StaticVehicleProfile";
        constexpr const char* ProfilePath =
            "StaticVehicleProfile /Game/Characters/PlayerCar/TuningProfiles/TuningProfile_V4_2.TuningProfile_V4_2";
        constexpr const char* Node = "IWTuningNodeBlendValue";
        // EBlendProfileOperation::Blend, toward the node's own number. The other is BlendToMultiplied.
        constexpr uint8_t BlendTo = 0;

        // A value in one of the profile's parts, like Setup and TireFriction.
        struct Field
        {
            const char* part;
            const char* name;
        };

        // Game thread. Null until the car's assets are loaded.
        ue::UObject* BaseProfile()
        {
            static engine::Weak profile;
            if (!profile.Get())
                profile = engine::MakeWeak(engine::FindObject(ProfilePath));
            return profile.Get();
        }

        // Game thread. The graph's nodes with a number of their own. Found once, since the graph is an asset that stays.
        std::vector<ue::UObject*> GraphNodes(ue::UObject* graph)
        {
            static engine::Weak of;
            static std::vector<engine::Weak> nodes;
            if (of.Get() != graph)
            {
                nodes.clear();
                for (int32_t i = 0, count = engine::ObjectCount(); i < count; ++i)
                    if (const auto object = engine::ObjectAt(i);
                        object && ue::OuterOf(object) == graph && engine::ClassIs(object, Node))
                        nodes.push_back(engine::MakeWeak(object));
                of = engine::MakeWeak(graph);
                log::Info("handling: {} has {} value nodes", engine::Name(graph), nodes.size());
            }
            std::vector<ue::UObject*> live;
            for (const auto& node : nodes)
                if (const auto object = node.Get())
                    live.push_back(object);
            return live;
        }

        // Game thread. Holds the field at its own value times `factor`, in the profile and in every node that blends it
        // toward a number. Once per row, logs how many nodes it found.
        void ScaleProfile(const Feature* row, const Missing& missing, bool& logged, std::span<const Field> fields, float factor)
        {
            const auto profile = BaseProfile();
            const auto graph = TuningGraph();
            if (!profile || !graph)
                return;
            static const auto value = reflect::Offset(Node, "Value");
            static const auto operation = reflect::Offset(Node, "BlendOperation");
            static const auto previous = reflect::Offset(Node, "PreviousFrac");
            static const auto part = reflect::NestedOffset(Node, {"BlendProperty", "StructName"});
            static const auto name = reflect::NestedOffset(Node, {"BlendProperty", "ParamName"});
            if (!value || !operation || !previous || !part || !name)
            {
                *missing = true;
                return;
            }
            const auto nodes = GraphNodes(graph);
            int held = 0;
            for (const auto& field : fields)
            {
                const auto offset = reflect::NestedOffset(Profile, {field.part, field.name});
                if (!offset)
                {
                    *missing = true;
                    return;
                }
                track::Write<float>(row, profile, *offset, track::Original<float>(row, profile, *offset) * factor);
                for (const auto node : nodes)
                {
                    if (ue::Read<uint8_t>(node, static_cast<size_t>(*operation)) != BlendTo ||
                        !engine::NameEquals(ue::Read<ue::FName>(node, static_cast<size_t>(*part)), field.part) ||
                        !engine::NameEquals(ue::Read<ue::FName>(node, static_cast<size_t>(*name)), field.name))
                        continue;
                    const float target = track::Original<float>(row, node, *value) * factor;
                    // The node may keep its last result while its blend doesn't move, so it's told to work it out again.
                    if (ue::Read<float>(node, static_cast<size_t>(*value)) != target)
                        *reinterpret_cast<float*>(reinterpret_cast<uint8_t*>(node) + *previous) = std::numeric_limits<float>::max();
                    track::Write<float>(row, node, *value, target);
                    ++held;
                }
            }
            if (!logged)
                log::Info("handling: {} at {:.0f}%, the profile and {} node(s)", row->Label(), factor * 100, held);
            logged = true;
        }

        // Game thread. The curves the drive force is read from, by the speed going forward or back. Where one falls to
        // nothing is the top speed, so more force alone can't go past it. Found once, like the nodes.
        std::vector<ue::UObject*> SpeedCurves(ue::UObject* graph)
        {
            static engine::Weak of;
            static std::vector<engine::Weak> curves;
            if (of.Get() != graph)
            {
                curves.clear();
                const auto input = reflect::Offset("IWTuningNodeBlendCurve", "CurveInput");
                const auto curve = reflect::Offset("IWTuningNodeBlendCurve", "Curve");
                for (int32_t i = 0, count = engine::ObjectCount(); input && curve && i < count; ++i)
                {
                    const auto object = engine::ObjectAt(i);
                    if (!object || ue::OuterOf(object) != graph || !engine::ClassIs(object, "IWTuningNodeBlendCurve") ||
                        !engine::Name(ue::Read<ue::FName>(object, static_cast<size_t>(*input))).starts_with("PhysSpeed"))
                        continue;
                    const auto found = ue::Read<ue::UObject*>(object, static_cast<size_t>(*curve));
                    if (found && std::ranges::none_of(curves, [found](const engine::Weak& kept) { return kept.Get() == found; }))
                        curves.push_back(engine::MakeWeak(found));
                }
                of = engine::MakeWeak(graph);
                log::Info("handling: {} has {} speed curves", engine::Name(graph), curves.size());
            }
            std::vector<ue::UObject*> live;
            for (const auto& kept : curves)
                if (const auto object = kept.Get())
                    live.push_back(object);
            return live;
        }

        // The speed curves as they were, so they can go back.
        struct Stretched
        {
            std::vector<std::pair<engine::Weak, std::vector<ue::FRichCurveKey>>> originals;
            float factor = 1;
        };

        // Game thread. Each curve reaches its points at `factor` times the speed, so the force fades out that much
        // later. Slopes shrink to keep the shape.
        void KeepStretch(Stretched& held, const Missing& missing, float factor)
        {
            const auto graph = TuningGraph();
            if (!graph || held.factor == factor)
                return;
            static const auto keys = reflect::NestedOffset("CurveFloat", {"FloatCurve", "Keys"});
            if (!keys)
            {
                *missing = true;
                return;
            }
            if (held.originals.empty())
                for (const auto curve : SpeedCurves(graph))
                {
                    const auto now = ue::Read<ue::TArray<ue::FRichCurveKey>>(curve, static_cast<size_t>(*keys));
                    if (now.Data && now.Num > 0)
                        held.originals.emplace_back(engine::MakeWeak(curve), std::vector(now.Data, now.Data + now.Num));
                }
            for (const auto& [kept, original] : held.originals)
            {
                const auto curve = kept.Get();
                const auto now = curve ? ue::Read<ue::TArray<ue::FRichCurveKey>>(curve, static_cast<size_t>(*keys))
                                       : ue::TArray<ue::FRichCurveKey>{};
                if (now.Num != static_cast<int32_t>(original.size()))
                    continue;
                for (size_t i = 0; i < original.size(); ++i)
                {
                    auto key = original[i];
                    key.time *= factor;
                    key.arriveTangent /= factor;
                    key.leaveTangent /= factor;
                    now.Data[i] = key;
                }
            }
            log::Info("handling: top speed at {:.0f}%, {} curve(s)", factor * 100, held.originals.size());
            held.factor = factor;
        }

        void DropStretch(Stretched& held)
        {
            static const auto keys = reflect::NestedOffset("CurveFloat", {"FloatCurve", "Keys"});
            for (const auto& [kept, original] : held.originals)
                if (const auto curve = kept.Get(); curve && keys)
                {
                    const auto now = ue::Read<ue::TArray<ue::FRichCurveKey>>(curve, static_cast<size_t>(*keys));
                    if (now.Num == static_cast<int32_t>(original.size()))
                        std::ranges::copy(original, now.Data);
                }
            held = {};
        }

        // Game thread. The car's wheels, which keep their own suspension.
        std::vector<ue::UObject*> Wheels()
        {
            const auto manager = game::CarManager();
            const auto controller = manager ? game::Return<ue::UObject*>(manager, "GetVehicleController").value_or(nullptr) : nullptr;
            std::vector<ue::UObject*> wheels;
            if (controller)
                game::Call(controller, "GetWheels", {}, [&wheels](game::Params& params) { wheels = params.Array<ue::UObject*>("ReturnValue"); });
            return wheels;
        }

        Slider* ProfileSlider(const char* id, const char* label, const char* help, float least, float most, float step,
            std::vector<Field> fields)
        {
            auto* row = catalog::Make<Slider>(id, label, help, least, most, step, 100.0f, "%");
            const auto missing = NewMissing();
            row->block = NeedsGame(missing, &game::HasCarManager);
            auto logged = std::make_shared<bool>(false);
            row->tick = [row, missing, logged, fields = std::move(fields)] {
                ScaleProfile(row, missing, *logged, fields, row->Value() / 100.0f);
            };
            row->restore = [logged] { *logged = false; };
            return row;
        }
    }

    void AddTab(catalog::Page& page)
    {
        using namespace catalog;
        auto& tab = catalog::AddTab(page, "Handling");

        // Held every tick, since the game sets the graph again whenever its settings apply. The graph outlives the car,
        // so turning it off puts back what the settings ask for even with no car.
        const auto powerMissing = NewMissing();
        auto* power = Make<Slider>("car.car.power", "Engine Power", "How hard the engine pulls.", 25.0f, 500.0f, 25.0f,
            100.0f, "%");
        power->block = NeedsGame(powerMissing, &game::HasCarManager);
        auto tuned = std::make_shared<engine::Weak>();
        // Past a point more force only spins the wheels, so how much force the tires take before they slip grows with it.
        auto slipLogged = std::make_shared<bool>(false);
        power->tick = [power, powerMissing, tuned, slipLogged] {
            const auto graph = TuningGraph();
            if (!graph)
                return;
            if (!SetPower(graph, power->Value() / 100.0f))
            {
                *powerMissing = true;
                return;
            }
            constexpr Field Slip[] = {{"Motor", "DriveForceToMaxSlip"}};
            ScaleProfile(power, powerMissing, *slipLogged, Slip, power->Value() / 100.0f);
            // Once per graph, read back the way the game's own reader sees it.
            if (tuned->Get() != graph)
                log::Info("engine power at {:.0f}%, {} reads less {:.2f} more {:.2f}", power->Value(), engine::Name(graph),
                    GraphValue(graph, PowerNames()->first).value_or(-1), GraphValue(graph, PowerNames()->second).value_or(-1));
            *tuned = engine::MakeWeak(graph);
        };
        power->restore = [tuned, slipLogged] {
            *slipLogged = false;
            if (const auto graph = tuned->Get())
                SetPower(graph, SettingsPower());
            *tuned = {};
        };

        const auto speedMissing = NewMissing();
        auto* speed = Make<Slider>("car.handling.speed", "Top Speed", "How fast the car can go.", 50.0f, 300.0f, 10.0f,
            100.0f, "%");
        speed->block = NeedsGame(speedMissing, &game::HasCarManager);
        auto stretched = std::make_shared<Stretched>();
        speed->tick = [speed, speedMissing, stretched] { KeepStretch(*stretched, speedMissing, speed->Value() / 100.0f); };
        speed->restore = [stretched] { DropStretch(*stretched); };
        auto* grip = ProfileSlider("car.handling.grip", "Grip", "How well the tires hold the road.", 25.0f, 500.0f, 25.0f,
            {{"Setup", "TireFriction"}, {"Setup", "LateralForceMultiplier"}});
        auto* steer = ProfileSlider("car.handling.steering", "Steering", "How far the front wheels turn.", 50.0f, 200.0f,
            10.0f, {{"Setup", "MaxSteerAngle"}});
        auto* brakes = ProfileSlider("car.handling.brakes", "Brakes", "How hard the car stops.", 25.0f, 500.0f, 25.0f,
            {{"Brakes", "MaxBrakeForce"}});
        auto* roll = ProfileSlider("car.handling.roll", "Roll Stability", "How much the car leans in turns.", 0.0f, 500.0f,
            25.0f, {{"Setup", "AntiRoll"}});

        const auto springMissing = NewMissing();
        auto* springs = Make<Slider>("car.handling.suspension", "Suspension", "How stiff the springs are.", 25.0f, 400.0f,
            25.0f, 100.0f, "%");
        springs->block = NeedsGame(springMissing, &game::HasCar);
        springs->tick = [springs, springMissing] {
            const float factor = springs->Value() / 100.0f;
            for (const auto wheel : Wheels())
                for (const char* field : {"SuspensionSpring", "SuspensionDamper"})
                    if (const auto offset = reflect::Offset("WheelComponent", field); offset && wheel)
                        track::Write<float>(springs, wheel, *offset, track::Original<float>(springs, wheel, *offset) * factor);
                    else
                        *springMissing = true;
        };

        power->icon = Icon::Engine;
        speed->icon = Icon::Boost;
        grip->icon = Icon::Traction;
        steer->icon = Icon::SteeringWheel;
        brakes->icon = Icon::Handbrake;
        roll->icon = Icon::Steep;
        springs->icon = Icon::Wheels;
        Add(tab, "Engine", {power, speed}).Look("engine", "rose");
        Add(tab, "Driving", {grip, steer, brakes, roll, springs}).Look("gauge", "cyan");
    }
}
