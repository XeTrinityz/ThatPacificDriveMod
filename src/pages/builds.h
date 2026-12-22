#pragma once

#include "tpdm.h"
#include "xt/features/feature.h"

// The builds: a full set of car parts in one go.
namespace tpdm::pages::builds
{
    // Before the first frame. The Fit a Build row, whose options are the builds.
    Group* FitABuild();
}
