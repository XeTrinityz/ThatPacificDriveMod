#pragma once

#include <optional>
#include <vector>

#include "tpdm.h"
#include "xt/ui/icons.h"

// The game's own textures, read straight out of its paks. Most are white and the menu tints them by their alpha, but
// some, like the sticker art, are drawn in their own colours.
namespace tpdm::ui::texture
{
    using xt::ui::icons::Image;

    // The first mip of a cooked UTexture2D, as UE 4.27 lays it out in the .uexp. A big texture keeps that mip in its
    // .ubulk, given as `bulk`. Empty when it isn't one this reads.
    std::optional<Image> Decode(const std::vector<unsigned char>& data, const std::vector<unsigned char>* bulk = nullptr);
}
