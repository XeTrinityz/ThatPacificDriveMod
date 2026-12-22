#pragma once

#include "pages/common.h"
#include "tpdm.h"

// Third Person on the Player page. The body gets a plain material, the held tool a copy in the hand, and the aim still
// starts at your head. Game thread.
namespace tpdm::pages::thirdperson
{
    // Keeps you in third person while `wanted`, and puts everything back once it isn't.
    void Keep(const Feature* row, const Missing& missing, bool wanted);
}
