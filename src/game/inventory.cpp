#include "game/inventory.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <iterator>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "core/engine.h"
#include "core/reflect.h"
#include "game/game.h"
#include "tpdm.h"
#include "xt/core/log.h"

namespace tpdm::inventory
{
    namespace
    {
        // A width and height a function hands back through two out parameters.
        std::optional<Point> SizeOf(ue::UObject* object)
        {
            std::optional<Point> size;
            game::Call(object, "GetSize", {}, [&size](game::Params& params) {
                const auto width = params.Get<int32_t>("Width");
                const auto height = params.Get<int32_t>("Height");
                if (width && height)
                    size = Point{*width, *height};
            });
            return size;
        }

        // Game thread. The items whose slot hangs over the edge, sits on a hidden or blocked cell or overlaps an item
        // placed before it. The game has placement flags for this, but they're only worked out for its own UI.
        std::vector<ue::UObject*> Misplaced(ue::UObject* container, ue::UObject* layout)
        {
            const auto slotsAt = reflect::Offset("ItemContainer", "Slots");
            const auto itemsAt = reflect::Offset("ItemSlot", "Items");
            const auto locationAt = reflect::Offset("ItemTileSlot", "Location");
            const auto grid = SizeOf(layout);
            if (!slotsAt || !itemsAt || !locationAt || !grid || grid->x <= 0 || grid->y <= 0)
                return {};
            std::vector<bool> taken(static_cast<size_t>(grid->x) * grid->y, false);
            std::vector<ue::UObject*> moving;
            const auto slots = ue::Read<ue::TArray<ue::UObject*>>(container, *slotsAt);
            for (int32_t i = 0; slots.Data && i < slots.Num; ++i)
            {
                const auto slot = slots.Data[i];
                if (!slot || !engine::ClassIs(slot, "ItemTileSlot"))
                    continue;
                const auto held = ue::Read<ue::TArray<ue::UObject*>>(slot, *itemsAt);
                if (!held.Data || held.Num <= 0)
                    continue;
                const auto at = ue::Read<Point>(slot, *locationAt);
                const auto size = SizeOf(slot).value_or(Point{1, 1});
                bool fits = at.x >= 0 && at.y >= 0 && at.x + size.x <= grid->x && at.y + size.y <= grid->y;
                for (int32_t y = at.y; fits && y < at.y + size.y; ++y)
                    for (int32_t x = at.x; fits && x < at.x + size.x; ++x)
                    {
                        int32_t cell = 0;
                        game::Call(
                            layout, "GetCellAttributes",
                            [container, x, y](game::Params& params) {
                                return params.Set<ue::UObject*>("Container", container) && params.Set("Location", Point{x, y});
                            },
                            [&cell](game::Params& params) { cell = params.Get<int32_t>("ReturnValue").value_or(0); });
                        fits = !(cell & Closed) && !taken[static_cast<size_t>(y) * grid->x + x];
                    }
                if (!fits)
                {
                    moving.insert(moving.end(), held.Data, held.Data + held.Num);
                    continue;
                }
                for (int32_t y = at.y; y < at.y + size.y; ++y)
                    for (int32_t x = at.x; x < at.x + size.x; ++x)
                        taken[static_cast<size_t>(y) * grid->x + x] = true;
            }
            return moving;
        }

        // How the game reads and writes one of an item's states. `field` is the short name its own setters pass.
        struct GaugeInfo
        {
            const char* getter;
            const char* target;
            const char* max;
            bool whole;
            float State::*out;
            const char* property;
            const wchar_t* field;
        };

        // In the order of Gauge.
        constexpr GaugeInfo Gauges[] = {
            {"GetDurability", "Target", "MaxDurability", true, &State::durability,
                "ItemProperties /Game/Gameplay/Inventory/GenericItemProperties/IP_Durability.IP_Durability", L"Durability"},
            {"GetHealth", "Target", "MaxHealth", false, &State::health,
                "ItemProperties /Game/Gameplay/Inventory/GenericItemProperties/IP_Health.IP_Health", L"Health"},
            {"GetFuelableInfo", "Instance", "Max Fuel", false, &State::fuel,
                "ItemProperties /Game/Gameplay/Inventory/GenericItemProperties/IP_Fuelable.IP_Fuelable", L"Fuel"},
            {"GetBattery", "Target", "MaxBattery", false, &State::charge,
                "ItemProperties /Game/Gameplay/Inventory/GenericItemProperties/IP_Battery.IP_Battery", L"Battery"},
        };

        struct Reading
        {
            float max;
            float percent;
        };

        std::optional<Reading> ReadGauge(ue::UObject* utils, ue::UObject* item, const GaugeInfo& gauge)
        {
            std::optional<Reading> reading;
            game::Call(
                utils, gauge.getter,
                [item, &gauge](game::Params& params) {
                    return params.Set<ue::UObject*>(gauge.target, item) &&
                           params.Set<ue::UObject*>("__WorldContext", game::InventoryManager());
                },
                [&reading, &gauge](game::Params& params) {
                    const float max = gauge.whole ? static_cast<float>(params.Get<int32_t>(gauge.max).value_or(0))
                                                  : params.Get<float>(gauge.max).value_or(0);
                    reading = Reading{max, params.Get<float>("Percent").value_or(0)};
                });
            return reading;
        }
    }

    ue::UObject* NewItem(ue::UObject* archetype)
    {
        return game::Return<ue::UObject*>(game::Defaults("InventoryBlueprintLibrary"), "CreateItemInstance",
            [archetype](game::Params& params) {
                return params.Set<ue::UObject*>("WorldContextObject", game::InventoryManager()) &&
                       params.Set("Archetype", archetype) && params.Set<uint8_t>("CreateContext", 1);
            })
            .value_or(nullptr);
    }

    bool AddItem(ue::UObject* container, ue::UObject* item)
    {
        return game::Return<bool>(container, "AddItem", [item](game::Params& params) {
            return params.Set<ue::UObject*>("Item", item) && params.Set<bool>("CreateSlotIfFull", false);
        }).value_or(false);
    }

    bool RemoveItem(ue::UObject* container, ue::UObject* item)
    {
        return game::Return<bool>(container, "RemoveItem", [item](game::Params& params) { return params.Set<ue::UObject*>("Item", item); })
            .value_or(false);
    }

    bool GiveToPlayer(ue::UObject* item)
    {
        bool given = false;
        game::Call(
            game::Defaults("BFL_InventorySlotUtils_C"), "Player Give Item",
            [item](game::Params& params) {
                return params.Set("Instance", item) && params.Set("To_Backpack_Only", true) &&
                    params.Set<ue::UObject*>("__WorldContext", game::InventoryManager());
            },
            [&given](game::Params& params) { given = params.Get<bool>("Success").value_or(false); });
        if (given)
            game::Call(game::CharacterManager(), "BindAvailableHotbarSlot", [item](game::Params& params) {
                return params.Set("Instance", item) && params.Set("Transfer", true) && params.Set("Activate", true);
            });
        return given;
    }

    bool Drop(ue::UObject* item)
    {
        const auto utils = game::Defaults("BFL_InventorySlotUtils_C");
        bool dropped = false;
        if (utils)
            game::Call(
                utils, "Spawn Item Player Drop",
                [item](game::Params& params) {
                    return params.Set<ue::UObject*>("Instance", item) && params.Set<bool>("Supress_Autofill", true) &&
                           params.Set<ue::UObject*>("__WorldContext", game::CharacterManager());
                },
                [&dropped](game::Params& params) { dropped = params.Get<bool>("Drop_Success").value_or(false); });
        return dropped;
    }

    void Repack(ue::UObject* container)
    {
        const auto layout = game::Read<ue::UObject*>(container, "ItemContainer", "Layout");
        if (!layout || !*layout || !engine::ClassIs(*layout, "ItemTileLayout"))
            return;
        const auto moving = Misplaced(container, *layout);
        if (moving.empty())
            return;
        // Checked first, so nothing comes out that can't go back in or down at your feet.
        const auto utils = game::Defaults("BFL_InventorySlotUtils_C");
        if (!engine::FindFunction(container, "RemoveItem") || !engine::FindFunction(container, "AddItem") || !utils ||
            !engine::FindFunction(utils, "Spawn Item Player Drop"))
        {
            log::Warn("repack of {} skipped, the game is missing what it takes", engine::Name(container));
            return;
        }
        // All out first, so they go back in with the most room to choose from. Nothing collects garbage before
        // they're back in or dropped, since it all happens in this one call.
        for (const auto item : moving)
            RemoveItem(container, item);
        int dropped = 0;
        for (const auto item : moving)
        {
            if (AddItem(container, item))
                continue;
            dropped += Drop(item);
        }
        log::Info("repacked {} item(s) in {}, dropped {}", moving.size(), engine::Name(container), dropped);
    }

    void RepackYours()
    {
        const auto manager = game::InventoryManager();
        if (!manager)
            return;
        std::vector<ue::UObject*> containers;
        for (const auto& [function, out] : {std::pair{"GetPlayerInventory", "Inventory_Player"}, std::pair{"GetCarInventories", "Inventory_Trunk"}})
            game::Call(manager, function, {}, [&containers, out](game::Params& params) {
                if (const auto found = params.Get<ue::UObject*>(out); found && *found)
                    containers.push_back(*found);
            });
        game::Call(manager, "GetAllGarageInventories", {}, [&containers](game::Params& params) {
            for (const auto found : params.Array<ue::UObject*>("Inventories"))
                if (found)
                    containers.push_back(found);
        });
        std::ranges::sort(containers);
        containers.erase(std::ranges::unique(containers).begin(), containers.end());
        for (const auto container : containers)
            Repack(container);
    }

    std::vector<Locker> BuiltLockers(const char* className)
    {
        std::vector<Locker> lockers;
        const auto type = engine::FindClass(className);
        const auto component = type ? reflect::Offset(className, "BP_InventoryContainerComponent_ExternalInventory") : std::nullopt;
        const auto container = reflect::Offset("BP_InventoryContainerComponent_ExternalInventory_C", "Container");
        if (!component || !container)
            return lockers;
        for (int32_t i = 0; i < engine::ObjectCount(); ++i)
        {
            const auto actor = engine::ObjectAt(i);
            if (!actor || reinterpret_cast<const ue::UObject*>(ue::ClassOf(actor)) != type || engine::IsTemplate(actor))
                continue;
            // The storage only exists once the locker is built.
            const auto part = ue::Read<ue::UObject*>(actor, static_cast<size_t>(*component));
            const auto box = part ? ue::Read<ue::UObject*>(part, static_cast<size_t>(*container)) : nullptr;
            if (box && std::ranges::none_of(lockers, [box](const Locker& locker) { return locker.container == box; }))
                lockers.push_back({actor, box});
        }
        return lockers;
    }

    bool IsStory(ue::UObject* item)
    {
        const auto archetype = game::Read<ue::UObject*>(item, "ItemInstance", "Archetype").value_or(nullptr);
        if (archetype && engine::Name(archetype).starts_with("IA_Narrative_"))
            return true;
        const auto manager = game::InventoryManager();
        return manager && game::Return<bool>(manager, "IsItemCritical",
                              [item](game::Params& params) { return params.Set("ItemInstance", item); }).value_or(false);
    }

    ue::UObject* Held()
    {
        const auto player = game::Player();
        return player ? game::HeldItem(player) : nullptr;
    }

    std::optional<Emptied> Empty(ue::UObject* container)
    {
        std::vector<ue::UObject*> items;
        if (!game::Call(container, "GetAllItems", {}, [&items](game::Params& params) { items = params.Array<ue::UObject*>("Items"); }))
            return std::nullopt;
        const auto held = Held();
        Emptied emptied;
        for (const auto item : items)
        {
            if (!item)
                continue;
            if (item == held || IsStory(item))
                ++emptied.kept;
            else
                emptied.removed += RemoveItem(container, item);
        }
        return emptied;
    }

    bool Swap(ue::UObject* container, ue::FName name, ue::UObject* slot, ue::UObject* item)
    {
        const auto add = [container, name](ue::UObject* part) {
            return game::Return<bool>(container, "AddItem", [name, part](game::Params& params) {
                return params.Set("Slot", name) && params.Set("Item", part) && params.Set("CreateSlot", true);
            }).value_or(false);
        };
        std::vector<ue::UObject*> removed;
        game::Call(slot, "RemoveAllItems", {}, [&removed](game::Params& params) { removed = params.Array<ue::UObject*>("Removed"); });
        if (item && !add(item))
        {
            for (const auto old : removed)
                add(old);
            return false;
        }
        return true;
    }

    ue::UObject* Equipped()
    {
        const auto manager = game::InventoryManager();
        return manager ? game::Read<ue::UObject*>(manager, "BaseInventoryManager", "Inventory_CarEquipped").value_or(nullptr)
                       : nullptr;
    }

    std::vector<ue::UObject*> Stacks(ue::UObject* container)
    {
        std::vector<ue::UObject*> slots;
        if (!container)
            return slots;
        // The car's parts and the parts lockers keep one slot per name.
        if (engine::ClassIs(container, "NamedItemContainer"))
        {
            std::vector<ue::FName> names;
            game::Call(container, "GetSlotNames", {}, [&names](game::Params& params) { names = params.Array<ue::FName>("SlotNames"); });
            for (const auto& name : names)
                if (const auto slot = game::Return<ue::UObject*>(container, "GetSlot",
                        [&name](game::Params& params) { return params.Set("Slot", name); }).value_or(nullptr))
                    slots.push_back(slot);
        }
        else if (const auto list = game::Read<ue::TArray<ue::UObject*>>(container, "ItemContainer", "Slots"); list && list->Data)
            slots.assign(list->Data, list->Data + std::max(list->Num, 0));
        std::erase_if(slots, [](ue::UObject* slot) {
            const auto items = slot ? game::Read<ue::TArray<ue::UObject*>>(slot, "ItemSlot", "Items") : std::nullopt;
            return !items || !items->Data || items->Num <= 0 || !items->Data[0];
        });
        return slots;
    }

    std::string Title(ue::UObject* archetype)
    {
        static std::unordered_map<ue::UObject*, std::string> titles;
        if (!archetype)
            return {};
        if (const auto known = titles.find(archetype); known != titles.end())
            return known->second;
        const auto title = game::Read<ue::FText>(archetype, "BaseArchetype", "Title");
        return titles.emplace(archetype, title ? game::TextString(*title) : std::string{}).first->second;
    }

    std::string Name(ue::UObject* archetype)
    {
        auto title = Title(archetype);
        return title.empty() && archetype ? engine::Name(archetype) : title;
    }

    State ReadState(ue::UObject* item)
    {
        // Which of them a kind of item has, worked out from its first item. Most, like resources, have none.
        static std::unordered_map<ue::UObject*, unsigned> has;

        State state;
        const auto utils = game::Defaults("BFL_ItemPropertyUtilityFns_C");
        const auto archetype = item ? game::Read<ue::UObject*>(item, "ItemInstance", "Archetype").value_or(nullptr) : nullptr;
        if (!utils || !archetype)
            return state;
        const auto known = has.find(archetype);
        const unsigned asked = known == has.end() ? (1u << std::size(Gauges)) - 1 : known->second;
        unsigned found = 0;
        for (unsigned i = 0; i < std::size(Gauges); ++i)
        {
            if (!(asked & (1u << i)))
                continue;
            const auto& gauge = Gauges[i];
            if (const auto read = ReadGauge(utils, item, gauge); read && read->max > 0)
            {
                found |= 1u << i;
                state.*gauge.out = std::clamp(read->percent, 0.0f, 1.0f);
            }
        }
        if (known == has.end())
            has.emplace(archetype, found);
        return state;
    }

    bool SetState(ue::UObject* item, Gauge gauge, float fraction)
    {
        const auto index = static_cast<size_t>(gauge);
        const auto& info = Gauges[index];
        static std::optional<ue::FName> names[std::size(Gauges)];
        if (!names[index])
            names[index] = game::MakeName(info.field);
        const auto utils = game::Defaults("BFL_ItemPropertyUtilityFns_C");
        const auto library = game::Defaults("InventoryBlueprintLibrary");
        const auto property = engine::FindObject(info.property);
        const auto reading = item && utils ? ReadGauge(utils, item, info) : std::nullopt;
        if (!library || !property || !names[index] || !reading || reading->max <= 0)
            return false;
        const float value = std::clamp(fraction, 0.0f, 1.0f) * reading->max;
        // The value is a wildcard the game copies byte for byte into the field, so a float field takes the float's bits.
        const int32_t raw = info.whole ? static_cast<int32_t>(std::lround(value)) : std::bit_cast<int32_t>(value);
        return game::Return<bool>(library, "SetItemProperty", [&](game::Params& params) {
            return params.Set<ue::UObject*>("PropertyComponent", property) && params.Set<ue::UObject*>("Instance", item) &&
                   params.Set("PropertyName", *names[index]) && params.Set<int32_t>("Value", raw);
        }).value_or(false);
    }

    std::optional<int64_t> Currency(ue::UObject* currency)
    {
        // A TMap element as the engine lays it out: the pair, then its place in the hash chain.
        struct Element
        {
            ue::UObject* currency;
            int64_t amount;
            int32_t next;
            int32_t hash;
        };
        static_assert(sizeof(Element) == 24);
        const auto manager = game::InventoryManager();
        const auto offset = manager ? reflect::Offset("BaseInventoryManager", "CurrencyTable") : std::nullopt;
        if (!offset || !currency)
            return std::nullopt;
        for (const auto& element : ue::LiveElements<Element>(manager, static_cast<size_t>(*offset)))
            if (element.currency == currency)
                return element.amount;
        // The game only adds a currency to its table once the player gets some.
        return 0;
    }

    bool AdjustCurrency(ue::UObject* currency, float amount)
    {
        const auto manager = game::InventoryManager();
        return manager && currency && game::Call(manager, "CurrencyAdjust", [currency, amount](game::Params& params) {
            return params.Set("Currency", currency) && params.Set("Amount", amount);
        });
    }
}
