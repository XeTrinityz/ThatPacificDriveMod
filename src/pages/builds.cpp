#include "pages/builds.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <format>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>
#include <windows.h>

#include "core/engine.h"
#include "core/gamethread.h"
#include "core/reflect.h"
#include "game/game.h"
#include "game/inventory.h"
#include "pages/common.h"
#include "tpdm.h"
#include "xt/core/log.h"
#include "xt/features/catalog.h"
#include "xt/features/ticker.h"

namespace tpdm::pages::builds
{
    namespace
    {
        constexpr const char* Manager = "BP_CarManager_C";

        constexpr std::array<const wchar_t*, 2> BumperSlots{L"Car.Equip.Attachments.FrontGrill", L"Car.Equip.Attachments.RearTow"};
        constexpr std::array<const wchar_t*, 4> WheelSlots{L"Car.Equip.Essentials.WheelFL", L"Car.Equip.Essentials.WheelFR",
            L"Car.Equip.Essentials.WheelRL", L"Car.Equip.Essentials.WheelRR"};
        constexpr std::array<const wchar_t*, 2> HeadlightSlots{
            L"Car.Equip.Attachments.HeadLightLeft", L"Car.Equip.Attachments.HeadLightRight"};
        constexpr std::array<const wchar_t*, 1> EngineSlots{L"Car.Equip.Essentials.Engine"};
        // Where each rack carries its item: the back seats, the four side racks by the rear windows, then the roof. The
        // rack itself is the same slot with _Rack on the end, and an item only goes on a rack the car has.
        constexpr std::array<const wchar_t*, 8> RackSlots{L"Car.Equip.Attachments.BackSeatLeft",
            L"Car.Equip.Attachments.BackSeatRight", L"Car.Equip.Attachments.LeftRearWindowFront",
            L"Car.Equip.Attachments.LeftRearWindowBack", L"Car.Equip.Attachments.RightRearWindowFront",
            L"Car.Equip.Attachments.RightRearWindowBack", L"Car.Equip.Attachments.RoofFront", L"Car.Equip.Attachments.RoofBack"};
        using Racks = std::array<const char*, RackSlots.size()>;

        // A full set of parts. Only the tyres and the engine change how the car drives, since parts have no weight. Every
        // build takes the LIM-Chipped engine, which has the most power and health of all. Doors and panels come from one
        // of the game's own body sets, named by its car manager field, which knows which body slots take a door and
        // which a panel.
        struct Build
        {
            const char* id;
            const char* label;
            const char* help;
            const char* body;
            const char* bumper;
            const char* headlight;
            const char* tyre;
            // In the order of RackSlots.
            Racks racks;
        };

        // Armored body parts have the most health and the best impact and blast resistance. Powered bumpers have the most
        // health and impact resistance, at a small battery drain. Reinforced headlights take half damage from hits.
        // All-terrain tyres grip passably on every surface and have the most health.
        constexpr const char* Armored = "ReinforcedCar";
        constexpr const char* Powered = "IA_Attach_Body_Bumper_Absorb";
        constexpr const char* Reinforced = "IA_Attach_Headlight_PhysResist";
        constexpr const char* AllTerrain = "IA_Attach_Wheel_Adaptive";
        constexpr const char* Engine = "IA_Attach_Engine_SuperTurbo";

        // Rack items. The back seats take a tank or a battery, the sides storage, small tanks, batteries and chargers,
        // and the roof the big storage, tank and battery and the abilities.
        constexpr const char* Tank = "IA_Attach_Fuel_Basic2";
        constexpr const char* LeakProofTank = "IA_Attach_Fuel_ResistLeak";
        constexpr const char* BigBattery = "IA_Attach_Battery_Large";
        constexpr const char* LeakProofBattery = "IA_Attach_Battery_Resist_Leak";
        constexpr const char* SideStorage = "IA_Attach_Util_Storage_Small";
        constexpr const char* Turbine = "IA_Attach_Util_BatteryCharger_Wind";
        constexpr const char* Solar = "IA_Attach_Util_BatteryCharger_Solar";
        constexpr const char* LightningRod = "IA_Attach_Util_BatteryCharger_Electric";
        constexpr const char* Lazarus = "IA_Attach_Util_Lifesaver";
        constexpr const char* RoofStorage = "IA_Attach_Util_Storage_Large";
        constexpr const char* Reservoir = "IA_Attach_Util_FuelLarge";
        constexpr const char* RoofBattery = "IA_Attach_Util_Extra_Battery";
        constexpr const char* IonShield = "IA_Attach_Util_Ability_BubbleShield";
        constexpr const char* Radar = "IA_Attach_Util_Ability_ResourceScanner";

        constexpr Build Builds[] = {
            // The common pick: the big tank and battery in the back, storage and a turbine on the sides with the Lazarus
            // Device, and the big storage and tank on the roof.
            {"car.car.best", "Fit Best Build", "The toughest part in every slot.", Armored, Powered, Reinforced, AllTerrain,
                {Tank, BigBattery, Lazarus, SideStorage, Turbine, SideStorage, RoofStorage, Reservoir}},
            // Puncture-proof tyres are the only ones rated full on roads, and they never go flat. Long drives want fuel
            // and charge, so two turbines and the roof tank.
            {"car.car.speed", "Fit Speed Build", "Best build on puncture-proof tires.", Armored, Powered, Reinforced,
                "IA_Attach_Wheel_ResistFlat", {Tank, BigBattery, Turbine, SideStorage, Turbine, SideStorage, RoofStorage, Reservoir}},
            // Offroad tyres grip best off the road, in mud and in the rain. The Resource Radar finds loot out there.
            {"car.car.handling", "Fit Handling Build", "Best build on offroad tires.", Armored, Powered, Reinforced,
                "IA_Attach_Wheel_Offroad", {Tank, BigBattery, Lazarus, SideStorage, Turbine, SideStorage, RoofStorage, Radar}},
            // A whole car of one resistance, bumpers included, since matching parts side by side resist more. Only
            // electricity has its own headlights. The racks match too. Insulated gets the battery that shrugs off
            // electricity and rods that charge from the lightning, Anticorrosive the tank and battery that can't leak,
            // and Lead-Plated solar panels and the Ion Shield against radiation.
            {"car.car.insulated", "Fit Insulated Build", "Insulated parts against electricity.", "ElectricCar",
                "IA_Attach_Body_Bumper_Resist_Electric", "IA_Attach_Headlight_ElectricResist", AllTerrain,
                {Tank, LeakProofBattery, LightningRod, SideStorage, LightningRod, SideStorage, RoofStorage, RoofBattery}},
            {"car.car.anticorrosive", "Fit Anticorrosive Build", "Anticorrosive parts against acid.", "AcidCar",
                "IA_Attach_Body_Bumper_Resist_Acid", Reinforced, AllTerrain,
                {LeakProofTank, LeakProofBattery, Lazarus, SideStorage, Turbine, SideStorage, RoofStorage, Reservoir}},
            {"car.car.leadplated", "Fit Lead-Plated Build", "Lead-plated parts against radiation.", "RadiationCar",
                "IA_Attach_Body_Bumper_Resist_Radiation", Reinforced, AllTerrain,
                {Tank, BigBattery, Solar, SideStorage, Solar, SideStorage, RoofStorage, IonShield}},
        };

        // A TMap<FGameplayTag, UItemArchetype*> element as the engine lays it out: the pair, then its place in the hash
        // chain.
        struct SetPart
        {
            ue::FName slot;
            ue::UObject* part;
            int32_t hashNext;
            int32_t hashIndex;
        };
        static_assert(sizeof(SetPart) == 24);

        struct Fit
        {
            ue::FName slot;
            engine::Weak part;
            // The rack the slot is on, which the car has to have.
            std::optional<ue::FName> rack;
        };

        // Game thread. The body slots in one of the game's body sets and the part each one takes. Empty when the set
        // isn't laid out the way this reads it.
        std::vector<Fit> BodySet(ue::UObject* manager, const char* field)
        {
            const auto offset = reflect::Offset(Manager, field);
            if (!offset)
                return {};
            std::vector<Fit> body;
            for (const auto& element : ue::SetElements<SetPart>(manager, *offset))
                if (element.part && engine::Name(element.slot).starts_with("Car.Equip.Body."))
                    body.push_back({element.slot, engine::MakeWeak(element.part)});
            return body;
        }

        // Game thread. Each slot the build fills, and its part. The parts are assets that stay loaded, so each build looks
        // them up once. Empty while there's no car manager.
        const std::vector<Fit>& Fits(const Build& build, const Missing& missing)
        {
            static std::array<std::vector<Fit>, std::size(Builds)> cache;
            auto& fits = cache[static_cast<size_t>(&build - Builds)];
            if (*missing || (!fits.empty() && std::ranges::all_of(fits, [](const Fit& fit) { return fit.part.Get(); })))
                return fits;
            fits.clear();
            const auto manager = game::CarManager();
            if (!manager)
                return fits;
            auto found = BodySet(manager, build.body);
            if (found.empty())
            {
                log::Warn("{} has no body set {}", build.id, build.body);
                *missing = true;
                return fits;
            }
            // Each kind of part, the slots it goes in, and for a rack item the rack.
            struct Kind
            {
                const char* name;
                std::vector<const wchar_t*> slots;
                bool onRack = false;
            };
            std::vector<Kind> kinds{{build.bumper, {BumperSlots.begin(), BumperSlots.end()}},
                {build.tyre, {WheelSlots.begin(), WheelSlots.end()}},
                {build.headlight, {HeadlightSlots.begin(), HeadlightSlots.end()}},
                {Engine, {EngineSlots.begin(), EngineSlots.end()}}};
            for (size_t r = 0; r < RackSlots.size(); ++r)
                if (build.racks[r])
                    kinds.push_back({build.racks[r], {RackSlots[r]}, true});
            std::vector<ue::UObject*> parts(kinds.size());
            for (int32_t i = 0, count = engine::ObjectCount(); i < count; ++i)
                if (const auto object = engine::ObjectAt(i))
                    for (size_t k = 0; k < parts.size(); ++k)
                        if (!parts[k] && engine::NameEquals(ue::NameOf(object), kinds[k].name))
                            parts[k] = object;
            for (size_t k = 0; k < parts.size(); ++k)
            {
                if (!parts[k])
                {
                    log::Warn("{} isn't loaded", kinds[k].name);
                    *missing = true;
                    return fits;
                }
                for (const auto text : kinds[k].slots)
                {
                    const auto slot = game::MakeName(text);
                    const auto rack = kinds[k].onRack ? game::MakeName(std::wstring(text) + L"_Rack") : std::nullopt;
                    if (!slot || (kinds[k].onRack && !rack))
                    {
                        *missing = true;
                        return fits;
                    }
                    found.push_back({*slot, engine::MakeWeak(parts[k]), rack});
                }
            }
            fits = std::move(found);
            return fits;
        }

        // Game thread. The kind of part in a slot, or null when it's empty.
        ue::UObject* Fitted(ue::UObject* slot)
        {
            const auto items = game::Read<ue::TArray<ue::UObject*>>(slot, "ItemSlot", "Items");
            if (!items || !items->Data || items->Num <= 0 || !items->Data[0])
                return nullptr;
            return game::Read<ue::UObject*>(items->Data[0], "ItemInstance", "Archetype").value_or(nullptr);
        }

        struct Change
        {
            ue::UObject* slot;
            ue::FName name;
            ue::UObject* part;
            // Another part is fitted there now.
            bool replaces;
        };

        // Game thread. Every slot that doesn't hold the build's part yet.
        std::vector<Change> Changes(const Build& build, const Missing& missing, ue::UObject* container)
        {
            std::vector<Change> changes;
            const auto slotOf = [container](ue::FName name) {
                return game::Return<ue::UObject*>(container, "GetSlot", [name](game::Params& params) { return params.Set("Slot", name); });
            };
            for (const auto& fit : Fits(build, missing))
            {
                const auto found = slotOf(fit.slot);
                if (!found)
                {
                    *missing = true;
                    return {};
                }
                const auto slot = *found;
                if (fit.rack)
                {
                    const auto rack = slotOf(*fit.rack).value_or(nullptr);
                    if (!rack || !Fitted(rack))
                        continue;
                }
                const auto part = fit.part.Get();
                const auto held = slot ? Fitted(slot) : nullptr;
                if (slot && part && held != part)
                    changes.push_back({slot, fit.slot, part, held != nullptr});
            }
            return changes;
        }

        // Game thread. Swaps in the build's part wherever it isn't fitted yet.
        void FitBuild(const Build& build, const Missing& missing)
        {
            const auto container = inventory::Equipped();
            if (!container)
                return;
            // Checked first, so a slot is never emptied with no way to fill it again.
            if (!engine::FindFunction(container, "AddItem"))
            {
                *missing = true;
                return;
            }
            const auto changes = Changes(build, missing, container);
            int fitted = 0;
            for (const auto& change : changes)
            {
                const auto item = engine::FindFunction(change.slot, "RemoveAllItems") ? inventory::NewItem(change.part) : nullptr;
                if (!item)
                {
                    *missing = true;
                    return;
                }
                if (!inventory::Swap(container, change.name, change.slot, item))
                {
                    log::Warn("{} didn't go in {}", engine::Name(change.part), engine::Name(change.name));
                    continue;
                }
                ++fitted;
            }
            log::Info("{}: fitted {} part(s)", build.id, fitted);
        }

        // Game thread. How many stacks the trunk holds, or -1 with no car.
        int TrunkStacks()
        {
            const auto manager = game::InventoryManager();
            const auto trunk = manager && game::CarManager()
                                   ? game::Return<ue::UObject*>(manager, "GetCarInventories", {}, "Inventory_Trunk").value_or(nullptr)
                                   : nullptr;
            return trunk ? static_cast<int>(inventory::Stacks(trunk).size()) : -1;
        }

        // Game thread. The game's own stock reset, which empties every slot of the car and fills it from the car
        // manager's DefaultCarEquipment, the car a new game starts with. The racks go with it, so the car sets its
        // mounts back up the way its arrival reset does. The trunk's items live in its storage part, which goes too.
        void FitDefault(const Missing& missing)
        {
            if (TrunkStacks() > 0)
            {
                Alert(L"Empty the trunk first");
                return;
            }
            Run(missing, &game::CarManager, "DbgActEvt_Reset Car Equipment - Stock_Execute");
            if (const auto car = game::Car())
                game::Call(car, "HandleRefreshUpgradeSlots", [](game::Params& params) { return params.Set<bool>("HardpointOnly", true); });
            log::Info("car.car.default: the car is back to stock");
        }

        Button* DefaultButton()
        {
            const auto missing = NewMissing();
            auto trunk = std::make_shared<std::atomic<int>>(-1);
            auto next = std::make_shared<ULONGLONG>(0);
            ticker::WhileMenuOpen([trunk, next] {
                const ULONGLONG now = GetTickCount64();
                if (now < *next)
                    return;
                *next = now + 1000;
                *trunk = TrunkStacks();
            });
            auto* row = JobButton("car.car.default", "Fit Default Build", "The car as a new game starts it.",
                [missing] { PostJob([missing] { FitDefault(missing); }); });
            row->block = Also(NeedsGame(missing, +[] { return game::HasCarManager() && game::HasInventoryManager(); }),
                [trunk] { return *trunk > 0 ? std::string("Empty the trunk first") : std::string{}; });
            row->confirm = "Puts the car back the way a new game starts it, with stock parts in every slot and no racks or "
                           "upgrades. Everything fitted now is destroyed. This stays in your save.";
            row->icon = ui::icons::Icon::Car;
            return row;
        }

        // Asks first only when fitted parts would go, and says how many.
        Button* BuildButton(const Build& build, const xt::Browser* shelf)
        {
            const auto missing = NewMissing();
            // Counted while the button is on screen. Below 0 until the car has been looked at.
            auto replacing = std::make_shared<std::atomic<int>>(-1);
            auto next = std::make_shared<ULONGLONG>(0);
            ticker::WhileMenuOpen([&build, shelf, missing, replacing, next] {
                if (!shelf->Listed())
                {
                    *replacing = -1;
                    *next = 0;
                    return;
                }
                // Each count reads every slot of the car, and parts only change when you fit them.
                const ULONGLONG now = GetTickCount64();
                if (now < *next)
                    return;
                *next = now + 1000;
                const auto container = *missing ? nullptr : inventory::Equipped();
                if (!container || !game::CarManager())
                {
                    *replacing = -1;
                    return;
                }
                const auto changes = Changes(build, missing, container);
                *replacing = static_cast<int>(std::ranges::count_if(changes, [](const Change& change) { return change.replaces; }));
            });
            auto* row = JobButton(build.id, build.label, build.help,
                [&build, missing] { PostJob([&build, missing] { FitBuild(build, missing); }); });
            Lock(*row, missing, +[] { return game::HasCarManager() && game::HasInventoryManager(); });
            row->ask = [replacing]() -> std::string {
                const int count = *replacing;
                if (count == 0)
                    return {};
                const auto what = count < 0 ? std::string("the fitted parts") : std::format("{} fitted part{}", count, count == 1 ? "" : "s");
                return std::format("Swaps out {}. The old parts are destroyed. This stays in your save.", what);
            };
            row->icon = ui::icons::Icon::Car;
            return row;
        }
    }

    std::vector<Button*> Buttons(const xt::Browser* shelf)
    {
        std::vector<Button*> buttons = {DefaultButton()};
        for (const auto& each : Builds)
            buttons.push_back(BuildButton(each, shelf));
        return buttons;
    }
}
