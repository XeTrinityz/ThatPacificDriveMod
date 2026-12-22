#include "pages/pages.h"

#include <algorithm>
#include <format>
#include <optional>
#include <span>
#include <string_view>
#include <vector>
#include <windows.h>

#include "core/engine.h"
#include "core/reflect.h"
#include "game/inventory.h"
#include "pages/common.h"
#include "tpdm.h"
#include "xt/core/log.h"
#include "xt/features/catalog.h"

namespace tpdm::pages
{
    namespace
    {
        using inventory::Closed;
        using inventory::Point;

        // The game's inventory settings. How much an item stacks and how much room it takes are looked up in these
        // maps by the item's category every time they're needed, so a change counts for every item at once.
        constexpr const char* Settings = "DrivingInventorySettings";

        // A TMap's element as the engine lays it out: the pair, then its place in the hash chain.
        template <class Value>
        struct Element
        {
            uint8_t key;
            Value value;
            int32_t hashNext;
            int32_t hashIndex;
        };

        static_assert(sizeof(Element<int32_t>) == 16);
        static_assert(sizeof(Element<Point>) == 20);

        // A map's elements. The game fills these once from its config and never removes from them, so every element
        // is in use. Empty when the map isn't laid out that way.
        template <class Value>
        std::span<Element<Value>> Elements(const char* field)
        {
            const auto settings = game::Defaults(Settings);
            const auto offset = reflect::Offset(Settings, field);
            if (!settings || !offset)
                return {};
            return ue::SetElements<Element<Value>>(settings, *offset);
        }

        struct Stacks
        {
            std::vector<int32_t> originals;
        };

        void KeepStacks(const Missing& missing, Stacks& stacks, float factor)
        {
            const auto map = Elements<int32_t>("ItemStackSizes");
            if (map.empty() || (!stacks.originals.empty() && stacks.originals.size() != map.size()))
            {
                *missing = true;
                return;
            }
            if (stacks.originals.empty())
                for (const auto& element : map)
                    stacks.originals.push_back(element.value);
            // Things that don't stack, like tools and car parts, stay that way.
            for (size_t i = 0; i < map.size(); ++i)
                map[i].value = stacks.originals[i] > 1 ? static_cast<int32_t>(stacks.originals[i] * factor) : stacks.originals[i];
        }

        void DropStacks(Stacks& stacks)
        {
            const auto map = Elements<int32_t>("ItemStackSizes");
            if (map.size() == stacks.originals.size())
                for (size_t i = 0; i < map.size(); ++i)
                    map[i].value = stacks.originals[i];
            stacks = {};
        }

        // How much room an item takes for each Item Size choice after Normal.
        int32_t Shrunk(int32_t cells, int choice)
        {
            return choice == 1 ? std::max(1, (cells + 1) / 2) : 1;
        }

        // Most items take their room from their category. The few without one keep their own width and height.
        struct Sizes
        {
            std::vector<Point> originals;
            std::vector<std::pair<engine::Weak, Point>> own;
            bool scanned = false;
            int applied = 0;
        };

        void FindOwnSizes(Sizes& sizes)
        {
            const auto grid = reflect::Offset("ItemArchetype", "GridSize");
            const auto width = reflect::Offset("ItemArchetype", "TileWidth");
            const auto height = reflect::Offset("ItemArchetype", "TileHeight");
            sizes.scanned = true;
            if (!grid || !width || !height)
                return;
            for (int32_t i = 0, count = engine::ObjectCount(); i < count; ++i)
            {
                const auto object = engine::ObjectAt(i);
                if (!object || !engine::ClassIs(object, "ItemArchetype") ||
                    engine::Name(object).starts_with("Default__") || ue::Read<uint8_t>(object, *grid) != 0)
                    continue;
                sizes.own.emplace_back(engine::MakeWeak(object), Point{ue::Read<int32_t>(object, *width), ue::Read<int32_t>(object, *height)});
            }
            log::Info("{} item(s) set their own size", sizes.own.size());
        }

        void WriteOwn(const Sizes& sizes, int choice)
        {
            const auto width = reflect::Offset("ItemArchetype", "TileWidth");
            const auto height = reflect::Offset("ItemArchetype", "TileHeight");
            if (!width || !height)
                return;
            for (const auto& [weak, original] : sizes.own)
                if (const auto archetype = weak.Get())
                {
                    const auto at = reinterpret_cast<uint8_t*>(archetype);
                    *reinterpret_cast<int32_t*>(at + *width) = choice ? Shrunk(original.x, choice) : original.x;
                    *reinterpret_cast<int32_t*>(at + *height) = choice ? Shrunk(original.y, choice) : original.y;
                }
        }

        void KeepSizes(const Missing& missing, Sizes& sizes, int choice)
        {
            const auto map = Elements<Point>("ItemGridSizes");
            if (map.empty() || (!sizes.originals.empty() && sizes.originals.size() != map.size()))
            {
                *missing = true;
                return;
            }
            if (sizes.originals.empty())
                for (const auto& element : map)
                    sizes.originals.push_back(element.value);
            if (!sizes.scanned)
                FindOwnSizes(sizes);
            for (size_t i = 0; i < map.size(); ++i)
                map[i].value = {Shrunk(sizes.originals[i].x, choice), Shrunk(sizes.originals[i].y, choice)};
            if (choice != sizes.applied)
            {
                WriteOwn(sizes, choice);
                // Going from Tiny to Compact makes things bigger, so some may no longer fit where they are.
                if (choice < sizes.applied)
                    inventory::RepackYours();
                sizes.applied = choice;
            }
        }

        void DropSizes(Sizes& sizes)
        {
            const auto map = Elements<Point>("ItemGridSizes");
            if (map.size() == sizes.originals.size())
                for (size_t i = 0; i < map.size(); ++i)
                    map[i].value = sizes.originals[i];
            WriteOwn(sizes, 0);
            if (sizes.applied)
                inventory::RepackYours();
            sizes = {};
        }

        // FAttributeBox: the cells it covers, what they are, and which of its edges the inventory draws. Boxes with
        // every edge drawn are the outlined pockets of a backpack or trunk.
        struct Zone
        {
            int32_t attributes;
            Point location;
            Point size;
            int32_t edges;
        };
        static_assert(sizeof(Zone) == 24);

        constexpr int32_t Outlined = 15;


        // A layout as the game had it: its height and its boxes, the ones every container uses and the per-layer ones a
        // trunk picks from by tier.
        struct Layout
        {
            engine::Weak object;
            int32_t height = 0;
            std::vector<Zone> zones;
            std::vector<std::vector<Zone>> layers;
        };

        struct Growth
        {
            bool open = false;
            int rows = 0;
            bool operator==(const Growth&) const = default;
        };

        struct Grown
        {
            // How many rows its screen fits. A layout gets only the extra rows that keep it on screen.
            int32_t most = 0;
            std::vector<Layout> layouts;
            Growth applied;
            ULONGLONG lastSearch = 0;
        };

        std::vector<Zone> CopyZones(const ue::TArray<Zone>& zones)
        {
            return zones.Data && zones.Num > 0 ? std::vector<Zone>(zones.Data, zones.Data + zones.Num) : std::vector<Zone>{};
        }

        // Opening turns hidden and blocked boxes into outlined pockets. Rows go under the grid, and every box that
        // reached the old bottom reaches the new one, so the outlines take in the new rows.
        void Shape(const ue::TArray<Zone>& live, const std::vector<Zone>& original, int32_t height, bool open, int rows)
        {
            if (live.Num != static_cast<int32_t>(original.size()))
                return;
            for (size_t i = 0; i < original.size(); ++i)
            {
                auto zone = original[i];
                if (open && (zone.attributes & Closed))
                {
                    zone.attributes &= ~Closed;
                    zone.edges = Outlined;
                }
                if (zone.location.y + zone.size.y == height)
                    zone.size.y += rows;
                live.Data[i] = zone;
            }
        }

        void WriteLayouts(const Grown& grown, Growth growth)
        {
            const auto heightAt = reflect::Offset("ItemTileLayout", "ContainerHeight");
            const auto zonesAt = reflect::Offset("ItemTileLayout", "AttributeZones");
            const auto layersAt = reflect::Offset("ItemTileLayout", "AttributeZoneLayers");
            if (!heightAt || !zonesAt || !layersAt)
                return;
            for (const auto& layout : grown.layouts)
            {
                const auto object = layout.object.Get();
                if (!object)
                    continue;
                const int rows = std::clamp(grown.most - layout.height, 0, growth.rows);
                *reinterpret_cast<int32_t*>(reinterpret_cast<uint8_t*>(object) + *heightAt) = layout.height + rows;
                Shape(ue::Read<ue::TArray<Zone>>(object, *zonesAt), layout.zones, layout.height, growth.open, rows);
                // A trunk's layers mark where a fitted crafting bench sits, so those stay closed.
                const auto layers = ue::Read<ue::TArray<ue::TArray<Zone>>>(object, *layersAt);
                if (layers.Num == static_cast<int32_t>(layout.layers.size()))
                    for (size_t i = 0; i < layout.layers.size(); ++i)
                        Shape(layers.Data[i], layout.layers[i], layout.height, false, rows);
            }
        }

        // Looks for the layouts at most every two seconds, since some only load in the garage.
        void FindLayouts(Grown& grown, std::span<const std::string_view> names)
        {
            const auto heightAt = reflect::Offset("ItemTileLayout", "ContainerHeight");
            const auto zonesAt = reflect::Offset("ItemTileLayout", "AttributeZones");
            const auto layersAt = reflect::Offset("ItemTileLayout", "AttributeZoneLayers");
            // A garage grid is a new object each time the garage loads.
            std::erase_if(grown.layouts, [](const Layout& held) { return !held.object.Get(); });
            const auto now = GetTickCount64();
            if (!heightAt || !zonesAt || !layersAt || grown.layouts.size() == names.size() || now - grown.lastSearch < 2000)
                return;
            grown.lastSearch = now;
            for (int32_t i = 0, count = engine::ObjectCount(); i < count; ++i)
            {
                const auto object = engine::ObjectAt(i);
                if (!object)
                    continue;
                const auto name = ue::NameOf(object);
                if (std::ranges::none_of(names, [name](std::string_view wanted) { return engine::NameEquals(name, wanted); }) ||
                    !engine::ClassIs(object, "ItemTileLayout") ||
                    std::ranges::any_of(grown.layouts, [object](const Layout& held) { return held.object.Get() == object; }))
                    continue;
                Layout layout{engine::MakeWeak(object), ue::Read<int32_t>(object, *heightAt),
                    CopyZones(ue::Read<ue::TArray<Zone>>(object, *zonesAt))};
                const auto layers = ue::Read<ue::TArray<ue::TArray<Zone>>>(object, *layersAt);
                for (int32_t j = 0; layers.Data && j < layers.Num; ++j)
                    layout.layers.push_back(CopyZones(layers.Data[j]));
                grown.layouts.push_back(std::move(layout));
                // The new one still has the game's shape, so everything is written again.
                grown.applied = {};
            }
        }

        void KeepGrowth(Grown& grown, std::span<const std::string_view> names, Growth growth)
        {
            FindLayouts(grown, names);
            if (growth == grown.applied)
                return;
            WriteLayouts(grown, growth);
            if (growth.rows < grown.applied.rows || (grown.applied.open && !growth.open))
                inventory::RepackYours();
            grown.applied = growth;
        }

        void DropGrowth(Grown& grown)
        {
            WriteLayouts(grown, {});
            if (grown.applied != Growth{})
                inventory::RepackYours();
            grown = {grown.most};
        }

        constexpr std::string_view Backpacks[] = {"CL_Player_Backpack", "CL_Player_Backpack_T2", "CL_Player_Backpack_T3"};
        constexpr std::string_view Trunks[] = {"CL_Car_Trunk", "CL_Car_Trunk_T2", "CL_Car_Trunk_T3"};
        constexpr std::string_view Lockers[] = {"CL_Garage_V1", "CL_Garage_Expansion", "CL_Garage_Parts_Transfer"};

        bool HasLayoutFields()
        {
            return reflect::Offset("ItemTileLayout", "ContainerHeight") && reflect::Offset("ItemTileLayout", "AttributeZones") &&
                   reflect::Offset("ItemTileLayout", "AttributeZoneLayers");
        }

        // Hidden corners open up first, which keeps the grid on screen, then rows go under it. Each row only offers as
        // many rows as fit for the biggest layout it changes.
        Choice* SizeChoice(const char* id, const char* label, std::span<const std::string_view> names, bool corners, int rows,
            int32_t most)
        {
            // These names are saved in settings.toml, so the wording can't change.
            std::vector<std::string> options{"Normal"};
            if (corners)
                options.emplace_back("Full");
            for (int i = 1; i <= rows; ++i)
                options.push_back(std::format("{}+ {} Row{}", corners ? "Full " : "", i, i > 1 ? "s" : ""));
            auto* row = catalog::Make<Choice>(id, label, corners ? "Opens the corners, then adds rows." : "Adds rows below the grid.",
                std::move(options));
            const auto missing = NewMissing();
            row->block = NeedsGame(missing, &game::HasInventoryManager);
            auto grown = std::make_shared<Grown>(Grown{most});
            row->tick = [row, grown, names, corners, missing] {
                if (!HasLayoutFields())
                {
                    *missing = true;
                    return;
                }
                const int choice = row->Index();
                KeepGrowth(*grown, names, corners ? Growth{choice > 0, std::max(0, choice - 1)} : Growth{false, choice});
            };
            row->restore = [grown] { DropGrowth(*grown); };
            return row;
        }
    }

    void AddInventory(catalog::Page& page)
    {
        using namespace catalog;
        using ui::icons::Icon;
        auto& tab = AddTab(page, "Storage");

        const auto stacksMissing = NewMissing();
        auto* stacks = Make<Slider>("items.inventory.stacks", "Stack Size", "How many items fit in one stack.", 1.0f, 10.0f,
            1.0f, 1.0f, "x");
        stacks->block = NeedsGame(stacksMissing);
        auto stacksHeld = std::make_shared<Stacks>();
        stacks->tick = [stacks, stacksMissing, stacksHeld] { KeepStacks(stacksMissing, *stacksHeld, stacks->Value()); };
        stacks->restore = [stacksHeld] { DropStacks(*stacksHeld); };

        const auto sizeMissing = NewMissing();
        auto* size = Make<Choice>("items.inventory.size", "Item Size", "How much room items take up.",
            std::vector<std::string>{"Normal", "Compact", "Tiny"});
        size->block = NeedsGame(sizeMissing);
        auto sizesHeld = std::make_shared<Sizes>();
        size->tick = [size, sizeMissing, sizesHeld] { KeepSizes(sizeMissing, *sizesHeld, size->Index()); };
        size->restore = [sizesHeld] { DropSizes(*sizesHeld); };

        // The backpack and trunk screens fit 13 rows and the locker screen 12. The T3 backpack is 10 rows, the T3 trunk
        // 12, the first locker 11 and the expansion locker 12. The lockers have no hidden corners.
        auto* backpack = SizeChoice("items.inventory.backpack", "Backpack Size", Backpacks, true, 3, 13);
        auto* trunk = SizeChoice("items.inventory.trunk", "Trunk Size", Trunks, true, 1, 13);
        auto* lockers = SizeChoice("items.inventory.lockers", "Locker Size", Lockers, false, 1, 12);

        static constexpr const wchar_t* UseTimes[] = {L"WB.Tuning.InventoryUseTime.Default", L"WB.Tuning.InventoryUseTime.Food",
            L"WB.Tuning.InventoryUseTime.FoodLarge", L"WB.Tuning.InventoryUseTime.MedPack"};
        auto* use = TuningSlider("items.inventory.use", "Item Use Time", "How long eating or a medkit takes.", 10.0f, 100.0f,
            10.0f, UseTimes);
        use->icon = Icon::Heal;

        stacks->icon = Icon::Amount;
        size->icon = Icon::Tools;
        backpack->icon = Icon::Backpack;
        trunk->icon = Icon::Trunk;
        lockers->icon = Icon::Storage;
        Add(tab, "Item Sizes", {stacks, size}).Look("package", "blue");
        Add(tab, "Container Sizes", {backpack, trunk, lockers, QuickSlots()}).Look("backpack", "emerald");
        Add(tab, "Using Items", {use}).Look("hourglass", "amber");
    }
}
