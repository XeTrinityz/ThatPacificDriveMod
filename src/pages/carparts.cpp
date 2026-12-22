#include "pages/carparts.h"

#include <algorithm>
#include <atomic>
#include <charconv>
#include <cstdint>
#include <format>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>
#include <windows.h>

#include "core/engine.h"
#include "core/gamethread.h"
#include "core/reflect.h"
#include "game/game.h"
#include "game/inventory.h"
#include "game/travel.h"
#include "game/world.h"
#include "pages/builds.h"
#include "pages/common.h"
#include "pages/picker.h"
#include "tpdm.h"
#include "ui/icons.h"
#include "xt/core/log.h"
#include "xt/features/browser.h"
#include "xt/features/catalog.h"
#include "xt/features/ticker.h"

namespace tpdm::pages::carparts
{
    namespace
    {
        using xt::Browser;
        namespace browse = xt::browse;

        constexpr const char* Manager = "BP_CarManager_C";

        // The categories the slots go under, in the order the tab lists them.
        constexpr const char* Groups[] = {"Engine and Wheels", "Body", "Bumpers and Lights", "Racks and Gadgets"};
        constexpr const char* GroupGlyphs[] = {"engine", "car", "headlight", "saddlebag"};
        constexpr const char* GroupTones[] = {"amber", "blue", "cyan", "emerald"};
        static_assert(std::size(GroupGlyphs) == std::size(Groups) && std::size(GroupTones) == std::size(Groups));

        int GroupOf(std::string_view tag)
        {
            if (tag.starts_with("Car.Equip.Essentials."))
                return 0;
            if (tag.starts_with("Car.Equip.Body."))
                return 1;
            for (const auto front : {"Car.Equip.Attachments.FrontGrill", "Car.Equip.Attachments.RearTow", "Car.Equip.Attachments.HeadLight"})
                if (tag.starts_with(front))
                    return 2;
            return 3;
        }

        uint64_t KeyOf(ue::FName name)
        {
            return static_cast<uint64_t>(static_cast<uint32_t>(name.ComparisonIndex)) << 32 | name.Number;
        }

        using Icon = ui::icons::Icon;

        // A kind of part that fits a slot.
        struct Part
        {
            ue::UObject* kind = nullptr;
            std::string name;
            Icon icon{};
        };
        using Parts = std::vector<Part>;

        // A slot as last read.
        struct Slot
        {
            ue::FName tag{};
            std::string text;
            std::string name;
            int group = 0;
            // The kind of part fitted, only compared off the game thread, and its name. Null when it's empty.
            ue::UObject* kind = nullptr;
            std::string part;
            Icon icon{};
            float health = -1;
            bool wheel = false;
            bool flat = false;
            int32_t curable = 0;
            // The car can't do without a part here.
            bool critical = false;
            // Every kind of part that fits, once it's been worked out.
            Parts fits;
            bool fitsKnown = false;

            // Something here can be changed: the part has health, or another part fits. A slot like Left Dash has
            // neither.
            bool Editable() const
            {
                return (kind && health >= 0) || std::ranges::any_of(fits, [this](const Part& fit) { return fit.kind != kind; });
            }
        };

        // A fitted part's health and state, like "85%  Flat".
        std::string Describe(const Slot& slot)
        {
            std::string text = slot.health >= 0 ? std::format("{:.0f}%", slot.health * 100) : std::string{};
            if (slot.flat)
                text += text.empty() ? "Flat" : "  Flat";
            return text;
        }

        // An entry of the tab: a part in a slot it fits. `slot` is the slot as last read, without its list of fits.
        struct Listed
        {
            Slot slot;
            Part part;
            bool fitted = false;
        };

        // What the game thread read last. Under `lock`, since the menu and the art read it too.
        std::mutex lock;
        std::vector<Slot> latest;
        // By entry key.
        std::unordered_map<uint64_t, Listed> listed;
        // The entry the rows under the actions are for.
        Listed selected;
        // When another page last asked for the fitted parts. Reading goes on for a second after.
        std::atomic<uint64_t> askedAt = 0;
        // The slot of the selected entry, for its marker, and when it last was.
        ue::FName marked{};
        std::atomic<uint64_t> markedAt = 0;
        // Game thread.
        uint64_t nextRead = 0;
        std::unordered_map<uint64_t, Parts> fitting;
        // Game thread. Each slot's tag key. Its place here, from 1, goes into its entries' keys.
        std::vector<uint64_t> slotIds;

        Browser* shelf = nullptr;
        // The rows under the actions, for the fitted part that's selected.
        std::unique_ptr<Button> repairRow;
        std::unique_ptr<TextField> healthRow;
        std::unique_ptr<Toggle> flatRow;
        std::unique_ptr<Button> cureRow;

        // Game thread. A slot's name and whether the game lets you swap its part, from its own slot data. Read once per
        // slot, since neither changes.
        struct Known
        {
            std::string name;
            bool shown = false;
        };
        const Known& Know(ue::UObject* manager, ue::FName tag)
        {
            static std::unordered_map<uint64_t, Known> known;
            if (const auto found = known.find(KeyOf(tag)); found != known.end())
                return found->second;
            Known slot;
            const auto data = game::Return<ue::UObject*>(manager, "GetEquipmentData",
                [tag](game::Params& params) { return params.Set("Slot", tag); }, "Data").value_or(nullptr);
            // Slots with no data, like the brakes or the chassis, aren't in the game's own car screen either.
            if (data)
            {
                slot.shown = game::Read<bool>(data, "EquipmentSlotData_C", "AllowPartSwap").value_or(false);
                if (const auto text = game::Read<ue::FText>(data, "EquipmentSlotData_C", "SlotName"))
                    slot.name = game::TextString(*text);
            }
            if (slot.name.empty())
                slot.name = engine::Name(tag);
            return known.emplace(KeyOf(tag), std::move(slot)).first->second;
        }

        // Game thread. The part fitted in the slot, or null.
        ue::UObject* PartIn(ue::UObject* manager, ue::FName tag)
        {
            ue::UObject* part = nullptr;
            game::Call(
                manager, "GetItemInstanceEquippedInSlot", [tag](game::Params& params) { return params.Set("Slot", tag); },
                [&part](game::Params& params) {
                    if (params.Get<bool>("HasItem").value_or(false))
                        part = params.Get<ue::UObject*>("Instance").value_or(nullptr);
                });
            return part;
        }

        ue::UObject* KindOf(ue::UObject* part)
        {
            return part ? game::Read<ue::UObject*>(part, "ItemInstance", "Archetype").value_or(nullptr) : nullptr;
        }

        // Game thread. The curable status effects on a part, like a flat or cracked glass.
        std::vector<ue::UObject*> Curable(ue::UObject* part)
        {
            std::vector<ue::UObject*> curable;
            if (const auto effects = game::StatusEffectManager(); effects && part)
                game::Call(
                    effects, "GetCurableStatusEffects",
                    [part](game::Params& params) { return params.Set<ue::UObject*>("Instance", part) && params.Set<bool>("IsPlayer", false); },
                    [&curable](game::Params& params) { curable = params.Array<ue::UObject*>("Status_Effects"); });
            return curable;
        }

        // Game thread. The slots the car can't do without, from the car manager's own list.
        std::vector<uint64_t> CriticalSlots(ue::UObject* manager)
        {
            // A TMap<FGameplayTag, UItemArchetype*> element as the engine lays it out.
            struct CriticalPart
            {
                ue::FName slot;
                ue::UObject* part;
                int32_t hashNext;
                int32_t hashIndex;
            };
            static_assert(sizeof(CriticalPart) == 24);
            std::vector<uint64_t> slots;
            if (const auto offset = reflect::Offset(Manager, "CriticalCarEquipment"))
                for (const auto& element : ue::LiveElements<CriticalPart>(manager, static_cast<size_t>(*offset)))
                    slots.push_back(KeyOf(element.slot));
            return slots;
        }

        // Game thread. Every slot the game lets you swap a part in, empty ones too.
        std::vector<Slot> ReadSlots()
        {
            std::vector<Slot> slots;
            const auto manager = game::CarManager();
            if (!manager || !game::Player())
                return slots;
            std::vector<ue::FName> tags;
            game::Call(
                manager, "GetEquipmentSlots", [](game::Params& params) { return params.Set<bool>("Include_Empty", true); },
                [&tags](game::Params& params) { tags = params.Array<ue::FName>("EquipSlots"); });
            const auto critical = CriticalSlots(manager);
            for (const auto tag : tags)
            {
                const auto& known = Know(manager, tag);
                if (!known.shown)
                    continue;
                Slot slot;
                slot.tag = tag;
                slot.text = engine::Name(tag);
                slot.name = known.name;
                slot.group = GroupOf(slot.text);
                slot.wheel = slot.text.starts_with("Car.Equip.Essentials.Wheel");
                slot.critical = std::ranges::find(critical, KeyOf(tag)) != critical.end();
                if (const auto found = fitting.find(KeyOf(tag)); found != fitting.end())
                {
                    slot.fits = found->second;
                    slot.fitsKnown = true;
                }
                if (const auto part = PartIn(manager, tag))
                {
                    slot.kind = KindOf(part);
                    slot.part = inventory::Name(slot.kind);
                    slot.icon = ItemIcon(slot.kind);
                    slot.health = inventory::ReadState(part).health;
                    slot.curable = static_cast<int32_t>(Curable(part).size());
                    if (slot.wheel)
                        slot.flat = game::Return<bool>(manager, "GetPartFlat", [tag](game::Params& params) { return params.Set("Slot", tag); },
                            "Is_Flat").value_or(false);
                }
                slots.push_back(std::move(slot));
            }
            // By heading, then by tag, which keeps the doors together and the wheels in order.
            std::ranges::sort(slots, {}, [](const Slot& slot) { return std::tie(slot.group, slot.text); });
            return slots;
        }

        // Game thread. Works out which parts fit one more slot, a slot a tick, since it asks the game about every part.
        // A part's default item knows the slots it supports.
        void WorkOutFits(const std::vector<ue::FName>& tags)
        {
            const auto utils = game::Defaults("BFL_ItemPropertyUtilityFns_C");
            const auto next = std::ranges::find_if(tags, [](ue::FName tag) { return !fitting.contains(KeyOf(tag)); });
            if (!utils || next == tags.end())
                return;
            const auto parts = picker::CarParts();
            if (parts.empty())
                return;
            Parts fits;
            for (const auto& [kind, name] : parts)
            {
                const auto item = game::Read<ue::UObject*>(kind, "ItemArchetype", "DefaultInstance").value_or(nullptr);
                bool supports = false;
                if (item)
                    game::Call(
                        utils, "GetInstanceSlotData",
                        [item, tag = *next](game::Params& params) {
                            return params.Set("Instance", item) && params.Set("Slot", tag) &&
                                   params.Set<ue::UObject*>("__WorldContext", game::InventoryManager());
                        },
                        [&supports](game::Params& params) { supports = params.Get<bool>("Supports_Slot").value_or(false); });
                if (supports)
                    fits.push_back({kind, name, ItemIcon(kind)});
            }
            fitting.emplace(KeyOf(*next), std::move(fits));
        }

        // The low half of the key of a fitted part that isn't among its slot's fits.
        constexpr uint64_t OddPart = 0xFFFF;

        // Game thread. Every part under each slot it fits, and what's fitted there.
        void List(const std::vector<Slot>& slots)
        {
            std::vector<browse::Entry> list;
            std::unordered_map<uint64_t, Listed> parts;
            for (const auto& read : slots)
            {
                if (!read.Editable())
                    continue;
                auto known = std::ranges::find(slotIds, KeyOf(read.tag));
                if (known == slotIds.end())
                    known = slotIds.insert(slotIds.end(), KeyOf(read.tag));
                const auto number = static_cast<uint64_t>(known - slotIds.begin()) + 1;
                Slot slot = read;
                slot.fits.clear();
                const auto add = [&](uint64_t low, const Part& part) {
                    const bool fitted = part.kind == read.kind;
                    browse::Entry entry;
                    entry.key = number << 32 | low;
                    entry.name = part.name;
                    entry.detail = fitted ? Describe(read) : std::string{};
                    entry.about = std::format("{} {}.", fitted ? "Fitted in" : "Fits", read.name);
                    entry.tags = read.name;
                    entry.category = read.group;
                    entry.group = read.name;
                    entry.state = fitted ? 0 : 1;
                    parts.emplace(entry.key, Listed{slot, part, fitted});
                    list.push_back(std::move(entry));
                };
                bool among = false;
                for (size_t n = 0; n < read.fits.size(); ++n)
                {
                    among = among || read.fits[n].kind == read.kind;
                    add(n + 1, read.fits[n]);
                }
                if (read.kind && !among)
                    add(OddPart, {read.kind, read.part, read.icon});
            }
            {
                std::scoped_lock guard(lock);
                listed = std::move(parts);
            }
            shelf->Set(std::move(list));
        }

        // Game thread, while the menu is open.
        void Watch()
        {
            const uint64_t now = GetTickCount64();
            if (!shelf->Listed() && now - askedAt > 1000)
                return;
            std::vector<ue::FName> tags;
            {
                std::scoped_lock guard(lock);
                for (const auto& slot : latest)
                    tags.push_back(slot.tag);
            }
            WorkOutFits(tags);
            if (now < nextRead)
                return;
            nextRead = now + 1000;
            auto slots = ReadSlots();
            // Once every slot's fits are known, so what the tab shows and hides can be checked against the game.
            static bool logged = false;
            if (!logged && !slots.empty() && std::ranges::all_of(slots, [](const Slot& slot) { return slot.fitsKnown; }))
            {
                logged = true;
                const auto filled = std::ranges::count_if(slots, [](const Slot& slot) { return slot.kind != nullptr; });
                const auto icons = std::ranges::count_if(slots, [](const Slot& slot) { return slot.icon != Icon{}; });
                std::string critical;
                std::string hidden;
                for (const auto& slot : slots)
                {
                    if (slot.critical)
                        critical += (critical.empty() ? "" : ", ") + slot.name;
                    if (!slot.Editable())
                        hidden += (hidden.empty() ? "" : ", ") + slot.name;
                }
                log::Info("parts tab first read: {} slots, {} with a part, {} with an icon, the car needs {}, hidden {}",
                    slots.size(), filled, icons, critical.empty() ? std::string("none of them") : critical,
                    hidden.empty() ? std::string("none") : hidden);
            }
            List(slots);
            std::scoped_lock guard(lock);
            latest = std::move(slots);
        }

        // Game thread. Changes the part in a slot when it still holds the kind it held when read.
        template <class Work>
        void InSlot(ue::FName tag, ue::UObject* kind, Work work)
        {
            const auto manager = game::CarManager();
            const auto part = manager ? PartIn(manager, tag) : nullptr;
            if (!part || KindOf(part) != kind)
                return;
            work(manager, part);
            nextRead = 0;
        }

        // Game thread. The part's actor on the car, or null.
        ue::UObject* ActorIn(ue::UObject* manager, ue::FName tag)
        {
            ue::UObject* actor = nullptr;
            game::Call(
                manager, "GetItemManifestationEquippedInSlot", [tag](game::Params& params) { return params.Set("Slot", tag); },
                [&actor](game::Params& params) {
                    if (params.Get<bool>("HasItem").value_or(false))
                        actor = params.Get<ue::UObject*>("Manifestation").value_or(nullptr);
                });
            return actor;
        }

        // Game thread. The health component on the part's actor, the one the game's own repair goes through.
        ue::UObject* HealthOf(ue::UObject* manager, ue::FName tag)
        {
            static engine::Weak health;
            if (!health.Get())
                health = engine::MakeWeak(engine::FindObject("ItemProperties /Game/Gameplay/Inventory/GenericItemProperties/IP_Health.IP_Health"));
            const auto actor = ActorIn(manager, tag);
            const auto library = game::Defaults("InventoryBlueprintLibrary");
            ue::UObject* component = nullptr;
            if (actor && library && health.Get())
                game::Call(
                    library, "FindPropertyComponent",
                    [actor](game::Params& params) {
                        return params.Set<ue::UObject*>("Target", actor) && params.Set<ue::UObject*>("ItemProperty", health.Get());
                    },
                    [&component](game::Params& params) {
                        if (params.Get<bool>("ReturnValue").value_or(false))
                            component = params.Get<ue::UObject*>("PropertyComponent").value_or(nullptr);
                    });
            return component;
        }

        // Game thread. Heals the part to full, the way the game's repair does, or sets its health to a fraction of its
        // most when `fraction` is 0 or more.
        void Heal(ue::FName tag, ue::UObject* kind, float fraction)
        {
            InSlot(tag, kind, [tag, fraction](ue::UObject* manager, ue::UObject* part) {
                const auto component = HealthOf(manager, tag);
                if (!component)
                    return;
                if (fraction < 0)
                    game::Call(component, "HealDamage",
                        [](game::Params& params) { return params.Set<float>("Amount", 100000.0f) && params.Set<bool>("Force", false); });
                else
                {
                    float most = 0;
                    if (const auto utils = game::Defaults("BFL_ItemPropertyUtilityFns_C"))
                        game::Call(
                            utils, "GetHealth",
                            [part](game::Params& params) {
                                return params.Set<ue::UObject*>("Target", part) &&
                                       params.Set<ue::UObject*>("__WorldContext", game::InventoryManager());
                            },
                            [&most](game::Params& params) { most = params.Get<float>("MaxHealth").value_or(0); });
                    if (most <= 0)
                        return;
                    game::Call(component, "SetHealth", [most, fraction](game::Params& params) { return params.Set("Health", most * fraction); });
                }
                game::Call(manager, "UpdateAggregateHealth");
                log::Info("parts: {} now at {:.0f}% health", inventory::Name(KindOf(part)), inventory::ReadState(part).health * 100);
            });
        }

        // Game thread. Fits a new part of that kind, or takes the part out when `kind` is null, if the slot still holds
        // `was`.
        void Fit(ue::FName tag, ue::UObject* was, ue::UObject* kind)
        {
            const auto manager = game::CarManager();
            const auto container = inventory::Equipped();
            if (!manager || !container || KindOf(PartIn(manager, tag)) != was)
                return;
            const auto slot = game::Return<ue::UObject*>(container, "GetSlot", [tag](game::Params& params) { return params.Set("Slot", tag); })
                                  .value_or(nullptr);
            const auto item = kind ? inventory::NewItem(kind) : nullptr;
            if (!slot || (kind && !item))
                return;
            const bool done = inventory::Swap(container, tag, slot, item);
            log::Info("parts: {} in {} {}", kind ? inventory::Name(kind) : std::string("nothing"), engine::Name(tag),
                done ? "fitted" : "refused");
            if (!done)
                Alert(L"The slot won't take that part");
            nextRead = 0;
        }

        constexpr const char* Gone = "The old part is destroyed. This stays in your save.";

        // Any thread. The part in a slot an entry stands for, when it's still listed.
        std::optional<Listed> Find(uint64_t key)
        {
            std::scoped_lock guard(lock);
            const auto found = listed.find(key);
            return found == listed.end() ? std::nullopt : std::optional(found->second);
        }

        // Any thread. The fitted part the rows under the actions are for.
        Slot Selected()
        {
            std::scoped_lock guard(lock);
            return selected.slot;
        }

        // Game thread.
        browse::Outcome FitEntry(const browse::Entry& entry, int)
        {
            const auto found = Find(entry.key);
            if (!found)
                return {"That part is gone", true};
            if (found->fitted)
                return {"Already fitted", true};
            return Heard([&found] { Fit(found->slot.tag, found->slot.kind, found->part.kind); });
        }

        // Game thread.
        browse::Outcome RemoveEntry(const browse::Entry& entry, int)
        {
            const auto found = Find(entry.key);
            if (!found)
                return {"That part is gone", true};
            if (!found->fitted)
                return {"That one isn't fitted", true};
            if (found->slot.critical)
                return {"The car needs this part", true};
            return Heard([&found] { Fit(found->slot.tag, found->slot.kind, nullptr); });
        }

        // Render thread, under `lock`. The selected entry's slot gets its marker on the car.
        void Mark(const Listed& entry)
        {
            marked = entry.slot.tag;
            markedAt = GetTickCount64();
        }

        // Render thread. The rows for a fitted part, only what it and its slot can do.
        std::vector<Feature*> More(const browse::Entry& entry)
        {
            std::scoped_lock guard(lock);
            const auto found = listed.find(entry.key);
            if (found == listed.end())
                return {};
            Mark(found->second);
            if (!found->second.fitted)
                return {};
            // The toggle only follows the tire when that changes, so a press isn't put back by an older read.
            const bool flatChanged = KeyOf(selected.slot.tag) != KeyOf(found->second.slot.tag) || selected.slot.flat != found->second.slot.flat;
            selected = found->second;
            const auto& slot = selected.slot;
            std::vector<Feature*> rows;
            if (slot.health >= 0)
                rows.insert(rows.end(), {repairRow.get(), healthRow.get()});
            if (slot.wheel)
            {
                if (flatChanged)
                    flatRow->Load(slot.flat);
                rows.push_back(flatRow.get());
            }
            if (slot.curable)
                rows.push_back(cureRow.get());
            return rows;
        }

        // Before the first frame. The rows More hands out, each for whichever fitted part is selected.
        void MakeRows()
        {
            repairRow = NewJobButton("car.parts.repair", "Repair", "Back to full health.",
                [] { PostJob([slot = Selected()] { Heal(slot.tag, slot.kind, -1); }); });
            repairRow->block = [] { return Selected().health >= 0.995f ? std::string("Good as new") : std::string{}; };
            healthRow = std::make_unique<TextField>("car.parts.health", "Health %", "Type a number from 1 to 100.",
                [] { return std::format("{:.0f}", Selected().health * 100); },
                [](std::string text) {
                    while (!text.empty() && (text.back() == '%' || text.back() == ' '))
                        text.pop_back();
                    float percent = 0;
                    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), percent);
                    // Below 1 would leave a part at no health without the game breaking it.
                    if (!text.empty() && error == std::errc{} && end == text.data() + text.size())
                        PostJob([slot = Selected(), fraction = std::clamp(percent, 1.0f, 100.0f) / 100] {
                            Heal(slot.tag, slot.kind, fraction);
                        });
                });
            flatRow = std::make_unique<Toggle>("car.parts.flat", "Flat Tire", "Whether the tire is flat.");
            flatRow->saved = false;
            flatRow->changed = [] {
                PostJob([slot = Selected(), on = flatRow->On()] {
                    InSlot(slot.tag, slot.kind, [tag = slot.tag, on](ue::UObject* manager, ue::UObject*) {
                        game::Call(manager, "SetPartFlat", [tag, on](game::Params& params) { return params.Set("Slot", tag) && params.Set("Flat", on); });
                    });
                });
            };
            cureRow = NewJobButton("car.parts.cure", "Cure Status Effects", "Fixes what's wrong with it.", [] {
                PostJob([slot = Selected()] {
                    InSlot(slot.tag, slot.kind, [](ue::UObject*, ue::UObject* part) {
                        log::Info("parts: cured {} effect(s) on {}", CureEffects(part), inventory::Name(KindOf(part)));
                    });
                });
            });
            cureRow->block = [] { return Selected().curable ? std::string{} : std::string("Nothing to cure"); };
        }

    }

    int CureEffects(ue::UObject* part)
    {
        const auto effects = game::StatusEffectManager();
        int cured = 0;
        for (const auto effect : Curable(part))
        {
            if (!effect || !effects)
                continue;
            // The manager's CureStatusEffect turns these down outside its own repair flow, so this removes them through
            // its native RemoveStatusEffect instead.
            const bool removed = game::Return<bool>(effects, "RemoveStatusEffect",
                [effect](game::Params& params) { return params.Set<ue::UObject*>("StatusEffect", effect); }).value_or(false);
            if (!removed)
                log::Warn("{} on {} wasn't removed", engine::Name(effect), engine::Name(part));
            cured += removed;
        }
        return cured;
    }

    std::vector<std::pair<ue::FName, std::string>> Repairable()
    {
        askedAt = GetTickCount64();
        std::vector<std::pair<ue::FName, std::string>> parts;
        std::scoped_lock guard(lock);
        for (const auto& slot : latest)
            if (slot.kind && slot.health >= 0)
                parts.emplace_back(slot.tag, slot.name);
        return parts;
    }

    void Repair(ue::FName tag)
    {
        const auto manager = game::CarManager();
        const auto part = manager ? PartIn(manager, tag) : nullptr;
        if (!part)
            return;
        Heal(tag, KindOf(part), -1);
        if (engine::Name(tag).starts_with("Car.Equip.Essentials.Wheel"))
            game::Call(manager, "SetPartFlat", [tag](game::Params& params) { return params.Set("Slot", tag) && params.Set("Flat", false); });
        log::Info("parts: repaired {}, cured {} effect(s)", inventory::Name(KindOf(part)), CureEffects(part));
        nextRead = 0;
    }

    void AddTab(catalog::Page& page)
    {
        MakeRows();
        shelf = catalog::Make<Browser>("car.parts", "Parts", "Every part, under each slot it fits.");
        for (size_t i = 0; i < std::size(Groups); ++i)
            shelf->categories.push_back({Groups[i], GroupGlyphs[i], GroupTones[i]});
        shelf->states = {"Fitted", "Not Fitted"};
        shelf->primary = {"Fit", &FitEntry, 1, std::format("Fits a new one in this slot. {}", Gone), "Fits a new one in its slot."};
        shelf->secondary = {"Remove", &RemoveEntry, 1, std::format("Takes the part out. {}", Gone), "Takes the part out."};
        // Never locks. It's asked for the selected entry, which is the one to mark on the car.
        shelf->lock = [](const browse::Entry& entry) {
            std::scoped_lock guard(lock);
            if (const auto found = listed.find(entry.key); found != listed.end())
                Mark(found->second);
            return std::string{};
        };
        shelf->more = &More;
        shelf->art = [](uint64_t key, xt::ui::icons::Image& image) {
            const auto found = Find(key);
            return found && ui::icons::Art(found->part.icon, image);
        };
        shelf->extras = builds::Buttons();
        catalog::AddBrowser(page, "Parts", shelf);
        Lock(*shelf, nullptr, &game::HasCarManager);
        ticker::WhileMenuOpen(&Watch);
        // The selected entry's slot, on the car.
        world::AddSource([] { return GetTickCount64() - markedAt < 250; }, [](std::vector<world::Marker>& markers) {
            ue::FName tag;
            std::string name;
            Icon icon{};
            {
                std::scoped_lock guard(lock);
                tag = marked;
                for (const auto& slot : latest)
                    if (KeyOf(slot.tag) == KeyOf(tag))
                    {
                        name = slot.name;
                        icon = slot.icon;
                    }
            }
            const auto manager = game::CarManager();
            const auto actor = manager ? ActorIn(manager, tag) : nullptr;
            if (const auto at = actor ? travel::LocationOf(actor) : std::nullopt)
                markers.push_back({*at, name, icon});
        });
    }
}
