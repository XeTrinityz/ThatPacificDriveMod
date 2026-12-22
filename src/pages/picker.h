#pragma once

#include <string>
#include <utility>
#include <vector>

#include "core/ue.h"
#include "tpdm.h"
#include "xt/features/catalog.h"

// The Items page's Add tab: a browser of every item the game hands out, added where the player picks.
namespace tpdm::pages::picker
{
    // Before the first frame. `kits` are the buttons that add a ready-made set, shown with the browser's actions.
    void AddTab(catalog::Page& page, std::vector<Button*> kits);
    // Game thread. The car parts the Add tab lists, with their names, or empty while the list is still being built.
    std::vector<std::pair<ue::UObject*, std::string>> CarParts();
    // Game thread. The same for the car's cosmetics, paints and decals included.
    std::vector<std::pair<ue::UObject*, std::string>> Cosmetics();
}
