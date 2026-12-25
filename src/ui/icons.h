#pragma once

#include <string_view>

#include "tpdm.h"
#include "xt/ui/icons.h"

// The game's own icons, read out of its paks at start so the menu can use its art without shipping any of it. They go
// into the kit's atlas, which draws one wherever a page, a card or a row is given it.
namespace tpdm::ui::icons
{
    using xt::ui::icons::Ready;

    enum class Icon : int
    {
        None,
        // Pages.
        Player = xt::ui::icons::FirstFree,
        Car,
        World,
        Items,
        Settings,
        // Markers.
        Exit,
        Gateway,
        Anchor,
        // Rows.
        God,
        Fall,
        Storm,
        Heal,
        Speed,
        Jump,
        Noclip,
        FreeCamera,
        HideHud,
        Interact,
        You,
        Fuel,
        Battery,
        Armor,
        Ailments,
        Engine,
        Repair,
        FuelCan,
        EnterCar,
        ExitCar,
        Steep,
        Weather,
        Clock,
        Events,
        MarkCar,
        Save,
        Craft,
        Blueprint,
        Tools,
        Harvest,
        Energy,
        Backpack,
        Storage,
        Trunk,
        Scrap,
        Deny,
        Logbook,
        Map,
        Bypass,
        Timer,
        TimeShift,
        Task,
        Mission,
        Tape,
        Bench,
        Garage,
        Chip,
        Brush,
        Lens,
        Overlap,
        Motion,
        Star,
        Disc,
        Computer,
        Book,
        Boost,
        Lock,
        Stop,
        Healer,
        Charger,
        Trader,
        GasStation,
        Dumpster,
        StormChest,
        Crosshair,
        Cabin,
        House,
        SwampHouse,
        Barn,
        TownBuilding,
        Building,
        Trailer,
        Tower,
        RadioStation,
        PowerStation,
        TrainCar,
        GasPump,
        MapTape,
        Pin,
        // The game's own prompts, for the rows that move a saved spot.
        KeyUp,
        KeyDown,
        XboxA,
        // The game's empty hotbar slot, for a mount with nothing in it.
        EmptySlot,
        // The handling rows.
        SteeringWheel,
        Traction,
        Handbrake,
        Wheels,
        Highway,
        Scanner,
        Search,
        Amount,
        Container,
        NoBag,
        // The cosmetics editor's slot tabs.
        SlotAntenna,
        SlotBobblehead,
        SlotHoodOrnament,
        SlotMirror,
        SlotShifter,
        SlotSticker,
        SlotSteeringWheel,
        Count,
    };

    // Reads and decodes every icon and packs the atlas. Once, at start.
    void Load();

    // Any thread. The icon of an item's texture, by its package like /Game/UI/Icons/00_Item_Icons/Car_Parts/ENGINE/ENGINE-T3.
    // Only the folders items keep their icons in are read, to keep the atlas small. None for any other.
    Icon Item(std::string_view package);

    // Any thread, once the atlas is ready. An icon's picture at full size, read again from the paks, for a list that
    // shows it big. False for one that wasn't read.
    bool Art(Icon icon, xt::ui::icons::Image& image);
    // Any thread. The first picture read from a folder, like /Game/Gameplay/Inventory/Items/Car/Cosmetic/License_Plate/
    // Melicht_01/T_, for an item that has no icon of its own. None when there isn't one.
    Icon PictureIn(std::string_view folder);
}
