#include "pages/pages.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <span>
#include <string>
#include <vector>

#include "core/engine.h"
#include "features/track.h"
#include "game/freecam.h"
#include "game/travel.h"
#include "game/tuning.h"
#include "game/world.h"
#include "pages/common.h"
#include "pages/thirdperson.h"
#include "tpdm.h"
#include "xt/core/log.h"
#include "xt/features/catalog.h"

namespace tpdm::pages
{
    namespace
    {
        constexpr const char* Character = "PDP_MainCharacter_C";
        constexpr const char* Manager = "BP_MainCharacterManager_C";
        constexpr const char* Movement = "CharacterMovementComponent";
        constexpr const char* Director = "BP_ResourceDirector_C";
        constexpr const char* Controls = "BP_PlayerController_MainCharacter_C";

        // God mode on one pawn. `seen` is set once the manager's flag has read on, so a game version that keeps
        // it somewhere else doesn't get the action every tick.
        struct God
        {
            engine::Weak player;
            bool on = false;
            bool seen = false;
        };

        // The game's debug flight is a toggle, so it's flipped whenever the state isn't what we want. Never
        // in the car, where the pawn rides along attached.
        void KeepFlying(const Missing& missing, bool wanted)
        {
            const auto player = game::Player();
            if (!player || !game::Controller() || *missing)
                return;
            const auto attached = Ask(player, "IsCharacterAttached", "Attached");
            const auto flying = Ask(player, "IsFlying", "Flying");
            if (!attached || !flying)
            {
                *missing = true;
                return;
            }
            if (!*attached && *flying != wanted)
                Run(missing, &game::Controller, "DbgActEvt_Toggle Flight_Execute");
        }

        // Collision is only off while you fly. In the car the game looks after the pawn, so it's left alone there,
        // and collision only comes back on where we were the ones to turn it off.
        void KeepGhost(const Missing& missing, engine::Weak& mine, bool wanted)
        {
            const auto player = game::Player();
            if (!player || *missing)
                return;
            const auto attached = Ask(player, "IsCharacterAttached", "Attached");
            const auto flying = Ask(player, "IsFlying", "Flying");
            const auto solid = Ask(player, "GetActorEnableCollision", "ReturnValue");
            if (!attached || !flying || !solid)
            {
                *missing = true;
                return;
            }
            if (*attached)
                return;
            const bool ghost = wanted && *flying;
            if (ghost == !*solid || (!ghost && mine.Get() != player))
                return;
            if (!game::Call(player, "SetActorEnableCollision",
                    [ghost](game::Params& params) { return params.Set<bool>("bNewActorEnableCollision", !ghost); }))
            {
                *missing = true;
                return;
            }
            mine = ghost ? engine::MakeWeak(player) : engine::Weak{};
        }

        // Holds a field of the player's movement component at the game's value times `factor`.
        void ScaleMovement(const Feature* row, const Missing& missing, const char* field, float factor)
        {
            const auto player = game::Player();
            if (!player)
                return;
            const auto movement = game::Read<ue::UObject*>(player, "Character", "CharacterMovement");
            const auto offset = reflect::Offset(Movement, field);
            if (!movement || !offset)
            {
                *missing = true;
                return;
            }
            if (*movement)
                track::Write<float>(row, *movement, *offset, track::Original<float>(row, *movement, *offset) * factor);
        }

        // FTuningFloat. One with a tag is read from the game's tuning instead of its own number, so the tag is
        // cleared for the number to count.
        struct Tuning
        {
            bool overridden;
            uint8_t pad[3];
            ue::FName tag;
            float value;
        };
        static_assert(sizeof(Tuning) == 0x10);

        // Holds a tuning float on one object. Scaled, it's what the game would read for it times `amount`, and otherwise
        // `amount` itself. False when the field is gone.
        bool HoldTuning(const Feature* row, ue::UObject* object, std::string_view className, const char* field, float amount,
            bool scaled = false)
        {
            const auto offset = reflect::Offset(className, field);
            if (!offset)
                return false;
            auto held = track::Original<Tuning>(row, object, *offset);
            float value = amount;
            if (scaled)
            {
                const auto library = game::Defaults("TuningFloatLibrary");
                if (!library)
                    return true;
                float base = held.value;
                if (held.tag.ComparisonIndex || held.tag.Number)
                    base = game::Return<float>(library, "Conv_TuningFloatToFloat",
                        [&held](game::Params& params) { return params.Set("TuneFloat", held); }).value_or(base);
                value = base * amount;
            }
            held.tag = {};
            held.value = value;
            track::Write(row, object, *offset, held);
            return true;
        }

        // Whether a tool wears is decided in Blueprint, so the tool in your hand is topped up after each use instead.
        void KeepToolFull(const Missing& missing)
        {
            const auto player = game::Player();
            const auto item = player ? game::HeldItem(player) : nullptr;
            if (!item)
                return;
            for (const auto durability : game::ComponentsOf(item, "BP_DurabilityComponent_C"))
            {
                std::optional<int32_t> left;
                std::optional<int32_t> most;
                if (!game::Call(durability, "Get Durability", {},
                        [&](game::Params& params) {
                            left = params.Get<int32_t>("Durability");
                            most = params.Get<int32_t>("Max Durability");
                        }) ||
                    !left || !most)
                {
                    *missing = true;
                    return;
                }
                if (*left < *most && !game::Call(durability, "Set Durability", [&most](game::Params& params) {
                        return params.Set<int32_t>("New Durability", *most);
                    }))
                    *missing = true;
            }
        }

        // The game's debug death takes your health to nothing, and the game then runs its usual death. Ironcar deletes
        // the save on death, and in the garage there's no run to die on, so both get a message instead.
        void KillYourself(const Missing& missing)
        {
            const auto library = game::Defaults("BlueprintGameUtilities");
            const auto instance = game::GameInstance();
            if (!game::CharacterManager() || !library || !instance)
                return;
            if (Ask(instance, "IsInGarage", "ReturnValue").value_or(false))
            {
                Alert(L"Kill Yourself only works on a run");
                return;
            }
            ue::UObject* settings = game::Return<ue::UObject*>(library, "GetDrivingGameUserSettings").value_or(nullptr);
            const auto ironcar = settings ? game::Read<bool>(settings, "DrivingGameUserSettings", "IroncarMode") : std::nullopt;
            const auto death = settings ? game::Read<bool>(settings, "DrivingGameUserSettings", "bEnablePlayerDeath") : std::nullopt;
            if (!ironcar || !death)
            {
                *missing = true;
                return;
            }
            if (*ironcar)
                Alert(L"Kill Yourself is off in Ironcar, where dying deletes your save");
            else if (!*death)
                Alert(L"Your difficulty settings turn death off");
            else
                Run(missing, &game::CharacterManager, "DbgActEvt_Kill Player_Execute");
        }

        // The hotbar keeps one shortcut more than it shows, for the empty hand.
        std::optional<int> ShownSlots(const Missing& missing, ue::UObject* manager)
        {
            const auto container = game::Read<ue::UObject*>(manager, Manager, "HotbarShortcuts");
            const auto offset = reflect::Offset("HotbarContainer", "Shortcuts");
            if (!container || !offset)
            {
                *missing = true;
                return std::nullopt;
            }
            if (!*container)
                return std::nullopt;
            return ue::Read<ue::TArray<ue::UObject*>>(*container, *offset).Num - 1;
        }

        void SetSlots(const Missing& missing, ue::UObject* manager, int32_t slots)
        {
            if (!game::Call(manager, "SetNumHotBarSlots", [slots](game::Params& params) { return params.Set("NumSlots", slots); }))
                *missing = true;
        }

        // The choices after Normal. Slots past 8 have no number key, but scrolling and the d-pad reach them.
        constexpr int SlotCounts[] = {0, 8, 10, 12};

        // What the slot count was set to, so it's only set again when the game changes it, like when you put on
        // another backpack.
        struct Slots
        {
            engine::Weak manager;
            int wanted = 0;
            int seen = 0;
        };

        void KeepSlots(const Missing& missing, Slots& slots, int wanted)
        {
            const auto manager = game::CharacterManager();
            const auto shown = manager ? ShownSlots(missing, manager) : std::nullopt;
            if (!shown || (slots.manager.Get() == manager && slots.wanted == wanted && slots.seen == *shown))
                return;
            if (*shown != wanted)
                SetSlots(missing, manager, wanted);
            slots = {engine::MakeWeak(manager), wanted, ShownSlots(missing, manager).value_or(wanted)};
        }

        // Back to the count your equipment gives.
        void DropSlots(const Missing& missing, Slots& slots)
        {
            const auto manager = slots.manager.Get();
            slots = {};
            if (!manager)
                return;
            std::optional<int32_t> desired;
            game::Call(manager, "Get Desired Hotbar Count", {},
                [&desired](game::Params& params) { desired = params.Get<int32_t>("HotBarSlots"); });
            if (desired)
                SetSlots(missing, manager, *desired);
        }

        using CurveKey = ue::FRichCurveKey;

        // A kick pushes an object by its mass times this curve, breakables included. The push that breaks a breakable
        // takes a tuning value for its size instead.
        constexpr const char* KickCurve = "CurveFloat /Game/Systems/Controller/C_PlayerKickMassMultiplier.C_PlayerKickMassMultiplier";
        constexpr const wchar_t* KickTunings[] = {L"WB.Tuning.Player.KickBreakableImpulseScale.Small",
            L"WB.Tuning.Player.KickBreakableImpulseScale.Medium", L"WB.Tuning.Player.KickBreakableImpulseScale.Large"};

        // The curve's keys and the tuning values as the game had them.
        struct Kick
        {
            engine::Weak curve;
            int32_t offset = 0;
            std::vector<CurveKey> keys;
            tuning::Scaled breaking;
        };

        void KeepKick(const Missing& missing, Kick& kick, float factor)
        {
            if (*missing)
                return;
            if (!kick.curve.Get())
            {
                const auto curve = engine::FindObject(KickCurve);
                const auto offset = reflect::NestedOffset("CurveFloat", {"FloatCurve", "Keys"});
                if (!curve || !offset)
                {
                    *missing = true;
                    return;
                }
                const auto keys = ue::Read<ue::TArray<CurveKey>>(curve, *offset);
                kick.curve = engine::MakeWeak(curve);
                kick.offset = *offset;
                kick.keys.assign(keys.Data, keys.Data + std::max(keys.Num, 0));
            }
            const auto keys = ue::Read<ue::TArray<CurveKey>>(kick.curve.Get(), kick.offset);
            if (keys.Num == static_cast<int32_t>(kick.keys.size()))
                for (size_t i = 0; i < kick.keys.size(); ++i)
                {
                    keys.Data[i].value = kick.keys[i].value * factor;
                    keys.Data[i].arriveTangent = kick.keys[i].arriveTangent * factor;
                    keys.Data[i].leaveTangent = kick.keys[i].leaveTangent * factor;
                }
            tuning::Keep(kick.breaking, KickTunings, factor);
        }

        void DropKick(Kick& kick)
        {
            if (const auto curve = kick.curve.Get())
            {
                const auto keys = ue::Read<ue::TArray<CurveKey>>(curve, kick.offset);
                if (keys.Num == static_cast<int32_t>(kick.keys.size()))
                    std::copy(kick.keys.begin(), kick.keys.end(), keys.Data);
            }
            tuning::Drop(kick.breaking);
            kick = {};
        }

        // What the tool rows scale. The tools keep most of their numbers as tuning floats of their own, which are
        // held on the tool in your hand. The rest are only read from the game's tuning, like the cutter's shot, which
        // is its own actor, and how much a harvest gives.
        constexpr const char* ToolDamageFields[] = {"MaxDamage", "ImpactDamage"};
        constexpr const wchar_t* ToolDamage[] = {L"WB.Tuning.Tools.Breaker.UnlockDamage", L"WB.Tuning.Tools.Breaker.T2.UnlockDamage",
            L"WB.Tuning.Tools.Cutter.ExplosionDamage", L"WB.Tuning.Tools.Unlocker.HitDamage"};
        // The pull grows with the reach, or the far end of the cone would barely move anything.
        constexpr const char* VacuumFields[] = {"SuckDistMax", "SuckPower"};
        constexpr const wchar_t* HarvestYield[] = {L"WB.Tuning.Tools.Harvester.DecisionProductMulti.Default",
            L"WB.Tuning.Tools.Harvester.DecisionProductMulti.Scrapper.T2", L"WB.Tuning.Tools.Harvester.DecisionProductMulti.Scrapper.Shiny",
            L"WB.Tuning.Tools.Harvester.DecisionProductMulti.Breaker.T2"};

        // A slider in percent that scales the held tool's own numbers and a set of the game's tuning values.
        Slider* ToolSlider(const char* id, const char* label, const char* help, float most, float step,
            std::span<const char* const> fields, std::span<const wchar_t* const> tags)
        {
            auto* row = catalog::Make<Slider>(id, label, help, 100.0f, most, step, 100.0f, "%");
            row->block = NeedsGame();
            auto scaled = std::make_shared<tuning::Scaled>();
            row->tick = [row, scaled, fields, tags] {
                const float factor = row->Value() / 100.0f;
                if (!tags.empty())
                    tuning::Keep(*scaled, tags, factor);
                const auto player = game::Player();
                const auto item = player && !fields.empty() ? game::HeldItem(player) : nullptr;
                if (!item)
                    return;
                const auto type = engine::Name(reinterpret_cast<const ue::UObject*>(ue::ClassOf(item)));
                for (const auto field : fields)
                    HoldTuning(row, item, type, field, factor, true);
            };
            row->restore = [scaled] { tuning::Drop(*scaled); };
            return row;
        }
    }

    Choice* QuickSlots()
    {
        const auto missing = NewMissing();
        auto* row = catalog::Make<Choice>("player.player.slots", "Quick Slots", "How many slots your hotbar has.",
            std::vector<std::string>{"Normal", "8", "10", "12"});
        row->block = NeedsGame(missing, &game::HasCharacterManager);
        auto held = std::make_shared<Slots>();
        row->tick = [row, missing, held] { KeepSlots(missing, *held, SlotCounts[row->Index()]); };
        row->restore = [missing, held] { DropSlots(missing, *held); };
        row->icon = ui::icons::Icon::Backpack;
        return row;
    }

    void AddPlayer()
    {
        using namespace catalog;
        using ui::icons::Icon;
        auto& page = AddPage("Player", "user");
        page.icon = ui::icons::Icon::Player;
        auto& healthTab = AddTab(page, "Health");
        auto& movementTab = AddTab(page, "Movement");
        auto& toolsTab = AddTab(page, "Tools");

        // The game's own invulnerability. A new pawn after a load needs it again.
        auto* god = Make<Toggle>("player.player.god", "Invincibility", "Nothing hurts you.");
        const auto godMissing = NewMissing();
        auto godOn = std::make_shared<God>();
        god->block = NeedsGame(godMissing, &game::HasCharacterManager);
        god->tick = [godMissing, godOn] {
            const auto player = game::Player();
            if (!player)
                return;
            if (godOn->player.Get() == player)
            {
                const auto manager = game::CharacterManager();
                const auto flag = manager ? game::Read<bool>(manager, Manager, "IsInvunerable") : std::nullopt;
                if (flag && *flag)
                    godOn->seen = true;
                // The same pawn can lose it, like after a scene. Only a flag that has read on before says so.
                if (!flag || *flag || !godOn->seen)
                    return;
            }
            if (!game::CharacterManager())
                return;
            Run(godMissing, &game::CharacterManager, "DbgActEvt_MakePlayerInvulnerable_Execute");
            *godOn = {engine::MakeWeak(player), true};
        };
        god->restore = [godMissing, godOn] {
            if (godOn->on)
                Run(godMissing, &game::CharacterManager, "DbgActEvt_Undo Invulnerable_Execute");
            *godOn = {};
        };

        auto* heal = ActionButton("player.player.heal", "Heal to Full", "Brings your health back to full.", &game::CharacterManager,
            &game::HasCharacterManager, "DbgActEvt_Full Heal Player_Execute");

        auto* fall = FlagToggle("player.player.fall", "No Fall Damage", "Landing from any height doesn't hurt.", &game::Player,
            &game::HasPlayer, Character, "SuppressNextFall");

        auto* storm = Make<Toggle>("player.player.storm", "No Storm Damage", "The storm doesn't hurt you on foot.");
        const auto stormMissing = NewMissing();
        storm->block = NeedsGame(stormMissing);
        storm->tick = [storm, stormMissing] {
            const auto player = game::Player();
            if (!player)
                return;
            if (const auto offset = reflect::Offset(Character, "ZoneStorm_DamageRate"))
                track::Write<float>(storm, player, *offset, 0.0f);
            else
                *stormMissing = true;
        };

        auto* speed = Make<Slider>("player.player.speed", "Movement Speed",
            "How fast you move.", 50.0f, 300.0f, 10.0f, 100.0f, "%");
        const auto speedMissing = NewMissing();
        speed->block = NeedsGame(speedMissing);
        speed->tick = [speed, speedMissing] {
            const auto player = game::Player();
            if (!player)
                return;
            const float factor = speed->Value() / 100.0f;
            for (const char* field : {"WalkingSpeed", "RunningSpeed", "SprintingSpeed", "CrouchingSpeed"})
                if (const auto offset = reflect::Offset(Character, field))
                    track::Write<float>(speed, player, *offset, track::Original<float>(speed, player, *offset) * factor);
                else
                    *speedMissing = true;
        };

        const auto jumpMissing = NewMissing();
        auto* jump = Make<Slider>("player.player.jump", "Jump Height",
            "How high you jump.", 50.0f,
            500.0f, 25.0f, 100.0f, "%");
        jump->block = NeedsGame(jumpMissing);
        // The height grows with the square of the take-off speed.
        jump->tick = [jump, jumpMissing] {
            ScaleMovement(jump, jumpMissing, "JumpZVelocity", std::sqrt(jump->Value() / 100.0f));
        };

        auto* fly = Make<Toggle>("player.player.fly", "Noclip",
            "Fly through walls and the ground.");
        const auto flyMissing = NewMissing();
        auto flyMine = std::make_shared<engine::Weak>();
        fly->block = NeedsGame(flyMissing, &game::HasController);
        fly->tick = [flyMissing, flyMine] {
            KeepFlying(flyMissing, true);
            KeepGhost(flyMissing, *flyMine, true);
        };
        fly->restore = [flyMissing, flyMine] {
            KeepFlying(flyMissing, false);
            KeepGhost(flyMissing, *flyMine, false);
        };

        // The game heals you itself while nothing hurts you, but stops at a tenth of your health. Its limit goes to
        // full, so when it heals and how fast stay the game's own.
        const auto regenMissing = NewMissing();
        auto* regen = Make<Toggle>("player.player.regen", "Health Regen", "Heals to full when nothing hurts you.");
        regen->block = NeedsGame(regenMissing, &game::HasResourceDirector);
        regen->tick = [regen, regenMissing] {
            if (const auto director = game::ResourceDirector())
                for (const char* field : {"TUNE_HealthRegenLimit", "TUNE_IntroMapRegenLimit"})
                    if (!HoldTuning(regen, director, Director, field, 1.0f))
                        *regenMissing = true;
        };

        auto* kill = PostButton("player.player.kill", "Kill Yourself", "You die where you stand.", &game::HasCharacterManager,
            &KillYourself);
        kill->danger = true;
        kill->confirm = "You die where you stand, and the game takes from you what it does on any death. That stays in "
                        "your save.";

        // The manager keeps the default and the pawn's damage helper keeps its own, so both are held.
        const auto radsMissing = NewMissing();
        auto* rads = Make<Toggle>("player.player.rads", "No Radiation Damage", "Radiation doesn't hurt you.");
        rads->block = NeedsGame(radsMissing, &game::HasCharacterManager);
        rads->tick = [rads, radsMissing] {
            const auto player = game::Player();
            const auto manager = game::CharacterManager();
            if (!player || !manager)
                return;
            if (!HoldTuning(rads, manager, Manager, "DefaultPlayerRadiationDamageScale", 0.0f))
                *radsMissing = true;
            const auto helper = game::Read<ue::UObject*>(player, Character, "AC_PlayerHealthReceiverHelper");
            if (!helper)
                *radsMissing = true;
            else if (*helper)
                if (!HoldTuning(rads, *helper, "AC_PlayerHealthReceiverHelper_C", "PlayerRadiationDamageScale", 0.0f))
                    *radsMissing = true;
        };

        const auto toolsMissing = NewMissing();
        auto* tools = Make<Toggle>("player.player.tools", "Unbreakable Tools", "Your tools never wear out.");
        tools->block = NeedsGame(toolsMissing);
        tools->tick = [toolsMissing] { KeepToolFull(toolsMissing); };

        // The scan's hold is a timer, and a timer of 0 is cleared instead of firing.
        const auto scanMissing = NewMissing();
        auto* scan = Make<Toggle>("player.player.scan", "Instant Scanning", "Scans finish the moment you start.");
        scan->block = NeedsGame(scanMissing, &game::HasController);
        scan->tick = [scan, scanMissing] {
            const auto controller = game::Controller();
            if (controller && engine::ClassIs(controller, Controls))
                if (!HoldTuning(scan, controller, Controls, "ScanHoldDuration", 0.05f))
                    *scanMissing = true;
        };

        const auto kickMissing = NewMissing();
        auto* kick = Make<Slider>("player.player.kick", "Kick Strength", "How hard you kick.", 50.0f,
            1000.0f, 50.0f, 100.0f, "%");
        kick->block = NeedsGame(kickMissing, &game::HasCharacterManager);
        auto kicked = std::make_shared<Kick>();
        kick->tick = [kick, kickMissing, kicked] { KeepKick(kickMissing, *kicked, kick->Value() / 100.0f); };
        kick->restore = [kicked] { DropKick(*kicked); };

        auto* power = ToolSlider("player.player.toolpower", "Tool Power", "How hard your tools hit.",
            500.0f, 25.0f, ToolDamageFields, ToolDamage);
        auto* reach = ToolSlider("player.player.vacuum", "Vacuum Reach", "How far vacuums pull.", 400.0f,
            25.0f, VacuumFields, {});
        auto* harvest = ToolSlider("player.player.harvest", "Harvest Yield", "Resources per harvest.",
            500.0f, 50.0f, {}, HarvestYield);

        god->icon = Icon::God;
        fall->icon = Icon::Fall;
        storm->icon = Icon::Storm;
        heal->icon = Icon::Heal;
        speed->icon = Icon::Speed;
        jump->icon = Icon::Jump;
        fly->icon = Icon::Noclip;
        regen->icon = Icon::Timer;
        rads->icon = Icon::Armor;
        tools->icon = Icon::Repair;
        kill->icon = Icon::Deny;
        power->icon = Icon::Tools;
        reach->icon = Icon::Harvest;
        harvest->icon = Icon::Scrap;
        scan->icon = Icon::Lens;
        kick->icon = Icon::Boost;
        Add(healthTab, "Health", {god, fall, storm, rads, regen, heal, kill}).Look("heart", "rose");
        Add(movementTab, "Movement", {speed, jump, kick, fly}).Look("footsteps", "emerald");
        Add(toolsTab, "Tools", {tools, power, reach, harvest, scan}).Look("wrench", "amber");

        auto& camera = AddTab(page, "Camera");

        // Unsaved, so a restart never starts the game in it.
        auto* freeCam = Make<Toggle>("player.camera.free", "Free Camera",
            "Flies the camera while you stay put.");
        freeCam->saved = false;
        const auto freeMissing = NewMissing();
        freeCam->block = NeedsGame(freeMissing, &game::HasController);
        const auto moveMissing = NewMissing();
        freeCam->tick = [freeMissing, moveMissing] {
            if (!freecam::Start())
                *freeMissing = true;
            else if (freecam::TakeTeleport())
                MoveToCamera(moveMissing);
        };
        freeCam->restore = [] { freecam::Stop(); };

        // Hidden again for every new HUD, which comes with each load.
        auto* hud = Make<Toggle>("player.camera.hud", "Hide HUD", "Hides the game's HUD for screenshots.");
        const auto hudMissing = NewMissing();
        auto hudOn = std::make_shared<engine::Weak>();
        // Only the main HUD widget, which holds health, tasks and the hotbar. The HUD's other list also holds the
        // player menu and captions, which must keep working.
        const auto setHidden = [hudMissing](ue::UObject* target, bool hidden) {
            if (!game::Call(target, "Set HUD Hidden", [hidden](game::Params& params) { return params.Set<bool>("Index", hidden); }))
                *hudMissing = true;
        };
        hud->block = NeedsGame(hudMissing, &game::HasHud);
        hud->tick = [hudOn, setHidden] {
            const auto target = game::Hud();
            if (!target || hudOn->Get() == target)
                return;
            setHidden(target, true);
            *hudOn = engine::MakeWeak(target);
        };
        hud->restore = [hudOn, setHidden] {
            if (const auto target = hudOn->Get())
                setHidden(target, false);
            *hudOn = {};
        };

        auto* controls = Make<Toggle>("player.camera.controls", "Show Camera Controls",
            "Shows the free camera's keys.", true);
        auto* marker = Make<Toggle>("player.camera.marker", "Mark Current Position",
            "Marks you while the free camera is on.", true);
        world::AddSource([marker] { return marker->On() && freecam::Active(); },
            [](std::vector<world::Marker>& markers) {
                const auto player = game::Player();
                if (!player)
                    return;
                if (const auto at = travel::LocationOf(player))
                    markers.push_back({*at, "You"});
            });

        auto* third = Make<Toggle>("player.camera.third", "Third Person", "Puts the camera behind you.");
        const auto thirdMissing = NewMissing();
        third->block = NeedsGame(thirdMissing);
        third->tick = [third, thirdMissing] { thirdperson::Keep(third, thirdMissing, true); };
        third->restore = [third, thirdMissing] { thirdperson::Keep(third, thirdMissing, false); };

        freeCam->icon = Icon::FreeCamera;
        hud->icon = Icon::HideHud;
        third->icon = Icon::Player;
        controls->icon = Icon::Interact;
        marker->icon = Icon::You;
        freeCam->options = {controls, marker};
        Add(camera, "Camera", {freeCam, hud, third}).Look("camera", "cyan");
    }
}
