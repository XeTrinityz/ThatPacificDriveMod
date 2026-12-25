#pragma once

#include <cstdint>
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

    // Where a file sits in its pak, so it can be read again later without going through the pak's index.
    struct Place
    {
        std::filesystem::path pak;
        int64_t offset = 0;
        bool zlib = false;
    };

    // The same read, which also notes where each file it found sits.
    std::unordered_map<std::string, std::vector<unsigned char>> Read(const std::filesystem::path& folder,
        const std::vector<std::string>& paths, std::unordered_map<std::string, Place>& places);

    // Any thread. The file at a place Read noted, or empty when it can't be read.
    std::vector<unsigned char> ReadAt(const Place& place);
}
