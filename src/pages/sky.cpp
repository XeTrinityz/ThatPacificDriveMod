#include "pages/sky.h"

#include <array>
#include <charconv>
#include <cmath>
#include <cstring>
#include <format>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>
#include <windows.h>

#include "core/engine.h"
#include "game/game.h"
#include "pages/common.h"
#include "tpdm.h"
#include "xt/core/log.h"

namespace tpdm::pages::sky
{
    namespace
    {
        using Icon = ui::icons::Icon;

        constexpr const char* TimeManager = "BP_ToDManager_C";

        Button* TimeAction(const char* id, const char* label, const char* help, const char* function)
        {
            return ActionButton(id, label, help, &game::TimeOfDay, &game::HasTimeOfDay, function);
        }

        int Number(const std::string& text)
        {
            int value = 0;
            std::from_chars(text.data(), text.data() + text.size(), value);
            return value;
        }

        std::optional<float> GameTime(ue::UObject* manager)
        {
            std::optional<float> time;
            game::Call(manager, "Get Current Time Of Day", {},
                [&time](game::Params& params) { time = params.Get<float>("Returned Time Of Day"); });
            return time;
        }

        bool SetGameTime(ue::UObject* manager, float time)
        {
            return game::Call(manager, "Set Current Time Of Day",
                [time](game::Params& params) { return params.Set<float>("New Time Of Day", time); });
        }

        // The clock as the game shows it, plus the hour on a 24 hour scale.
        struct Face
        {
            std::string full;
            float hours = 0;
        };

        std::optional<Face> ReadFace(ue::UObject* manager)
        {
            std::optional<ue::FText> full, hour, minute, meridiem;
            game::Call(manager, "GetCurrentTimeOfDayAsText", {}, [&](game::Params& params) {
                full = params.Get<ue::FText>("Full");
                hour = params.Get<ue::FText>("Hour");
                minute = params.Get<ue::FText>("Minute");
                meridiem = params.Get<ue::FText>("Meridiem");
            });
            if (!full || !hour || !minute || !meridiem)
                return std::nullopt;
            Face face{game::TextString(*full)};
            const std::string half = game::TextString(*meridiem);
            int hours = Number(game::TextString(*hour));
            if (!half.empty())
                hours = hours % 12 + (half[0] == 'P' || half[0] == 'p' ? 12 : 0);
            face.hours = static_cast<float>(hours) + static_cast<float>(Number(game::TextString(*minute))) / 60.0f;
            return face;
        }

        // The game's number for a whole day. Found by matching its raw time against the clock it shows.
        std::optional<float> DayLength(float raw, float hours)
        {
            if (hours < 1)
                return std::nullopt;
            for (const float day : {24.0f, 1.0f})
                if (std::fabs(raw - hours / 24.0f * day) <= day / 720.0f)
                    return day;
            return std::nullopt;
        }

        // In the order of the Clock Speed options.
        constexpr std::array Rates{0.0f, 0.5f, 1.0f, 2.0f, 5.0f, 10.0f, 30.0f, 60.0f};
        constexpr int NormalRate = 2;

        // Each tick scales how far the game moved the clock since the last one, so the speed rides on top of the
        // game's own pace, which changes through the day.
        struct Clock
        {
            engine::Weak manager;
            float day = 0;
            float last = 0;
            bool started = false;
            ULONGLONG nextLook = 0;
        };

        // The Set Time options, every half hour.
        constexpr int Steps = 48;

        std::string StepName(int step)
        {
            const int hour = step / 2;
            return std::format("{}:{:02} {}", hour % 12 == 0 ? 12 : hour % 12, step % 2 * 30, hour < 12 ? "AM" : "PM");
        }

        // ST_TOD_WeatherOverride. The game shows the one with the highest priority.
        struct WeatherOverride
        {
            float priority;
            float rain;
            float fog;
            float wind;
            float darkness;
            float zoneStorm;
            float acid;
            ue::FName identifier;
            float speed;
        };
        static_assert(sizeof(WeatherOverride) == 0x28);

        struct Weather
        {
            const char* key;
            const char* name;
            const char* help;
            // The debug action that starts the game's matching event. It brings what the look alone can't,
            // like lightning.
            const char* event;
            // The event class whose look we copy. Clear skies has none.
            const char* source;
        };

        // The keys are settings.toml keys, so they're never renamed.
        constexpr std::array Weathers{
            Weather{"clear", "Clear Skies", "No rain, fog or storm.", "DbgActEvt_Force Clear Event_Execute", nullptr},
            Weather{"lightrain", "Light Rain", "A light shower.", "DbgActEvt_Force Event: Rain Light_Execute",
                "WEV_Rain_Light_C"},
            Weather{"heavyrain", "Heavy Rain", "A downpour.", "DbgActEvt_Force Event: Rain Heavy_Execute",
                "WEV_Rain_Heavy_C"},
            Weather{"lightfog", "Light Fog", "A thin haze.", "DbgActEvt_Force Event: Fog Light_Execute", "WEV_Fog_Light_C"},
            Weather{"thickfog", "Thick Fog", "Fog you can barely see through.", "DbgActEvt_Force Event: Fog Medium_Execute",
                "WEV_Fog_Medium_C"},
            Weather{"storm", "Thunderstorm", "Rain, wind and lightning.", "DbgActEvt_Force Event: Storm_Execute",
                "WEV_Storm_C"},
            Weather{"darkness", "Darkness", "The sky goes dark.", "DbgActEvt_Force Event: Dark Heavy_Execute",
                "WEV_Darkness_Heavy_C"},
        };
        constexpr int CustomIndex = static_cast<int>(Weathers.size());

        std::optional<ue::FName> OurName()
        {
            static std::optional<ue::FName> name;
            if (!name)
                name = game::MakeName(L"ThatPacificDriveMod");
            return name;
        }

        bool SameName(ue::FName a, ue::FName b)
        {
            return a.ComparisonIndex == b.ComparisonIndex && a.Number == b.Number;
        }

        // The look of an event, or with no source light rain's with every amount at zero, so its clock speed part stays
        // what the game uses.
        std::optional<WeatherOverride> MakeOverride(const char* source, ue::FName name)
        {
            const char* from = source ? source : "WEV_Rain_Light_C";
            const auto defaults = game::Defaults(from);
            auto values = defaults ? game::Read<WeatherOverride>(defaults, from, "WeatherOverride") : std::nullopt;
            if (!values)
                return std::nullopt;
            if (!source)
                values->rain = values->fog = values->wind = values->darkness = values->zoneStorm = values->acid = 0;
            values->priority = 1000;
            values->identifier = name;
            return values;
        }

        std::optional<ue::TArray<WeatherOverride>> Overrides(ue::UObject* manager)
        {
            return game::Read<ue::TArray<WeatherOverride>>(manager, TimeManager, "TargetWeatherOverrideArray");
        }

        // Where ours sits in the game's list, or -1.
        int FindOurs(ue::UObject* manager, ue::FName name)
        {
            const auto list = Overrides(manager);
            if (!list || !list->Data)
                return -1;
            for (int32_t i = 0; i < list->Num; ++i)
                if (SameName(list->Data[i].identifier, name))
                    return i;
            return -1;
        }

        bool AddOverride(ue::UObject* manager, const WeatherOverride& values)
        {
            return game::Call(manager, "AddTODWeatherOverride",
                       [&values](game::Params& params) { return params.Set("Override Struct", values); }) &&
                   game::Call(manager, "PutHighestTODOverrideInEntry0");
        }

        void RemoveOverride(ue::UObject* manager, ue::FName name)
        {
            game::Call(manager, "RemoveTODWeatherOverride",
                [name](game::Params& params) { return params.Set("Identifier Tag", name); });
            game::Call(manager, "PutHighestTODOverrideInEntry0");
        }

        // The weather row holding the weather now, shared by them all, so a row going off after another came on
        // leaves the new one's weather alone.
        struct Held
        {
            engine::Weak manager;
            int index = -1;
            WeatherOverride values{};
        };

        // Game thread. Keeps `values` as the weather. The event starts once, when the row takes over.
        void Hold(Held& held, const Missing& missing, int index, const WeatherOverride& values, const char* event,
            const char* label)
        {
            const auto manager = game::TimeOfDay();
            const auto name = OurName();
            if (!manager || !name)
                return;
            const bool fresh = held.manager.Get() != manager || held.index != index;
            if (fresh || std::memcmp(&held.values, &values, sizeof values) != 0)
            {
                if (fresh && event && !game::Call(manager, event))
                {
                    *missing = true;
                    return;
                }
                RemoveOverride(manager, *name);
                if (!AddOverride(manager, values))
                {
                    *missing = true;
                    return;
                }
                // Skips the slow blend the game uses for its own changes.
                game::Call(manager, "QuickSetWeatherOverrideAndCurrent",
                    [&values](game::Params& params) { return params.Set("ST_TOD_WeatherOverride", values); });
                held = {engine::MakeWeak(manager), index, values};
                log::Info("weather held at {}: rain {} fog {} wind {} darkness {} storm {} acid {} speed {}", label,
                    values.rain, values.fog, values.wind, values.darkness, values.zoneStorm, values.acid, values.speed);
                return;
            }
            // Events the game starts later add their own, so ours is put back on top when it slips.
            const int at = FindOurs(manager, *name);
            if (at < 0)
                AddOverride(manager, held.values);
            else if (at > 0)
                game::Call(manager, "PutHighestTODOverrideInEntry0");
        }

        std::string DescribeWeather(ue::UObject* manager)
        {
            struct Part
            {
                const char* name;
                const char* field;
            };
            constexpr Part parts[]{
                {"Rain", "TOD_Override_Rain_Current"},
                {"Fog", "TOD_Override_Fog_Current"},
                {"Darkness", "TOD_Override_Darkness_Current"},
                {"Storm", "TOD Override Zone Storm Current"},
                {"Acid", "TOD Override Acid Current"},
                {"Wind", "TOD_Override_Wind_Current"},
            };
            std::string text;
            for (const auto& part : parts)
                if (const auto value = game::Read<float>(manager, TimeManager, part.field); value && *value >= 0.05f)
                    text += std::format("{}{} {:.0f}%", text.empty() ? "" : ", ", part.name, *value * 100.0f);

            // Logged when the list changes, so a weather that won't change can be traced to what holds it.
            static std::optional<std::string> lastList;
            std::string list;
            if (const auto overrides = Overrides(manager); overrides && overrides->Data)
                for (int32_t i = 0; i < overrides->Num; ++i)
                    list += std::format("{}{} {:g}", list.empty() ? "" : ", ",
                        engine::Name(overrides->Data[i].identifier), overrides->Data[i].priority);
            if (!lastList || list != *lastList)
            {
                log::Info("weather overrides: {}", list.empty() ? "none" : list);
                lastList = list;
            }

            return text.empty() ? "Clear" : text;
        }

        // A weather row. Only one is on at a time, so turning one on turns the rest off.
        Toggle* WeatherRow(const std::string& key, const char* label, const char* help, int index, const char* event,
            std::function<std::optional<WeatherOverride>(ue::FName)> values, const std::shared_ptr<Held>& held,
            const std::shared_ptr<std::vector<Toggle*>>& rows)
        {
            auto* row = catalog::Make<Toggle>("world.weather." + key, label, help);
            const auto missing = NewMissing();
            row->block = NeedsGame(missing, &game::HasTimeOfDay);
            row->changed = [row, rows] {
                if (row->On())
                    for (const auto other : *rows)
                        if (other != row)
                            other->Reset();
            };
            row->tick = [held, missing, index, event, label, values] {
                const auto name = OurName();
                const auto wanted = name ? values(*name) : std::nullopt;
                if (!wanted)
                {
                    *missing = true;
                    return;
                }
                Hold(*held, missing, index, *wanted, event, label);
            };
            // The forced event runs its course. Clearing it could also end a storm the game started on its own.
            row->restore = [held, index] {
                if (held->index != index)
                    return;
                if (const auto manager = held->manager.Get(); manager && OurName())
                    RemoveOverride(manager, *OurName());
                *held = {};
            };
            row->icon = Icon::Weather;
            rows->push_back(row);
            return row;
        }
    }

    void AddWeatherTab(catalog::Page& page)
    {
        auto& tab = catalog::AddTab(page, "Weather");
        auto* now = catalog::Make<Readout>("world.weather.now", "Current Weather", "How strong the weather is right now.", [] {
            const auto manager = game::TimeOfDay();
            return manager ? DescribeWeather(manager) : std::string{};
        });
        now->block = NeedsGame(nullptr, &game::HasTimeOfDay);

        auto held = std::make_shared<Held>();
        auto rows = std::make_shared<std::vector<Toggle*>>();
        std::vector<Feature*> presets;
        for (int i = 0; i < CustomIndex; ++i)
        {
            const auto& weather = Weathers[static_cast<size_t>(i)];
            presets.push_back(WeatherRow(weather.key, weather.name, weather.help, i, weather.event,
                [source = weather.source](ue::FName name) { return MakeOverride(source, name); }, held, rows));
        }

        struct Part
        {
            const char* key;
            const char* label;
            const char* help;
            float WeatherOverride::*field;
        };
        constexpr Part parts[]{
            {"rain", "Rain", "How hard it rains.", &WeatherOverride::rain},
            {"fog", "Fog", "How thick the fog is.", &WeatherOverride::fog},
            {"wind", "Wind", "How strong the wind blows.", &WeatherOverride::wind},
            {"darkness", "Darkness", "How dark the sky gets.", &WeatherOverride::darkness},
            {"storm", "Storm", "How strong the Zone storm looks.", &WeatherOverride::zoneStorm},
            {"acid", "Acid Rain", "How much of the rain is acid.", &WeatherOverride::acid},
        };
        std::vector<std::pair<Slider*, float WeatherOverride::*>> amounts;
        std::vector<Feature*> options;
        for (const auto& part : parts)
        {
            auto* amount = catalog::Make<Slider>(std::string("world.weather.custom") + part.key, part.label, part.help,
                0.0f, 100.0f, 5.0f, 0.0f, "%");
            amounts.emplace_back(amount, part.field);
            options.push_back(amount);
        }
        auto* custom = WeatherRow("custom", "Custom", "Your own mix, set in its options.", CustomIndex, nullptr,
            [amounts](ue::FName name) {
                auto values = MakeOverride(nullptr, name);
                if (values)
                    for (const auto& [amount, field] : amounts)
                        (*values).*field = amount->Value() / 100.0f;
                return values;
            },
            held, rows);
        custom->options = options;
        presets.push_back(custom);

        catalog::Add(tab, "Weather", now, {}).Look("cloud", "cyan");
        auto& section = tab.sections.back();
        section.rows.insert(section.rows.end(), presets.begin(), presets.end());
    }

    void AddTimeTab(catalog::Page& page)
    {
        auto& tab = catalog::AddTab(page, "Time");
        auto* now = catalog::Make<Readout>("world.time.now", "Game Time", "The time of day right now.", [] {
            const auto manager = game::TimeOfDay();
            const auto face = manager ? ReadFace(manager) : std::nullopt;
            return face ? face->full : std::string{};
        });
        now->block = NeedsGame(nullptr, &game::HasTimeOfDay);

        auto* speed = catalog::Make<Choice>("world.time.clock", "Clock Speed", "How fast the time of day moves.",
            std::vector<std::string>{"Stopped", "Half", "Normal", "2x", "5x", "10x", "30x", "60x"}, NormalRate);
        static_assert(Rates.size() == 8);
        const auto speedMissing = NewMissing();
        auto clock = std::make_shared<Clock>();
        speed->block = NeedsGame(speedMissing, &game::HasTimeOfDay);
        speed->tick = [speed, speedMissing, clock] {
            const auto manager = game::TimeOfDay();
            if (!manager)
                return;
            if (clock->manager.Get() != manager)
                *clock = {engine::MakeWeak(manager)};
            const auto now = GameTime(manager);
            if (!now)
            {
                *speedMissing = true;
                return;
            }
            if (clock->day <= 0)
            {
                const ULONGLONG tick = GetTickCount64();
                if (tick < clock->nextLook)
                    return;
                clock->nextLook = tick + 1000;
                const auto face = ReadFace(manager);
                const auto day = face ? DayLength(*now, face->hours) : std::nullopt;
                if (!day)
                    return;
                clock->day = *day;
                log::Info("game clock reads {} at {} for {}", *day, *now, face->full);
            }
            if (!clock->started)
            {
                clock->last = *now;
                clock->started = true;
                return;
            }
            // Going back or leaping ahead means midnight passed or something like the Dawn button moved it.
            const float moved = *now - clock->last;
            if (moved < 0 || moved > clock->day / 48)
            {
                clock->last = *now;
                return;
            }
            // Midnight is left to the game, which counts the days.
            const float next = clock->last + moved * Rates[static_cast<size_t>(speed->Index())];
            if (next >= clock->day)
            {
                clock->last = *now;
                return;
            }
            if (!SetGameTime(manager, next))
            {
                *speedMissing = true;
                return;
            }
            clock->last = next;
        };
        speed->restore = [clock] { *clock = {}; };
        speed->icon = Icon::Clock;

        std::vector<std::string> times;
        for (int step = 0; step < Steps; ++step)
            times.push_back(StepName(step));
        auto* set = catalog::Make<Choice>("world.time.set", "Set Time", "Moves the clock to the time shown.", times, Steps / 2);
        const auto setMissing = NewMissing();
        set->block = NeedsGame(setMissing, &game::HasTimeOfDay);
        set->run = [set, setMissing] {
            PostJob([setMissing, step = set->Index()] {
                const auto manager = game::TimeOfDay();
                const auto raw = manager ? GameTime(manager) : std::nullopt;
                if (!raw)
                    return;
                // The game counts a day as 1. The clock it shows says so when it can, past 1 AM.
                const auto face = ReadFace(manager);
                const float day = (face ? DayLength(*raw, face->hours) : std::nullopt).value_or(1.0f);
                if (!SetGameTime(manager, day * static_cast<float>(step) / Steps))
                    *setMissing = true;
            });
        };
        Reporting(*set);
        set->icon = Icon::Timer;

        auto* dawn = TimeAction("world.time.dawn", "Dawn", "Jumps the clock to dawn.", "DbgActEvt_Set ToD Dawn_Execute");
        auto* noon = TimeAction("world.time.noon", "Noon", "Jumps the clock to noon.", "DbgActEvt_Set ToD Noon_Execute");
        auto* sunset = TimeAction("world.time.sunset", "Sunset", "Jumps the clock to sunset.", "DbgActEvt_Set Tod Sunset_Execute");
        auto* midnight =
            TimeAction("world.time.midnight", "Midnight", "Jumps the clock to midnight.", "DbgActEvt_Set ToD Midnight_Execute");
        auto* later = TimeAction("world.time.later", "One Hour Forward", "Moves the clock one hour forward.",
            "DbgActEvt_ToD AddTime1Hour_Execute");
        auto* earlier = TimeAction("world.time.earlier", "One Hour Back", "Moves the clock one hour back.",
            "DbgActEvt_ToD SubtractTime1Hour_Execute");
        for (auto* jump : {dawn, noon, sunset, midnight})
            jump->icon = Icon::Clock;
        later->icon = Icon::TimeShift;
        earlier->icon = Icon::TimeShift;

        catalog::Add(tab, "Time", now, {speed, set}).Look("clock", "amber");
        catalog::Add(tab, "Jump To", {dawn, noon, sunset, midnight, later, earlier}).Look("sun", "purple");
    }
}
