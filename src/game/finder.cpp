#include "game/finder.h"

#include <algorithm>
#include <windows.h>

#include "game/game.h"
#include "tpdm.h"

namespace tpdm::world
{
    namespace
    {
        constexpr int32_t FinderSlice = 20000;
        constexpr ULONGLONG FinderRest = 2000;
    }

    Finder::Finder(std::vector<std::string> names, std::string locateWith)
        : classNames(std::move(names)), locate(std::move(locateWith))
    {
    }

    int Finder::KindOf(ue::UClass* type)
    {
        if (const auto it = kinds.find(type); it != kinds.end())
            return it->second;
        int kind = -1;
        for (auto walk = reinterpret_cast<const ue::UStruct*>(type); walk && kind < 0; walk = ue::SuperOf(walk))
        {
            const auto name = ue::NameOf(reinterpret_cast<const ue::UObject*>(walk));
            for (size_t i = 0; i < classNames.size(); ++i)
                if (engine::NameEquals(name, classNames[i]))
                {
                    kind = static_cast<int>(i);
                    break;
                }
        }
        kinds.emplace(type, kind);
        return kind;
    }

    void Finder::Step()
    {
        if (index < 0)
        {
            const ULONGLONG now = GetTickCount64();
            if (now < nextLook)
                return;
            // A new map unloads the old one's classes, and their addresses can go to others.
            if (const auto current = engine::World(); current != world)
            {
                world = current;
                kinds.clear();
            }
            next.clear();
            index = 0;
        }

        const int32_t end = std::min(index + FinderSlice, engine::ObjectCount());
        for (; index < end; ++index)
        {
            // Class defaults and the templates a Blueprint keeps its components in aren't in the world.
            const auto object = engine::ObjectAt(index);
            if (!object || engine::IsTemplate(object))
                continue;
            const int kind = KindOf(ue::ClassOf(object));
            if (kind < 0)
                continue;
            if (const auto weak = engine::MakeWeak(object); weak.Get())
                next.push_back({weak, static_cast<size_t>(kind)});
        }
        if (index < engine::ObjectCount())
            return;

        for (auto& entry : next)
            if (const auto actor = entry.actor.Get())
                game::Call(actor, locate, {},
                    [&entry](game::Params& params) { entry.at = params.Get<ue::FVector>("ReturnValue").value_or(ue::FVector{}); });
        found.swap(next);
        index = -1;
        nextLook = GetTickCount64() + FinderRest;
    }

    const std::vector<Finder::Found>& Finder::Actors() const
    {
        return found;
    }
}
