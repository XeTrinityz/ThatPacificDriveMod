#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "core/ue.h"
#include "tpdm.h"

// Items and the containers that hold them: your backpack, the trunk and the garage lockers. Game thread.
namespace tpdm::inventory
{
    // A cell, or a width and height, on an item grid.
    struct Point
    {
        int32_t x;
        int32_t y;
    };

    // The cell attributes the game hides or blocks.
    inline constexpr int32_t Closed = 1 | 2;

    // A new item of that type, made the way the game's kits make theirs.
    ue::UObject* NewItem(ue::UObject* archetype);

    // Wherever it fits. False when it doesn't, or the call is missing.
    bool AddItem(ue::UObject* container, ue::UObject* item);
    bool RemoveItem(ue::UObject* container, ue::UObject* item);

    // In your backpack and on a free hotbar slot, like the game's tool kits. False when the backpack is full or the call
    // is missing.
    bool GiveToPlayer(ue::UObject* item);

    // At your feet, the way the game drops an item. False when it couldn't.
    bool Drop(ue::UObject* item);

    // Moves misplaced items into free room, and drops at your feet whatever doesn't fit, the way the game does when
    // you swap to a smaller backpack.
    void Repack(ue::UObject* container);
    // Your backpack, the car's trunk and the garage's storage.
    void RepackYours();

    // A locker built in the garage, and the storage in it.
    struct Locker
    {
        ue::UObject* actor;
        ue::UObject* container;
    };

    // The garage's first Locker and the Expanded Lockers, by class.
    inline constexpr const char* FirstLocker = "BP_Garage_InventoryContainer_StarterStorage_C";
    inline constexpr const char* ExpandedLocker = "BP_Garage_InventoryExpansion_01_C";

    // The lockers of that kind built in the garage. The game's own list of garage storage also has storage nobody can
    // open, so it isn't used. Empty away from the garage.
    std::vector<Locker> BuiltLockers(const char* className);

    // Story items and the ones the game marks as critical, which a mission may still need.
    bool IsStory(ue::UObject* item);

    // The item in your hands, or null.
    ue::UObject* Held();

    struct Emptied
    {
        int32_t removed = 0;
        int32_t kept = 0;
    };
    // Takes everything out of the container but story items and the item in your hands. Nothing when the game is
    // missing the call.
    std::optional<Emptied> Empty(ue::UObject* container);

    // The parts fitted to the car, one named slot each.
    ue::UObject* Equipped();

    // Empties one of the car's slots, then fits `item` there, the way the game's own debug part sets do. With no item
    // it's only emptied. What comes out is gone for good. When the slot won't take the item, the old part goes back and
    // it's false. `container` is Equipped and `name` the slot's tag.
    bool Swap(ue::UObject* container, ue::FName name, ue::UObject* slot, ue::UObject* item);

    // The slots that hold something, one per stack. Works for the car's named slots and the parts lockers too.
    std::vector<ue::UObject*> Stacks(ue::UObject* container);

    // The kind of item as the game names it, or empty for one it never shows, like a cut item. Cached, since every read
    // leaves an engine string behind.
    std::string Title(ue::UObject* archetype);
    // Its title, or its asset name when it has none.
    std::string Name(ue::UObject* archetype);

    // How worn, hurt, full and charged an item is, from 0 to 1, through the game's own getters. Below 0 for what the
    // item doesn't have.
    struct State
    {
        float durability = -1;
        float health = -1;
        float fuel = -1;
        float charge = -1;
    };
    State ReadState(ue::UObject* item);

    // One of the states in State.
    enum class Gauge
    {
        Durability,
        Health,
        Fuel,
        Charge,
    };
    // Sets how worn, hurt, full or charged an item is, from 0 to 1, through the game's own SetItemProperty. False when
    // the item doesn't have it or the game refuses.
    bool SetState(ue::UObject* item, Gauge gauge, float fraction);

    // How much of a currency the player has, like stable anchor energy, in hundredths, the way the game keeps it. Nothing
    // when the game's table can't be read.
    std::optional<int64_t> Currency(ue::UObject* currency);
    // Adds whole units to a currency, or takes them away when negative, the way the game's own rewards do.
    bool AdjustCurrency(ue::UObject* currency, float amount);
}
