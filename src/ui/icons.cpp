#include "ui/icons.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "core/pak.h"
#include "tpdm.h"
#include "ui/texture.h"
#include "xt/core/log.h"
#include "xt/core/paths.h"

namespace tpdm::ui::icons
{
    namespace
    {
        constexpr size_t Count = static_cast<size_t>(Icon::Count) - 1;

        // In the order of Icon, after None. The markers use the same ones as the game's own HUD and map legend.
        constexpr const char* Assets[] = {
            "UI/Icons/Categories/Player_Crafting/PC-All",
            "UI/Images/HUD/Wagon_Icon",
            "UI/Icons/ResourceProviders/RP_BURNED-TREE",
            "UI/Images/Crafting/Backpack",
            "UI/Icons/00_Item_Icons/Resources/GEAR",
            "UI/Images/Minimap/Map-Exit",
            "UI/Icons/Minimap/EXITS/PORTAL",
            "UI/Images/Minimap/Map-AnchorEye",
            "UI/Icons/Ability_Icons/IMPACT-SHIELD",
            "UI/Icons/00_Item_Icons/Equipment/Boots",
            "UI/Icons/CarDashDisplays/W-Storm",
            "UI/Icons/00_Item_Icons/Tools/HEALTH-KIT",
            "UI/Icons/Ability_Icons/JUKE-JETS",
            "UI/Icons/Ability_Icons/JUMP-JACKS",
            "UI/Icons/Ability_Icons/ANTI-GRAVITY-CORE",
            "UI/Icons/HUD/HUD-Scan",
            "UI/Images/HUD/NO_sign",
            "UI/Icons/HUD/HUD-Interact",
            "UI/Images/T_Icon_User_Silhouette",
            "UI/Icons/CarDashDisplays/W-Fuel",
            "UI/Icons/CarDashDisplays/W-Battery",
            "UI/Icons/Ability_Icons/BRACER-SHIELD",
            "UI/Icons/StatusEffects/FX-FLAT-TIRE",
            "UI/Icons/Categories/Crafting___Inventing/ENGINES",
            "UI/Icons/00_Item_Icons/Tools/MECHANIC-KIT",
            "UI/Icons/00_Item_Icons/Tools/FUEL-CAN",
            "UI/Icons/HUD/HUD-Enter-Car",
            "UI/Icons/HUD/HUD-Exit-Car",
            "UI/Icons/CarDashDisplays/W-Steep",
            "UI/Icons/Hazards/WIND-SQUALL",
            "UI/Icons/Ability_Icons/TIME-WARPER",
            "UI/Icons/Hazards/HAZARD-WEIRD",
            "UI/Icons/GarageStations/Garage-Car-Display",
            "UI/Icons/HUD/Hud-Misc-Floppy",
            "UI/Icons/GarageStations/Craft-Bench-1",
            "UI/Icons/00_Item_Icons/Tools/RECIPE_BLUEPRINT",
            "UI/Icons/00_Item_Icons/Tools/PRYBAR",
            "UI/Icons/Categories/Crafting___Inventing/COLLECTION-TOOLS",
            "UI/Icons/00_Item_Icons/Resources/ANCHOR-STABLE",
            "UI/Icons/00_Item_Icons/Equipment/Pack-T3",
            "UI/Icons/GarageStations/Basic-Storage",
            "UI/Icons/Categories/Crafting___Inventing/CAR-TRUNK",
            "UI/Icons/00_Item_Icons/Resources/STEEL-SCRAP",
            "UI/Images/T_Icon_Deny",
            "UI/Images/HUD/HUD_Logbook",
            "UI/Icons/GarageStations/Planning-Map",
            "UI/Icons/GarageStations/Highway-Bypass",
            "UI/Icons/00_Item_Icons/Car_Parts_-_slots/CC_TIME",
            "UI/Icons/00_Item_Icons/Car_Parts/MANOUVER/TIME-MANOUVER",
            "UI/Icons/Narrative/Q-DEEP-FACILITY-SCANNABLES",
            "UI/Icons/GarageStations/Quest-Tube",
            "UI/Icons/Categories/Logbook/LB-NARRATIVE",
            "UI/Icons/GarageStations/Craft-Bench-2",
            "UI/Icons/Categories/Crafting___Inventing/GARAGE-STATIONS",
            "UI/Icons/00_Item_Icons/Resources/LIM-CHIP",
            "UI/Icons/GarageStations/Detailing-Station",
            "UI/Images/HUD/Zoom_Icon",
            "UI/Icons/StatusEffects/FX-OVERLAP",
            "UI/Icons/HUD/HUD-Throw",
            "UI/Icons/StatusEffects/FX-SHINY",
            "UI/Icons/Categories/Logbook/LB-_RUN",
            "UI/Icons/GarageStations/Station",
            "UI/Icons/HUD/HUD-Misc-Book",
            "UI/Icons/Ability_Icons/BOOST",
            "UI/Icons/StatusEffects/FX-LOCKED",
            "UI/Icons/Minimap/BOONS/BOON-Shelter-T2_Logbook",
            "UI/Icons/Minimap/BOONS/BOON-Anomaly-Healing_Logbook",
            "UI/Icons/Minimap/BOONS/BOON-Anomaly-Charging_Logbook",
            "UI/Images/Route_Planning_Map/Expedition/T_Icon_Expedition_Junction_ZoneTrader",
            "UI/Icons/Minimap/BUILDINGS/BUILDING-Gas-Station",
            "UI/Icons/00_Item_Icons/Resources/Dumpster-Pearl",
            "UI/Icons/Logbook/Logbook-Stormchest",
            "UI/Images/Minimap/Gobbler-Cursor",
            "UI/Icons/Minimap/BUILDINGS/BUILDING-Small-Cabin",
            "UI/Icons/Minimap/BUILDINGS/BUILDING-Generic-House",
            "UI/Icons/Minimap/BUILDINGS/BUILDING-Swamp-House",
            "UI/Icons/Minimap/BUILDINGS/BUILDING-barn",
            "UI/Icons/Minimap/BUILDINGS/BUILDING-Town-Building",
            "UI/Icons/Minimap/BUILDINGS/BUILDING-Generic",
            "UI/Icons/Minimap/BUILDINGS/BUILDING-Research-Trailer",
            "UI/Icons/Minimap/BUILDINGS/BUILDING-Observation-Tower",
            "UI/Icons/Minimap/BUILDINGS/BUILDING-Radio-Station",
            "UI/Icons/Minimap/BUILDINGS/BUILDING-Swamp-Power-Station",
            "UI/Icons/Minimap/BUILDINGS/BUILDING-Train-Car",
            "UI/Icons/GarageStations/Gas-Pump",
            "UI/Images/Minimap/Map-Tape",
            "UI/Images/Minimap/Map-Pin",
            "UI/Icons/Controllers/PC/KB-UpArrow",
            "UI/Icons/Controllers/PC/KB-DownArrow",
            "UI/Icons/Controllers/Xbox_Controller/XA",
            "UI/Images/HUD/Slot_-_Empty",
            "UI/Icons/Categories/Cosmetic/C-WHEEL",
            "UI/Icons/CarDashDisplays/Updated/W-Traction",
            "UI/Icons/00_Item_Icons/Car_Parts/Part-Handbrake",
            "UI/Icons/Categories/Crafting___Inventing/WHEELS",
            "UI/Icons/GarageStations/Highway-Bypass",
            "UI/Images/Route_Planning_Map/charge_token",
            "UI/Icons/HUD/HUD-Search",
            "UI/Icons/00_Item_Icons/Resources/GRAVITY-GEL",
            "UI/Icons/HUD/HUD-Open-Container",
            "UI/Icons/HUD/HUD-No-bag",
            "UI/Icons/Categories/Cosmetic/C-ANTENNA",
            "UI/Icons/Categories/Cosmetic/C-BOBBLE",
            "UI/Icons/Categories/Cosmetic/C-HOOD",
            "UI/Icons/Categories/Cosmetic/C-Hanger",
            "UI/Icons/Categories/Cosmetic/C-SHIFTER",
            "UI/Icons/Categories/Cosmetic/C-STICKER",
            "UI/Icons/Categories/Cosmetic/C-WHEEL",
        };
        // A missing path would leave a null at the end, so the count has to match.
        static_assert(std::size(Assets) == Count);

        // Stickers and the license plate keep their pictures with the item.
        constexpr std::string_view StickerArt = "PenDriverPro/Content/Gameplay/Inventory/Items/Car/Cosmetic/Bumper_Sticker/";
        constexpr std::string_view PlateArt = "PenDriverPro/Content/Gameplay/Inventory/Items/Car/Cosmetic/License_Plate/";

        // Where items keep their icons. Most are under 00_Item_Icons. Ability parts like Juke Jets use the ability
        // icons, garage decor the station icons, notes the clipboards, story items the narrative ones, lockboxes the
        // map's boon icons and anchors the run result screen's. Cosmetics have a cropped picture of their own.
        constexpr std::string_view ItemFolders[] = {
            "PenDriverPro/Content/UI/Icons/00_Item_Icons/",
            "PenDriverPro/Content/UI/Icons/Ability_Icons/",
            "PenDriverPro/Content/UI/Icons/Cosmetics_-_Illustrations/Cropped-Slot/",
            "PenDriverPro/Content/UI/Icons/GarageStations/",
            "PenDriverPro/Content/UI/Icons/Clipboards/",
            "PenDriverPro/Content/UI/Icons/Narrative/",
            "PenDriverPro/Content/UI/Icons/Minimap/BOONS/",
            "PenDriverPro/Content/UI/Images/RunResultScreen/Anchor_Energy/",
            StickerArt,
            PlateArt,
        };

        // The sticker art and the stickers' and plate's own pictures are drawn in their own colours, the way the game
        // shows them. The rest are white, or one colour like the cosmetic sketches, and take the caller's tint.
        constexpr std::string_view ColouredFolders[] = {
            "PenDriverPro/Content/UI/Icons/00_Item_Icons/Collectibles/Illo_-_Stickers/",
            "PenDriverPro/Content/Gameplay/Inventory/Items/Car/Cosmetic/Bumper_Sticker/",
            "PenDriverPro/Content/Gameplay/Inventory/Items/Car/Cosmetic/License_Plate/",
        };

        // Written by Load, then only read once the atlas is ready.
        std::unordered_map<std::string, Icon> items;

        // Where an item's picture sits in the paks, to read it again at full size.
        struct Source
        {
            pak::Place texture;
            pak::Place bulk;
            bool hasBulk = false;
            bool coloured = false;
            // One of the menu's own icons, which keeps its dark detail the way Load does it.
            bool fixed = false;
        };
        std::unordered_map<Icon, Source> sources;

        // Some, like the map tape, are a white shape with dark detail inside. On a mostly white one the dark parts show
        // through, so the detail survives the tint. A grey one, like the shiny star, stays as it is.
        void KeepDetail(xt::ui::icons::Image& image)
        {
            if (image.colour.size() != image.alpha.size() * 3)
                return;
            std::vector<int> light(image.alpha.size());
            int64_t total = 0;
            int64_t kept = 0;
            for (size_t p = 0; p < light.size(); ++p)
            {
                light[p] = (image.colour[p * 3] * 299 + image.colour[p * 3 + 1] * 587 + image.colour[p * 3 + 2] * 114) / 1000;
                total += image.alpha[p];
                kept += image.alpha[p] * light[p] / 255;
            }
            if (total && kept * 10 >= total * 6)
                for (size_t p = 0; p < light.size(); ++p)
                    image.alpha[p] = static_cast<unsigned char>(image.alpha[p] * light[p] / 255);
        }
    }

    void Load()
    {
        const auto started = std::chrono::steady_clock::now();
        std::vector<std::string> paths;
        for (const char* asset : Assets)
            paths.push_back(std::string("PenDriverPro/Content/") + asset + ".uexp");
        for (const auto folder : ItemFolders)
            paths.push_back(std::string(folder) + "*");
        std::unordered_map<std::string, pak::Place> places;
        const auto files = pak::Read(paths::ExeDir().parent_path().parent_path() / "Content" / "Paks", paths, places);

        size_t read = 0;
        for (size_t i = 0; i < Count; ++i)
        {
            const auto file = files.find(paths[i]);
            if (file == files.end())
            {
                log::Warn("icon {} isn't in the paks", Assets[i]);
                continue;
            }
            auto image = texture::Decode(file->second);
            if (image)
                KeepDetail(*image);
            if (image && xt::ui::icons::Add(static_cast<Icon>(i + 1), *image))
            {
                ++read;
                sources.emplace(static_cast<Icon>(i + 1), Source{places[paths[i]], {}, false, false, true});
            }
            else
                log::Warn("icon {} couldn't be decoded", Assets[i]);
        }
        // With none of them read the paks aren't this build's, so the kit's glyphs stand in everywhere.
        if (!read)
            return;

        // In path order, so each item keeps the same Icon from one start to the next.
        std::vector<std::string_view> found;
        // The item folders also hold meshes and materials, so only their pictures count there.
        const auto picture = [](std::string_view path) {
            if (!path.starts_with("PenDriverPro/Content/Gameplay/"))
                return true;
            const auto name = path.substr(path.rfind('/') + 1);
            return name.starts_with("T_") && name.ends_with("_D.uexp");
        };
        for (const auto& file : files)
            if (file.first.ends_with(".uexp") && picture(file.first) &&
                std::ranges::any_of(ItemFolders, [&file](std::string_view folder) { return file.first.starts_with(folder); }))
                found.push_back(file.first);
        std::ranges::sort(found);
        constexpr std::string_view Content = "PenDriverPro/Content/";
        int next = static_cast<int>(Icon::Count);
        for (const auto path : found)
        {
            const auto bulk = files.find(std::string(path.substr(0, path.size() - 5)) + ".ubulk");
            const auto image = texture::Decode(files.find(std::string(path))->second, bulk == files.end() ? nullptr : &bulk->second);
            const auto icon = static_cast<Icon>(next);
            const bool coloured = std::ranges::any_of(ColouredFolders, [path](std::string_view folder) { return path.starts_with(folder); });
            // Rows and markers draw them small, so they skip the biggest size to keep the atlas down.
            if (!image || !xt::ui::icons::Add(icon, *image, coloured, true))
                continue;
            ++next;
            Source source{places[std::string(path)], {}, false, coloured};
            if (bulk != files.end())
            {
                source.bulk = places[bulk->first];
                source.hasBulk = true;
            }
            sources.emplace(icon, std::move(source));
            const auto package = std::string("/Game/") + std::string(path.substr(Content.size(), path.size() - Content.size() - 5));
            items.emplace(package, icon);
        }

        xt::ui::icons::Finish();
        const auto took = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started);
        log::Info("icons {} of {} and {} of {} item icons read in {} ms", read, Count, items.size(), found.size(), took.count());
    }

    Icon PictureIn(std::string_view folder)
    {
        if (!Ready())
            return Icon::None;
        // The map has no order, so the lowest Icon wins, which is the first by path.
        Icon best = Icon::None;
        for (const auto& [package, icon] : items)
            if (package.starts_with(folder) && (best == Icon::None || icon < best))
                best = icon;
        return best;
    }

    bool Art(Icon icon, xt::ui::icons::Image& image)
    {
        if (!Ready())
            return false;
        const auto found = sources.find(icon);
        if (found == sources.end())
            return false;
        const auto data = pak::ReadAt(found->second.texture);
        const auto bulk = found->second.hasBulk ? pak::ReadAt(found->second.bulk) : std::vector<unsigned char>{};
        auto decoded = data.empty() ? std::nullopt : texture::Decode(data, bulk.empty() ? nullptr : &bulk);
        if (!decoded)
            return false;
        if (found->second.fixed)
            KeepDetail(*decoded);
        // A shape takes the menu's tint, so it carries no colours of its own.
        if (!found->second.coloured)
            decoded->colour.clear();
        image = std::move(*decoded);
        return true;
    }

    Icon Item(std::string_view package)
    {
        if (!Ready())
            return Icon::None;
        const auto found = items.find(std::string(package));
        return found == items.end() ? Icon::None : found->second;
    }
}
