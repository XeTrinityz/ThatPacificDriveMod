#include "pages/pages.h"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

#include "core/cvar.h"
#include "core/engine.h"
#include "core/reflect.h"
#include "game/finder.h"
#include "game/inventory.h"
#include "game/travel.h"
#include "pages/common.h"
#include "pages/crafting.h"
#include "pages/picker.h"
#include "pages/stash.h"
#include "tpdm.h"
#include "xt/core/log.h"
#include "xt/features/catalog.h"

namespace tpdm::pages
{
    namespace
    {
        // The garage stations' and the Zone's converters' numbers. Each is read when it's used, so holding them counts
        // at once. The repair station reads its total once a visit starts.
        constexpr const wchar_t* RepairTags[] = {L"WB.Tuning.GarageStations.CarRepairer.HealPerLoop",
            L"WB.Tuning.GarageStations.CarRepairer.HealMax"};
        constexpr const wchar_t* ChargerTags[] = {L"WB.Tuning.GarageStations.BatteryCharger.BaseChargeAmount",
            L"WB.Tuning.GarageStations.BatteryCharger.BaseRechargeRate", L"WB.Tuning.GarageStations.BatteryCharger.T2ChargeAmount",
            L"WB.Tuning.GarageStations.BatteryCharger.T2RechargeRate"};
        constexpr const wchar_t* ShredderTimes[] = {L"WB.Tuning.GarageStations.PartShredder.TimeBeforeDispensing",
            L"WB.Tuning.GarageStations.PartShredder.TimeBetweenDispensedItems",
            L"WB.Tuning.GarageStations.PartShredder.TimeBetweenDispensedBulkItems"};
        constexpr const wchar_t* PaintRefund[] = {L"WB.Tuning.GarageStations.PartShredder.PaintRefundChance"};
        constexpr const wchar_t* ConverterInputs[] = {L"WB.Tuning.Resources.Converters.InputsPerConversion.Magnetizer",
            L"WB.Tuning.Resources.Converters.InputsPerConversion.Small.Default",
            L"WB.Tuning.Resources.Converters.InputsPerConversion.Small.Biolum",
            L"WB.Tuning.Resources.Converters.InputsPerConversion.Small.Coal",
            L"WB.Tuning.Resources.Converters.InputsPerConversion.Small.Fabric",
            L"WB.Tuning.Resources.Converters.InputsPerConversion.Small.Glass",
            L"WB.Tuning.Resources.Converters.InputsPerConversion.Small.LeadAlchemy",
            L"WB.Tuning.Resources.Converters.InputsPerConversion.Small.Magnet",
            L"WB.Tuning.Resources.Converters.InputsPerConversion.Small.Plasma",
            L"WB.Tuning.Resources.Converters.InputsPerConversion.Small.Plastic",
            L"WB.Tuning.Resources.Converters.InputsPerConversion.Small.Rubber",
            L"WB.Tuning.Resources.Converters.InputsPerConversion.Small.Tape",
            L"WB.Tuning.Resources.Converters.InputsPerConversion.Small.Thermo"};

        constexpr const char* Converter = "BP_Spawn_Resource_ConverterBase_C";
        // More uses than a converter ever gives, held on each one. The game counts down from its total, read once when
        // the converter spawns, and the meter clamps at full.
        constexpr int32_t EndlessCharge = 999;

        constexpr const char* Inventory = "BP_InventoryManager_C";
        constexpr const wchar_t* FreeCrafting = L"od.Debug.FreeCrafting";

        constexpr const char* Spawner = "BP_GarageInstallation_Spawner_C";

        struct Switched
        {
            bool on = false;
            int32_t original = 0;
        };

        bool NodeCall(ue::UObject* state, const char* function, const char* param, ue::UObject* node, const char* out, bool& value)
        {
            return game::Call(
                state, function, [param, node](game::Params& params) { return params.Set(param, node); },
                [out, &value](game::Params& params) { value = params.Get<bool>(out).value_or(false); });
        }

        // The upgrade classes a garage spot can build, from its own soft references. Only classes already loaded
        // are returned, and every upgrade in the research tree is.
        std::vector<ue::UObject*> SpotUpgrades(ue::UObject* spawner)
        {
            std::vector<ue::FSoftObjectPtr> soft;
            if (const auto first = game::Read<ue::FSoftObjectPtr>(spawner, Spawner, "InstallUpgradeOnSpawn"))
                soft.push_back(*first);
            if (const auto list = game::Read<ue::TArray<ue::FSoftObjectPtr>>(spawner, Spawner, "DebugInstallUpgrades"); list && list->Data)
                soft.insert(soft.end(), list->Data, list->Data + list->Num);

            std::vector<ue::UObject*> classes;
            for (const auto& entry : soft)
            {
                const auto path = engine::Name(entry.asset);
                const auto dot = path.rfind('.');
                if (dot == std::string::npos)
                    continue;
                const auto type = engine::FindClass(std::string_view(path).substr(dot + 1));
                if (type && std::find(classes.begin(), classes.end(), type) == classes.end())
                    classes.push_back(type);
            }
            return classes;
        }

        // The research tree has numbered copies of some stations, like the Parts Locker's _2nd to _4th, and tiers like
        // the storage expansion's Tier2. Each is its own upgrade class, while every spot only names the first, so
        // building by spot never reaches them. The game counts one as built when a station item carries its class as
        // a status effect, which is how an upgrade lands on a station, so each goes onto a station of its kind that's
        // already built and doesn't carry that upgrade yet. Nothing is rebuilt, so what's stored in them stays.
        // Returns how many went on.
        int FillNumberedUpgrades(ue::UObject* state, const std::vector<ue::UObject*>& nodes)
        {
            const auto inventory = game::InventoryManager();
            const auto effects = game::StatusEffectManager();
            const auto upgradeNode = engine::FindClass("GenericGraphUpgradeNode");
            ue::UObject* stations = nullptr;
            if (inventory)
                game::Call(inventory, "GetGarageStations", {},
                    [&stations](game::Params& params) { stations = params.Get<ue::UObject*>("Stations_Container").value_or(nullptr); });
            if (!stations || !effects || !upgradeNode)
                return 0;
            std::vector<ue::UObject*> items;
            game::Call(stations, "GetAllItems", {}, [&items](game::Params& params) { items = params.Array<ue::UObject*>("Items"); });
            // Each station item with the names of the upgrades on it.
            std::vector<std::pair<ue::UObject*, std::vector<std::string>>> carried;
            for (const auto item : items)
            {
                std::vector<ue::UObject*> on;
                game::Call(effects, "GetStatusEffects", [item](game::Params& params) { return params.Set<ue::UObject*>("Instance", item); },
                    [&on](game::Params& params) { on = params.Array<ue::UObject*>("ReturnValue"); });
                std::vector<std::string> names;
                for (const auto effect : on)
                    if (effect)
                        names.push_back(engine::Name(reinterpret_cast<const ue::UObject*>(ue::ClassOf(effect))));
                carried.emplace_back(item, std::move(names));
            }

            constexpr std::string_view Copies[] = {"_2nd", "_3rd", "_4th"};
            int added = 0;
            for (const auto node : nodes)
            {
                bool unlocked = false;
                bool installed = true;
                if (!node || !engine::IsA(node, upgradeNode) || !NodeCall(state, "IsNodeUnlocked", "Node", node, "ReturnValue", unlocked) ||
                    !unlocked || !NodeCall(state, "IsUpgradeActuallyInstalled", "UpgradeNode", node, "Installed", installed) || installed)
                    continue;
                const auto upgrade = game::Read<ue::UObject*>(node, "GenericGraphUpgradeNode", "UpgradeClass").value_or(nullptr);
                if (!upgrade)
                    continue;
                // Like UP_Garage_InventoryParts_Install_3rd_C: its family is UP_Garage_InventoryParts_Install, and the
                // stations of its kind are the ones carrying anything named UP_Garage_InventoryParts_.
                const std::string full = engine::Name(upgrade);
                std::string family = full.ends_with("_C") ? full.substr(0, full.size() - 2) : full;
                for (const auto suffix : Copies)
                    if (family.ends_with(suffix))
                        family.resize(family.size() - suffix.size());
                const auto cut = std::min(family.find("_Install"), family.find("_Tier"));
                if (cut == std::string::npos)
                    continue;
                const auto kind = family.substr(0, cut + 1);
                // A station is taken when it carries a numbered copy of the family, and the first to carry the family's
                // own upgrade keeps that one.
                bool firstSeen = false;
                std::pair<ue::UObject*, std::vector<std::string>>* host = nullptr;
                for (auto& entry : carried)
                {
                    const auto& names = entry.second;
                    if (std::ranges::none_of(names, [&kind](const std::string& on) { return on.starts_with(kind); }))
                        continue;
                    const bool own = std::ranges::find(names, family + "_C") != names.end();
                    const bool copied = std::ranges::any_of(names, [&family](const std::string& on) {
                        return on.starts_with(family) && on != family + "_C";
                    });
                    if (copied || (own && !firstSeen))
                    {
                        firstSeen |= own;
                        continue;
                    }
                    host = &entry;
                    break;
                }
                if (!host)
                    continue;
                if (!game::Call(effects, "AddItemStatusEffect", [item = host->first, upgrade](game::Params& params) {
                        return params.Set<ue::UObject*>("Instance", item) && params.Set<ue::UObject*>("StatusEffectClass", upgrade);
                    }))
                    continue;
                host->second.push_back(full);
                game::Call(state, "MarkAsPurchased", [node](game::Params& params) { return params.Set("Node", node); });
                log::Info("research: {} on a station of its kind", full);
                ++added;
            }
            return added;
        }

        // Game thread. Researches every node in the game's research trees. In the garage it then builds every
        // researched upgrade at its spot, the same as placing the crafted upgrade there, so nothing waits to be
        // crafted and carried over.
        void ResearchAll(const Missing& missing)
        {
            const auto manager = game::InventoryManager();
            if (!manager)
                return;
            ue::UObject* state = nullptr;
            const auto nodesOffset = reflect::Offset("GenericGraph", "Nodes");
            if (!nodesOffset || !game::Call(manager, "GetUnlockState", {}, [&state](game::Params& params) {
                    state = params.Get<ue::UObject*>("ReturnValue").value_or(nullptr);
                }))
            {
                *missing = true;
                return;
            }
            if (!state)
                return;

            std::vector<ue::UObject*> nodes;
            std::vector<ue::UObject*> graphs;
            game::Call(state, "GetUnlockGraphs", {}, [&graphs](game::Params& params) { graphs = params.Array<ue::UObject*>("ReturnValue"); });
            for (const auto graph : graphs)
                if (const auto list = graph ? ue::Read<ue::TArray<ue::UObject*>>(graph, *nodesOffset) : ue::TArray<ue::UObject*>{}; list.Data)
                    nodes.insert(nodes.end(), list.Data, list.Data + list.Num);

            // A node might only take once the one before it is in, so it goes round until a pass adds nothing.
            int researched = 0;
            for (int pass = 0; pass < 16; ++pass)
            {
                int added = 0;
                for (const auto node : nodes)
                {
                    bool unlocked = false;
                    if (!node || !NodeCall(state, "IsNodeUnlocked", "Node", node, "ReturnValue", unlocked))
                        continue;
                    if (unlocked)
                        continue;
                    game::Call(
                        state, "UnlockNode", [node](game::Params& params) { return params.Set("Node", node) && params.Set("bSuppressEvents", false); },
                        [&added](game::Params& params) { added += params.Get<bool>("ReturnValue").value_or(false); });
                }
                researched += added;
                if (!added)
                    break;
            }

            // The garage spots only exist in the garage.
            int built = 0;
            bool canCheck = true;
            std::vector<ue::UObject*> spawners;
            const auto statics = game::Defaults("GameplayStatics");
            const auto spawnerClass = engine::FindClass(Spawner);
            if (statics && spawnerClass)
                game::Call(
                    statics, "GetAllActorsOfClass",
                    [spawnerClass](game::Params& params) {
                        return params.Set<ue::UObject*>("WorldContextObject", game::Player()) && params.Set<ue::UObject*>("ActorClass", spawnerClass);
                    },
                    [&spawners](game::Params& params) { spawners = params.Array<ue::UObject*>("OutActors"); });

            for (size_t i = 0; i < spawners.size() && canCheck; ++i)
                for (const auto upgrade : SpotUpgrades(spawners[i]))
                {
                    ue::UObject* node = game::Return<ue::UObject*>(state, "FindUpgradeNode",
                        [upgrade](game::Params& params) { return params.Set("ItemUpgrade", upgrade); }).value_or(nullptr);
                    bool unlocked = false;
                    bool installed = false;
                    if (!node || !NodeCall(state, "IsNodeUnlocked", "Node", node, "ReturnValue", unlocked) || !unlocked)
                        continue;
                    if (!NodeCall(state, "IsUpgradeActuallyInstalled", "UpgradeNode", node, "Installed", installed))
                    {
                        canCheck = false;
                        break;
                    }
                    if (installed)
                        continue;
                    game::Call(spawners[i], "InstallSpecificUpgrade",
                        [upgrade](game::Params& params) { return params.Set("Upgrade", upgrade) && params.Set("Suppress_Build_VFX", true); });
                    game::Call(state, "MarkAsPurchased", [node](game::Params& params) { return params.Set("Node", node); });
                    ++built;
                }

            if (canCheck && !spawners.empty())
                built += FillNumberedUpgrades(state, nodes);
            log::Info("research has {} nodes, researched {}, built {} upgrades at {} garage spots", nodes.size(), researched, built,
                spawners.size());
            if (!canCheck)
                log::Warn("research: the game can't say which garage upgrades are in, so the rest weren't built");
        }

        // The game's basic tools kit without its fuel can. The car already has the one can it needs, and a second
        // can't be scrapped or sold. These load with the inventory manager, whose own kits use them.
        constexpr const char* BasicTools[] = {
            "Unlocker/IA_Tool_Target_Unlocker_Basic.IA_Tool_Target_Unlocker_Basic",
            "Scrapper/IA_Tool_Target_ItemHarvest_Scrapper.IA_Tool_Target_ItemHarvest_Scrapper",
            "Healer/IA_Tool_Target_Healer_Basic.IA_Tool_Target_Healer_Basic",
            "Flashlight/Potato/IA_Tool_Toggle_Flashlight.IA_Tool_Toggle_Flashlight",
            "FixStatusEffect/FixSeal/IA_Tool_Target_FixSeal.IA_Tool_Target_FixSeal",
            "FixStatusEffect/FixSeal/IA_Tool_Target_FixSeal.IA_Tool_Target_FixSeal",
        };

        // Crafting materials the game's own resource pile leaves out.
        constexpr const char* ExtraResources[] = {
            "Basic/RawSilicon/IA_Resource_Raw_Silicon.IA_Resource_Raw_Silicon",
            "Basic/RawTitanium/IA_Resource_Raw_Titanium.IA_Resource_Raw_Titanium",
            "Refined/BioBulb/IA_Resource_Refined_Biobulb.IA_Resource_Refined_Biobulb",
            "Refined/Circuitboard/IA_Resource_Refined_Chip_Circuitboard.IA_Resource_Refined_Chip_Circuitboard",
            "Refined/Sheets/IA_Resource_Refined_Sheet_Alloy.IA_Resource_Refined_Sheet_Alloy",
            "Refined/Sheets/IA_Resource_Refined_Sheet_Titanium.IA_Resource_Refined_Sheet_Titanium",
            "Refined/SolarCell/IA_Resource_Refined_SolarCell.IA_Resource_Refined_SolarCell",
        };
        constexpr int32_t ExtraResourceCount = 20;

        void GiveBasicTools(const Missing& missing)
        {
            if (!game::InventoryManager())
                return;
            const auto utils = game::Defaults("BFL_InventorySlotUtils_C");
            if (!utils)
            {
                log::Warn("basic tools: BFL_InventorySlotUtils_C isn't loaded");
                return;
            }
            if (!engine::FindFunction(utils, "Player Give Item"))
            {
                *missing = true;
                return;
            }
            int given = 0;
            for (const auto path : BasicTools)
            {
                const auto archetype = engine::FindObject(std::string("ItemArchetype /Game/Gameplay/Inventory/Items/Tools/") + path);
                if (!archetype)
                {
                    log::Info("basic tools skipped {}, it isn't loaded", path);
                    continue;
                }
                const auto item = inventory::NewItem(archetype);
                if (!item)
                {
                    *missing = true;
                    return;
                }
                given += inventory::GiveToPlayer(item);
            }
            log::Info("gave {} of {} basic tools", given, std::size(BasicTools));
        }

        // Game thread. Unlocks every piece of player equipment the way the equipment station does. The game applies
        // the highest tier of each kind, so the biggest backpack and the best of each resistance win.
        void UnlockEquipment(const Missing& missing)
        {
            const auto manager = game::CharacterManager();
            if (!manager)
                return;
            int unlocked = 0;
            for (int32_t i = 0, count = engine::ObjectCount(); i < count; ++i)
            {
                const auto object = engine::ObjectAt(i);
                if (!object || !engine::Name(object).starts_with("IA_PlayerEquipment_") ||
                    !engine::ClassIs(object, "ItemArchetype"))
                    continue;
                if (!game::Call(manager, "Add Player Upgrade",
                        [object](game::Params& params) { return params.Set<ue::UObject*>("Unlocked Upgrade", object); }))
                {
                    *missing = true;
                    return;
                }
                ++unlocked;
            }
            log::Info("unlocked {} pieces of equipment", unlocked);
        }

        using inventory::BuiltLockers;
        using inventory::ExpandedLocker;
        using inventory::FirstLocker;
        using inventory::Locker;

        // How far from the first Locker a locker still counts as the one next to it.
        constexpr float NextToRange = 500.0f;

        ue::FVector Location(ue::UObject* actor)
        {
            return travel::LocationOf(actor).value_or(ue::FVector{});
        }

        // Game thread. The Expanded Locker built next to the first Locker, or the first Locker when there's none. Only
        // one, since a Pneumatic Locker there holds nearly anything. Lockers further off are left alone.
        ue::UObject* PileLocker()
        {
            const auto first = BuiltLockers(FirstLocker);
            if (first.empty())
                return nullptr;
            const auto origin = Location(first.front().actor);
            const Locker* nearest = nullptr;
            float best = NextToRange;
            for (const auto& locker : BuiltLockers(ExpandedLocker))
            {
                const auto at = Location(locker.actor);
                const float distance = std::hypot(at.X - origin.X, at.Y - origin.Y, at.Z - origin.Z);
                log::Info("expanded locker {:.0f} from the first Locker", distance);
                if (distance < best)
                {
                    best = distance;
                    nearest = &locker;
                }
            }
            return nearest ? nearest->container : first.front().container;
        }

        // Game thread. The game's resource pile, from the lists it keeps for it, into one garage locker. Crafting in the
        // garage takes from every locker, so nothing has to be moved. The game's version also adds a story item that can't be got rid of,
        // and anchor energy, which the Inventory tab's currency rows give.
        void GiveResourcePile(const Missing& missing)
        {
            const auto manager = game::InventoryManager();
            if (!manager)
                return;
            const auto locker = PileLocker();
            if (!locker)
            {
                Alert(L"Add Resources to Locker needs you in the garage, with the first Locker built");
                return;
            }

            int added = 0;
            int left = 0;
            std::vector<std::pair<std::vector<ue::UObject*>, int32_t>> batches;
            const std::pair<const char*, const char*> piles[] = {
                {"DEBUG_ResourcePileItemTypesCore", "DEBUG_ResourcePileItemCountCore"},
                {"DEBUG_ResourcePileItemTypes", "DEBUG_ResourcePileItemCount"},
            };
            for (const auto& [list, count] : piles)
            {
                const auto types = game::Read<ue::TArray<ue::UObject*>>(manager, Inventory, list);
                const auto each = game::Read<int32_t>(manager, Inventory, count);
                if (!types || !each)
                {
                    *missing = true;
                    return;
                }
                batches.emplace_back(std::vector<ue::UObject*>(types->Data, types->Data + std::max(types->Num, 0)), *each);
            }
            // Only there once something like a recipe has loaded them, which is why one can be skipped.
            std::vector<ue::UObject*> extra;
            for (const auto path : ExtraResources)
                if (const auto archetype = engine::FindObject(std::string("ItemArchetype /Game/Gameplay/Inventory/Items/Resources/") + path))
                    extra.push_back(archetype);
                else
                    log::Info("resource pile skipped {}, it isn't loaded", path);
            batches.emplace_back(std::move(extra), ExtraResourceCount);

            for (const auto& [archetypes, each] : batches)
                for (const auto archetype : archetypes)
                    // The game's list has flares in it too.
                    for (int32_t n = 0; archetype && engine::Name(archetype).starts_with("IA_Resource_") && n < each; ++n)
                    {
                        const auto item = inventory::NewItem(archetype);
                        // When one doesn't fit, the rest of that type won't either.
                        if (!item || !inventory::AddItem(locker, item))
                        {
                            left += each - n;
                            break;
                        }
                        ++added;
                    }
            log::Info("resource pile put {} item(s) in a garage locker, {} didn't fit", added, left);
            auto message = L"Put " + std::to_wstring(added) + L" items in your garage locker";
            if (left)
                message += L". " + std::to_wstring(left) + L" didn't fit";
            Tell(message);
        }

        Toggle* Crafting(const char* id, const char* label, const char* help, const char* field)
        {
            return FlagToggle(id, label, help, &game::InventoryManager, &game::HasInventoryManager, Inventory, field);
        }
    }

    void AddItems()
    {
        using namespace catalog;
        using ui::icons::Icon;
        auto& page = AddPage("Items", "package");
        page.icon = ui::icons::Icon::Items;
        stash::AddTab(page);

        // Everything a kit hands out stays in the save, so each one asks first.
        const auto kit = [](const char* id, const char* label, const char* help, const char* confirm, const char* function) {
            auto* row = ActionButton(id, label, help, &game::InventoryManager, &game::HasInventoryManager, function);
            row->confirm = confirm;
            return row;
        };
        const auto ownKit = [](const char* id, const char* label, const char* help, const char* confirm,
                                void (*give)(const Missing&)) {
            auto* row = PostButton(id, label, help, &game::HasInventoryManager, give);
            row->confirm = confirm;
            return row;
        };
        picker::AddTab(page,
            {
                WithIcon(ownKit("items.kits.tools", "Add Basic Tools", "Prybar, scrapper, flashlight and more.",
                             "Gives you the game's basic tools, without the fuel can. They stay in your save.", &GiveBasicTools),
                    Icon::Tools),
                WithIcon(kit("items.kits.harvest", "Add Harvesting Tools", "Gives you the harvesting tools.",
                             "Gives you the game's harvesting tools. They stay in your save.",
                             "DbgActEvt_GiveHarvesterTools_Execute"),
                    Icon::Harvest),
                WithIcon(ownKit("items.kits.pile", "Add Resources to Locker", "Every crafting resource, in a locker.",
                             "Puts every crafting resource in the Expanded Locker next to your first Locker, or the first "
                             "Locker without one. It stays in your save.",
                             &GiveResourcePile),
                    Icon::Storage),
                WithIcon(kit("items.kits.parts", "Add Spare Parts to Car", "Puts spare car parts in the car.",
                             "Puts spare car parts in the car. They stay in your save.", "DbgActEvt_GiveSparePartsToCar_Execute"),
                    Icon::Trunk),
                WithIcon(kit("items.kits.resources", "Add Basic Resources to Car", "Basic crafting resources, in the car.",
                             "Puts basic crafting resources in the car. They stay in your save.",
                             "DbgActEvt_GiveBasicResourcesToCar_Execute"),
                    Icon::Scrap),
            });

        auto& tab = AddTab(page, "Crafting");

        // The game's own debug switch, a cheat variable the console won't set in this build. At 2 the player
        // always counts as having enough of every input.
        auto* free = Make<Toggle>("items.crafting.free", "Free Crafting",
            "Crafting and research cost nothing.");
        const auto freeMissing = NewMissing();
        auto switched = std::make_shared<Switched>();
        free->block = NeedsGame(freeMissing);
        free->tick = [free, freeMissing, switched] {
            if (*freeMissing)
                return;
            if (!switched->on)
            {
                const auto value = cvar::Int(FreeCrafting);
                if (!value)
                {
                    *freeMissing = true;
                    return;
                }
                *switched = {true, value[0]};
                value[0] = value[1] = 2;
            }
            crafting::Keep(free);
        };
        free->restore = [switched] {
            if (const auto value = cvar::Int(FreeCrafting); value && switched->on)
                value[0] = value[1] = switched->original;
            crafting::Drop();
            *switched = {};
        };

        free->icon = Icon::Craft;
        Add(tab, "Rules",
            {
                free,
                WithIcon(Crafting("items.crafting.recipes", "All Recipes", "Every recipe shows at the stations.",
                             "AllRecipesUnlocked"),
                    Icon::Blueprint),
                WithIcon(Crafting("items.crafting.tier", "Ignore Station Tier",
                             "Crafts above your station's tier.", "IgnoreCraftTier"),
                    Icon::Bench),
                WithIcon(Crafting("items.crafting.upgrades", "Ignore Required Upgrades",
                             "Crafts without the upgrades it needs.", "IgnorePrereqUpgrades"),
                    Icon::Garage),
            }).Look("hammer", "amber");

        auto* repair = TuningSlider("items.stations.repair", "Repair Station Power", "Heals more each visit, and faster.",
            100.0f, 1000.0f, 50.0f, RepairTags);
        auto* charger = TuningSlider("items.stations.charger", "Battery Charger Power", "Holds and gives more charge.", 100.0f,
            1000.0f, 50.0f, ChargerTags);
        auto* shredder = TuningToggle("items.stations.shredder", "Fast Part Shredder", "Hands out what it breaks down at once.",
            ShredderTimes, 0.05f);
        auto* paint = TuningToggle("items.stations.paint", "Always Refund Paint", "Shredded painted parts give the paint.",
            PaintRefund, 1000.0f);
        auto* inputs = TuningSlider("items.stations.inputs", "Converter Cost", "How much a converter takes per item.", 10.0f,
            100.0f, 10.0f, ConverterInputs);
        auto* endless = Make<Toggle>("items.stations.endless", "Endless Converters", "Zone converters never run dry.");
        const auto endlessMissing = NewMissing();
        endless->block = NeedsGame(endlessMissing);
        endless->tick = [endless, endlessMissing] {
            static world::Finder finder{{Converter}};
            finder.Step();
            for (const auto& found : finder.Actors())
            {
                const auto actor = found.actor.Get();
                if (!actor)
                    continue;
                static const auto count = reflect::Offset(Converter, "ChargeRemainingCount");
                if (!count)
                {
                    *endlessMissing = true;
                    return;
                }
                if (ue::Read<int32_t>(actor, static_cast<size_t>(*count)) < EndlessCharge)
                    track::Write<int32_t>(endless, actor, *count, EndlessCharge);
            }
        };
        repair->icon = Icon::Repair;
        charger->icon = Icon::Charger;
        shredder->icon = Icon::Scrap;
        paint->icon = Icon::Brush;
        inputs->icon = Icon::Amount;
        endless->icon = Icon::Energy;
        Add(tab, "Garage Stations", {repair, charger, shredder, paint}).Look("toolbox", "cyan");
        Add(tab, "Zone Converters", {inputs, endless}).Look("refresh", "purple");

        // Everything a kit hands out stays in the save, so each one asks first.
        AddInventory(page);
    }

    std::vector<Feature*> UnlockRows()
    {
        using ui::icons::Icon;
        auto* research = PostButton("items.crafting.research", "Research Everything", "Researches every recipe and upgrade.",
            &game::HasInventoryManager, &ResearchAll);
        research->confirm = "Researches every recipe and upgrade. In the garage it also builds every garage upgrade in "
                            "place. This stays in your save.";

        // The anti-theft gloves and backpack are among them, and with those nothing can steal from you.
        auto* gear = PostButton("items.unlocks.equipment", "Unlock All Equipment", "Every suit, armor, glove and backpack.",
            &game::HasCharacterManager, &UnlockEquipment);
        gear->confirm = "Unlocks every suit, armor, glove, boot and backpack, and you wear the best of each. This stays "
                        "in your save.";

        research->icon = Icon::Blueprint;
        gear->icon = Icon::Backpack;
        return {research, gear};
    }
}
