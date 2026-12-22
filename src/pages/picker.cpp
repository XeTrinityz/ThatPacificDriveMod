#include "pages/picker.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdint>
#include <deque>
#include <format>
#include <memory>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>
#include <windows.h>

#include "core/engine.h"
#include "core/gamethread.h"
#include "game/game.h"
#include "game/inventory.h"
#include "pages/common.h"
#include "tpdm.h"
#include "xt/core/log.h"
#include "xt/features/ticker.h"

namespace tpdm::pages::picker
{
    namespace
    {
        // In the order the Category row lists them. Only the last one shows story items.
        constexpr const char* Categories[] = {"Resources", "Tools", "Car Parts", "Paint and Decals", "Garage", "Equipment",
            "Tapes", "Story"};
        constexpr int CarPartsCategory = 2;
        constexpr int CosmeticsCategory = 3;
        constexpr int Story = 7;
        static_assert(std::size(Categories) == Story + 1);

        // In the order of the Add To row.
        enum Destination
        {
            Backpack,
            Trunk,
            Locker,
            Feet,
        };
        constexpr const wchar_t* Places[] = {L"your backpack", L"the trunk", L"a garage locker", L"your feet"};
        constexpr const char* PlaceNames[] = {"backpack", "trunk", "garage locker", "feet"};
        // In the order of the Amount row. 0 is a full stack.
        constexpr int Amounts[] = {1, 5, 0};

        struct Entry
        {
            ue::UObject* archetype;
            std::string name;
            int category;
            std::string section;
            ui::icons::Icon icon{};
        };

        // Filled on the game thread, then only read once `ready` says so.
        std::vector<Entry> entries;
        std::atomic<bool> ready = false;
        // When the menu last listed the tab. The list is only built once it has.
        std::atomic<uint64_t> askedAt = 0;
        // Game thread. The item kinds still to look at.
        std::vector<ue::UObject*> pending;
        bool walked = false;

        // A list row and what it's found by. Render thread.
        struct Row
        {
            std::unique_ptr<Button> button;
            std::string lower;
            int category;
        };
        std::deque<Row> rows;
        std::vector<catalog::Section> sections;
        bool built = false;
        std::string typed;
        std::string search;
        Choice* category = nullptr;
        Choice* to = nullptr;
        Choice* amount = nullptr;

        std::string Lower(std::string_view text)
        {
            std::string out(text);
            for (auto& c : out)
                c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            return out;
        }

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

        // Game thread, while the menu is open. Builds the list once the tab shows: every item kind is found in one
        // pass, then named a hundred a tick, since each name is a call into the game.
        void Build()
        {
            if (ready || GetTickCount64() - askedAt > 1000)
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
            std::ranges::sort(entries, {}, [](const Entry& entry) { return std::tie(entry.category, entry.section, entry.name); });
            log::Info("add tab lists {} items", entries.size());
            ready = true;
        }

        std::wstring Wide(const std::string& text)
        {
            const int size = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
            std::wstring out(static_cast<size_t>(std::max(size, 0)), L'\0');
            if (size > 0)
                MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), size);
            return out;
        }

        // Game thread. Adds `count` of the item where the player picked, or a full stack when it's 0, and says how it
        // went in the game's own alert.
        void Give(ue::UObject* archetype, const std::string& name, int where, int count)
        {
            const auto manager = game::InventoryManager();
            if (!manager || !game::Player())
                return;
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
            {
                Alert(where == Locker ? L"A garage locker needs you in the garage" : L"The game has nowhere to put it");
                return;
            }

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
            log::Info("add tab: {} of {} {} to {}", added, count, name, PlaceNames[where]);
            const auto place = Places[where];
            if (added == count)
                Tell(where == Feet ? std::format(L"Dropped {} {} at your feet", added, Wide(name))
                                    : std::format(L"Added {} {} to {}", added, Wide(name), place));
            else if (added == 0)
                Alert(where == Feet ? std::wstring(L"Couldn't drop it here") : std::format(L"No room in {}", place));
            else
                Alert(std::format(L"Added {} of {} {}. No room for the rest", added, count, Wide(name)));
        }

        bool Shows(const Row& row)
        {
            const int picked = category->Index();
            if (search.empty())
                return row.category == picked;
            // A search looks through every category but the story items, unless that's the one picked.
            if (row.category == Story && picked != Story)
                return false;
            return row.lower.find(search) != std::string::npos;
        }

        // Render thread. One section per heading, made once the list is built.
        const std::vector<catalog::Section>& Sections()
        {
            askedAt = GetTickCount64();
            if (built || !ready)
                return sections;
            built = true;
            int last = -1;
            for (size_t i = 0; i < entries.size(); ++i)
            {
                const auto& entry = entries[i];
                if (sections.empty() || entry.category != last || sections.back().heading != entry.section)
                    sections.push_back(NewSection(entry.section, nullptr, {}));
                last = entry.category;
                auto& row = rows.emplace_back();
                row.lower = Lower(entry.name);
                row.category = entry.category;
                row.button = NewJobButton(std::format("items.add.item_{}", i), entry.name, "Adds it where Add To says.",
                    [archetype = entry.archetype, name = entry.name] {
                        const int where = to->Index();
                        const int count = Amounts[amount->Index()];
                        PostJob([archetype, name, where, count] { Give(archetype, name, where, count); });
                    });
                row.button->block = NeedsGame(nullptr, &game::HasInventoryManager);
                row.button->value = [] { return std::string("Add"); };
                row.button->icon = entry.icon;
                row.button->hidden = [&row] { return !Shows(row); };
                sections.back().rows.push_back(row.button.get());
            }
            return sections;
        }
    }

    void Want()
    {
        askedAt = GetTickCount64();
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

    void AddTab(catalog::Page& page, std::vector<Feature*> kits)
    {
        using namespace catalog;
        using ui::icons::Icon;
        auto& tab = catalog::AddTab(page, "Add");

        auto* find = Make<TextField>("items.add.search", "Search", "Finds items by name, in every category.",
            [] { return typed; },
            [](std::string text) {
                search = Lower(text);
                typed = std::move(text);
            });
        find->blank = true;
        category = Make<Choice>("items.add.category", "Category", "Which items the list shows.",
            std::vector<std::string>(std::begin(Categories), std::end(Categories)));
        category->saved = false;
        // Labels are saved, so new ones go on the end.
        to = Make<Choice>("items.add.to", "Add To", "Where added items go.",
            std::vector<std::string>{"Backpack", "Trunk", "Garage Locker", "At Your Feet"});
        amount = Make<Choice>("items.add.amount", "Amount", "How many each press adds.",
            std::vector<std::string>{"One", "Five", "A Full Stack"});
        // Settings for adding, not changes to the game, so Turn Everything Off and the on counts leave them alone.
        category->preference = to->preference = amount->preference = true;
        find->icon = Icon::Search;
        category->icon = Icon::Items;
        to->icon = Icon::Backpack;
        amount->icon = Icon::Amount;

        auto* kit = Make<Group>("items.add.kits", "Add a Kit", "A ready-made set of items in one go.");
        kit->options = std::move(kits);
        kit->icon = Icon::Tools;

        Add(tab, "Find", {find, category}).Look("search", "blue");
        Add(tab, "Add", {to, amount, kit}).Look("plus", "emerald");
        tab.more = &Sections;
        ticker::WhileMenuOpen(&Build);
    }
}
