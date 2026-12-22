#include "pages/pages.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <format>
#include <memory>
#include <string>
#include <vector>
#include <windows.h>

#include "core/engine.h"
#include "core/reflect.h"
#include "features/track.h"
#include "game/tuning.h"
#include "pages/common.h"
#include "pages/sky.h"
#include "tpdm.h"
#include "xt/core/log.h"
#include "xt/features/catalog.h"
#include "xt/features/ticker.h"

namespace tpdm::pages
{
    namespace
    {
        constexpr const char* Storms = "BP_StormManager_C";
        // How far instability has got on this run, in seconds at the normal pace. The storm comes when it reaches the
        // storm manager's TimeBeforeInstabilityStarts.
        constexpr const wchar_t* Instability = L"WB.WorldState.Instability.Current";

        bool InGarage()
        {
            const auto instance = game::GameInstance();
            return !instance || game::Read<bool>(instance, "DrivingGameInstance", "bIsInGarage").value_or(true);
        }

        std::string Minutes(float seconds)
        {
            const int whole = static_cast<int>(std::max(seconds, 0.0f));
            return std::format("{}:{:02}", whole / 60, whole % 60);
        }

        // Game thread. How long until the storm, as the menu shows it.
        std::string StormStatus()
        {
            const auto storm = game::StormManager();
            if (!storm)
                return {};
            if (InGarage())
                return "Not on a run";
            if (game::Read<ue::UObject*>(storm, Storms, "SpawnedStormIfValid").value_or(nullptr))
                return "The storm is here";
            const auto start = game::Read<float>(storm, Storms, "TimeBeforeInstabilityStarts");
            if (!start)
                return {};
            const float now = tuning::BoardFloat(tuning::RouteBoard(), Instability).value_or(0);
            const bool frozen = !game::Read<bool>(storm, Storms, "NewInstabilityTimerActive").value_or(true);
            return std::format("{}{} until the storm", frozen ? "Frozen, " : "", Minutes(*start - now));
        }

        // Each tick scales how far instability moved since the last one, the way Clock Speed does the time of day.
        struct Paced
        {
            engine::Weak board;
            float last = -1;
        };

        constexpr const char* Pufferfish = "BP_Boon_LootCreature_C";

        // Game thread. Each pufferfish gets the game's own ending, the one its fourth chase gives: it drops its burr of
        // loot, flies off and is gone. One already on its way is left alone, so it never drops a second burr.
        void SendPufferfishAway(const Missing& missing)
        {
            int sent = 0;
            for (int32_t i = 0; i < engine::ObjectCount(); ++i)
            {
                const auto object = engine::ObjectAt(i);
                if (!object || !engine::ClassIs(object, Pufferfish) || engine::IsTemplate(object) ||
                    game::Read<bool>(object, Pufferfish, "Start Fly Away").value_or(false))
                    continue;
                if (!game::Call(object, "Start End Sequence"))
                {
                    *missing = true;
                    return;
                }
                ++sent;
            }
            log::Info("sent {} pufferfish away", sent);
            if (!sent)
                Alert(L"No pufferfish here");
        }

        // What the menu thread needs for the expedition rows, from the last read.
        struct Expeditions
        {
            std::atomic<bool> enabled = false;
            std::atomic<int> difficulty = 0;
        };

        constexpr const char* Quests = "BaseMissionManager";
        constexpr const char* ObjectiveState = "MissionObjectiveState";

        // How long the story waits for the game to start its next mission before it counts as stuck. The game
        // waits for things like a radio call to end, and starting the mission early as well would skip one.
        constexpr float StuckAfter = 30;

        // Whispers in the Woods pauses the main story with this switch while one of its chapters runs. A chapter
        // that ends with its state still on leaves the main story paused for good.
        ue::UObject* DormancySwitch()
        {
            static engine::Weak cached;
            static ULONGLONG nextLook = 0;
            if (const auto found = cached.Get())
                return found;
            const ULONGLONG now = GetTickCount64();
            if (now < nextLook)
                return nullptr;
            nextLook = now + 10000;
            const auto found = engine::FindObject(
                "GlobalStateSwitch /Game/Systems/GlobalStateSwitches/GSS_MainQuestsDormancy.GSS_MainQuestsDormancy");
            cached = engine::MakeWeak(found);
            return found;
        }

        template <class T>
        std::vector<T> Copy(const std::optional<ue::TArray<T>>& list)
        {
            if (!list || !list->Data || list->Num <= 0)
                return {};
            return std::vector<T>(list->Data, list->Data + list->Num);
        }

        struct Story
        {
            ue::UObject* manager = nullptr;
            // The story's current objective, as its MissionObjectiveState, and the mission running in it.
            ue::UObject* objective = nullptr;
            ue::UObject* mission = nullptr;
            ue::UObject* task = nullptr;
            bool asleep = false;
            // Seconds the objective has waited for its next mission, or below zero when it isn't waiting.
            float waiting = -1;
        };

        std::optional<bool> AskWorld(ue::UObject* object, const char* function, ue::UObject* world)
        {
            std::optional<bool> value;
            if (!game::Call(
                    object, function, [world](game::Params& params) { return params.Set("WorldContextObject", world); },
                    [&value](game::Params& params) { value = params.Get<bool>("ReturnValue"); }))
                return std::nullopt;
            return value;
        }

        bool SwitchOn(ue::UObject* gameInstance, ue::UObject* toggle)
        {
            bool value = game::Return<bool>(gameInstance, "GetGlobalSwitch",
                [toggle](game::Params& params) { return params.Set("SWITCH", toggle); }).value_or(false);
            return value;
        }

        // The first open task, starting from the one the mission says is active.
        ue::UObject* OpenTask(ue::UObject* mission)
        {
            ue::UObject* active = game::Return<ue::UObject*>(mission, "GetActiveTask").value_or(nullptr);
            if (active && !Ask(active, "IsCompleted", "ReturnValue").value_or(true))
                return active;
            for (const auto task : Copy(game::Read<ue::TArray<ue::UObject*>>(mission, "MissionState", "Tasks")))
                if (task && !Ask(task, "IsCompleted", "ReturnValue").value_or(true))
                    return task;
            return nullptr;
        }

        Story ReadStory(const Missing& missing)
        {
            Story story;
            story.manager = game::QuestManager();
            const auto world = engine::World();
            if (!story.manager || !world)
                return story;

            bool chapter = false;
            bool dormant = false;
            for (const auto state : Copy(game::Read<ue::TArray<ue::UObject*>>(story.manager, Quests, "ActiveObjectives")))
            {
                const auto objective = state ? game::Read<ue::UObject*>(state, ObjectiveState, "Objective") : std::nullopt;
                if (!objective || !*objective)
                    continue;
                if (engine::Name(*objective).starts_with("QO_Fig"))
                    chapter = true;
                const auto sleeping = AskWorld(*objective, "IsDormant", world);
                if (!sleeping)
                {
                    *missing = true;
                    return story;
                }
                if (*sleeping)
                    dormant = true;
                else if (!story.objective &&
                         game::Read<bool>(*objective, "MissionObjective", "bIsCritpath").value_or(false))
                    story.objective = state;
            }

            if (dormant && !chapter)
                if (const auto toggle = DormancySwitch(); toggle && game::GameInstance())
                    story.asleep = SwitchOn(game::GameInstance(), toggle);

            if (!story.objective)
                return story;
            if (Ask(story.objective, "IsAwaitingInterrupt", "ReturnValue").value_or(false))
            {
                story.waiting = 0;
                game::Call(story.objective, "GetInterruptDuration", {}, [&story](game::Params& params) {
                    story.waiting = params.Get<float>("ReturnValue").value_or(0);
                });
                return story;
            }
            story.mission = game::Read<ue::UObject*>(story.objective, ObjectiveState, "ActiveMissionState").value_or(nullptr);
            if (story.mission)
                story.task = OpenTask(story.mission);
            return story;
        }

        std::string TaskTitle(ue::UObject* task)
        {
            // Kept per task, since every read makes a string the engine allocated and we can't free.
            static engine::Weak last;
            static std::string title;
            if (last.Get() == task && last.Get())
                return title;
            std::optional<ue::FText> text = game::Return<ue::FText>(task, "GetTitle");
            title = text ? game::TextString(*text) : std::string{};
            last = engine::MakeWeak(task);
            return title;
        }

        // What the menu thread needs for the story rows' locks, from the last read.
        struct StoryRows
        {
            std::atomic<bool> asleep = false;
            std::atomic<bool> task = false;
            std::atomic<float> waiting = -1;
        };

        // A debug action and the name the menu gives it. The function is the dump's spelling, which the lookup takes.
        struct Action
        {
            const char* label;
            const char* function;
        };

        // A row that steps through debug actions on one object and runs the one shown.
        Choice* ActionChoice(const char* id, const char* label, const char* help, Target target, bool (*ready)(),
            std::vector<Action> actions)
        {
            std::vector<std::string> names;
            for (const auto& action : actions)
                names.emplace_back(action.label);
            auto* row = catalog::Make<Choice>(id, label, help, names);
            const auto missing = NewMissing();
            row->block = NeedsGame(missing, ready);
            row->run = [row, missing, target, actions] {
                const char* function = actions[static_cast<size_t>(row->Index())].function;
                PostFor(row, [missing, target, function] { Run(missing, target, function); });
            };
            return row;
        }

        // TScriptInterface as the engine lays it out.
        struct Loggable
        {
            ue::UObject* object;
            void* interface;
        };

        // Game thread. Adds every entry the logbook can hold, then marks them all read. Entries already in the book
        // are skipped, since adding one again fires the game's duplicate event.
        void FillLogbook(const Missing& missing)
        {
            const auto manager = game::ProgressionManager();
            if (!manager)
                return;
            const auto book = game::Read<ue::UObject*>(manager, "BaseProgressionManager", "LogBook");
            if (!book)
            {
                *missing = true;
                return;
            }
            if (!*book)
                return;

            std::vector<Loggable> loggable;
            if (!game::Call(*book, "GetAllLoggableObjects", {},
                    [&loggable](game::Params& params) { loggable = params.Array<Loggable>("ReturnValue"); }))
            {
                *missing = true;
                return;
            }

            int added = 0;
            for (const auto& data : loggable)
            {
                if (!data.object)
                    continue;
                ue::UObject* entry = game::Return<ue::UObject*>(*book, "FindEntry",
                    [&data](game::Params& params) { return params.Set("Object", data.object); }).value_or(nullptr);
                if (entry)
                    continue;
                game::Call(
                    *book, "AddEntry", [&data](game::Params& params) { return params.Set("Object", data.object); },
                    [&added](game::Params& params) { added += params.Get<bool>("ReturnValue").value_or(false); });
            }

            std::vector<ue::UObject*> unread;
            game::Call(*book, "GetUnacknowledgedEntries", {},
                [&unread](game::Params& params) { unread = params.Array<ue::UObject*>("ReturnValue"); });
            for (const auto entry : unread)
                if (entry)
                    game::Call(entry, "SetAcknowledged", [](game::Params& params) { return params.Set("PlayerAcknowledged", true); });

            log::Info("logbook has {} loggable, added {}, marked {} read", loggable.size(), added, unread.size());
        }
    }

    void AddWorld()
    {
        using namespace catalog;
        using ui::icons::Icon;
        auto& page = AddPage("World", "globe");
        page.icon = ui::icons::Icon::World;
        sky::AddWeatherTab(page);
        sky::AddTimeTab(page);
        auto& run = AddTab(page, "Run");
        auto& story = AddTab(page, "Progress");

        auto* events = FlagToggle("world.zone.events", "No Zone Events",
            "No asteroid showers, waves or swarms.", &game::EventDirector,
            &game::HasEventDirector, "BP_GameplayEventDirector_C", "ForceNoEvents");

        auto* save = ActionButton("world.zone.save", "Save Now", "Runs the game's autosave right away.", &game::AutoSave,
            &game::HasAutoSave, "DbgActEvt_[Autosave] FORCE Trigger Autosave_Execute");
        save->confirm = "Runs the game's autosave now. Everything you changed so far is written to your save.";

        auto* calm = FlagToggle("world.zone.instability", "Freeze Instability",
            "The storm that ends a run never starts.", &game::StormManager,
            &game::HasStormManager, "BP_StormManager_C", "NewInstabilityTimerActive", false);

        auto* event = ActionChoice("world.zone.event", "Start Zone Event", "Starts the event shown.", &game::EventDirector,
            &game::HasEventDirector,
            {
                {"Random", "DbgActEvt_Force_New_Random_Event_Execute"},
                {"Minor", "DbgActEvt_Force_Minor_Event_Execute"},
                {"Surprise", "DbgActEvt_Force_Suprise_Event_Execute"},
                {"Acid Storm", "DbgActEvt_Force_Acid_Storm_Event_Execute"},
                {"Heavy Storm", "DbgActEvt_Force_Heavy_Storm_Event_Execute"},
                {"Wind Storm", "DbgActEvt_Force_Wind_Storm_Event_Execute"},
                {"Heavy Fog", "DbgActEvt_Force_Heavy_Fog_Event_Execute"},
                {"Asteroid Shower", "DbgActEvt_Force_Asteroid_Event_Execute"},
                {"Asteroids and Acid", "DbgActEvt_Asteroid_And_Acid_Execute"},
                {"Earthquake", "DbgActEvt_Force_Seismic_Event_Execute"},
                {"Light Radiation", "DbgActEvt_Force_Light_Rad__Event_Execute"},
                {"Heavy Radiation", "DbgActEvt_Force_Heavy_Rad__Event_Execute"},
                {"Machine Malfunction", "DbgActEvt_Force_MachineMalfunction_Event_Execute"},
                {"Anomaly Surge", "DbgActEvt_Force_Hazard_Spawn_Event_Execute"},
                {"Bonus Loot Anchor", "DbgActEvt_Force_Bonus_Loot_Anchor_Execute"},
            });
        auto* swarm = ActionChoice("world.zone.swarm", "Start Anomaly Swarm", "Sends the swarm shown at you.",
            &game::EventDirector, &game::HasEventDirector,
            {
                {"Acid Leeches", "DbgActEvt_Troop_AcidLeech_Execute"},
                {"Electric Leeches", "DbgActEvt_Troop_ElectricLeech_Execute"},
                {"Explosive Leeches", "DbgActEvt_Troop_ExplosiveLeech_Execute"},
                {"Malfunction Leeches", "DbgActEvt_Troop_MalfunctionLeech_Execute"},
                {"Radiation Leeches", "DbgActEvt_Troop_RadLeech_Execute"},
                {"Impact Swarmers", "DbgActEvt_StartSwarmerTroop_Impact_Execute"},
                {"Acid Swarmers", "DbgActEvt_StartSwarmerTroop_Acid_Execute"},
                {"Electric Swarmers", "DbgActEvt_StartSwarmerTroop_Electric_Execute"},
                {"Grabbers", "DbgActEvt_Force_Physics_Grabber_Troop_Execute"},
                {"Surprise Mine", "DbgActEvt_Force_Surprise_Mine_Execute"},
                {"Explosive Bollards", "DbgActEvt_SurpriseExplosiveBollards_Execute"},
                {"Pit", "DbgActEvt_StartPitEvent_Execute"},
                {"Gas Squall", "DbgActEvt_StartGasSquall_Execute"},
            });
        auto* spawn = ActionChoice("world.zone.spawn", "Spawn Anomaly", "Puts the anomaly shown near you.", &game::HazardManager,
            &game::HasHazardManager,
            {
                {"Landmine", "DbgActEvt_SPAWN_LANDMINE_Execute"},
                {"Leech", "DbgActEvt_SPAWN_LEECH_Execute"},
                {"Speed Boost", "DbgActEvt_SPAWN_SPEED_BOOST_Execute"},
                {"Loot Creature", "DbgActEvt_Spawn_LootCreatureNearby_Execute"},
            });
        auto* sight = ActionChoice("world.zone.sight", "Show Zone Sight", "Shows the sight or sound shown.",
            &game::AmbienceManager, &game::HasAmbienceManager,
            {
                {"Random", "DbgActEvt_ForceNewAmbientEvent_Execute"},
                {"Bigfoot", "DbgActEvt_ForceBigfoot_Execute"},
                {"Fireflies", "DbgActEvt_ForceFireflies_Execute"},
                {"Birds Circling", "DbgActEvt_ForceBirdsCircling_Execute"},
                {"Birds Startled", "DbgActEvt_ForceBirdsStartled_Execute"},
                {"Static Ghost", "DbgActEvt_ForceStaticGhost_Execute"},
                {"Whispers", "DbgActEvt_ForceTeaserWhispers_Execute"},
            });

        events->icon = Icon::Events;
        calm->icon = Icon::Storm;
        save->icon = Icon::Save;
        event->icon = Icon::Events;
        swarm->icon = Icon::Overlap;
        spawn->icon = Icon::Crosshair;
        sight->icon = Icon::Lens;
        auto* stormNow = Make<Readout>("world.zone.storm", "Storm", "How long until the storm comes.", &StormStatus);
        stormNow->block = NeedsGame(nullptr, &game::HasStormManager);
        const auto notOnRun = [] { return InGarage() ? std::string("Only on a run") : std::string{}; };

        auto* pace = Make<Slider>("world.zone.pace", "Storm Timer Speed", "How fast the storm timer counts.",
            10.0f, 1000.0f, 10.0f, 100.0f, "%");
        pace->block = NeedsGame(nullptr, &game::HasStormManager);
        auto paced = std::make_shared<Paced>();
        pace->tick = [pace, paced] {
            const auto board = tuning::RouteBoard();
            const auto now = board ? tuning::BoardFloat(board, Instability) : std::nullopt;
            if (!now)
                return;
            if (paced->board.Get() != board || paced->last < 0)
            {
                *paced = {engine::MakeWeak(board), *now};
                return;
            }
            // Going back means the timer was reset, and a leap means a new map or something like Start the Storm.
            const float moved = *now - paced->last;
            if (moved < 0 || moved > 5)
            {
                paced->last = *now;
                return;
            }
            const float next = paced->last + moved * pace->Value() / 100.0f;
            tuning::SetBoardFloat(board, Instability, next);
            paced->last = next;
        };
        pace->restore = [paced] { *paced = {}; };

        auto* reset = ActionButton("world.zone.reset", "Reset Storm Timer", "Instability starts over from nothing.",
            &game::StormManager, &game::HasStormManager, "ClearInstability");
        reset->block = Also(reset->block, notOnRun);
        auto* bring = ActionButton("world.zone.bring", "Start the Storm", "Brings the storm in right now.",
            &game::StormManager, &game::HasStormManager, "SpawnInstabilityStorm");
        bring->block = Also(bring->block, notOnRun);

        auto* air = Make<Toggle>("world.zone.radiation", "No Ambient Radiation",
            "The map's air gives no radiation.");
        const auto airMissing = NewMissing();
        air->block = NeedsGame(airMissing, &game::HasHazardManager);
        air->tick = [air, airMissing] {
            const auto hazards = game::HazardManager();
            if (!hazards)
                return;
            static const auto offset = reflect::Offset("BP_HazardManager_C", "CurrentLevelAmbientRadiation");
            if (!offset)
            {
                *airMissing = true;
                return;
            }
            if (ue::Read<float>(hazards, static_cast<size_t>(*offset)) != 0.0f)
                track::Write<float>(air, hazards, *offset, 0.0f);
        };

        pace->icon = Icon::Timer;
        reset->icon = Icon::TimeShift;
        bring->icon = Icon::Storm;
        air->icon = Icon::Ailments;
        Add(run, "Storm", stormNow, {calm, pace, reset, bring}).Look("storm", "rose");
        Add(run, "Events", {events, event}).Look("bolt", "amber");
        Add(run, "Radiation", {air}).Look("skull", "emerald");
        auto* puffer = PostButton("world.zone.pufferfish", "Send Pufferfish Away", "It drops its loot and leaves.",
            &game::HasPlayer, &SendPufferfishAway);
        puffer->icon = Icon::Exit;
        Add(run, "Anomalies", {swarm, spawn, puffer}).Look("bug", "purple");
        Add(run, "Zone Life", {sight}).Look("eye", "teal");

        const auto storyMissing = NewMissing();
        const auto needsStory = NeedsGame(storyMissing, &game::HasQuestManager);
        auto rows = std::make_shared<StoryRows>();

        auto* storyNow = Make<Readout>("world.story.now", "Main Story", "What the story is waiting for.",
            [storyMissing, rows] {
                const auto now = ReadStory(storyMissing);
                rows->asleep = now.asleep;
                rows->task = now.task != nullptr;
                rows->waiting = now.waiting;
                if (now.asleep)
                    return std::string("Paused after a DLC chapter");
                if (now.waiting >= 0)
                    return std::format("Waiting for the next mission, {:.0f} s", now.waiting);
                if (now.task)
                {
                    const auto title = TaskTitle(now.task);
                    return title.empty() ? std::string("A task with no name") : title;
                }
                return std::string("No open task");
            });
        storyNow->block = needsStory;

        auto* finish = JobButton("world.story.finish", "Finish Current Task",
            "Marks the current story task done.", [storyMissing] {
                PostJob([storyMissing] {
                    const auto now = ReadStory(storyMissing);
                    if (!now.task || !now.mission)
                        return;
                    log::Info("finishing story task {}", TaskTitle(now.task));
                    if (!game::Call(now.mission, "ForceCompleteTask",
                            [task = now.task](game::Params& params) { return params.Set("Task", task); }))
                        *storyMissing = true;
                });
            });
        finish->block = Also(needsStory, [rows] { return rows->task ? std::string{} : "No open task right now"; });

        auto* next = JobButton("world.story.next", "Start Next Mission",
            "Starts a mission that never began.",
            [storyMissing] {
                PostJob([storyMissing] {
                    const auto now = ReadStory(storyMissing);
                    if (now.waiting < StuckAfter)
                        return;
                    const auto objective =
                        game::Read<ue::UObject*>(now.objective, ObjectiveState, "Objective").value_or(nullptr);
                    if (!objective)
                        return;
                    log::Info("starting the next mission of {}", engine::Name(objective));
                    if (!game::Call(now.manager, "AdvanceObjective", [objective](game::Params& params) {
                            return params.Set("Objective", objective) && params.Set<ue::UObject*>("Override", nullptr);
                        }))
                        *storyMissing = true;
                });
            });
        next->block = Also(needsStory, [rows]() -> std::string {
            const float waited = rows->waiting;
            if (waited < 0)
                return "The story isn't waiting for a mission";
            return waited < StuckAfter ? "Give the game a moment to start it" : std::string{};
        });

        auto* wake = JobButton("world.story.wake", "Resume Main Story",
            "Gets a stuck main story going again.",
            [storyMissing] {
                PostJob([storyMissing] {
                    const auto toggle = DormancySwitch();
                    const auto gameInstance = game::GameInstance();
                    if (!ReadStory(storyMissing).asleep || !toggle || !gameInstance)
                        return;
                    // Each chapter's state goes back to "don't care", which lets go of the main story.
                    for (const auto state : Copy(game::Read<ue::TArray<ue::FName>>(toggle, "GlobalStateSwitch", "States")))
                        if (!game::Call(gameInstance, "SetGlobalSwitch", [toggle, state](game::Params& params) {
                                return params.Set("SWITCH", toggle) && params.Set("State", state) &&
                                       params.Set<uint8_t>("Position", 0);
                            }))
                        {
                            *storyMissing = true;
                            return;
                        }
                    log::Info("woke the main story, its switch is now {}", SwitchOn(gameInstance, toggle) ? "on" : "off");
                });
            });
        wake->block = Also(needsStory, [rows] { return rows->asleep ? std::string{} : "The main story isn't paused"; });

        finish->confirm = "Marks the current story task as done, as if you finished it. This stays in your save.";
        next->confirm = "Starts the next main story mission now. This stays in your save.";
        wake->confirm = "Lets the paused main story run again. This stays in your save.";

        finish->icon = Icon::Task;
        next->icon = Icon::Mission;
        wake->icon = Icon::Tape;
        Add(story, "Main Story", storyNow, {finish, next, wake}).Look("book", "blue");

        auto* fill = PostButton("items.logbook.fill", "Complete Logbook", "Adds every entry, all marked as read.",
            &game::HasProgressionManager, &FillLogbook);
        fill->confirm = "Adds every logbook entry and marks them all as read. This stays in your save.";
        fill->icon = Icon::Logbook;

        auto* chatter = ActionButton("world.story.chatter", "Skip Radio Chatter", "Ends the call or line playing now.",
            &game::Controller, &game::HasController, "DbgActEvt_Skip_Active_Dialogue_Execute");
        chatter->icon = Icon::Disc;
        auto* tips = ActionButton("world.story.tips", "Reset Tutorial Pop-ups", "Shows the tutorial pop-ups again.",
            &game::NuxManager, &game::HasNuxManager, "DbgActEvt_Reset_NUX_Prompts_Execute");
        tips->icon = Icon::Book;
        story.sections.back().rows.push_back(chatter);

        auto unlocks = UnlockRows();
        unlocks.push_back(fill);
        Add(story, "Unlocks", {}).Look("unlock", "emerald");
        story.sections.back().rows = unlocks;
        Add(story, "Game", {save, tips}).Look("save", "cyan");

        auto expeditions = std::make_shared<Expeditions>();
        ticker::WhileMenuOpen([expeditions] {
            const auto progression = game::ProgressionManager();
            if (!progression)
                return;
            constexpr const char* Progression = "BP_ProgressionManager_C";
            expeditions->enabled = game::Read<bool>(progression, Progression, "ExpeditionsEnabled").value_or(false);
            expeditions->difficulty = game::Read<int32_t>(progression, Progression, "CurrentExpeditionDifficulty").value_or(0);
        });
        const auto needsExpeditions = [expeditions] {
            return expeditions->enabled ? std::string{} : std::string("Unlock expeditions first");
        };
        auto* unlockExpeditions = ActionButton("world.story.expeditions", "Unlock Expeditions",
            "The runs the game opens after the story.", &game::ChartManager, &game::HasProgressionManager,
            "DbgActEvt_Enable Expeditions_Execute");
        unlockExpeditions->block = Also(unlockExpeditions->block,
            [expeditions] { return expeditions->enabled ? std::string("Already unlocked") : std::string{}; });
        unlockExpeditions->confirm = "Unlocks expeditions, the runs the game opens after the story. This stays in your save.";
        auto* harder = ActionButton("world.story.harder", "Raise Expedition Difficulty", "The next expedition is a tier harder.",
            &game::ProgressionManager, &game::HasProgressionManager, "DbgActEvt_IncrementExpeditionDifficulty_Execute");
        harder->block = Also(harder->block, needsExpeditions);
        auto* easier = ActionButton("world.story.easier", "Lower Expedition Difficulty", "The next expedition is a tier easier.",
            &game::ProgressionManager, &game::HasProgressionManager, "DbgActEvt_DecrementExpeditionDifficulty_Execute");
        easier->block = Also(Also(easier->block, needsExpeditions),
            [expeditions] { return expeditions->difficulty <= 1 ? std::string("Already the easiest") : std::string{}; });
        for (auto* step : {harder, easier})
            step->value = [expeditions] { return std::format("Tier {}", expeditions->difficulty.load()); };
        unlockExpeditions->icon = Icon::Map;
        harder->icon = Icon::KeyUp;
        easier->icon = Icon::KeyDown;
        Add(story, "Expeditions", {unlockExpeditions, harder, easier}).Look("compass", "amber");
    }
}
