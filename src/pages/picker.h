#pragma once

#include <string>
#include <utility>
#include <vector>

#include "core/ue.h"
#include "tpdm.h"
#include "xt/features/catalog.h"

// The Items page's Add tab: every item the game hands out, by category, added where the player picks.
namespace tpdm::pages::picker
{
    // Before the first frame. `kits` are the options of the Add a Kit row.
    void AddTab(catalog::Page& page, std::vector<Feature*> kits);

    // Asks for the item list before the Add tab has shown, for a tab that needs it too. Render thread.
    void Want();
    // Game thread. The car parts the Add tab lists, with their names, or empty while the list is still being built.
    std::vector<std::pair<ue::UObject*, std::string>> CarParts();
    // Game thread. The same for the car's cosmetics, paints and decals included.
    std::vector<std::pair<ue::UObject*, std::string>> Cosmetics();
}
