#pragma once

#include <filesystem>
#include <string>
#include <unordered_map>
#include <vector>

#include "tpdm.h"

// Reads files straight out of the game's .pak archives, for art the menu borrows from the game. It only knows what
// this build ships: pak version 11 with a full directory index, no encryption, and zlib or no compression.
namespace tpdm::pak
{
    // Paths are spelled as the pak lists them, like "PenDriverPro/Content/UI/Images/HUD/Wagon_Icon.uexp". A path ending
    // in * takes every file that starts with the rest. A path no pak has, or one that can't be read, is left out of the
    // result.
    std::unordered_map<std::string, std::vector<unsigned char>> Read(const std::filesystem::path& folder,
        const std::vector<std::string>& paths);
}
