#pragma once

#include <atomic>
#include <format>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>

#include "core/engine.h"
#include "core/gamethread.h"
#include "core/reflect.h"
#include "features/track.h"
#include "game/game.h"
#include "game/tuning.h"
#include "tpdm.h"
#include "ui/icons.h"
#include "xt/features/catalog.h"
#include "xt/features/feature.h"

// Shared by the game pages.
namespace tpdm::pages
{
    // The items page's Storage tab: stack sizes, item sizes and storage rows.
    void AddInventory(catalog::Page& page);

    // Made by the player page and shown with the storage rows on the items page.
    Choice* QuickSlots();

    // Why a row is locked when the ProcessEvent hook didn't go in. The log says what failed.
    inline constexpr const char* NoHook = "Couldn't hook the game. Check the log";

    using Target = ue::UObject* (*)();

    // Set when the game turns out not to have a debug action, so the row locks instead of doing nothing.
    using Missing = std::shared_ptr<std::atomic<bool>>;

    inline Missing NewMissing()
    {
        return std::make_shared<std::atomic<bool>>(false);
    }

    // Game thread. Puts you, or your car, at the free camera. The camera's teleport key runs it.
    void MoveToCamera(const Missing& missing);

    // Game thread. Takes you, or the car with you in it, to just short of an actor, like a garage station. Made by the
    // teleport page.
    void GoToActor(const Missing& missing, ue::UObject* target, const std::string& label);
    // Game thread. Whether there's ground on foot beside an actor with no wall between, so a list can leave out what
    // GoToActor couldn't reach.
    bool HasOpenSpot(ue::UObject* target);

    // The items page's research and equipment unlocks, shown on the world page's Progress tab. Called once.
    std::vector<Feature*> UnlockRows();

    // The car page's moves, like Enter Car and Bring Car to Crosshair, shown on the teleport page's Car tab.
    void AddCarMoves(catalog::Tab& tab);

    // Game thread. Calls the action and remembers when it doesn't exist.
    inline void Run(const Missing& missing, Target target, const char* function)
    {
        if (const auto object = target())
            if (!game::Call(object, function))
                *missing = true;
    }

    // Game thread. Calls a function that hands back one bool, like the game's IsFlying. Empty when the
    // function or its parameter doesn't exist.
    inline std::optional<bool> Ask(ue::UObject* object, const char* function, const char* out)
    {
        return game::Return<bool>(object, function, {}, out);
    }

    // Game thread. Shows the message in the game's own HUD alerts.
    inline void Alert(const std::wstring& message)
    {
        const auto feedback = engine::FindInstance("BP_FeedbackManager_C");
        // The text's data stays with us for good, so the engine never frees it under the alert.
        const auto text = feedback ? game::MakeText(message) : std::nullopt;
        if (text)
            game::Call(feedback, "DisplayHUDAlert", [&text](game::Params& params) {
                return params.Set("Message", *text) && params.Set<uint8_t>("Alert_level", 0);
            });
    }

    // For a button: posts the action to the game thread.
    inline std::function<void()> Later(Missing missing, Target target, const char* function)
    {
        return [missing, target, function] { gamethread::Post([=] { Run(missing, target, function); }); };
    }

    // The lock most game rows share.
    inline std::function<std::string()> NeedsGame(Missing missing = nullptr, bool (*ready)() = &game::HasPlayer)
    {
        return [missing, ready]() -> std::string {
            if (missing && *missing)
                return "Not available in this version";
            if (!gamethread::Running())
                return NoHook;
            if (!game::HasPlayer() || !ready())
                return "Load a save first";
            return {};
        };
    }

    // A section made as the menu lists a tab, for the tabs whose sections come and go.
    inline catalog::Section NewSection(std::string heading, Readout* status = nullptr, std::vector<Feature*> rows = {})
    {
        catalog::Section section;
        section.heading = std::move(heading);
        section.status = status;
        section.rows = std::move(rows);
        return section;
    }

    // Gives a row its game icon, for the themes that show one.
    template <class T>
    T* WithIcon(T* row, ui::icons::Icon icon)
    {
        row->icon = icon;
        return row;
    }

    // Metres as the rows show them. Nothing below 0, which means there's nothing there.
    inline std::string Distance(float metres)
    {
        if (metres < 0)
            return {};
        return metres < 1000 ? std::format("{:.0f} m", metres) : std::format("{:.1f} km", metres / 1000);
    }

    // A button whose work runs on the game thread, locked like the rest until the game is ready.
    inline Button* PostButton(const char* id, const char* label, const char* help, bool (*ready)(), void (*run)(const Missing&))
    {
        const auto missing = NewMissing();
        auto* row = catalog::Make<Button>(id, label, help, [missing, run] { gamethread::Post([missing, run] { run(missing); }); });
        row->block = NeedsGame(missing, ready);
        return row;
    }

    // A lock with one more reason after `first`, which wins when both apply.
    inline std::function<std::string()> Also(std::function<std::string()> first, std::function<std::string()> then)
    {
        return [first = std::move(first), then = std::move(then)]() -> std::string {
            if (auto why = first(); !why.empty())
                return why;
            return then();
        };
    }

    // A button that runs one of the game's debug actions.
    inline Button* ActionButton(const char* id, const char* label, const char* help, Target target, bool (*ready)(),
        const char* function)
    {
        const auto missing = NewMissing();
        auto* row = catalog::Make<Button>(id, label, help, Later(missing, target, function));
        row->block = NeedsGame(missing, ready);
        return row;
    }

    // Game thread. The icon the game shows for a kind of item, from its own brush. Read once per kind, and None for
    // one whose icon isn't among the ones read.
    inline ui::icons::Icon ItemIcon(ue::UObject* archetype)
    {
        static std::unordered_map<ue::UObject*, ui::icons::Icon> known;
        if (!archetype)
            return {};
        if (const auto found = known.find(archetype); found != known.end())
            return found->second;
        static const auto icon = reflect::Offset("ItemArchetype", "Icon");
        static const auto resource = reflect::NestedOffset("ItemArchetype", {"Icon", "ResourceObject"});
        if (!icon || !resource)
            return {};
        // The texture's package is its asset path, like /Game/UI/Icons/00_Item_Icons/Car_Parts/ENGINE/ENGINE-T3.
        const auto read = [](ue::UObject* texture) {
            const auto package = texture ? ue::OuterOf(texture) : nullptr;
            return package ? engine::Name(package) : std::string{};
        };
        auto path = read(ue::Read<ue::UObject*>(archetype, static_cast<size_t>(*resource)));
        // A cosmetic's own icon is only its kind's, like every shifter's. The game draws its own picture from the slot
        // preview the item keeps among its alternate icons.
        if (path.find("Collectibles/Generic") != std::string::npos || path.find("PLACEHOLDER") != std::string::npos)
        {
            const auto utils = game::Defaults("BFL_Widget_Utils_C");
            const auto function = utils ? engine::FindFunction(utils, "GetAltIcons") : nullptr;
            const auto brush = function ? reflect::FieldOffset(function, "IconBrush") : std::nullopt;
            if (brush)
                game::Call(
                    utils, "GetAltIcons",
                    [archetype](game::Params& params) {
                        return params.Set<ue::UObject*>("IA", archetype) && params.Set<bool>("bGetFullPreview", false) &&
                               params.Set<bool>("bDecal", false) && params.Set<ue::UObject*>("__WorldContext", game::InventoryManager());
                    },
                    [&](game::Params& params) {
                        const auto texture = ue::Read<ue::UObject*>(params.Data(), static_cast<size_t>(*brush + *resource - *icon));
                        if (const auto alternate = read(texture); !alternate.empty() && alternate.find("PLACEHOLDER") == std::string::npos)
                            path = alternate;
                    });
        }
        auto found = path.empty() ? ui::icons::Icon{} : ui::icons::Item(path);
        // Like the license plate, which has no icon at all, only the picture it's drawn with beside it.
        if (found == ui::icons::Icon{})
        {
            const auto own = engine::Name(ue::OuterOf(archetype));
            found = ui::icons::PictureIn(own.substr(0, own.rfind('/') + 1) + "T_");
        }
        known.emplace(archetype, found);
        return found;
    }

    // A slider in percent that holds a set of the game's tuning values at their originals times it. The tags must
    // outlive the row.
    inline Slider* TuningSlider(const char* id, const char* label, const char* help, float least, float most, float step,
        std::span<const wchar_t* const> tags)
    {
        auto* row = catalog::Make<Slider>(id, label, help, least, most, step, 100.0f, "%");
        row->block = NeedsGame();
        auto scaled = std::make_shared<tuning::Scaled>();
        row->tick = [row, scaled, tags] { tuning::Keep(*scaled, tags, row->Value() / 100.0f); };
        row->restore = [scaled] { tuning::Drop(*scaled); };
        return row;
    }

    // A toggle that holds a set of tuning values at their originals times `factor` while it's on.
    inline Toggle* TuningToggle(const char* id, const char* label, const char* help, std::span<const wchar_t* const> tags,
        float factor)
    {
        auto* row = catalog::Make<Toggle>(id, label, help);
        row->block = NeedsGame();
        auto scaled = std::make_shared<tuning::Scaled>();
        row->tick = [scaled, tags, factor] { tuning::Keep(*scaled, tags, factor); };
        row->restore = [scaled] { tuning::Drop(*scaled); };
        return row;
    }

    // A flag the game reads live, held at `held` while the row is on. The tracker puts the old value back.
    inline Toggle* FlagToggle(const char* id, const char* label, const char* help, Target target, bool (*ready)(),
        const char* className, const char* field, bool held = true)
    {
        auto* row = catalog::Make<Toggle>(id, label, help);
        const auto missing = NewMissing();
        row->block = NeedsGame(missing, ready);
        row->tick = [row, missing, target, className, field, held] {
            const auto object = target();
            if (!object)
                return;
            if (const auto offset = reflect::Offset(className, field))
                track::Write<bool>(row, object, *offset, held);
            else
                *missing = true;
        };
        return row;
    }
}
