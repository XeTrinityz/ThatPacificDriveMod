#pragma once

#include <atomic>
#include <format>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>
#include <windows.h>

#include "core/engine.h"
#include "core/gamethread.h"
#include "core/reflect.h"
#include "features/track.h"
#include "game/game.h"
#include "game/tuning.h"
#include "tpdm.h"
#include "ui/icons.h"
#include "xt/toast.h"
#include "xt/features/browser.h"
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

    // Game thread. Calls a function that hands back one bool, like the game's IsFlying. Empty when the
    // function or its parameter doesn't exist.
    inline std::optional<bool> Ask(ue::UObject* object, const char* function, const char* out)
    {
        return game::Return<bool>(object, function, {}, out);
    }

    // What a job on the game thread has to say goes out as a toast under the row it ran for.
    namespace report
    {
        // Game thread. The row whose job is running, and whether the job has said anything yet.
        inline Feature* row = nullptr;
        inline bool said = false;
        // Game thread. Where a browser action's job puts what it has to say, for the browser to show.
        inline xt::browse::Outcome* heard = nullptr;
        // The button being pressed, on the thread that pressed it.
        inline thread_local Feature* pressed = nullptr;

        inline void Say(const std::wstring& message, bool failed)
        {
            const int wide = static_cast<int>(message.size());
            std::string text(static_cast<size_t>(WideCharToMultiByte(CP_UTF8, 0, message.data(), wide, nullptr, 0, nullptr, nullptr)), '\0');
            WideCharToMultiByte(CP_UTF8, 0, message.data(), wide, text.data(), static_cast<int>(text.size()), nullptr, nullptr);
            if (heard)
                *heard = {std::move(text), failed};
            else if (row)
            {
                said = true;
                row->Flash(std::move(text), failed);
            }
            else if (failed)
                toast::Warn(std::move(text));
            else
                toast::Success(std::move(text));
        }
    }

    // Game thread. Says why a job couldn't act, like "No room beside the car", as a warning.
    inline void Alert(const std::wstring& message)
    {
        report::Say(message, true);
    }

    // Game thread. Says what a job did, in place of the plain Done.
    inline void Tell(const std::wstring& message)
    {
        report::Say(message, false);
    }

    // Game thread. Runs a job for a browser's action and hands back what it said, or Done.
    template <class Job>
    xt::browse::Outcome Heard(Job&& job)
    {
        xt::browse::Outcome said;
        report::heard = &said;
        job();
        report::heard = nullptr;
        return said;
    }

    // Game thread. Runs a row's job, then says Done under the row's name unless the job said something itself.
    template <class Job>
    void RunFor(Feature* row, Job&& job)
    {
        report::row = row;
        report::said = false;
        job();
        if (!report::said)
            row->Flash({});
        report::row = nullptr;
    }

    // Runs a job on the game thread for a row, which then says how it went.
    template <class Job>
    void PostFor(Feature* row, Job job)
    {
        gamethread::Post([row, job = std::move(job)]() mutable { RunFor(row, job); });
    }

    // Runs a job on the game thread, for the row being pressed when there is one.
    template <class Job>
    void PostJob(Job job)
    {
        if (auto* row = report::pressed)
            PostFor(row, std::move(job));
        else
            gamethread::Post([job = std::move(job)]() mutable {
                // A row's job that faulted leaves its row set, and this one isn't that row's.
                report::row = nullptr;
                job();
            });
    }

    // Wraps what a button runs, so the jobs it posts know their row. `self` holds the row once it's made.
    inline std::function<void()> Pressing(std::shared_ptr<Feature*> self, std::function<void()> press)
    {
        return [self, press = std::move(press)] {
            struct Scope
            {
                ~Scope() { report::pressed = nullptr; }
            } scope;
            report::pressed = *self;
            press();
        };
    }

    // For a Choice that runs: the jobs its run posts know their row. Call it once `run` is set.
    inline void Reporting(Choice& row)
    {
        row.run = Pressing(std::make_shared<Feature*>(&row), std::move(row.run));
    }

    // A button whose jobs say how they went.
    inline Button* JobButton(std::string id, std::string label, std::string help, std::function<void()> press)
    {
        auto self = std::make_shared<Feature*>(nullptr);
        auto* row = catalog::Make<Button>(std::move(id), std::move(label), std::move(help), Pressing(self, std::move(press)));
        *self = row;
        return row;
    }

    // The same for a row the page keeps itself, like one made as a list is read.
    inline std::unique_ptr<Button> NewJobButton(std::string id, std::string label, std::string help, std::function<void()> press)
    {
        auto self = std::make_shared<Feature*>(nullptr);
        auto row = std::make_unique<Button>(std::move(id), std::move(label), std::move(help), Pressing(self, std::move(press)));
        *self = row.get();
        return row;
    }

    // Game thread. Calls the action and remembers when it doesn't exist. A row's job says so too. A tick only locks its
    // row.
    inline void Run(const Missing& missing, Target target, const char* function)
    {
        if (const auto object = target())
            if (!game::Call(object, function))
            {
                *missing = true;
                if (report::row)
                    Alert(L"Not in this game version. Check for an update");
            }
    }

    // Why a game row can't be used right now.
    inline std::function<std::string()> NeedsGame(Missing missing = nullptr, bool (*ready)() = &game::HasPlayer)
    {
        return [missing, ready]() -> std::string {
            if (missing && *missing)
                return "Not in this game version. Check for an update";
            if (!gamethread::Running())
                return NoHook;
            if (!game::HasPlayer() || !ready())
                return "Load a save first";
            return {};
        };
    }

    // Locks a row the way most game rows are. It only locks the row, so what's on keeps its hold through a loading screen
    // and in the main menu, like stack sizes, which count for every item at once. A tick that finds a piece of the game
    // missing keeps trying, since some pieces only turn up later.
    inline void Lock(Feature& row, Missing missing = nullptr, bool (*ready)() = &game::HasPlayer)
    {
        row.wait = NeedsGame(missing, ready);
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

    // Gives a row its game icon.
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
        auto* row = JobButton(id, label, help, [missing, run] { PostJob([missing, run] { run(missing); }); });
        Lock(*row, missing, ready);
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
        auto* row = JobButton(id, label, help,
            [missing, target, function] { PostJob([missing, target, function] { Run(missing, target, function); }); });
        Lock(*row, missing, ready);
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
        Lock(*row);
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
        Lock(*row);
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
        Lock(*row, missing, ready);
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
