#include "pages/looks.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <format>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>
#include <windows.h>

#include "core/engine.h"
#include "core/gamethread.h"
#include "game/game.h"
#include "game/inventory.h"
#include "pages/common.h"
#include "pages/finish.h"
#include "pages/picker.h"
#include "tpdm.h"
#include "xt/core/log.h"
#include "xt/features/ticker.h"

namespace tpdm::pages::looks
{
    namespace
    {
        using Icon = ui::icons::Icon;

        // Every paintable part carries one of these. SetPaint and SetDecal keep the palette on the part's own item, so
        // it stays in the save, then redraw the part. The game's own spray cans and its colour reset go through them.
        constexpr const char* Tintable = "BP_TintableComponent_C";

        // A paint or decal the way its spray can or kit sets it: the palette class, and the tag the part's actor gets.
        struct Palette
        {
            const char* label;
            const char* palette;
            const char* tag;
        };

        // From the game's own cans and kits. Light Blue and Wood Panel are what the car comes with, and Bare Metal is
        // the paint stripper.
        constexpr Palette Paints[] = {
            {"Light Blue (Stock)", "BP_Palette_Paint_StockCar_C", "ActorTags.Properties.Color.LightBlue"},
            {"Astropunk Red", "BP_Palette_Paint_BizDev_Invincible_01_Red_C", "ActorTags.Properties.Color.InvincibleRed"},
            {"Bare Metal", "BP_Palette_Paint_Crafted_01_C", "ActorTags.Properties.Color.None"},
            {"Beige", "BP_Palette_Paint_Beige_C", "ActorTags.Properties.Color.Beige"},
            {"Black", "BP_Palette_Paint_Generic_Black_C", "ActorTags.Properties.Color.Black"},
            {"Blue", "BP_Palette_Paint_Generic_Blue_C", "ActorTags.Properties.Color.Blue"},
            {"Brown", "BP_Palette_Paint_Generic_Brown_C", "ActorTags.Properties.Color.Brown"},
            {"Burnt Orange", "BP_Palette_Paint_BurntOrange_C", "ActorTags.Properties.Color.BurntOrange"},
            {"Crimson", "BP_Palette_Paint_BurntRed_C", "ActorTags.Properties.Color.BurntRed"},
            {"Evergreen", "BP_Palette_Paint_Evergreen_C", "ActorTags.Properties.Color.Evergreen"},
            {"Gold", "BP_Palette_Paint_LightGold_C", "ActorTags.Properties.Color.LightGold"},
            {"Government Yellow", "BP_Palette_Paint_Gov_Yellow_C", "ActorTags.Properties.Color.Yellow"},
            {"Gray", "BP_Palette_Paint_GenericGray_C", "ActorTags.Properties.Color.Gray"},
            {"Green", "BP_Palette_Paint_Generic_Green_C", "ActorTags.Properties.Color.Green"},
            {"Lime Green", "BP_Palette_Paint_HotrodGreen_C", "ActorTags.Properties.Color.HotrodGreen"},
            {"Matcha", "BP_Palette_Paint_SicklyGreen_C", "ActorTags.Properties.Color.SicklyGreen"},
            {"Off White", "BP_Palette_Paint_Generic_Offwhite_C", "ActorTags.Properties.Color.OffWhite"},
            {"Orange", "BP_Palette_Paint_HotrodOrange_C", "ActorTags.Properties.Color.HotrodOrange"},
            {"Pink", "BP_Palette_Paint_Pink_C", "ActorTags.Properties.Color.Pink"},
            {"Purple", "BP_Palette_Paint_HotrodPurple_C", "ActorTags.Properties.Color.HotrodPurple"},
            {"Red", "BP_Palette_Paint_Generic_Red_C", "ActorTags.Properties.Color.Red"},
            {"Teal", "BP_Palette_Paint_Teal_C", "ActorTags.Properties.Color.Teal"},
        };
        constexpr Palette Decals[] = {
            {"None", "BP_Palette_Decal_Empty_C", nullptr},
            {"ARDA", "BP_Palette_Decal_Arda_01_C", "ActorTags.Properties.Decal.Stripes.Black"},
            {"Animal Stripes", "BP_Palette_Decal_AnimalStripes_01_C", "ActorTags.Properties.Decal.WoodPanel"},
            {"Black Stripes", "BP_Palette_Decal_Stripes_01_Black_C", "ActorTags.Properties.Decal.Stripes.Black"},
            {"Blizzard", "BP_Palette_Decal_Blizzard_01_C", "ActorTags.Properties.Decal.Blizzard"},
            {"Camo", "BP_Palette_Decal_Camo_01_C", "ActorTags.Properties.Decal.WoodPanel"},
            {"Dumpster Devotee", "BP_Palette_Decal_Dumpster_01_C", "ActorTags.Properties.Decal.Dumpster"},
            {"Flames", "BP_Palette_Decal_Flames_01_C", "ActorTags.Properties.Decal.Stripes.Black"},
            {"Floral", "BP_Palette_Decal_Floral_01_C", "ActorTags.Properties.Decal.Stripes.Black"},
            {"Gold ARDA", "BP_Palette_Decal_Arda_01_LightGold_C", "ActorTags.Properties.Decal.Stripes.Black"},
            {"Gold Flames", "BP_Palette_Decal_Flames_01_LightGold_C", "ActorTags.Properties.Decal.Stripes.Black"},
            {"Gold Numbers", "BP_Palette_Decal_Numbers_01_LightGold_C", "ActorTags.Properties.Decal.Stripes.Black"},
            {"Gold Panel", "BP_Palette_Decal_Panel_LightGold_C", "ActorTags.Properties.Decal.WoodPanel"},
            {"Gold Sketchy", "BP_Palette_Decal_Sketchy_LightGold_C", "ActorTags.Properties.Decal.Stripes.Black"},
            {"Gold Stripes", "BP_Palette_Decal_Stripes_01_LightGold_C", "ActorTags.Properties.Decal.Stripes.Black"},
            {"Gold Two Tone", "BP_Palette_Decal_Twotone_LightGold_C", "ActorTags.Properties.Decal.WoodPanel"},
            {"Green ARDA", "BP_Palette_Decal_Arda_01_HotrodGreen_C", "ActorTags.Properties.Decal.Stripes.Black"},
            {"Green Flames", "BP_Palette_Decal_Flames_01_HotrodGreen_C", "ActorTags.Properties.Decal.Stripes.Black"},
            {"Green Numbers", "BP_Palette_Decal_Numbers_01_HotrodGreen_C", "ActorTags.Properties.Decal.Stripes.Black"},
            {"Green Panel", "BP_Palette_Decal_Panel_HotrodGreen_C", "ActorTags.Properties.Decal.WoodPanel"},
            {"Green Sketchy", "BP_Palette_Decal_Sketchy_HotrodGreen_C", "ActorTags.Properties.Decal.Stripes.Black"},
            {"Green Stripes", "BP_Palette_Decal_Stripes_01_HotrodGreen_C", "ActorTags.Properties.Decal.Stripes.Black"},
            {"Green Two Tone", "BP_Palette_Decal_Twotone_HotrodGreen_C", "ActorTags.Properties.Decal.WoodPanel"},
            {"Mural", "BP_Palette_Decal_Mural_01_C", "ActorTags.Properties.Decal.WoodPanel"},
            {"Not Today", "BP_Palette_Decal_No_01_C", "ActorTags.Properties.Decal.Stripes.Black"},
            {"Numbers", "BP_Palette_Decal_Numbers_01_C", "ActorTags.Properties.Decal.Stripes.Black"},
            {"Orange ARDA", "BP_Palette_Decal_Arda_01_HotrodOrange_C", "ActorTags.Properties.Decal.Stripes.Black"},
            {"Orange Flames", "BP_Palette_Decal_Flames_01_HotrodOrange_C", "ActorTags.Properties.Decal.Stripes.Black"},
            {"Orange Numbers", "BP_Palette_Decal_Numbers_01_HotrodOrange_C", "ActorTags.Properties.Decal.Stripes.Black"},
            {"Orange Panel", "BP_Palette_Decal_Panel_HotrodOrange_C", "ActorTags.Properties.Decal.WoodPanel"},
            {"Orange Sketchy", "BP_Palette_Decal_Sketchy_HotrodOrange_C", "ActorTags.Properties.Decal.Stripes.Black"},
            {"Orange Stripes", "BP_Palette_Decal_Stripes_01_HotrodOrange_C", "ActorTags.Properties.Decal.Stripes.Black"},
            {"Orange Two Tone", "BP_Palette_Decal_Twotone_HotrodOrange_C", "ActorTags.Properties.Decal.WoodPanel"},
            {"Pink ARDA", "BP_Palette_Decal_Arda_01_Pink_C", "ActorTags.Properties.Decal.Stripes.Black"},
            {"Pink Flames", "BP_Palette_Decal_Flames_01_Pink_C", "ActorTags.Properties.Decal.Stripes.Black"},
            {"Pink Numbers", "BP_Palette_Decal_Numbers_01_Pink_C", "ActorTags.Properties.Decal.Stripes.Black"},
            {"Pink Panel", "BP_Palette_Decal_Panel_Pink_C", "ActorTags.Properties.Decal.WoodPanel"},
            {"Pink Sketchy", "BP_Palette_Decal_Sketchy_Pink_C", "ActorTags.Properties.Decal.Stripes.Black"},
            {"Pink Stripes", "BP_Palette_Decal_Stripes_01_Pink_C", "ActorTags.Properties.Decal.Stripes.Black"},
            {"Pink Two Tone", "BP_Palette_Decal_Twotone_Pink_C", "ActorTags.Properties.Decal.WoodPanel"},
            {"Purple ARDA", "BP_Palette_Decal_Arda_01_HotrodPurple_C", "ActorTags.Properties.Decal.Stripes.Black"},
            {"Purple Flames", "BP_Palette_Decal_Flames_01_HotrodPurple_C", "ActorTags.Properties.Decal.Stripes.Black"},
            {"Purple Numbers", "BP_Palette_Decal_Numbers_01_HotrodPurple_C", "ActorTags.Properties.Decal.Stripes.Black"},
            {"Purple Panel", "BP_Palette_Decal_Panel_HotrodPurple_C", "ActorTags.Properties.Decal.WoodPanel"},
            {"Purple Sketchy", "BP_Palette_Decal_Sketchy_HotrodPurple_C", "ActorTags.Properties.Decal.Stripes.Black"},
            {"Purple Stripes", "BP_Palette_Decal_Stripes_01_HotrodPurple_C", "ActorTags.Properties.Decal.Stripes.Black"},
            {"Purple Two Tone", "BP_Palette_Decal_Twotone_HotrodPurple_C", "ActorTags.Properties.Decal.WoodPanel"},
            {"Radium Driver", "BP_Palette_Decal_GlowInTheDark_01_C", "ActorTags.Properties.Decal.GlowInTheDark"},
            {"Regis III", "BP_Palette_Decal_BizDev_Invincible_01_C", "ActorTags.Properties.Decal.Invincible"},
            {"Retro Stripes", "BP_Palette_Decal_Stripe_02_C", "ActorTags.Properties.Decal.WoodPanel"},
            {"Shark Teeth", "BP_Palette_Decal_SharkTeeth_01_C", "ActorTags.Properties.Decal.Stripes.Black"},
            {"Sketchy", "BP_Palette_Decal_Sketchy_01_C", "ActorTags.Properties.Decal.Stripes.Black"},
            {"The Sarcophagus", "BP_Palette_Decal_Ultros_01_C", "ActorTags.Properties.Decal.Ultros"},
            {"The Shuttle", "BP_Palette_Decal_Shuttle_01_C", "ActorTags.Properties.Decal.SpaceShuttle"},
            {"Wave of the Future", "BP_Palette_Decal_Anomaly_01_C", "ActorTags.Properties.Decal.Anomaly"},
            {"Weird Wagon", "BP_Palette_Decal_Mystery_01_C", "ActorTags.Properties.Decal.Stripes.Black"},
            {"White Stripes", "BP_Palette_Decal_Stripes_01_White_C", "ActorTags.Properties.Decal.Stripes.White"},
            {"Wood Panel (Stock)", "BP_Palette_Decal_WoodPanel_C", "ActorTags.Properties.Decal.WoodPanel"},
            {"Year of the Dragon", "BP_Palette_Decal_YotD_01_C", "ActorTags.Properties.Decal.YotD"},
        };

        // The cosmetic slots, in the order the tab lists them. A slot this car doesn't have isn't shown.
        // `icon` is the slot's tab in the game's cosmetics editor, shown while the slot is empty.
        struct CosmeticSlot
        {
            const wchar_t* tag;
            const char* label;
            Icon icon = Icon::EmptySlot;
        };
        constexpr CosmeticSlot CosmeticSlots[] = {
            {L"Car.Equip.Cosmetics.HoodOrnament", "Hood Ornament", Icon::SlotHoodOrnament},
            {L"Car.Equip.Cosmetics.Antenna", "Antenna", Icon::SlotAntenna},
            {L"Car.Equip.Cosmetics.Headlight", "Headlights"},
            {L"Car.Equip.Cosmetics.LicensePlate", "License Plate"},
            {L"Car.Equip.Cosmetics.Sticker.L", "Left Sticker", Icon::SlotSticker},
            {L"Car.Equip.Cosmetics.Sticker.R", "Right Sticker", Icon::SlotSticker},
            {L"Car.Equip.Cosmetics.SteeringWheel", "Steering Wheel", Icon::SlotSteeringWheel},
            {L"Car.Equip.Cosmetics.Shifter", "Shifter", Icon::SlotShifter},
            {L"Car.Equip.Cosmetics.Mirror", "Mirror", Icon::SlotMirror},
            {L"Car.Equip.Cosmetics.Bobblehead", "Bobblehead", Icon::SlotBobblehead},
            {L"Car.Equip.Cosmetics.DashTwo", "Dashboard"},
            {L"Car.Equip.Cosmetics.DashThree", "Dashboard 2"},
            {L"Car.Equip.Cosmetics.Keychain", "Keychain"},
        };
        constexpr size_t CosmeticCount = std::size(CosmeticSlots);

        std::vector<std::string> Labels(std::span<const Palette> palettes)
        {
            std::vector<std::string> labels;
            for (const auto& palette : palettes)
                labels.emplace_back(palette.label);
            return labels;
        }

        int IndexOf(std::span<const Palette> palettes, const ue::UObject* type)
        {
            if (!type)
                return -1;
            for (size_t i = 0; i < palettes.size(); ++i)
                if (engine::NameEquals(ue::NameOf(type), palettes[i].palette))
                    return static_cast<int>(i);
            return -1;
        }

        uint64_t KeyOf(ue::FName name)
        {
            return static_cast<uint64_t>(static_cast<uint32_t>(name.ComparisonIndex)) << 32 | name.Number;
        }

        std::optional<ue::FName> NameOf(const char* text)
        {
            const std::string_view view = text;
            return game::MakeName(std::wstring(view.begin(), view.end()));
        }

        // The headings the paintable parts go under, in the order the tab lists them.
        constexpr const char* Groups[] = {"Chassis", "Doors", "Panels", "Bumpers", "Lights", "Wheels", "Other Parts"};

        int GroupOf(std::string_view tag)
        {
            if (tag == "Car.Equip.Internal.Soul")
                return 0;
            if (tag.starts_with("Car.Equip.Body.Doors") && tag != "Car.Equip.Body.DoorsTrunk")
                return 1;
            if (tag.starts_with("Car.Equip.Body."))
                return 2;
            if (tag.starts_with("Car.Equip.Attachments.FrontGrill") || tag.starts_with("Car.Equip.Attachments.RearTow"))
                return 3;
            if (tag.starts_with("Car.Equip.Attachments.HeadLight"))
                return 4;
            if (tag.starts_with("Car.Equip.Essentials.Wheel"))
                return 5;
            return 6;
        }

        // A paintable part as last read.
        struct Part
        {
            ue::FName tag{};
            std::string name;
            int group = 0;
            int paint = -1;
            int decal = -1;
            bool decals = false;
        };

        // A cosmetic slot as last read.
        struct Cosmetic
        {
            size_t slot = 0;
            ue::FName tag{};
            ue::UObject* kind = nullptr;
            std::string item;
            Icon icon{};
            // Every cosmetic that fits, once it's been worked out.
            std::vector<std::pair<ue::UObject*, std::string>> fits;
        };

        std::mutex lock;
        std::vector<Part> latestParts;
        std::vector<Cosmetic> latestCosmetics;
        uint64_t version = 0;
        // When the menu last listed the tab. Reading stops a second after it stops.
        std::atomic<uint64_t> askedAt = 0;
        // Game thread.
        uint64_t nextRead = 0;
        std::unordered_map<uint64_t, std::vector<std::pair<ue::UObject*, std::string>>> fitting;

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

        // Game thread. The item in a slot, or null.
        ue::UObject* ItemIn(ue::UObject* manager, ue::FName tag)
        {
            ue::UObject* item = nullptr;
            game::Call(
                manager, "GetItemInstanceEquippedInSlot", [tag](game::Params& params) { return params.Set("Slot", tag); },
                [&item](game::Params& params) {
                    if (params.Get<bool>("HasItem").value_or(false))
                        item = params.Get<ue::UObject*>("Instance").value_or(nullptr);
                });
            return item;
        }

        ue::UObject* KindOf(ue::UObject* item)
        {
            return item ? game::Read<ue::UObject*>(item, "ItemInstance", "Archetype").value_or(nullptr) : nullptr;
        }

        // Game thread. The paint component on a slot's part when it takes paint, or null.
        ue::UObject* PaintableIn(ue::UObject* manager, ue::FName tag)
        {
            const auto actor = ActorIn(manager, tag);
            const auto components = actor ? game::ComponentsOf(actor, Tintable) : std::vector<ue::UObject*>{};
            const auto component = components.empty() ? nullptr : components.front();
            return component && game::Return<bool>(component, "CanBeTinted", {}, "Supports").value_or(false) ? component : nullptr;
        }

        // Game thread. A slot's name as the game shows it, read once per slot.
        const std::string& SlotName(ue::UObject* manager, ue::FName tag)
        {
            static std::unordered_map<uint64_t, std::string> names;
            if (const auto found = names.find(KeyOf(tag)); found != names.end())
                return found->second;
            std::string name;
            const auto data = game::Return<ue::UObject*>(manager, "GetEquipmentData",
                [tag](game::Params& params) { return params.Set("Slot", tag); }, "Data").value_or(nullptr);
            if (const auto text = data ? game::Read<ue::FText>(data, "EquipmentSlotData_C", "SlotName") : std::nullopt)
                name = game::TextString(*text);
            if (name.empty())
                name = engine::Name(tag).substr(engine::Name(tag).rfind('.') + 1);
            return names.emplace(KeyOf(tag), std::move(name)).first->second;
        }

        // Game thread. A palette's class, loaded from its asset when no loaded item has brought it in yet, like the
        // event decal kits. One that can't be loaded is tried once.
        ue::UObject* PaletteClass(const Palette& palette, bool decal)
        {
            if (const auto type = engine::FindClass(palette.palette))
                return type;
            static std::unordered_map<const char*, ue::UObject*> loaded;
            if (const auto found = loaded.find(palette.palette); found != loaded.end())
                return found->second;
            // Like /Game/BaseArt/Palettes/Decals/BP_Palette_Decal_Flames_01.BP_Palette_Decal_Flames_01_C.
            const std::string_view type = palette.palette;
            const auto asset = type.substr(0, type.size() - 2);
            const auto path = std::format("/Game/BaseArt/Palettes/{}/{}.{}", decal ? "Decals" : "Paints", asset, type);
            const auto library = game::Defaults("KismetSystemLibrary");
            const auto name = game::MakeName(std::wstring(path.begin(), path.end()));
            ue::UObject* result = nullptr;
            if (library && name)
            {
                ue::FSoftObjectPtr soft;
                soft.asset = *name;
                result = game::Return<ue::UObject*>(library, "LoadAsset_Blocking",
                    [&soft](game::Params& params) { return params.Set("Asset", soft); }).value_or(nullptr);
            }
            if (!result)
                log::Warn("looks: {} couldn't be loaded", path);
            loaded.emplace(palette.palette, result);
            return result;
        }

        // Game thread. Paints a part, or gives it a decal.
        void Apply(ue::UObject* component, bool decal, const Palette& palette)
        {
            const auto type = PaletteClass(palette, decal);
            if (!type)
                return;
            const auto tag = palette.tag ? NameOf(palette.tag).value_or(ue::FName{}) : ue::FName{};
            game::Call(component, decal ? "SetDecal" : "SetPaint", [type, tag, decal](game::Params& params) {
                return params.Set<ue::UObject*>(decal ? "Decal" : "Paint", type) && params.Set("ColorTag", tag);
            });
        }

        // Game thread. Every slot the car has, empty ones too.
        std::vector<ue::FName> Slots(ue::UObject* manager)
        {
            std::vector<ue::FName> tags;
            game::Call(
                manager, "GetEquipmentSlots", [](game::Params& params) { return params.Set<bool>("Include_Empty", true); },
                [&tags](game::Params& params) { tags = params.Array<ue::FName>("EquipSlots"); });
            return tags;
        }

        // The roof, pillars and fenders take their colour from this hidden part, not from the car actor's own paint.
        constexpr std::string_view Chassis = "Car.Equip.Internal.Soul";

        // Game thread. The chassis and the body's doors, panels, hood and trunk.
        void PaintBody(bool decal, size_t index)
        {
            const auto manager = game::CarManager();
            if (!manager)
                return;
            const auto& palette = decal ? Decals[index] : Paints[index];
            int painted = 0;
            for (const auto tag : Slots(manager))
                if (const auto text = engine::Name(tag); text.starts_with("Car.Equip.Body.") || text == Chassis)
                    if (const auto component = PaintableIn(manager, tag))
                    {
                        if (decal && !game::Return<bool>(component, "CanBeDecaled", {}, "Supports").value_or(false))
                            continue;
                        Apply(component, decal, palette);
                        ++painted;
                    }
            log::Info("looks: {} on {} body part(s)", palette.label, painted);
            nextRead = 0;
        }

        void PaintPart(ue::FName tag, bool decal, size_t index)
        {
            const auto manager = game::CarManager();
            if (const auto component = manager ? PaintableIn(manager, tag) : nullptr)
                Apply(component, decal, decal ? Decals[index] : Paints[index]);
            nextRead = 0;
        }

        // Game thread. Fits a cosmetic of that kind, or takes the one there off when `kind` is null. The old one is
        // gone, since any of them can be fitted again from here.
        void FitCosmetic(ue::FName tag, ue::UObject* kind)
        {
            const auto container = inventory::Equipped();
            const auto slot = container ? game::Return<ue::UObject*>(container, "GetSlot",
                                              [tag](game::Params& params) { return params.Set("Slot", tag); }).value_or(nullptr)
                                        : nullptr;
            const auto item = kind ? inventory::NewItem(kind) : nullptr;
            if (!slot || (kind && !item))
                return;
            if (!inventory::Swap(container, tag, slot, item))
                Alert(L"That doesn't fit there");
            log::Info("looks: {} in {}", kind ? inventory::Name(kind) : std::string("nothing"), engine::Name(tag));
            nextRead = 0;
        }

        // Game thread. Whether the kind of item is one of a kind, like every bobblehead and sticker. Paints and decals
        // aren't.
        bool Unique(ue::UObject* kind)
        {
            const auto properties = game::Read<ue::TArray<ue::UObject*>>(kind, "ItemArchetype", "Properties");
            if (!properties || !properties->Data)
                return false;
            return std::any_of(properties->Data, properties->Data + properties->Num,
                [](ue::UObject* property) { return property && engine::NameEquals(ue::NameOf(property), "IP_UniqueItem"); });
        }

        // Game thread. Every cosmetic the player doesn't own yet goes to the Detailing Station, the way the game's own
        // deposit does it: owned means in the station or on the car, so nothing doubles up. Then the game's own tags for
        // owned uniques are set again.
        void FillDetailingStation(const Missing& missing)
        {
            const auto manager = game::InventoryManager();
            if (!manager)
                return;
            ue::UObject* station = nullptr;
            if (!game::Call(manager, "GetUniqueItemsContainer", {},
                    [&station](game::Params& params) { station = params.Get<ue::UObject*>("Stations Container").value_or(nullptr); }))
            {
                *missing = true;
                return;
            }
            if (!station)
                return;
            std::vector<ue::UObject*> owned;
            game::Call(manager, "GetOwnedUniqueItems", {}, [&owned](game::Params& params) { owned = params.Array<ue::UObject*>("UniqueItems"); });
            std::vector<ue::UObject*> have;
            for (const auto item : owned)
                if (const auto kind = KindOf(item))
                    have.push_back(kind);
            // The item list is built a little at a time while this tab is open.
            const auto cosmetics = picker::Cosmetics();
            if (cosmetics.empty())
            {
                Alert(L"Still reading the item list, try again in a moment");
                return;
            }
            int added = 0;
            for (const auto& [kind, name] : cosmetics)
            {
                if (!Unique(kind) || std::ranges::find(have, kind) != have.end())
                    continue;
                const auto item = inventory::NewItem(kind);
                if (item && inventory::AddItem(station, item))
                {
                    have.push_back(kind);
                    ++added;
                }
            }
            game::Call(manager, "ApplyUniqueItemTags");
            log::Info("looks: {} cosmetic(s) added to the Detailing Station, {} owned before", added, owned.size());
            Tell(added ? L"Cosmetics added to the Detailing Station" : L"You have every cosmetic already");
        }

        // Game thread. Works out which cosmetics fit one more slot, a slot a tick, the way the parts tab does.
        void WorkOutFits(const std::vector<ue::FName>& tags)
        {
            const auto utils = game::Defaults("BFL_ItemPropertyUtilityFns_C");
            const auto next = std::ranges::find_if(tags, [](ue::FName tag) { return !fitting.contains(KeyOf(tag)); });
            if (!utils || next == tags.end())
                return;
            const auto items = picker::Cosmetics();
            if (items.empty())
                return;
            std::vector<std::pair<ue::UObject*, std::string>> fits;
            for (const auto& [kind, name] : items)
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
                    fits.emplace_back(kind, name);
            }
            fitting.emplace(KeyOf(*next), std::move(fits));
        }

        // Game thread, while the menu is open.
        void Watch()
        {
            const uint64_t now = GetTickCount64();
            if (now - askedAt > 1000)
                return;
            const auto manager = game::CarManager();
            if (!manager || !game::Player())
                return;
            static std::vector<ue::FName> cosmeticTags;
            if (cosmeticTags.empty())
                for (const auto& slot : CosmeticSlots)
                    if (const auto name = game::MakeName(slot.tag))
                        cosmeticTags.push_back(*name);
            WorkOutFits(cosmeticTags);
            if (now < nextRead)
                return;
            nextRead = now + 1000;

            const auto all = Slots(manager);
            std::vector<Part> parts;
            for (const auto tag : all)
            {
                if (engine::Name(tag).starts_with("Car.Equip.Cosmetics."))
                    continue;
                const auto component = PaintableIn(manager, tag);
                if (!component)
                    continue;
                Part part{tag, engine::Name(tag) == Chassis ? std::string("Chassis") : SlotName(manager, tag), GroupOf(engine::Name(tag))};
                game::Call(component, "GetTintableProperties", {}, [&part](game::Params& params) {
                    part.paint = IndexOf(Paints, params.Get<ue::UObject*>("Paint").value_or(nullptr));
                    part.decal = IndexOf(Decals, params.Get<ue::UObject*>("DecalPalette").value_or(nullptr));
                });
                part.decals = game::Return<bool>(component, "CanBeDecaled", {}, "Supports").value_or(false);
                parts.push_back(std::move(part));
            }
            std::ranges::sort(parts, {}, [](const Part& part) { return std::tie(part.group, part.name); });

            std::vector<Cosmetic> cosmetics;
            for (size_t i = 0; i < cosmeticTags.size() && i < CosmeticCount; ++i)
            {
                const auto tag = cosmeticTags[i];
                if (std::ranges::none_of(all, [tag](ue::FName slot) { return KeyOf(slot) == KeyOf(tag); }))
                    continue;
                Cosmetic cosmetic{i, tag, KindOf(ItemIn(manager, tag))};
                cosmetic.item = cosmetic.kind ? inventory::Name(cosmetic.kind) : std::string{};
                cosmetic.icon = ItemIcon(cosmetic.kind);
                if (const auto found = fitting.find(KeyOf(tag)); found != fitting.end())
                    cosmetic.fits = found->second;
                cosmetics.push_back(std::move(cosmetic));
            }

            std::scoped_lock guard(lock);
            latestParts = std::move(parts);
            latestCosmetics = std::move(cosmetics);
            ++version;
        }

        // A part's row and its options, made the first time it shows and kept for as long as the menu runs. Render
        // thread.
        struct PartRows
        {
            std::shared_ptr<Part> part = std::make_shared<Part>();
            std::unique_ptr<Readout> row;
            std::unique_ptr<Choice> paint;
            std::unique_ptr<Choice> decal;
            // What the part had when the choices were last set from it. They only follow the part when that changes, so
            // the one being picked isn't put back.
            int shownPaint = -2;
            int shownDecal = -2;
        };
        std::map<uint64_t, PartRows> partRows;

        struct CosmeticRows
        {
            std::shared_ptr<Cosmetic> cosmetic = std::make_shared<Cosmetic>();
            std::unique_ptr<Readout> row;
            std::unique_ptr<Choice> fit;
            std::unique_ptr<Button> remove;
            ue::UObject* shown = nullptr;
        };
        std::map<uint64_t, CosmeticRows> cosmeticRows;

        std::vector<catalog::Section> sections;
        uint64_t built = 0;

        // The tag's last part, like DoorsFL, keeps the id to two dots.
        std::string IdOf(const char* kind, ue::FName tag)
        {
            const auto text = engine::Name(tag);
            auto tail = text.substr(text.rfind("Car.Equip.") == 0 ? std::string_view("Car.Equip.").size() : 0);
            std::ranges::replace(tail, '.', '_');
            return std::format("car.looks.{}_{}", kind, tail);
        }

        // A choice that runs on the game thread with the option shown.
        std::unique_ptr<Choice> PaletteChoice(std::string id, const char* label, const char* help, std::span<const Palette> palettes,
            std::function<void(size_t)> apply)
        {
            auto choice = std::make_unique<Choice>(std::move(id), label, help, Labels(palettes));
            choice->saved = false;
            choice->run = [row = choice.get(), apply = std::move(apply)] {
                PostJob([apply, index = static_cast<size_t>(row->Index())] { apply(index); });
            };
            Reporting(*choice);
            return choice;
        }

        PartRows& NewPartRows(const Part& read)
        {
            auto& made = partRows[KeyOf(read.tag)];
            const auto tag = read.tag;
            made.row = std::make_unique<Readout>(IdOf("part", tag), read.name, "Its paint and decal.", std::function<std::string()>{});
            made.paint = PaletteChoice(IdOf("paint", tag), "Paint", "Paints this part.", Paints,
                [tag](size_t index) { PaintPart(tag, false, index); });
            made.decal = PaletteChoice(IdOf("decal", tag), "Decal", "Puts a decal on this part.", Decals,
                [tag](size_t index) { PaintPart(tag, true, index); });
            made.paint->icon = Icon::Brush;
            made.decal->icon = Icon::Brush;
            return made;
        }

        CosmeticRows& NewCosmeticRows(const Cosmetic& read)
        {
            auto& made = cosmeticRows[KeyOf(read.tag)];
            const auto cosmetic = made.cosmetic;
            const auto tag = read.tag;
            made.row = std::make_unique<Readout>(IdOf("cosmetic", tag), CosmeticSlots[read.slot].label, "What's fitted here.",
                std::function<std::string()>{});
            made.fit = std::make_unique<Choice>(IdOf("fit", tag), "Fit", "Puts one in this slot.", std::vector<std::string>{});
            made.fit->saved = false;
            made.fit->run = [cosmetic, fit = made.fit.get(), tag] {
                const auto index = static_cast<size_t>(fit->Index());
                if (index < cosmetic->fits.size())
                    PostJob([tag, kind = cosmetic->fits[index].first] { FitCosmetic(tag, kind); });
            };
            Reporting(*made.fit);
            made.fit->block = [cosmetic] { return cosmetic->fits.empty() ? std::string("Working out what fits") : std::string{}; };
            made.remove = NewJobButton(IdOf("remove", tag), "Remove", "Takes it off.",
                [tag] { PostJob([tag] { FitCosmetic(tag, nullptr); }); });
            made.remove->block = [cosmetic] { return cosmetic->kind ? std::string{} : std::string("Nothing fitted"); };
            made.remove->icon = Icon::Deny;
            return made;
        }

        // Render thread.
        const std::vector<catalog::Section>& Sections()
        {
            askedAt = GetTickCount64();
            picker::Want();
            std::vector<Part> parts;
            std::vector<Cosmetic> cosmetics;
            {
                std::scoped_lock guard(lock);
                if (version == built)
                    return sections;
                built = version;
                parts = latestParts;
                cosmetics = latestCosmetics;
            }
            sections.clear();
            for (const auto& read : parts)
            {
                if (sections.empty() || sections.back().heading != Groups[read.group])
                    sections.push_back(NewSection(Groups[read.group], nullptr, {}));
                auto& made = partRows.contains(KeyOf(read.tag)) ? partRows[KeyOf(read.tag)] : NewPartRows(read);
                *made.part = read;
                const auto paint = read.paint >= 0 ? std::string(Paints[read.paint].label) : std::string("Other");
                const auto decal = read.decal > 0 ? std::string(Decals[read.decal].label) : std::string{};
                made.row->Set(decal.empty() ? paint : paint + ", " + decal);
                made.row->icon = Icon::Brush;
                if (read.paint >= 0 && read.paint != made.shownPaint)
                    made.paint->Load(Stored(std::string(Paints[read.paint].label)));
                if (read.decal >= 0 && read.decal != made.shownDecal)
                    made.decal->Load(Stored(std::string(Decals[read.decal].label)));
                made.shownPaint = read.paint;
                made.shownDecal = read.decal;
                made.row->options = {made.paint.get()};
                if (read.decals)
                    made.row->options.push_back(made.decal.get());
                sections.back().rows.push_back(made.row.get());
            }
            if (!cosmetics.empty())
                sections.push_back(NewSection("Cosmetics", nullptr, {}));
            for (const auto& read : cosmetics)
            {
                auto& made = cosmeticRows.contains(KeyOf(read.tag)) ? cosmeticRows[KeyOf(read.tag)] : NewCosmeticRows(read);
                *made.cosmetic = read;
                made.row->Set(read.kind ? read.item : std::string("Empty"));
                made.row->icon = read.kind && read.icon != Icon{} ? read.icon : CosmeticSlots[read.slot].icon;
                std::vector<std::string> names;
                for (const auto& [kind, name] : read.fits)
                    names.push_back(name);
                made.fit->SetOptions(std::move(names));
                if (read.kind && read.kind != made.shown)
                    made.fit->Load(Stored(read.item));
                made.shown = read.kind;
                made.row->options = {made.fit.get(), made.remove.get()};
                sections.back().rows.push_back(made.row.get());
            }
            return sections;
        }
    }

    void AddTab(catalog::Page& page)
    {
        using namespace catalog;
        auto& tab = catalog::AddTab(page, "Looks");

        const auto paintMissing = NewMissing();
        auto* paint = Make<Choice>("car.looks.paint", "Body Paint", "Paints the chassis and body panels.", Labels(Paints));
        paint->saved = false;
        paint->block = NeedsGame(paintMissing, &game::HasCarManager);
        paint->run = [paint] { PostJob([index = static_cast<size_t>(paint->Index())] { PaintBody(false, index); }); };
        Reporting(*paint);

        auto* decal = Make<Choice>("car.looks.decal", "Body Decal", "A decal on the chassis and body.",
            Labels(Decals));
        decal->saved = false;
        decal->block = NeedsGame(paintMissing, &game::HasCarManager);
        decal->run = [decal] { PostJob([index = static_cast<size_t>(decal->Index())] { PaintBody(true, index); }); };
        Reporting(*decal);

        // The game's own reset, back to light blue with the wood panel on the body and bare metal on the rest.
        auto* reset = ActionButton("car.looks.reset", "Stock Colours", "Back to the colours the car came with.",
            &game::CarManager, &game::HasCarManager, "ResetCarColors");

        auto* station = PostButton("car.looks.station", "Add All Cosmetics", "Every cosmetic to the Detailing Station.",
            &game::HasInventoryManager, &FillDetailingStation);
        station->confirm = "Puts every cosmetic you don't own yet in the Detailing Station. Ones you have are skipped. This "
                           "stays in your save.";

        paint->icon = Icon::Brush;
        decal->icon = Icon::Brush;
        reset->icon = Icon::Car;
        station->icon = Icon::SlotBobblehead;
        Add(tab, "Whole Car", {paint, decal, reset}).Look("paint", "purple");
        const auto finishRows = finish::Rows();
        Add(tab, "Finish", {finishRows[0], finishRows[1]}).Look("spray-can", "amber");
        Add(tab, "Detailing Station", {station}).Look("sparkles", "cyan");
        tab.more = &Sections;
        ticker::WhileMenuOpen(&Watch);
    }
}
