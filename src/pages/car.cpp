#include "pages/pages.h"

#include <atomic>
#include <cstdint>
#include <format>
#include <iterator>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>
#include <windows.h>

#include "core/engine.h"
#include "game/inventory.h"
#include "game/travel.h"
#include "game/tuning.h"
#include "game/world.h"
#include "pages/carparts.h"
#include "pages/common.h"
#include "pages/handling.h"
#include "pages/looks.h"
#include "tpdm.h"
#include "xt/core/log.h"
#include "xt/features/catalog.h"
#include "xt/features/ticker.h"

namespace tpdm::pages
{
    namespace
    {
        constexpr const char* Manager = "BP_CarManager_C";

        // More than any part or tank can hold. The game caps each at its own maximum.
        constexpr float RepairAmount = 100000.0f;

        void RepairEverything(const Missing& missing)
        {
            const auto manager = game::CarManager();
            if (!manager)
                return;

            // The debug action only repairs a little per press, so this calls the repair it uses with a large
            // amount, once for each kind of slot.
            for (uint8_t slots = 0; slots < 3; ++slots)
                if (!game::Call(manager, "RepairAllCarEquipment", [slots](game::Params& params) {
                        return params.Set<float>("Amount", RepairAmount) && params.Set<bool>("DistributeDamage", false) &&
                               params.Set<uint8_t>("Slot_Types", slots);
                    }))
                {
                    *missing = true;
                    return;
                }

            std::vector<ue::UObject*> parts;
            game::Call(manager, "GetAllAttachedEquipment", {},
                [&parts](game::Params& params) { parts = params.Array<ue::UObject*>("Equipment_Instances"); });
            int cured = 0;
            for (const auto part : parts)
                cured += carparts::CureEffects(part);
            log::Info("repaired {} part(s), cured {} status effect(s)", parts.size(), cured);
        }

        void FillUp(const Missing& missing)
        {
            const auto manager = game::CarManager();
            if (!manager)
                return;
            const auto amount = [](game::Params& params) { return params.Set<float>("Amount", RepairAmount); };
            float fuel = 0;
            float charge = 0;
            if (!game::Call(manager, "RefuelAllFuelTanks", amount,
                    [&fuel](game::Params& params) { fuel = params.Get<float>("Amount Filled").value_or(0); }) ||
                !game::Call(manager, "ChargeAllBatteries", amount,
                    [&charge](game::Params& params) { charge = params.Get<float>("AmountCharged").value_or(0); }))
                *missing = true;
            log::Info("filled {} fuel and {} charge", fuel, charge);
        }

        // Game thread.
        bool InCar(ue::UObject* player)
        {
            return Ask(player, "IsCharacterAttached", "Attached").value_or(false);
        }

        // Game thread. You land on the ground by the driver's door, the car's left side.
        void GoToCar(const Missing& missing)
        {
            const auto player = game::Player();
            const auto car = game::Car();
            const auto at = car ? travel::LocationOf(car) : std::nullopt;
            if (!player || !at)
                return;
            if (InCar(player))
            {
                Alert(L"You're in the car already");
                return;
            }
            const auto facing = travel::RotationOf(car);
            const auto left = travel::Forward({0.0f, facing.Yaw - 90.0f, 0.0f});
            const ue::FVector spot{at->X + left.X * 250.0f, at->Y + left.Y * 250.0f, at->Z};
            const auto ground = travel::GroundUnder(player, spot, 300.0f, car);
            const auto moved = travel::StandOn(player, ground.value_or(spot));
            if (!moved)
                *missing = true;
            else if (!*moved)
                Alert(L"No room beside the car");
        }

        // Game thread. The car lands on the ground a few metres ahead of you, facing the way you do.
        void BringCarHere(const Missing& missing)
        {
            const auto player = game::Player();
            const auto car = game::Car();
            const auto at = player ? travel::LocationOf(player) : std::nullopt;
            if (!car || !at)
                return;
            if (InCar(player))
            {
                Alert(L"Get out of the car first");
                return;
            }
            const float yaw = travel::RotationOf(player).Yaw;
            const auto ahead = travel::Forward({0.0f, yaw, 0.0f});
            const ue::FVector spot{at->X + ahead.X * 600.0f, at->Y + ahead.Y * 600.0f, at->Z};
            const auto ground = travel::GroundUnder(car, spot, 300.0f, player).value_or(spot);
            if (!travel::MoveCar({ground.X, ground.Y, ground.Z + travel::CarDrop}, yaw))
                *missing = true;
        }

        // One of the car's upgrades. Each is an item in a slot of its own, like the racks BP_CarManager's
        // AddAllUpgradedHardpoints fits all at once.
        struct Upgrade
        {
            const char* key;
            const char* label;
            const char* help;
            const wchar_t* slot;
            const char* item;
            const char* icon;
            // The manager's own call for the trunk and bench tiers. Racks have none and are fitted here.
            const char* call = nullptr;
            int32_t tier = 0;
            // What the trunk and bench go back to, and its slot. The car's install of it takes the tiers out.
            const wchar_t* stock = nullptr;
            const char* stockItem = nullptr;
            // The tier slots the stock part replaces.
            std::span<const wchar_t* const> tiers = {};
        };

        constexpr const char* Rack = "ItemArchetype /Game/Gameplay/Inventory/Items/Car/Internal/StorageRacks/";
        constexpr const wchar_t* StockTrunk = L"Car.Equip.Internal.InventoryStorage";
        constexpr const char* StockTrunkItem =
            "ItemArchetype /Game/Gameplay/Inventory/Items/Car/Storage/Storage_Trunk_Basic_01/IA_Trunk_Storage_Basic.IA_Trunk_Storage_Basic";
        constexpr const wchar_t* TrunkTiers[] = {L"Car.Equip.Internal.InventoryStorageTierOne",
            L"Car.Equip.Internal.InventoryStorageTierTwo", L"Car.Equip.Internal.InventoryStorageTierThree"};
        constexpr const wchar_t* BenchTiers[] = {L"Car.Equip.Internal.Crafting_TierOne", L"Car.Equip.Internal.Crafting_TierTwo"};
        constexpr const char* RackIcon = "/Game/UI/Icons/00_Item_Icons/Car_Parts/MISC/";

        const Upgrade Upgrades[] = {
            {"roof_f", "Front Roof Rack", "A rack on the front of the roof.", L"Car.Equip.Attachments.RoofFront_Rack",
                "IA_CarUpgrade_Roof", "ROOF-RACK"},
            {"roof_r", "Rear Roof Rack", "A rack on the back of the roof.", L"Car.Equip.Attachments.RoofBack_Rack",
                "IA_CarUpgrade_Roof", "ROOF-RACK"},
            {"side_lf", "Front Left Side Rack", "The front rack by the left window.", L"Car.Equip.Attachments.LeftRearWindowFront_Rack",
                "IA_CarUpgrade_Side_Single", "WINDOW-RACK"},
            {"side_lr", "Rear Left Side Rack", "The back rack by the left window.", L"Car.Equip.Attachments.LeftRearWindowBack_Rack",
                "IA_CarUpgrade_Side_Single", "WINDOW-RACK"},
            {"side_rf", "Front Right Side Rack", "The front rack by the right window.", L"Car.Equip.Attachments.RightRearWindowFront_Rack",
                "IA_CarUpgrade_Side_Single", "WINDOW-RACK"},
            {"side_rr", "Rear Right Side Rack", "The back rack by the right window.", L"Car.Equip.Attachments.RightRearWindowBack_Rack",
                "IA_CarUpgrade_Side_Single", "WINDOW-RACK"},
            {"seat_l", "Left Seat Rack", "A rack on the left back seat.", L"Car.Equip.Attachments.BackSeatLeft_Rack",
                "IA_CarUpgrade_Backseat", "BACKSEAT-RACK"},
            {"seat_r", "Right Seat Rack", "A rack on the right back seat.", L"Car.Equip.Attachments.BackSeatRight_Rack",
                "IA_CarUpgrade_Backseat", "BACKSEAT-RACK"},
            {"trunk2", "A Trunk in the Trunk", "More room in the trunk.", L"Car.Equip.Internal.InventoryStorageTierTwo", nullptr,
                "/Game/UI/Icons/00_Item_Icons/Car_Parts/STORAGE/TRUNK-T2", "UpgradeCarStorageTrunk", 2, StockTrunk, StockTrunkItem,
                TrunkTiers},
            {"trunk3", "Augmented Trunk Storage", "The most room in the trunk.", L"Car.Equip.Internal.InventoryStorageTierThree",
                nullptr, "/Game/UI/Icons/00_Item_Icons/Car_Parts/STORAGE/TRUNK-T3", "UpgradeCarStorageTrunk", 3, StockTrunk,
                StockTrunkItem, TrunkTiers},
            {"bench", "Mobile Workbench", "A crafting bench in the trunk.", L"Car.Equip.Internal.Crafting_TierTwo", nullptr,
                "/Game/UI/Icons/00_Item_Icons/Car_Parts/MISC/BENCH-T1", "UpgradeCarCraftingBench", 2, L"Car.Equip.Internal.Crafting",
                "ItemArchetype /Game/Gameplay/Inventory/Items/Car/Crafting/Crafting_Trunk_Basic_01/IA_Trunk_Crafting_Basic.IA_Trunk_Crafting_Basic",
                BenchTiers},
        };
        constexpr size_t UpgradeCount = std::size(Upgrades);

        // Whether each upgrade is fitted, and whether a rack holds a part, read while the menu is open. Below 0 until
        // read.
        std::atomic<int> fitted[UpgradeCount];
        std::atomic<int> carrying[UpgradeCount];
        // How many stacks are in the trunk. The trunk's items live in its tier's own container, so a tier only changes
        // while it's empty.
        std::atomic<int> trunkItems = -1;

        bool IsRack(size_t index)
        {
            return !Upgrades[index].call;
        }

        // Game thread.
        std::optional<ue::FName> SlotOf(size_t index)
        {
            static std::optional<ue::FName> slots[UpgradeCount];
            if (!slots[index])
                slots[index] = game::MakeName(Upgrades[index].slot);
            return slots[index];
        }

        // Game thread. The slot a rack carries a part in, which is its own slot without _Rack.
        std::optional<ue::FName> CarriedOf(size_t index)
        {
            static std::optional<ue::FName> slots[UpgradeCount];
            if (!slots[index])
            {
                std::wstring_view slot = Upgrades[index].slot;
                slot.remove_suffix(std::wstring_view(L"_Rack").size());
                slots[index] = game::MakeName(slot);
            }
            return slots[index];
        }

        // Game thread.
        std::optional<bool> Holds(ue::UObject* manager, ue::FName slot)
        {
            return game::Return<bool>(manager, "GetItemInstanceEquippedInSlot",
                [slot](game::Params& params) { return params.Set("Slot", slot); }, "HasItem");
        }

        // Game thread. One of the car's named slots, or null.
        ue::UObject* MountOf(ue::UObject* container, ue::FName slot)
        {
            return container ? game::Return<ue::UObject*>(container, "GetSlot",
                                   [slot](game::Params& params) { return params.Set("Slot", slot); }).value_or(nullptr)
                             : nullptr;
        }

        // Why a trunk tier can't change right now, or empty.
        std::string TrunkBusy(size_t index)
        {
            if (Upgrades[index].stock != StockTrunk)
                return {};
            const int items = trunkItems;
            return items < 0 ? "Waiting for the trunk" : items > 0 ? "Empty the trunk first" : std::string{};
        }

        // Game thread, while the menu is open. Upgrades only change when fitted, so once a second is plenty.
        void WatchUpgrades()
        {
            static ULONGLONG next = 0;
            const ULONGLONG now = GetTickCount64();
            if (now < next)
                return;
            next = now + 1000;
            const auto manager = game::CarManager();
            for (size_t i = 0; i < UpgradeCount; ++i)
            {
                const auto slot = manager ? SlotOf(i) : std::nullopt;
                const auto has = slot ? Holds(manager, *slot) : std::nullopt;
                fitted[i] = has ? *has : -1;
                const auto carried = manager && IsRack(i) ? CarriedOf(i) : std::nullopt;
                const auto holds = carried ? Holds(manager, *carried) : std::nullopt;
                carrying[i] = holds ? *holds : -1;
            }
            const auto inventories = game::InventoryManager();
            const auto trunk = inventories && manager
                                   ? game::Return<ue::UObject*>(inventories, "GetCarInventories", {}, "Inventory_Trunk").value_or(nullptr)
                                   : nullptr;
            trunkItems = trunk ? static_cast<int>(inventory::Stacks(trunk).size()) : -1;
        }

        // Game thread. A rack goes in the way AddAllUpgradedHardpoints puts it there. The car then sets up the rack's own
        // slots, the way its handler for one upgrade and its handler for all the racks do.
        void FitUpgrade(const Missing& missing, size_t index)
        {
            const auto& upgrade = Upgrades[index];
            const auto manager = game::CarManager();
            const auto slot = SlotOf(index);
            if (!manager || !slot)
                return;
            if (upgrade.call)
            {
                const int32_t tier = upgrade.tier;
                if (!game::Call(manager, upgrade.call, [tier](game::Params& params) { return params.Set<int32_t>("Tier", tier); }))
                    *missing = true;
                return;
            }
            const auto kind = engine::FindObject(std::string(Rack) + upgrade.item + "." + upgrade.item);
            const auto container = inventory::Equipped();
            const auto mount = container ? game::Return<ue::UObject*>(container, "GetSlot",
                                               [&slot](game::Params& params) { return params.Set("Slot", *slot); }).value_or(nullptr)
                                         : nullptr;
            const auto item = kind && mount ? inventory::NewItem(kind) : nullptr;
            if (!item || !inventory::Swap(container, *slot, mount, item))
            {
                log::Warn("{} couldn't be fitted, rack {}, slot {}", upgrade.label, kind != nullptr, mount != nullptr);
                Alert(L"The car won't take that upgrade");
                return;
            }
            if (const auto car = game::Car())
            {
                game::Call(car, "DEBUG_OnUpgradeAdded", [&slot](game::Params& params) { return params.Set("InSlot", *slot); });
                game::Call(car, "HandleRefreshUpgradeSlots", [](game::Params& params) { return params.Set<bool>("HardpointOnly", true); });
            }
            log::Info("fitted the {}", upgrade.label);
        }

        // Game thread. A rack comes off with the part it carries, and the car sets the mount back up the way its refresh
        // does for an empty rack. The trunk and bench go back to their stock part, through the same install the game
        // runs for an upgrade. The tiers come out first, in case that install leaves them when it's the stock one.
        void RemoveUpgrade(const Missing& missing, size_t index)
        {
            const auto& upgrade = Upgrades[index];
            const auto manager = game::CarManager();
            const auto container = inventory::Equipped();
            const auto car = game::Car();
            const auto slot = SlotOf(index);
            if (!manager || !container || !car || !slot)
                return;
            const auto empty = [container](ue::FName name) {
                if (const auto mount = MountOf(container, name))
                    inventory::Swap(container, name, mount, nullptr);
            };
            if (IsRack(index))
            {
                if (const auto carried = CarriedOf(index))
                    empty(*carried);
                empty(*slot);
                if (!game::Call(car, "HandleRefreshUpgradeSlots", [](game::Params& params) { return params.Set<bool>("HardpointOnly", true); }))
                    *missing = true;
                log::Info("took the {} off", upgrade.label);
                return;
            }
            if (!TrunkBusy(index).empty())
                return;
            const auto stock = game::MakeName(upgrade.stock);
            const auto kind = engine::FindObject(upgrade.stockItem);
            const auto mount = stock ? MountOf(container, *stock) : nullptr;
            const auto item = kind && mount ? inventory::NewItem(kind) : nullptr;
            if (!item)
            {
                log::Warn("{} couldn't be taken off, stock part {}, slot {}", upgrade.label, kind != nullptr, mount != nullptr);
                Alert(L"The stock part couldn't be put back");
                return;
            }
            for (const auto tier : upgrade.tiers)
                if (const auto name = game::MakeName(tier))
                    empty(*name);
            if (!inventory::Swap(container, *stock, mount, item))
            {
                Alert(L"The stock part couldn't be put back");
                return;
            }
            if (!game::Call(car, "DEBUG_OnUpgradeAdded", [&stock](game::Params& params) { return params.Set("InSlot", *stock); }))
                *missing = true;
            log::Info("took the {} off, {} back in", upgrade.label, inventory::Name(kind));
        }

        // A lower tier of the trunk or bench, which the top one replaces, so fitting everything skips it.
        bool Lower(size_t index)
        {
            for (size_t other = 0; other < UpgradeCount; ++other)
                if (Upgrades[index].call && Upgrades[other].call == Upgrades[index].call && Upgrades[other].tier > Upgrades[index].tier)
                    return true;
            return false;
        }

        // Game thread. Each one not fitted yet, checked again here since the menu's read can be a second old. Going up a
        // trunk tier is the game's own path, so the trunk can hold things.
        void FitAll(const Missing& missing)
        {
            const auto manager = game::CarManager();
            if (!manager)
                return;
            int added = 0;
            for (size_t i = 0; i < UpgradeCount; ++i)
            {
                const auto slot = SlotOf(i);
                if (Lower(i) || !slot || Holds(manager, *slot).value_or(true))
                    continue;
                FitUpgrade(missing, i);
                ++added;
            }
            log::Info("fitted {} upgrade(s)", added);
        }

        // Game thread. Each one still fitted, checked again here since the menu's read can be a second old. A trunk tier
        // stays while the trunk holds anything.
        void RemoveAll(const Missing& missing)
        {
            const auto manager = game::CarManager();
            if (!manager)
                return;
            int removed = 0;
            bool trunkLeft = false;
            for (size_t i = 0; i < UpgradeCount; ++i)
            {
                const auto slot = SlotOf(i);
                if (!slot || !Holds(manager, *slot).value_or(false))
                    continue;
                if (!TrunkBusy(i).empty())
                {
                    trunkLeft = true;
                    continue;
                }
                RemoveUpgrade(missing, i);
                ++removed;
            }
            log::Info("took {} upgrade(s) off{}", removed, trunkLeft ? ", the trunk stays" : "");
            if (trunkLeft)
                Alert(L"The trunk upgrade stays until the trunk is empty");
        }

        Button* RemoveButton(size_t index, const Missing& missing)
        {
            const auto& upgrade = Upgrades[index];
            carrying[index] = -1;
            auto* row = JobButton(std::string("car.upgrades.") + upgrade.key + "_remove", "Remove",
                IsRack(index) ? "Takes it off, with the part it holds." : "Puts the stock one back.",
                [missing, index] { PostJob([missing, index] { RemoveUpgrade(missing, index); }); });
            row->block = [index]() -> std::string {
                if (fitted[index] <= 0)
                    return "Not fitted";
                return TrunkBusy(index);
            };
            row->ask = [index]() -> std::string {
                const auto& upgrade = Upgrades[index];
                if (!IsRack(index))
                    return std::format("Swaps the {} for the stock one. It's destroyed. This stays in your save.", upgrade.label);
                return std::format("Takes the {} off your car{}. This stays in your save.", upgrade.label,
                    carrying[index] > 0 ? ", with the part on it. Both are destroyed" : ". It's destroyed");
            };
            row->icon = ui::icons::Icon::Deny;
            return row;
        }

        Button* UpgradeButton(size_t index)
        {
            const auto& upgrade = Upgrades[index];
            fitted[index] = -1;
            const auto missing = NewMissing();
            auto* row = JobButton(std::string("car.upgrades.") + upgrade.key, upgrade.label, upgrade.help,
                [missing, index] { PostJob([missing, index] { FitUpgrade(missing, index); }); });
            // A lower trunk tier swaps out a higher one, which takes its container with it.
            row->block = Also(NeedsGame(missing, &game::HasCarManager), [index]() -> std::string {
                if (fitted[index] > 0)
                    return "Fitted";
                for (size_t other = 0; other < UpgradeCount; ++other)
                    if (Upgrades[other].call == Upgrades[index].call && Upgrades[other].tier > Upgrades[index].tier &&
                        fitted[other] > 0)
                        return TrunkBusy(index);
                return {};
            });
            row->confirm = std::format("Fits the {} to your car. This stays in your save.", upgrade.label);
            row->icon = ui::icons::Item(upgrade.call ? upgrade.icon : std::string(RackIcon) + upgrade.icon);
            row->options = {RemoveButton(index, missing)};
            return row;
        }

        // The game's own infinite fuel and battery flags only keep the gauges above empty, so the tanks still drain.
        // Every drain is scaled by a multiplier junction conditions put on the map's board, so that's held at 0 too.
        Toggle* InfiniteToggle(const char* id, const char* label, const char* help, const char* flag,
            const wchar_t* multiplier)
        {
            auto* row = FlagToggle(id, label, help, &game::CarManager, &game::HasCarManager, Manager, flag);
            auto held = std::make_shared<tuning::MapHeld>();
            row->tick = [hold = row->tick, held, multiplier] {
                hold();
                tuning::KeepMapTag(*held, multiplier, 0.0f);
            };
            row->restore = [held] { tuning::DropMapTag(*held); };
            return row;
        }

        Button* Action(const char* id, const char* label, const char* help, const char* function)
        {
            return ActionButton(id, label, help, &game::CarManager, &game::HasCarManager, function);
        }

        // Game thread. Repairs the chosen part, or every part for the first option.
        void RepairChosen(const Missing& missing, const std::vector<ue::FName>& targets, size_t index)
        {
            if (index == 0)
                RepairEverything(missing);
            else if (index <= targets.size())
                carparts::Repair(targets[index - 1]);
        }
    }

    void AddCarMoves(catalog::Tab& tab)
    {
        using namespace catalog;
        using ui::icons::Icon;
        auto* go = PostButton("car.car.goto", "Go to Car", "Puts you by the driver's door.", &game::HasCar, &GoToCar);
        auto* bring = PostButton("car.car.bring", "Bring Car Here", "Parks the car in front of you.", &game::HasCar,
            &BringCarHere);
        auto* unflip = ActionButton("car.car.unflip", "Flip Car Upright", "Puts the car back on its wheels.", &game::Controller,
            &game::HasController, "DbgActEvt_Debug Unflip Car_Execute");

        auto* mark = Make<Toggle>("world.markers.car", "Mark Car", "Marks the car when you're away.");
        mark->block = NeedsGame();
        world::AddSource([mark] { return mark->On(); }, [](std::vector<world::Marker>& markers) {
            const auto where = [](ue::UObject* actor) { return actor ? travel::LocationOf(actor) : std::optional<ue::FVector>{}; };
            const auto at = where(game::Car());
            const auto you = where(game::Player());
            if (!at || !you)
                return;
            // Inside or right next to the car the marker would only sit in the way.
            const float x = at->X - you->X, y = at->Y - you->Y, z = at->Z - you->Z;
            if (x * x + y * y + z * z > 600.0f * 600.0f)
                markers.push_back({*at, "Car", Icon::Car});
        });

        go->icon = Icon::Car;
        bring->icon = Icon::Car;
        unflip->icon = Icon::Steep;
        mark->icon = Icon::MarkCar;
        Add(tab, "You and the Car",
            {
                WithIcon(Action("car.car.into", "Enter Car", "Puts you in the driver's seat.",
                             "DbgActEvt_Teleport Player into Car_Execute"),
                    Icon::EnterCar),
                WithIcon(Action("car.car.out", "Exit Car", "Puts you outside the car.",
                             "DbgActEvt_Teleport Player out of car_Execute"),
                    Icon::ExitCar),
                go,
                bring,
                WithIcon(Action("car.car.crosshair", "Bring Car to Crosshair", "Moves the car to where you're looking.",
                             "DbgActEvt_Teleport Car To CrossHair_Execute"),
                    Icon::Car),
            }).Look("car", "blue");
        Add(tab, "Other",
            {
                WithIcon(Action("car.car.fuelcan", "Bring Fuel Can", "Moves the fuel can to you.",
                             "DbgActEvt_Teleport Fuel Can_Execute"),
                    Icon::FuelCan),
                unflip,
                mark,
            }).Look("rotate-ccw", "amber");
    }

    void AddCar()
    {
        using namespace catalog;
        using ui::icons::Icon;
        auto& page = AddPage("Car", "car");
        page.icon = ui::icons::Icon::Car;
        auto& tab = AddTab(page, "Condition");
        carparts::AddTab(page);
        auto& upgrades = AddTab(page, "Upgrades");
        handling::AddTab(page);
        looks::AddTab(page);

        auto* fuel = InfiniteToggle("car.car.fuel", "Infinite Fuel", "The tank never drains.", "ScriptEnableInfiniteGas",
            L"WB.Modifiers.Car.FuelConsumeMultiplier");
        auto* battery = InfiniteToggle("car.car.battery", "Infinite Battery", "The battery never drains.",
            "ScriptEnableInfiniteBattery", L"WB.Modifiers.Car.BatteryConsumeMultiplier");

        // The game's own car invulnerability flag, which its debug action only sets. Held every tick, since the
        // manager's TemporaryProtect turns it off again when its delay runs out.
        auto* armor = FlagToggle("car.car.armor", "Unbreakable Car", "Nothing damages the car or its parts.",
            &game::CarManager, &game::HasCarManager, Manager, "IsInvunerable");

        // A full repair: part health back to full, then every curable status effect on an installed part,
        // like a flat tyre or cracked glass. Quirks and upgrade resistances aren't curable, so they stay. The parts
        // listed are the ones fitted now, read while the row has focus.
        const auto repairMissing = NewMissing();
        auto* repair = Make<Choice>("car.car.repair", "Repair", "Fixes one part, or all of them.",
            std::vector<std::string>{"All Parts"});
        repair->saved = false;
        repair->block = NeedsGame(repairMissing, &game::HasCarManager);
        auto targets = std::make_shared<std::vector<ue::FName>>();
        repair->onFocus = [repair, targets] {
            std::vector<std::string> names{"All Parts"};
            targets->clear();
            for (const auto& [tag, name] : carparts::Repairable())
            {
                targets->push_back(tag);
                names.push_back(name);
            }
            repair->SetOptions(std::move(names));
        };
        repair->run = [repair, repairMissing, targets] {
            PostJob([repairMissing, targets = *targets, index = static_cast<size_t>(repair->Index())] {
                RepairChosen(repairMissing, targets, index);
            });
        };
        Reporting(*repair);

        auto* ailments = FlagToggle("car.car.ailments", "No Car Status Effects",
            "No new flat tires, leaks or the like.",
            &game::StatusEffectManager, &game::HasStatusEffectManager, "BP_StatusEffectManager_C", "DEBUG_ImmunizeCarSEs");
        auto* refill = PostButton("car.car.refill", "Refuel and Recharge", "Fills every fuel tank and battery.",
            &game::HasCarManager, &FillUp);

        ticker::WhileMenuOpen(&WatchUpgrades);
        std::vector<Button*> upgrade;
        for (size_t i = 0; i < UpgradeCount; ++i)
            upgrade.push_back(UpgradeButton(i));
        auto* fitAll = PostButton("car.upgrades.fitall", "Fit All Upgrades", "Every rack, the top trunk and the bench.",
            &game::HasCarManager, &FitAll);
        fitAll->block = Also(fitAll->block, [] {
            for (size_t i = 0; i < UpgradeCount; ++i)
                if (!Lower(i) && fitted[i] == 0)
                    return std::string{};
            return std::string("All fitted");
        });
        fitAll->confirm = "Fits every rack, Augmented Trunk Storage and the Mobile Workbench that your car doesn't have yet. "
                          "This stays in your save.";
        fitAll->icon = Icon::Car;
        auto* removeAll = PostButton("car.upgrades.removeall", "Remove All Upgrades", "Takes every upgrade off the car.",
            &game::HasCarManager, &RemoveAll);
        removeAll->block = Also(removeAll->block, [] {
            for (size_t i = 0; i < UpgradeCount; ++i)
                if (fitted[i] > 0)
                    return std::string{};
            return std::string("Nothing fitted");
        });
        removeAll->ask = [] {
            bool carried = false;
            bool trunk = false;
            for (size_t i = 0; i < UpgradeCount; ++i)
            {
                carried |= carrying[i] > 0;
                trunk |= fitted[i] > 0 && !TrunkBusy(i).empty();
            }
            return std::format("Takes every upgrade off your car{}. They're destroyed, and the trunk and bench get their "
                               "stock parts back.{} This stays in your save.",
                carried ? ", with the parts on the racks" : "", trunk ? " The trunk upgrade stays while the trunk holds anything." : "");
        };
        removeAll->icon = Icon::Deny;

        fuel->icon = Icon::Fuel;
        battery->icon = Icon::Battery;
        armor->icon = Icon::Armor;
        ailments->icon = Icon::Ailments;
        repair->icon = Icon::Repair;
        refill->icon = Icon::FuelCan;
        Add(tab, "Car", {fuel, battery, armor, ailments}).Look("car", "blue");
        Add(tab, "Repair and Refill", {repair, refill}).Look("wrench", "emerald");
        Add(upgrades, "Racks", {upgrade[0], upgrade[1], upgrade[2], upgrade[3], upgrade[4], upgrade[5], upgrade[6], upgrade[7]}).Look("crate", "amber");
        Add(upgrades, "Trunk", {upgrade[8], upgrade[9], upgrade[10]}).Look("package", "teal");
        Add(upgrades, "All", {fitAll, removeAll}).Look("check-circle", "purple");
    }
}
