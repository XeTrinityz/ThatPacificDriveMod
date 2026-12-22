#include "pages/route.h"

#include <atomic>
#include <cstdint>
#include <string>
#include <windows.h>

#include "core/reflect.h"
#include "game/game.h"
#include "pages/common.h"
#include "tpdm.h"
#include "xt/core/log.h"
#include "xt/features/ticker.h"

namespace tpdm::pages::route
{
    namespace
    {
        using Icon = ui::icons::Icon;

        constexpr const char* Progression = "BP_ProgressionManager_C";

        // Read while the menu is open, since the rows for leaving a run make no sense at home. Below 0 until read.
        std::atomic<int> inGarage = -1;

        // Game thread, while the menu is open.
        void Watch()
        {
            static ULONGLONG next = 0;
            const ULONGLONG now = GetTickCount64();
            if (now < next)
                return;
            next = now + 1000;
            const auto instance = game::GameInstance();
            const auto home = instance && game::Player() ? Ask(instance, "IsInGarage", "ReturnValue") : std::nullopt;
            inGarage = home ? *home : -1;
        }

        bool AtHome()
        {
            return inGarage > 0;
        }

        Button* Progress(const char* id, const char* label, const char* help, const char* function)
        {
            return ActionButton(id, label, help, &game::ProgressionManager, &game::HasProgressionManager, function);
        }
    }

    void AddTab(catalog::Page& page)
    {
        using namespace catalog;
        auto& tab = catalog::AddTab(page, "Route");
        ticker::WhileMenuOpen(&Watch);

        auto* home = Progress("route.run.home", "Return to Garage", "Ends the run as if you got out.",
            "DbgActEvt_Finish Current Run - SUCCESS_Execute");
        home->confirm = "Ends this run as a success and takes you back to the garage, the way a gateway does. This stays in "
                        "your save.";
        home->hidden = &AtHome;

        auto* abandon = Progress("route.run.abandon", "Abandon Run", "Ends the run as a failure.",
            "DbgActEvt_Finish Current Run - FAILED_Execute");
        abandon->confirm = "Ends this run as a failure and takes you back to the garage. The game takes what a lost run "
                           "costs. This stays in your save.";
        abandon->hidden = &AtHome;

        auto* gateway = ActionButton("world.zone.exit", "Open a Gateway", "Opens a gateway out of this map.",
            &game::StormManager, &game::HasStormManager, "DbgActEvt_SpawnRandomExit_Execute");
        gateway->confirm = "Opens a gateway out of this map now. It can't be closed again.";
        gateway->hidden = &AtHome;

        auto* reveal = Progress("world.zone.reveal", "Reveal Entire Map", "Uncovers every part of the map.",
            "DbgActEvt_Discover Entire Map_Execute");
        reveal->confirm = "Uncovers every part of the map. This stays in your save.";

        // The game calls them reveals inside, scanner charges on screen. It counts the ones used against the most you
        // can have, so a count of 0 means all of them back.
        auto* refill = Progress("route.map.refill", "Refill Scanner Charges", "All your scanner charges back.",
            "RechargeReveals");

        const auto revealsMissing = NewMissing();
        auto* reveals = Make<Toggle>("route.map.reveals", "Unlimited Scanner Charges", "Scanner charges never run out.");
        reveals->block = NeedsGame(revealsMissing, &game::HasProgressionManager);
        reveals->tick = [revealsMissing] {
            const auto manager = game::ProgressionManager();
            if (!manager)
                return;
            const auto used = game::Read<int32_t>(manager, Progression, "RevealsConsumed");
            if (!used)
            {
                *revealsMissing = true;
                return;
            }
            if (*used > 0 && !game::Call(manager, "RechargeReveals"))
                *revealsMissing = true;
        };

        auto* reroll = Progress("route.map.reroll", "Reroll Routes", "New routes to pick from.",
            "DbgActEvt_Rebuild Potential Routes_Execute");
        reroll->confirm = "Throws away the routes on offer and builds new ones. This stays in your save.";

        // Sets the world state's bAllowHighwayNavigation, which nothing turns off again.
        auto* highway = Progress("route.map.highway", "Allow Highway Travel", "Routes can take the highways.",
            "DbgActEvt_Set Allow Highway Navigation_Execute");
        highway->confirm = "Lets routes take the highways. The game has no way to turn it off again. This stays in your "
                           "save.";

        home->icon = Icon::Garage;
        abandon->icon = Icon::Deny;
        gateway->icon = Icon::Gateway;
        reveal->icon = Icon::Map;
        refill->icon = Icon::Scanner;
        reveals->icon = Icon::Scanner;
        reroll->icon = Icon::TimeShift;
        highway->icon = Icon::Highway;
        Add(tab, "Leave", {home, abandon, gateway}).Look("log-out", "rose");
        Add(tab, "Route Map", {reveal, refill, reveals, reroll, highway}).Look("map", "blue");
    }
}
