#pragma once

#include <vector>

#include "tpdm.h"
#include "xt/features/feature.h"

// The car's finish beyond its paint: the rust the parts are drawn with, and the colour of their bare metal, like the
// steel frames around the door windows.
namespace tpdm::pages::finish
{
    // Before the first frame. The No Rust and Paint Bare Metal rows, for the Looks tab.
    std::vector<Feature*> Rows();
}
