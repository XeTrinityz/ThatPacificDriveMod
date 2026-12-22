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

namespace tpdm::pages::stash
{
    namespace
    {
        // What a stack's row acts on, as last read.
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

        // In the order of the Place row. Your hands show with the backpack, and every garage locker together.
        enum Place
        {
            Backpack,
            Trunk,
            Lockers,
            PartsLockers,
            CurrencyPlace,
        };
        constexpr const char* PlaceNames[] = {"Backpack", "Trunk", "Garage Lockers", "Parts Lockers", "Currencies"};
        constexpr const char* Nothing[] = {"Nothing in your backpack", "Nothing in the trunk", "Nothing in the garage lockers",
            "Nothing in the parts lockers", "Load a save first"};
        static_assert(std::size(PlaceNames) == CurrencyPlace + 1 && std::size(Nothing) == CurrencyPlace + 1);

        // One place items are kept, as last read.
        struct Box
        {
            Place place;
            std::string key;
            std::string name;
            // The help its rows show.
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
        // In the order the Currencies section lists them. The names are the game's own.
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

        // What the game thread read last, for the menu.
        std::mutex lock;
        std::vector<Box> latest;
        // Each currency's amount, empty before a save is loaded.
        std::vector<int64_t> amounts;
        uint64_t version = 0;
        // When the menu last listed the tab. Reading stops a second after it stops.
        std::atomic<uint64_t> askedAt = 0;
        // Game thread.
        uint64_t nextRead = 0;

        // A stack's row and its options.
        struct StackRows
        {
            std::shared_ptr<Target> target = std::make_shared<Target>();
            std::unique_ptr<Readout> row;
            std::unique_ptr<TextField> count;
            std::unique_ptr<Button> add;
            std::unique_ptr<Button> fill;
            std::unique_ptr<Button> take;
            std::unique_ptr<Button> remove;
            std::unique_ptr<Button> repair;
            // In the order of inventory::Gauge.
            std::unique_ptr<TextField> gauges[4];
        };

        // A box's rows, made the first time it shows. Kept for as long as the menu runs, since it may still hold them.
        struct BoxRows
        {
            std::shared_ptr<engine::Weak> container = std::make_shared<engine::Weak>();
            std::unique_ptr<Readout> count;
            std::unique_ptr<Group> tidy;
            std::unique_ptr<Button> sort;
            std::unique_ptr<Button> empty;
            std::deque<StackRows> stacks;
        };

        // A currency's row and its options.
        struct CurrencyRows
        {
            std::unique_ptr<Readout> row;
            std::unique_ptr<TextField> set;
            std::unique_ptr<Button> add;
            int64_t amount = 0;
        };

        // Render thread.
        std::array<CurrencyRows, std::size(Currencies)> currencyRows;
        std::map<std::string, BoxRows> pool;
        std::vector<catalog::Section> sections;
        uint64_t built = 0;
        Button* emptyAll = nullptr;
        Choice* placeRow = nullptr;
        // Says why the list under Find is empty, since the tab's own message only shows with no rows at all.
        std::unique_ptr<Readout> nothingRow;
        // What the Search row holds, and lower case for matching.
        std::string typed;
        std::string search;
        // What the sections were last built for.
        int builtPlace = -1;
        std::string builtSearch;

        std::string Lower(std::string_view text)
        {
            std::string out(text);
            for (auto& c : out)
                c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            return out;
        }

        // A stack's count and the state of its first item, like "x3, Durability 80%".
        std::string Describe(int32_t count, const inventory::State& state)
        {
            std::string text = count > 1 ? std::format("x{}", count) : std::string{};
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
                box.stacks.push_back({Describe(items->Num, target.state), std::move(target)});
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
            Alert(message);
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

        // Game thread. Sets a currency to `value` whole units, or adds `value` to it, then reads it back.
        void ChangeCurrency(size_t index, double value, bool add)
        {
            const auto currency = CurrencyObject(index);
            const auto now = inventory::Currency(currency);
            if (!now)
                return;
            const double was = static_cast<double>(*now) / Hundredths;
            const double wanted = add ? was + value : std::clamp(value, 0.0, MostCurrency);
            if (wanted == was || !inventory::AdjustCurrency(currency, static_cast<float>(wanted - was)))
                return;
            log::Info("currency: {} went from {} to {}, the game's table holds {} hundredths", Currencies[index].name,
                Amount(*now), wanted, inventory::Currency(currency).value_or(-1));
            nextRead = 0;
        }

        // Game thread, while the menu is open.
        void Watch()
        {
            const uint64_t now = GetTickCount64();
            if (now - askedAt > 1000 || now < nextRead)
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
            std::scoped_lock guard(lock);
            latest = std::move(boxes);
            amounts = std::move(read);
            ++version;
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
        // story items and the one in your hands never come out.
        void Change(const Target& target, const std::function<int32_t(int32_t, int32_t)>& wanted)
        {
            const auto live = Resolve(target);
            if (!live)
                return;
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
                return;
            log::Info("inventory: {} went from {} to {}", target.name, count, count + added - removed);
            nextRead = 0;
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

        void Post(const std::shared_ptr<Target>& target, std::function<int32_t(int32_t, int32_t)> wanted)
        {
            gamethread::Post([copy = *target, wanted = std::move(wanted)] { Change(copy, wanted); });
        }

        // Render thread.
        StackRows& NewStackRows(BoxRows& box, const std::string& key, size_t index, const char* in)
        {
            auto& rows = box.stacks.emplace_back();
            const auto id = std::format("items.stash.{}_{}", key, index);
            const auto target = rows.target;
            rows.row = std::make_unique<Readout>(id, std::string{}, in, std::function<std::string()>{});

            rows.count = std::make_unique<TextField>(id + "_count", "Count", "How many are in the stack.",
                [target] { return std::to_string(target->count); },
                [target](std::string text) {
                    int32_t wanted = 0;
                    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), wanted);
                    // Below 1 would take the whole stack without asking.
                    if (error == std::errc{} && end == text.data() + text.size() && wanted >= 1)
                        Post(target, [wanted](int32_t, int32_t) { return wanted; });
                });

            const auto button = [&id, &target](const char* suffix, const char* label, const char* help,
                                    std::function<int32_t(int32_t, int32_t)> wanted) {
                return std::make_unique<Button>(id + suffix, label, help, [target, wanted] { Post(target, wanted); });
            };
            const auto full = [target] { return target->count >= target->capacity ? std::string("The stack is full") : std::string{}; };
            const auto kept = [target]() -> std::string {
                if (target->story)
                    return "A story item stays";
                return target->held ? "Put it away first" : std::string{};
            };
            rows.add = button("_add", "Add One", "One more in the stack.", [](int32_t count, int32_t) { return count + 1; });
            rows.add->block = full;
            rows.fill = button("_fill", "Fill the Stack", "As many as the stack holds.", [](int32_t, int32_t capacity) { return capacity; });
            rows.fill->block = full;
            rows.take = button("_take", "Remove One", "One less in the stack.", [](int32_t count, int32_t) { return count - 1; });
            rows.take->block = Also(kept, [target] { return target->count <= 1 ? std::string("Only one left") : std::string{}; });
            rows.remove = button("_remove", "Remove Stack", "Deletes the whole stack.", [](int32_t, int32_t) { return 0; });
            rows.remove->block = kept;
            rows.repair = std::make_unique<Button>(id + "_repair", "Repair", "Durability and health back to full.", [target] {
                gamethread::Post([copy = *target] {
                    SetStates(copy, {{inventory::Gauge::Durability, 1.0f}, {inventory::Gauge::Health, 1.0f}});
                });
            });
            rows.repair->block = [target] {
                const auto& state = target->state;
                const auto worn = [](float value) { return value >= 0 && value < 0.995f; };
                return worn(state.durability) || worn(state.health) ? std::string{} : std::string("Good as new");
            };
            for (size_t i = 0; i < std::size(rows.gauges); ++i)
                rows.gauges[i] = std::make_unique<TextField>(std::format("{}_{}", id, GaugeNames[i]), GaugeLabels[i],
                    "Type a number from 0 to 100.",
                    [target, i] { return std::format("{:.0f}", target->state.*GaugeFields[i] * 100); },
                    [target, i](std::string text) {
                        if (const auto percent = Percent(text))
                            gamethread::Post([copy = *target, i, percent] {
                                SetStates(copy, {{static_cast<inventory::Gauge>(i), *percent / 100}});
                            });
                    });
            rows.remove->ask = [target] {
                return target->count > 1 ? std::format("Deletes all {} {}. It can't be undone and stays in your save.", target->count, target->name)
                                         : std::format("Deletes the {}. It can't be undone and stays in your save.", target->name);
            };
            return rows;
        }

        // Render thread.
        BoxRows& Rows(const Box& box)
        {
            auto& rows = pool[box.key];
            if (rows.count)
                return rows;
            const auto id = std::format("items.stash.{}", box.key);
            rows.count = std::make_unique<Readout>(id, box.name, box.in, std::function<std::string()>{});
            const auto container = rows.container;
            rows.sort = std::make_unique<Button>(id + "_sort", "Sort", "Sorts it the way the game does.", [container] {
                gamethread::Post([weak = *container] {
                    if (const auto found = weak.Get(); found && game::Call(found, "Sort"))
                        nextRead = 0;
                });
            });
            rows.empty = std::make_unique<Button>(id + "_empty", "Empty", "Deletes all but story items.", [container] {
                gamethread::Post([weak = *container] {
                    const auto emptied = weak.Get() ? inventory::Empty(weak.Get()) : std::nullopt;
                    if (!emptied)
                        return;
                    nextRead = 0;
                    auto message = L"Removed " + std::to_wstring(emptied->removed) + L" items";
                    if (emptied->kept)
                        message += L". Kept " + std::to_wstring(emptied->kept) + L" you need";
                    Alert(message);
                });
            });
            rows.empty->confirm = "Deletes everything here but story items and what you hold. It can't be undone and stays "
                                  "in your save.";
            rows.tidy = std::make_unique<Group>(id + "_tidy", "Sort or Empty", "Sorts it, or deletes what's in it.");
            rows.tidy->icon = ui::icons::Icon::Container;
            return rows;
        }

        // Render thread. The place picked, one section for each of its boxes that holds something. A search looks
        // through every place instead.
        const std::vector<catalog::Section>& Sections()
        {
            askedAt = GetTickCount64();
            std::vector<Box> boxes;
            std::vector<int64_t> held;
            const int picked = placeRow->Index();
            {
                std::scoped_lock guard(lock);
                if (version == built && picked == builtPlace && search == builtSearch)
                    return sections;
                built = version;
                boxes = latest;
                held = amounts;
            }
            builtPlace = picked;
            builtSearch = search;
            sections.clear();
            if (search.empty() && picked == CurrencyPlace && held.size() == currencyRows.size())
            {
                auto& section = sections.emplace_back(NewSection("Currencies", nullptr, {}));
                for (size_t i = 0; i < held.size(); ++i)
                {
                    currencyRows[i].amount = held[i];
                    currencyRows[i].row->Set(Amount(held[i]));
                    section.rows.push_back(currencyRows[i].row.get());
                }
            }
            for (const auto& box : boxes)
            {
                const auto matches = [](const Stack& stack) { return Lower(stack.target.name).find(search) != std::string::npos; };
                if (box.stacks.empty() || (search.empty() && box.place != picked) ||
                    (!search.empty() && std::ranges::none_of(box.stacks, matches)))
                    continue;
                auto& rows = Rows(box);
                *rows.container = box.container;
                rows.count->Set(box.items == 1 ? std::string("1 item") : std::format("{} items", box.items));
                auto& section = sections.emplace_back(NewSection(box.name, rows.count.get(), {}));
                if (box.editable && search.empty())
                {
                    rows.sort->SetLabel("Sort " + box.name);
                    rows.empty->SetLabel("Empty " + box.name);
                    rows.tidy->options = {rows.sort.get(), rows.empty.get()};
                    if (box.locker)
                        rows.tidy->options.push_back(emptyAll);
                    section.rows.push_back(rows.tidy.get());
                }
                for (size_t i = 0; i < box.stacks.size(); ++i)
                {
                    while (rows.stacks.size() <= i)
                        NewStackRows(rows, box.key, rows.stacks.size(), box.in);
                    auto& stack = rows.stacks[i];
                    const auto& read = box.stacks[i];
                    if (!search.empty() && !matches(read))
                        continue;
                    *stack.target = read.target;
                    stack.row->SetLabel(read.target.name);
                    stack.row->icon = read.target.icon;
                    stack.row->Set(read.value);
                    // Only what the item holds.
                    std::vector<Feature*> options;
                    if (box.editable)
                    {
                        const auto& state = read.target.state;
                        if (read.target.capacity > 1)
                            options = {stack.count.get(), stack.add.get(), stack.fill.get(), stack.take.get()};
                        if (state.durability >= 0 || state.health >= 0)
                            options.push_back(stack.repair.get());
                        for (size_t gauge = 0; gauge < std::size(stack.gauges); ++gauge)
                            if (state.*GaugeFields[gauge] >= 0)
                                options.push_back(stack.gauges[gauge].get());
                        options.push_back(stack.remove.get());
                    }
                    stack.row->options = std::move(options);
                    stack.remove->SetLabel(read.target.capacity > 1 ? "Remove Stack" : "Remove");
                    section.rows.push_back(stack.row.get());
                }
            }
            if (sections.empty() && game::HasPlayer())
            {
                nothingRow->SetLabel(search.empty() ? Nothing[picked] : "Nothing by that name");
                sections.push_back(NewSection(search.empty() ? PlaceNames[picked] : "Search", nullptr, {nothingRow.get()}));
            }
            return sections;
        }
    }

    void AddTab(catalog::Page& page)
    {
        auto& tab = catalog::AddTab(page, "Inventory");
        emptyAll = PostButton("items.kits.clear", "Empty All Lockers", "Deletes all but story items.", &game::HasInventoryManager,
            &ClearLockers);
        emptyAll->confirm = "Deletes everything in your garage lockers except story items. It can't be undone and stays in "
                            "your save.";
        emptyAll->icon = ui::icons::Icon::Deny;

        for (size_t i = 0; i < currencyRows.size(); ++i)
        {
            auto& rows = currencyRows[i];
            const auto& info = Currencies[i];
            const auto id = std::format("items.currency.{}", info.key);
            rows.row = std::make_unique<Readout>(id, info.name, info.help, std::function<std::string()>{});
            rows.row->icon = ui::icons::Item(info.icon);
            rows.set = std::make_unique<TextField>(id + "_set", "Set Amount", "Type how much you want.",
                [&rows] { return Amount(rows.amount); },
                [i](std::string text) {
                    double wanted = 0;
                    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), wanted);
                    if (error == std::errc{} && end == text.data() + text.size())
                        gamethread::Post([i, wanted] { ChangeCurrency(i, wanted, false); });
                });
            // The first keeps the id of the kit that gave 100 of each energy.
            rows.add = std::make_unique<Button>(i == 0 ? std::string("items.kits.energy") : id + "_add", "Add 100",
                "100 more of it.", [i] { gamethread::Post([i] { ChangeCurrency(i, 100, true); }); });
            rows.row->options = {rows.set.get(), rows.add.get()};
        }
        auto* find = catalog::Make<TextField>("items.stash.search", "Search", "Finds items by name, in every place.",
            [] { return typed; },
            [](std::string text) {
                search = Lower(text);
                typed = std::move(text);
            });
        find->blank = true;
        placeRow = catalog::Make<Choice>("items.stash.place", "Place", "Which place the list shows.",
            std::vector<std::string>(std::begin(PlaceNames), std::end(PlaceNames)));
        placeRow->saved = false;
        placeRow->preference = true;
        find->icon = ui::icons::Icon::Search;
        placeRow->icon = ui::icons::Icon::Storage;
        catalog::Add(tab, "Find", {find, placeRow});

        nothingRow = std::make_unique<Readout>("items.stash.nothing", std::string{}, "Pick another place or search.",
            std::function<std::string()>{});
        nothingRow->icon = ui::icons::Icon::NoBag;
        tab.more = &Sections;
        ticker::WhileMenuOpen(&Watch);
    }
}
