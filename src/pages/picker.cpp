#include "pages/picker.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdint>
#include <format>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "core/engine.h"
#include "game/game.h"
#include "game/inventory.h"
#include "pages/common.h"
#include "tpdm.h"
#include "ui/icons.h"
#include "xt/core/log.h"
#include "xt/features/browser.h"
#include "xt/features/ticker.h"

namespace tpdm::pages::picker
{
    namespace
    {
        using xt::Browser;
        namespace browse = xt::browse;

        // In the order the browser lists them.
        constexpr const char* Categories[] = {"Resources", "Tools", "Car Parts", "Paint and Decals", "Garage", "Equipment",
            "Tapes", "Story"};
        constexpr const char* Glyphs[] = {"crate", "wrench", "engine", "spray-can", "hammer", "backpack", "cassette", "book"};
        constexpr const char* Tones[] = {"amber", "blue", "cyan", "rose", "teal", "emerald", "purple", "amber"};
        constexpr int CarPartsCategory = 2;
        constexpr int CosmeticsCategory = 3;
        constexpr int Story = 7;
        static_assert(std::size(Categories) == Story + 1);
        static_assert(std::size(Glyphs) == std::size(Categories) && std::size(Tones) == std::size(Categories));

        // In the order of the Add To row.
        enum Destination
        {
            Backpack,
            Trunk,
            Locker,
            Feet,
        };
        constexpr const char* Places[] = {"your backpack", "the trunk", "a garage locker", "your feet"};

        struct Item
        {
            ue::UObject* archetype;
            std::string name;
            int category;
            std::string section;
            ui::icons::Icon icon{};
            // What tells it from another of the same name, like a size.
            std::string note{};
            int rank = 0;
        };

        // Filled on the game thread, then only read once `ready` says so.
        std::vector<Item> entries;
        std::atomic<bool> ready = false;
        // Game thread. The item kinds still to look at.
        std::vector<ue::UObject*> pending;
        bool walked = false;

        Browser* shelf = nullptr;
        Choice* to = nullptr;

        // A folder name as a heading, like ExteriorGadgets as Exterior Gadgets.
        std::string Spaced(std::string_view folder)
        {
            std::string out;
            for (size_t i = 0; i < folder.size(); ++i)
            {
                const char c = folder[i] == '_' ? ' ' : folder[i];
                if (i && std::isupper(static_cast<unsigned char>(c)) && std::islower(static_cast<unsigned char>(folder[i - 1])))
                    out += ' ';
                out += c;
            }
            return out;
        }

        // The category and heading an item kind goes under, from its asset folder. -1 for kinds that are never handed
        // out, like the car's built-in parts.
        std::pair<int, std::string> Place(std::string_view path)
        {
            constexpr std::string_view Root = "/Inventory/Items/";
            const auto at = path.find(Root);
            // EmptyItem is the placeholder the game shows in an empty mount.
            if (at == std::string_view::npos || path.find("EmptyItem") != std::string_view::npos)
                return {-1, {}};
            std::vector<std::string_view> folders;
            for (auto rest = path.substr(at + Root.size()); rest.find('/') != std::string_view::npos;)
            {
                folders.push_back(rest.substr(0, rest.find('/')));
                rest.remove_prefix(rest.find('/') + 1);
            }
            if (folders.empty())
                return {-1, {}};
            const auto top = folders[0];
            const auto sub = folders.size() > 1 ? folders[1] : std::string_view{};
            const auto split = [&sub](int index) { return std::pair{index, sub.empty() ? std::string(Categories[index]) : Spaced(sub)}; };
            if (top == "Resources")
                return split(0);
            if (top == "Tools")
                return sub == "Debug" ? std::pair{-1, std::string{}} : std::pair{1, std::string(Categories[1])};
            if (top == "Car")
            {
                if (sub == "Cosmetic")
                    return {3, Categories[3]};
                // The Empty parts, like Engine Compartment, are fillers the game never fits. An empty mount shows its own
                // empty actor instead.
                if (sub == "Internal" || sub == "EmptySlots" || sub == "GenericBaseSlots" || path.find("Empty") != std::string_view::npos)
                    return {-1, {}};
                return split(2);
            }
            if (top == "Garage")
                return {4, Categories[4]};
            if (top == "PlayerEquipment")
                return split(5);
            if (top == "Audio")
                return {6, Categories[6]};
            if (top == "Narrative")
                return {Story, Categories[Story]};
            return {-1, {}};
        }

        // Game thread. Whether the item wears the game's placeholder for prototypes, the mark of a cut item. The
        // internal placeholder is left alone, since the one license plate has it.
        bool Placeholder(ue::UObject* archetype)
        {
            static const auto offset = reflect::NestedOffset("ItemArchetype", {"Icon", "ResourceObject"});
            const auto texture = offset ? ue::Read<ue::UObject*>(archetype, static_cast<size_t>(*offset)) : nullptr;
            return texture && engine::Name(texture).find("PLACEHOLDER_PROTOTYPE") != std::string::npos;
        }

        // Game thread, while the menu is open. Builds the list once a save is loaded, since that's when every item
        // kind is: they are found in one pass, then named a hundred a tick, since each name is a call into the game.
        void Build()
        {
            if (ready || !game::HasInventoryManager())
                return;
            if (!walked)
            {
                walked = true;
                for (int32_t i = 0, count = engine::ObjectCount(); i < count; ++i)
                    if (const auto object = engine::ObjectAt(i);
                        object && engine::ClassIs(object, "ItemArchetype") && !engine::IsTemplate(object))
                        pending.push_back(object);
                return;
            }
            for (int n = 0; n < 100 && !pending.empty(); ++n)
            {
                const auto archetype = pending.back();
                pending.pop_back();
                auto [kind, section] = Place(engine::FullName(archetype));
                if (kind < 0)
                    continue;
                // No name means the game never shows it, like a cut part. CheckDLC is false for a DLC the player
                // doesn't own.
                auto name = inventory::Title(archetype);
                if (name.empty() || !game::Return<bool>(archetype, "CheckDLC", {}).value_or(true))
                    continue;
                // Cut items like LIM Antenna, the Titanium doors, some stickers and resources like Titanium Ore keep a
                // name but still wear the game's placeholder icon. A cut sticker floats off the car. Story items stay,
                // since a quest may still need one that has no icon.
                if (kind != Story && Placeholder(archetype))
                    continue;
                entries.push_back({archetype, std::move(name), kind, std::move(section), ItemIcon(archetype)});
            }
            if (!pending.empty())
                return;
            std::ranges::sort(entries, {}, [](const Item& entry) { return std::tie(entry.category, entry.section, entry.name); });
            // The game gives some items one name more than once, like the anchors in three sizes. What their asset
            // names end with tells them apart.
            for (size_t from = 0; from < entries.size();)
            {
                const auto same = [&](const Item& other) {
                    return std::tie(other.category, other.section, other.name) ==
                           std::tie(entries[from].category, entries[from].section, entries[from].name);
                };
                const auto first = entries.begin() + static_cast<ptrdiff_t>(from);
                const size_t end = static_cast<size_t>(std::find_if_not(first, entries.end(), same) - entries.begin());
                if (end - from > 1)
                {
                    std::vector<std::string> assets;
                    for (size_t i = from; i < end; ++i)
                        assets.push_back(engine::Name(entries[i].archetype));
                    // What they share, back to a whole word.
                    size_t shared = assets[0].size();
                    for (const std::string& asset : assets)
                        shared = std::min(shared, static_cast<size_t>(std::ranges::mismatch(assets[0], asset).in1 - assets[0].begin()));
                    shared = assets[0].rfind('_', shared ? shared - 1 : 0);
                    shared = shared == std::string::npos ? 0 : shared + 1;
                    static constexpr std::pair<std::string_view, const char*> Sizes[] = {{"S", "Small"}, {"M", "Medium"}, {"L", "Large"}};
                    for (size_t i = from; i < end; ++i)
                    {
                        const std::string_view ending = std::string_view(assets[i - from]).substr(shared);
                        entries[i].note = Spaced(ending);
                        for (int size = 0; size < 3; ++size)
                            if (ending == Sizes[size].first)
                            {
                                entries[i].note = Sizes[size].second;
                                entries[i].rank = size;
                            }
                    }
                    std::ranges::stable_sort(first, entries.begin() + static_cast<ptrdiff_t>(end), {}, &Item::rank);
                }
                from = end;
            }
            log::Info("add tab lists {} items", entries.size());
            std::vector<browse::Entry> list;
            list.reserve(entries.size());
            for (size_t i = 0; i < entries.size(); ++i)
            {
                const Item& item = entries[i];
                browse::Entry entry;
                // From 1, since the menu takes 0 for no entry.
                entry.key = i + 1;
                entry.name = item.name;
                entry.detail = item.note;
                entry.category = item.category;
                // A category with one heading of its own name needs no heading.
                if (item.section != Categories[item.category])
                    entry.group = item.section;
                else
                    entry.tags = item.section;
                list.push_back(std::move(entry));
            }
            // Before the list goes out, since the art is asked for as soon as an entry shows.
            ready = true;
            shelf->Set(std::move(list));
        }

        // Game thread. Adds `count` of the item where the player picked, or a full stack when it's 0, and says how it
        // went.
        browse::Outcome Give(ue::UObject* archetype, const std::string& name, int where, int count)
        {
            const auto manager = game::InventoryManager();
            if (!manager || !game::Player())
                return {"Load a save first", true};
            if (count <= 0)
                count = std::max(1, game::Return<int32_t>(archetype, "GetStackSize", {}).value_or(1));
            std::vector<ue::UObject*> containers;
            const auto get = [manager](const char* function, const char* out) {
                return game::Return<ue::UObject*>(manager, function, {}, out).value_or(nullptr);
            };
            if (where == Backpack)
                containers.push_back(get("GetPlayerInventory", "Inventory_Player"));
            else if (where == Trunk)
                containers.push_back(get("GetCarInventories", "Inventory_Trunk"));
            else if (where == Locker)
                for (const auto className : {inventory::FirstLocker, inventory::ExpandedLocker})
                    for (const auto& locker : inventory::BuiltLockers(className))
                        containers.push_back(locker.container);
            std::erase(containers, nullptr);
            if (where != Feet && containers.empty())
                return {where == Locker ? "A garage locker needs you in the garage" : "The game has nowhere to put it", true};

            int added = 0;
            for (; added < count; ++added)
            {
                const auto item = inventory::NewItem(archetype);
                const bool placed = item && (where == Feet ? inventory::Drop(item)
                                                           : std::ranges::any_of(containers, [item](ue::UObject* container) {
                                                                 return inventory::AddItem(container, item);
                                                             }));
                if (!placed)
                    break;
            }
            const auto place = Places[where];
            log::Info("add tab: {} of {} {} to {}", added, count, name, place);
            if (added == count)
                return {where == Feet ? std::format("Dropped {} {} at your feet", added, name)
                                      : std::format("Added {} {} to {}", added, name, place)};
            if (added == 0)
                return {where == Feet ? std::string("Couldn't drop it here") : std::format("No room in {}", place), true};
            return {std::format("Added {} of {} {}. No room for the rest", added, count, name), true};
        }
    }

    std::vector<std::pair<ue::UObject*, std::string>> CarParts()
    {
        std::vector<std::pair<ue::UObject*, std::string>> parts;
        if (!ready)
            return parts;
        for (const auto& entry : entries)
            if (entry.category == CarPartsCategory)
                parts.emplace_back(entry.archetype, entry.name);
        return parts;
    }

    std::vector<std::pair<ue::UObject*, std::string>> Cosmetics()
    {
        std::vector<std::pair<ue::UObject*, std::string>> items;
        if (!ready)
            return items;
        for (const auto& entry : entries)
            if (entry.category == CosmeticsCategory)
                items.emplace_back(entry.archetype, entry.name);
        return items;
    }

    void AddTab(catalog::Page& page, std::vector<Button*> kits)
    {
        using ui::icons::Icon;
        shelf = catalog::Make<Browser>("items.add", "Add", "Every item the game hands out.");
        for (size_t i = 0; i < std::size(Categories); ++i)
            shelf->categories.push_back({Categories[i], Glyphs[i], Tones[i]});
        shelf->primary = {"Add",
            [](const browse::Entry& entry, int count) {
                const Item& item = entries[entry.key - 1];
                return Give(item.archetype, item.name, to->Index(), count == browse::Max ? 0 : count);
            },
            10, "", "Goes where Add To says. Max is a stack.", true};
        shelf->art = [](uint64_t key, xt::ui::icons::Image& image) {
            return ready && key >= 1 && key <= entries.size() && ui::icons::Art(entries[key - 1].icon, image);
        };

        // Labels are saved, so new ones go on the end.
        to = catalog::Make<Choice>("items.add.to", "Add To", "Where added items go.",
            std::vector<std::string>{"Backpack", "Trunk", "Garage Locker", "At Your Feet"});
        // A setting for adding, not a change to the game, so Turn Everything Off and the on counts leave it alone.
        to->preference = true;
        to->icon = Icon::Backpack;
        shelf->picks = {to};
        shelf->extras = std::move(kits);

        catalog::AddBrowser(page, "Add", shelf);
        Lock(*shelf, nullptr, &game::HasInventoryManager);
        ticker::WhileMenuOpen(&Build);
    }
}
