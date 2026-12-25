#pragma once

#include <vector>

#include "tpdm.h"
#include "xt/features/browser.h"
#include "xt/features/feature.h"

// The builds: a full set of car parts in one go.
namespace tpdm::pages::builds
{
    // Before the first frame. A button for each build, the default one first, for the list they sit under.
    std::vector<Button*> Buttons(const xt::Browser* shelf);
}
