#include "pages/stash.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <charconv>
#include <cstdint>
#include <deque>
#include <format>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_map>
#include <utility>
#include <vector>
#include <windows.h>

#include "core/engine.h"
#include "core/gamethread.h"
#include "game/game.h"
#include "game/inventory.h"
#include "pages/common.h"
#include "tpdm.h"
#include "ui/icons.h"
#include "xt/core/log.h"
#include "xt/features/browser.h"
#include "xt/features/ticker.h"

namespace tpdm::pages::stash
{
    namespace
    {
        using xt::Browser;
        namespace browse = xt::browse;

        // What a stack's entry acts on, as last read.
        struct Target
        {
            engine::Weak container;
            engine::Weak slot;
            // Only compared off the game thread, never read through.
            ue::UObject* archetype = nullptr;
            std::string name;
            int32_t count = 0;
            int32_t capacity = 0;
            // A story item, which never comes out.
            bool story = false;
            // The item in your hands is in it.
            bool held = false;
            // Its first item's.
            inventory::State state;
            ui::icons::Icon icon{};
        };

        struct Stack
        {
            std::string value;
            Target target;
        };

        // In the order of the tab's categories. Your hands show with the backpack, and every garage locker together.
        enum Place
        {
            Backpack,
            Trunk,
            Lockers,
            PartsLockers,
            CurrencyPlace,
        };
        constexpr const char* PlaceNames[] = {"Backpack", "Trunk", "Garage Lockers", "Parts Lockers", "Currencies"};
        constexpr const char* PlaceGlyphs[] = {"backpack", "car", "crate", "wrench", "coin"};
        constexpr const char* PlaceTones[] = {"emerald", "blue", "amber", "cyan", "purple"};
        static_assert(std::size(PlaceNames) == CurrencyPlace + 1 && std::size(PlaceGlyphs) == CurrencyPlace + 1 &&
                      std::size(PlaceTones) == CurrencyPlace + 1);

        // One place items are kept, as last read.
        struct Box
        {
            Place place;
            std::string key;
            std::string name;
            // Where it is, for its entries' longer text.
            const char* in;
            engine::Weak container;
            // Items can be added and taken out. Your hands and the parts lockers are only shown.
            bool editable = false;
            // A garage locker, which also offers emptying them all.
            bool locker = false;
            int32_t items = 0;
            std::vector<Stack> stacks;
        };

        struct CurrencyInfo
        {
            const char* key;
            const char* name;
            const char* help;
            const char* path;
            // Mechanic XP only has the game's placeholder, so it shows the mechanic kit.
            const char* icon;
        };
        // In the order the Currencies category lists them. The names are the game's own.
        constexpr CurrencyInfo Currencies[] = {
            {"stable", "Stable Energy", "From the Outer Zone. Research spends it.",
                "CurrencyArchetype /Game/Systems/Spawning/Anchors/CA_AnchorJuice_Stable.CA_AnchorJuice_Stable",
                "/Game/UI/Images/RunResultScreen/Anchor_Energy/Stable_Anchor_Alpha"},
            {"unstable", "Unstable Energy", "From the Mid Zone. Research spends it.",
                "CurrencyArchetype /Game/Systems/Spawning/Anchors/CA_AnchorJuice_Unstable.CA_AnchorJuice_Unstable",
                "/Game/UI/Images/RunResultScreen/Anchor_Energy/Unstable_Anchor_Alpha"},
            {"corrupted", "Corrupted Energy", "From the Deep Zone. Research spends it.",
                "CurrencyArchetype /Game/Systems/Spawning/Anchors/CA_AnchorJuice_Corrupted.CA_AnchorJuice_Corrupted",
                "/Game/UI/Images/RunResultScreen/Anchor_Energy/Corrupted_Anchor_Alpha"},
            {"mechxp", "Mechanic XP", "Earned by diagnosing car quirks.",
                "CurrencyArchetype /Game/Gameplay/StatusEffects/Quirks/CA_MechXP.CA_MechXP",
                "/Game/UI/Icons/00_Item_Icons/Tools/MECHANIC-KIT"},
        };
        // The game keeps currencies in hundredths, while CurrencyAdjust and the screens use whole units. The most Set
        // Amount takes keeps hundredths exact in the float the game adds.
        constexpr double Hundredths = 100;
        constexpr double MostCurrency = 100'000;

        // An amount the way the game shows it, with hundredths only when there are some.
        std::string Amount(int64_t hundredths)
        {
            return hundredths % 100 ? std::format("{:.2f}", hundredths / Hundredths) : std::to_string(hundredths / 100);
        }

        // A stack as the tab lists it.
        struct Listed
        {
            Target target;
            // Its container's name, like Locker 2.
            std::string box;
            // Items can be added and taken out.
            bool editable = false;
            bool locker = false;
        };

        // An entry's key is its container's number from 1 in the high half and its stack's from 1 in the low half. The
        // currencies take a container number of their own.
        constexpr uint64_t CurrencyBox = 0xFFFF;

        uint64_t KeyOf(uint64_t box, size_t index)
        {
            return box << 32 | (index + 1);
        }

        // The currency an entry stands for, or nothing for a stack.
        std::optional<size_t> CurrencyOf(uint64_t key)
        {
            return key >> 32 == CurrencyBox ? std::optional<size_t>((key & 0xFFFFFFFF) - 1) : std::nullopt;
        }

        // What the game thread read last, by entry key. Under `lock`, since the menu and the art read it too.
        std::mutex lock;
        std::unordered_map<uint64_t, Listed> listed;
        // Each currency's amount, empty before a save is loaded.
        std::vector<int64_t> amounts;
        // The entry the rows under the actions are for. Under `lock`.
        Listed selected;
        size_t selectedCurrency = 0;
        // Game thread.
        uint64_t nextRead = 0;
        // Game thread. Each container's key. Its place here, from 1, goes into its entries' keys.
        std::vector<std::string> boxKeys;

        Browser* shelf = nullptr;
        Button* emptyAll = nullptr;
        // The rows under the actions, for whichever entry is selected.
        std::unique_ptr<TextField> countRow;
        std::unique_ptr<Button> repairRow;
        // In the order of inventory::Gauge.
        std::unique_ptr<TextField> gaugeRows[4];
        std::unique_ptr<Button> removeRow;
        std::unique_ptr<Button> sortRow;
        std::unique_ptr<Button> emptyRow;
        std::unique_ptr<TextField> amountRow;

        // The state of a stack's first item, like "Durability 80%, Fuel 50%".
        std::string Describe(const inventory::State& state)
        {
            std::string text;
            const auto add = [&text](const char* what, float value) {
                if (value < 0)
                    return;
                if (!text.empty())
                    text += ", ";
                text += std::format("{} {:.0f}%", what, value * 100);
            };
            add("Durability", state.durability);
            add("Health", state.health);
            add("Fuel", state.fuel);
            add("Charge", state.charge);
            return text;
        }

        // Game thread.
        Box Look(Place place, ue::UObject* container, std::string key, std::string name, const char* in, bool editable,
            ue::UObject* held)
        {
            Box box{place, std::move(key), std::move(name), in, engine::MakeWeak(container), editable && container};
            for (const auto slot : inventory::Stacks(container))
            {
                const auto items = game::Read<ue::TArray<ue::UObject*>>(slot, "ItemSlot", "Items");
                if (!items || !items->Data || items->Num <= 0 || !items->Data[0])
                    continue;
                const auto first = items->Data[0];
                const auto archetype = game::Read<ue::UObject*>(first, "ItemInstance", "Archetype").value_or(nullptr);
                box.items += items->Num;
                Target target{box.container, engine::MakeWeak(slot), archetype, inventory::Name(archetype), items->Num};
                target.state = inventory::ReadState(first);
                target.icon = ItemIcon(archetype);
                if (box.editable)
                {
                    target.capacity = game::Return<int32_t>(slot, "GetCapacity", {}).value_or(0);
                    // The first item stands for the stack, since checking every item of a big one each second costs.
                    target.story = inventory::IsStory(first);
                    target.held = held && std::find(items->Data, items->Data + items->Num, held) != items->Data + items->Num;
                }
                box.stacks.push_back({Describe(target.state), std::move(target)});
            }
            return box;
        }

        // Game thread. Every place, in the order the tab lists them. The lockers only exist in the garage.
        std::vector<Box> ReadAll()
        {
            std::vector<Box> boxes;
            const auto manager = game::InventoryManager();
            if (!manager || !game::Player())
                return boxes;
            const auto held = inventory::Held();
            const auto get = [manager](const char* function, const char* out) {
                return game::Return<ue::UObject*>(manager, function, {}, out).value_or(nullptr);
            };
            const auto field = [manager](const char* className, const char* name) {
                return game::Read<ue::UObject*>(manager, className, name).value_or(nullptr);
            };
            boxes.push_back(Look(Backpack, field("BP_InventoryManager_C", "Inventory_PlayerHand"), "hands", "Hands",
                "In your hands.", false, held));
            boxes.push_back(Look(Backpack, get("GetPlayerInventory", "Inventory_Player"), "backpack", "Backpack",
                "In your backpack.", true, held));
            boxes.push_back(Look(Trunk, get("GetCarInventories", "Inventory_Trunk"), "trunk", "Trunk", "In the car's trunk.", true, held));

            // Numbered when there's more than one of a kind.
            const auto numbered = [&boxes, held](Place place, const std::vector<ue::UObject*>& containers, const char* key,
                                      const char* name, const char* in, bool locker) {
                const bool many = containers.size() > 1;
                for (size_t i = 0; i < containers.size(); ++i)
                {
                    boxes.push_back(Look(place, containers[i], many ? std::format("{}{}", key, i + 1) : key,
                        many ? std::format("{} {}", name, i + 1) : name, in, locker, held));
                    boxes.back().locker = locker;
                }
            };
            const auto lockers = [](const char* className) {
                std::vector<ue::UObject*> containers;
                for (const auto& locker : inventory::BuiltLockers(className))
                    containers.push_back(locker.container);
                return containers;
            };
            numbered(Lockers, lockers(inventory::FirstLocker), "locker", "Locker", "In a garage locker.", true);
            numbered(Lockers, lockers(inventory::ExpandedLocker), "expanded", "Expanded Locker", "In a garage locker.", true);
            std::vector<ue::UObject*> parts;
            game::Call(manager, "GetPartLockerInventories", {},
                [&parts](game::Params& params) { parts = params.Array<ue::UObject*>("Inventories"); });
            std::erase(parts, nullptr);
            numbered(PartsLockers, parts, "parts", "Parts Locker", "In a parts locker.", false);
            return boxes;
        }

        // Game thread. Empties the garage lockers the resource pile fills. Story items and the ones the game marks as
        // critical stay, since a mission may still need them.
        void ClearLockers(const Missing& missing)
        {
            const auto manager = game::InventoryManager();
            if (!manager)
                return;
            std::vector<ue::UObject*> lockers;
            for (const auto className : {inventory::FirstLocker, inventory::ExpandedLocker})
                for (const auto& locker : inventory::BuiltLockers(className))
                    lockers.push_back(locker.container);
            if (lockers.empty())
            {
                Alert(L"Empty All Lockers needs you in the garage, with a locker built");
                return;
            }

            int removed = 0;
            int kept = 0;
            for (const auto locker : lockers)
            {
                const auto emptied = inventory::Empty(locker);
                if (!emptied)
                {
                    *missing = true;
                    return;
                }
                removed += emptied->removed;
                kept += emptied->kept;
            }
            log::Info("cleared {} item(s) from {} garage locker(s), kept {} story item(s)", removed, lockers.size(), kept);
            auto message = L"Cleared " + std::to_wstring(removed) + L" items from your garage lockers";
            if (kept)
                message += L". Kept " + std::to_wstring(kept) + L" story items";
            Tell(message);
        }

        // Game thread. The currency, found once, since a lookup walks every object.
        ue::UObject* CurrencyObject(size_t index)
        {
            static std::array<engine::Weak, std::size(Currencies)> found;
            if (!found[index].Get())
                found[index] = engine::MakeWeak(engine::FindObject(Currencies[index].path));
            return found[index].Get();
        }

        // Game thread. Each currency's amount, or empty before a save is loaded.
        std::vector<int64_t> ReadAmounts()
        {
            std::vector<int64_t> read;
            if (!game::Player())
                return read;
            for (size_t i = 0; i < std::size(Currencies); ++i)
            {
                const auto amount = inventory::Currency(CurrencyObject(i));
                if (!amount)
                    return {};
                read.push_back(*amount);
            }
            return read;
        }

        // Game thread. Sets a currency to `value` whole units, or adds `value` to it down to none, then reads it back.
        void ChangeCurrency(size_t index, double value, bool add)
        {
            const auto currency = CurrencyObject(index);
            const auto now = inventory::Currency(currency);
            if (!now)
                return;
            const double was = static_cast<double>(*now) / Hundredths;
            const double wanted = add ? std::max(was + value, 0.0) : std::clamp(value, 0.0, MostCurrency);
            if (wanted == was || !inventory::AdjustCurrency(currency, static_cast<float>(wanted - was)))
                return;
            log::Info("currency: {} went from {} to {}, the game's table holds {} hundredths", Currencies[index].name,
                Amount(*now), wanted, inventory::Currency(currency).value_or(-1));
            nextRead = 0;
        }

        // Game thread, while the tab shows.
        void Watch()
        {
            const uint64_t now = GetTickCount64();
            if (!shelf->Listed() || now < nextRead)
                return;
            nextRead = now + 1000;
            auto boxes = ReadAll();
            auto read = ReadAmounts();
            // Once, so what the tab shows can be checked against the game.
            static bool logged = false;
            if (!logged && !boxes.empty())
            {
                logged = true;
                std::string summary;
                for (const auto& box : boxes)
                    summary += std::format("{}{} {}/{}", summary.empty() ? "" : ", ", box.name, box.stacks.size(), box.items);
                for (size_t i = 0; i < read.size(); ++i)
                    summary += std::format(", {} {}", Currencies[i].name, Amount(read[i]));
                log::Info("inventory tab first read, stacks/items: {}", summary);
            }

            std::vector<browse::Entry> list;
            std::unordered_map<uint64_t, Listed> stacks;
            for (auto& box : boxes)
            {
                auto known = std::ranges::find(boxKeys, box.key);
                if (known == boxKeys.end())
                    known = boxKeys.insert(boxKeys.end(), box.key);
                const auto number = static_cast<uint64_t>(known - boxKeys.begin()) + 1;
                const auto holds = box.items == 1 ? std::string("1 item") : std::format("{} items", box.items);
                for (size_t i = 0; i < box.stacks.size(); ++i)
                {
                    auto& stack = box.stacks[i];
                    browse::Entry entry;
                    entry.key = KeyOf(number, i);
                    entry.name = stack.target.name;
                    entry.detail = std::move(stack.value);
                    entry.about = std::format("{} {} there.", box.in, holds);
                    entry.category = box.place;
                    // A place with one container of its own name needs no heading.
                    if (box.name != PlaceNames[box.place])
                        entry.group = box.name;
                    entry.values[0] = static_cast<float>(stack.target.count);
                    stacks.emplace(entry.key, Listed{std::move(stack.target), box.name, box.editable, box.locker});
                    list.push_back(std::move(entry));
                }
            }
            for (size_t i = 0; i < read.size(); ++i)
            {
                browse::Entry entry;
                entry.key = KeyOf(CurrencyBox, i);
                entry.name = Currencies[i].name;
                entry.detail = Amount(read[i]);
                entry.about = std::format("{} Add and Take move 100 at a time.", Currencies[i].help);
                entry.category = CurrencyPlace;
                entry.values[0] = static_cast<float>(read[i] / Hundredths);
                list.push_back(std::move(entry));
            }
            {
                std::scoped_lock guard(lock);
                listed = std::move(stacks);
                amounts = std::move(read);
            }
            shelf->Set(std::move(list));
        }

        // Game thread. The stack's container, slot and items, or nothing once it has changed since it was read.
        struct Live
        {
            ue::UObject* container;
            ue::UObject* slot;
            std::vector<ue::UObject*> items;
        };
        std::optional<Live> Resolve(const Target& target)
        {
            const auto container = target.container.Get();
            const auto slot = target.slot.Get();
            if (!container || !slot || game::Return<ue::UObject*>(slot, "GetContainer", {}).value_or(nullptr) != container)
                return std::nullopt;
            const auto list = game::Read<ue::TArray<ue::UObject*>>(slot, "ItemSlot", "Items");
            if (!list || !list->Data || list->Num <= 0 || !list->Data[0] ||
                game::Read<ue::UObject*>(list->Data[0], "ItemInstance", "Archetype").value_or(nullptr) != target.archetype)
                return std::nullopt;
            return Live{container, slot, {list->Data, list->Data + list->Num}};
        }

        // Game thread. Brings the stack to `wanted(count, capacity)` items. It never grows past what its slot holds, and
        // story items and the one in your hands never come out. False when nothing changed.
        bool Change(const Target& target, const std::function<int32_t(int32_t, int32_t)>& wanted)
        {
            const auto live = Resolve(target);
            if (!live)
                return false;
            const auto [container, slot, items] = *live;
            const auto count = static_cast<int32_t>(items.size());
            const int32_t capacity = game::Return<int32_t>(slot, "GetCapacity", {}).value_or(count);
            const int32_t goal = std::max(wanted(count, capacity), 0);

            // The slot still takes more once it holds more than its capacity, so the limit is kept here.
            int32_t added = 0;
            for (int32_t now = count; now < std::min(goal, capacity); ++now)
            {
                const auto item = inventory::NewItem(target.archetype);
                if (!item || !game::Return<bool>(slot, "AddItem", [item](game::Params& params) {
                        return params.Set<ue::UObject*>("Item", item);
                    }).value_or(false))
                    break;
                ++added;
            }
            int32_t removed = 0;
            const auto held = inventory::Held();
            for (auto item = items.rbegin(); item != items.rend() && count - removed > goal; ++item)
                if (*item != held && !inventory::IsStory(*item))
                    removed += inventory::RemoveItem(container, *item);
            if (!added && !removed)
                return false;
            log::Info("inventory: {} went from {} to {}", target.name, count, count + added - removed);
            nextRead = 0;
            return true;
        }

        // In the order of inventory::Gauge.
        constexpr float inventory::State::*GaugeFields[] = {&inventory::State::durability, &inventory::State::health,
            &inventory::State::fuel, &inventory::State::charge};
        constexpr const char* GaugeNames[] = {"durability", "health", "fuel", "charge"};
        constexpr const char* GaugeLabels[] = {"Durability %", "Health %", "Fuel %", "Charge %"};

        // Game thread. Sets each state on every item in the stack, then reads the first back through the game's getter.
        void SetStates(const Target& target, const std::vector<std::pair<inventory::Gauge, float>>& states)
        {
            const auto live = Resolve(target);
            if (!live)
                return;
            for (const auto& [gauge, fraction] : states)
            {
                int32_t set = 0;
                for (const auto item : live->items)
                    set += inventory::SetState(item, gauge, fraction);
                // Repair asks for both, and most items have only one.
                if (!set)
                    continue;
                const auto now = inventory::ReadState(live->items.front());
                log::Info("inventory: set {} {} of {} to {:.0f}%, the game reads {:.0f}%", set, target.name,
                    GaugeNames[static_cast<size_t>(gauge)], fraction * 100, now.*GaugeFields[static_cast<size_t>(gauge)] * 100);
            }
            nextRead = 0;
        }

        // A number from 0 to 100 typed in a field, with or without a % after it.
        std::optional<float> Percent(std::string text)
        {
            while (!text.empty() && (text.back() == '%' || text.back() == ' '))
                text.pop_back();
            float value = 0;
            const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
            if (text.empty() || error != std::errc{} || end != text.data() + text.size())
                return std::nullopt;
            return std::clamp(value, 0.0f, 100.0f);
        }

        // Any thread. The stack an entry stands for, when it's still listed.
        std::optional<Listed> Find(uint64_t key)
        {
            std::scoped_lock guard(lock);
            const auto found = listed.find(key);
            return found == listed.end() ? std::nullopt : std::optional(found->second);
        }

        // Any thread. The stack the rows under the actions are for.
        Listed Selected()
        {
            std::scoped_lock guard(lock);
            return selected;
        }

        // How many of a currency one Add or Take moves.
        constexpr double CurrencyStep = 100;
        constexpr int MostAtOnce = 10;

        // Game thread.
        browse::Outcome Add(const browse::Entry& entry, int count)
        {
            if (const auto currency = CurrencyOf(entry.key))
            {
                ChangeCurrency(*currency, CurrencyStep * (count == browse::Max ? MostAtOnce : count), true);
                return {};
            }
            const auto found = Find(entry.key);
            if (!found)
                return {"That stack is gone", true};
            if (found->target.capacity <= 1)
                return {"It doesn't stack", true};
            const bool changed = Change(found->target,
                [count](int32_t now, int32_t capacity) { return count == browse::Max ? capacity : now + count; });
            return changed ? browse::Outcome() : browse::Outcome("The stack is full", true);
        }

        // Game thread. One always stays, so a whole stack only goes through Remove Stack, which asks first.
        browse::Outcome Take(const browse::Entry& entry, int count)
        {
            if (const auto currency = CurrencyOf(entry.key))
            {
                ChangeCurrency(*currency, -CurrencyStep * (count == browse::Max ? MostAtOnce : count), true);
                return {};
            }
            const auto found = Find(entry.key);
            if (!found)
                return {"That stack is gone", true};
            if (found->target.story)
                return {"A story item stays", true};
            if (found->target.held)
                return {"Put it away first", true};
            const bool changed = Change(found->target,
                [count](int32_t now, int32_t) { return count == browse::Max ? 1 : std::max(now - count, 1); });
            return changed ? browse::Outcome() : browse::Outcome("Only one left", true);
        }

        // Render thread. The rows for one entry, only what it holds.
        std::vector<Feature*> More(const browse::Entry& entry)
        {
            std::scoped_lock guard(lock);
            if (const auto currency = CurrencyOf(entry.key))
            {
                selectedCurrency = *currency;
                return {amountRow.get()};
            }
            const auto found = listed.find(entry.key);
            if (found == listed.end() || !found->second.editable)
                return {};
            selected = found->second;
            const auto& target = selected.target;
            std::vector<Feature*> rows;
            if (target.capacity > 1)
                rows.push_back(countRow.get());
            if (target.state.durability >= 0 || target.state.health >= 0)
                rows.push_back(repairRow.get());
            for (size_t gauge = 0; gauge < std::size(gaugeRows); ++gauge)
                if (target.state.*GaugeFields[gauge] >= 0)
                    rows.push_back(gaugeRows[gauge].get());
            removeRow->SetLabel(target.capacity > 1 ? "Remove Stack" : "Remove");
            rows.push_back(removeRow.get());
            sortRow->SetLabel("Sort " + selected.box);
            emptyRow->SetLabel("Empty " + selected.box);
            rows.push_back(sortRow.get());
            rows.push_back(emptyRow.get());
            return rows;
        }

        // Before the first frame. The rows More hands out, each for whichever stack is selected.
        void MakeRows()
        {
            countRow = std::make_unique<TextField>("items.stash.count", "Count", "How many are in the stack.",
                [] { return std::to_string(Selected().target.count); },
                [](std::string text) {
                    int32_t wanted = 0;
                    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), wanted);
                    // Below 1 would take the whole stack without asking.
                    if (error == std::errc{} && end == text.data() + text.size() && wanted >= 1)
                        PostJob([target = Selected().target, wanted] { Change(target, [wanted](int32_t, int32_t) { return wanted; }); });
                });
            repairRow = NewJobButton("items.stash.repair", "Repair", "Durability and health back to full.", [] {
                PostJob([target = Selected().target] {
                    SetStates(target, {{inventory::Gauge::Durability, 1.0f}, {inventory::Gauge::Health, 1.0f}});
                });
            });
            repairRow->block = [] {
                const auto state = Selected().target.state;
                const auto worn = [](float value) { return value >= 0 && value < 0.995f; };
                return worn(state.durability) || worn(state.health) ? std::string{} : std::string("Good as new");
            };
            for (size_t i = 0; i < std::size(gaugeRows); ++i)
                gaugeRows[i] = std::make_unique<TextField>(std::format("items.stash.{}", GaugeNames[i]), GaugeLabels[i],
                    "Type a number from 0 to 100.",
                    [i] { return std::format("{:.0f}", Selected().target.state.*GaugeFields[i] * 100); },
                    [i](std::string text) {
                        if (const auto percent = Percent(text))
                            PostJob([target = Selected().target, i, percent] {
                                SetStates(target, {{static_cast<inventory::Gauge>(i), *percent / 100}});
                            });
                    });
            removeRow = NewJobButton("items.stash.remove", "Remove Stack", "Deletes the whole stack.", [] {
                PostJob([target = Selected().target] { Change(target, [](int32_t, int32_t) { return 0; }); });
            });
            removeRow->block = []() -> std::string {
                const auto target = Selected().target;
                if (target.story)
                    return "A story item stays";
                return target.held ? "Put it away first" : std::string{};
            };
            removeRow->ask = [] {
                const auto target = Selected().target;
                return target.count > 1 ? std::format("Deletes all {} {}. It can't be undone and stays in your save.", target.count, target.name)
                                        : std::format("Deletes the {}. It can't be undone and stays in your save.", target.name);
            };
            removeRow->icon = ui::icons::Icon::Deny;
            sortRow = NewJobButton("items.stash.sort", "Sort", "Sorts it the way the game does.", [] {
                PostJob([weak = Selected().target.container] {
                    if (const auto found = weak.Get(); found && game::Call(found, "Sort"))
                        nextRead = 0;
                });
            });
            emptyRow = NewJobButton("items.stash.empty", "Empty", "Deletes all but story items.", [] {
                PostJob([weak = Selected().target.container] {
                    const auto emptied = weak.Get() ? inventory::Empty(weak.Get()) : std::nullopt;
                    if (!emptied)
                        return;
                    nextRead = 0;
                    auto message = L"Removed " + std::to_wstring(emptied->removed) + L" items";
                    if (emptied->kept)
                        message += L". Kept " + std::to_wstring(emptied->kept) + L" you need";
                    Tell(message);
                });
            });
            emptyRow->confirm = "Deletes everything here but story items and what you hold. It can't be undone and stays "
                                "in your save.";
            amountRow = std::make_unique<TextField>("items.stash.amount", "Set Amount", "Type how much you want.",
                [] {
                    std::scoped_lock guard(lock);
                    return selectedCurrency < amounts.size() ? Amount(amounts[selectedCurrency]) : std::string{};
                },
                [](std::string text) {
                    double wanted = 0;
                    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), wanted);
                    if (error != std::errc{} || end != text.data() + text.size())
                        return;
                    size_t index = 0;
                    {
                        std::scoped_lock guard(lock);
                        index = selectedCurrency;
                    }
                    PostJob([index, wanted] { ChangeCurrency(index, wanted, false); });
                });
        }

        // Any thread. An entry's picture.
        bool Art(uint64_t key, xt::ui::icons::Image& image)
        {
            if (const auto currency = CurrencyOf(key))
                return *currency < std::size(Currencies) && ui::icons::Art(ui::icons::Item(Currencies[*currency].icon), image);
            const auto found = Find(key);
            return found && ui::icons::Art(found->target.icon, image);
        }
    }

    void AddTab(catalog::Page& page)
    {
        emptyAll = PostButton("items.kits.clear", "Empty All Lockers", "Deletes all but story items.", &game::HasInventoryManager,
            &ClearLockers);
        emptyAll->confirm = "Deletes everything in your garage lockers except story items. It can't be undone and stays in "
                            "your save.";
        emptyAll->icon = ui::icons::Icon::Deny;
        MakeRows();

        shelf = catalog::Make<Browser>("items.stash", "Inventory", "What you carry and what you store.");
        for (size_t i = 0; i < std::size(PlaceNames); ++i)
            shelf->categories.push_back({PlaceNames[i], PlaceGlyphs[i], PlaceTones[i]});
        shelf->columns = {{"Count", "", [](float value) { return std::format("{:.0f}", value); }}};
        shelf->primary = {"Add", &Add, MostAtOnce, "", "More in the stack. Max fills it.", true};
        shelf->secondary = {"Take", &Take, 1, "", "Fewer in the stack. One always stays."};
        // Your hands and the parts lockers are only shown.
        shelf->lock = [](const browse::Entry& entry) {
            if (CurrencyOf(entry.key))
                return std::string{};
            const auto found = Find(entry.key);
            return found && !found->editable ? std::string("Only shown here") : std::string{};
        };
        shelf->more = &More;
        shelf->art = &Art;
        shelf->extras = {emptyAll};
        catalog::AddBrowser(page, "Inventory", shelf);
        Lock(*shelf);
        ticker::WhileMenuOpen(&Watch);
    }
}
