#include "core/reflect.h"

#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>

#include "core/engine.h"
#include "tpdm.h"
#include "xt/core/log.h"

namespace tpdm::reflect
{
    namespace
    {
        std::mutex lock;
        std::unordered_map<std::string, std::optional<int32_t>> cache;
        std::unordered_set<std::string> missingClasses;

        const ue::UStruct* FindClass(std::string_view name)
        {
            return reinterpret_cast<const ue::UStruct*>(engine::FindClass(name));
        }
    }

    std::optional<int32_t> FieldOffset(const void* type, std::string_view propertyName)
    {
        for (auto field = ue::ChildPropertiesOf(static_cast<const ue::UStruct*>(type)); field; field = ue::NextOf(field))
            if (engine::NameMatches(ue::NameOf(field), propertyName))
                return ue::OffsetOf(reinterpret_cast<const ue::FProperty*>(field));
        return std::nullopt;
    }

    std::optional<int32_t> NestedOffset(std::string_view className, std::initializer_list<std::string_view> path)
    {
        const ue::UStruct* type = FindClass(className);
        int32_t total = 0;
        size_t left = path.size();
        for (const auto name : path)
        {
            const ue::FField* found = nullptr;
            for (auto walk = type; walk && !found; walk = ue::SuperOf(walk))
                for (auto field = ue::ChildPropertiesOf(walk); field; field = ue::NextOf(field))
                    if (engine::NameEquals(ue::NameOf(field), name))
                    {
                        found = field;
                        break;
                    }
            if (!found)
                return std::nullopt;
            total += ue::OffsetOf(reinterpret_cast<const ue::FProperty*>(found));
            // Every name but the last is a struct property, which has an inner type.
            if (--left)
                type = ue::Read<const ue::UStruct*>(found, ue::off::StructPropertyStruct);
        }
        return total;
    }

    std::optional<int32_t> Offset(std::string_view className, std::string_view propertyName)
    {
        std::string key = std::string(className) + "." + std::string(propertyName);
        std::scoped_lock guard(lock);
        if (const auto it = cache.find(key); it != cache.end())
            return it->second;

        // A Blueprint class may only load later, like in the garage, so a missing class isn't cached.
        const auto found = FindClass(className);
        if (!found)
        {
            if (missingClasses.emplace(className).second)
                log::Warn("class {} not loaded", className);
            return std::nullopt;
        }

        std::optional<int32_t> result;
        for (auto type = found; type && !result; type = ue::SuperOf(type))
            for (auto field = ue::ChildPropertiesOf(type); field; field = ue::NextOf(field))
                if (engine::NameEquals(ue::NameOf(field), propertyName))
                {
                    result = ue::OffsetOf(reinterpret_cast<const ue::FProperty*>(field));
                    break;
                }

        if (!result)
            log::Warn("property {} not found", key);
        cache.emplace(std::move(key), result);
        return result;
    }
}
