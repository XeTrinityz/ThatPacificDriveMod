#pragma once

#include <cstdint>
#include <initializer_list>
#include <optional>
#include <string_view>

#include "tpdm.h"

namespace tpdm::reflect
{
    // Byte offset of a property on a class, found by name through the game's own type data.
    // Walks up the parent classes. Hits and missing properties are cached. A class that isn't loaded
    // yet is looked up again next time.
    std::optional<int32_t> Offset(std::string_view className, std::string_view propertyName);

    // The same for a function's parameters or any struct already in hand. Not cached.
    std::optional<int32_t> FieldOffset(const void* type, std::string_view propertyName);

    // Offset of a field inside a struct field, like "Component.Item.Quantity", from the class's start. Not cached.
    std::optional<int32_t> NestedOffset(std::string_view className, std::initializer_list<std::string_view> path);
}
