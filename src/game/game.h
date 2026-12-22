#pragma once

#include <cstdint>
#include <cstring>
#include <functional>
#include <vector>
#include <optional>
#include <string>
#include <string_view>

#include "core/reflect.h"
#include "core/ue.h"
#include "tpdm.h"

// The game's own objects, found by class name and kept as weak pointers. Everything here except the
// Has functions runs on the game thread.
namespace tpdm::game
{
    // Looks again for whatever is gone, at most once a second. `search` is false when nobody needs
    // the objects right now, so the menu being closed costs nothing.
    void Refresh(bool search);

    ue::UObject* Player();
    ue::UObject* CarManager();
    ue::UObject* CharacterManager();
    ue::UObject* StatusEffectManager();
    ue::UObject* Car();
    ue::UObject* Controller();
    ue::UObject* TimeOfDay();
    ue::UObject* EventDirector();
    ue::UObject* InventoryManager();
    ue::UObject* AutoSave();
    ue::UObject* Hud();
    ue::UObject* ProgressionManager();
    ue::UObject* StormManager();
    ue::UObject* QuestManager();
    ue::UObject* ChartManager();
    ue::UObject* GameInstance();
    ue::UObject* Waypoint();
    ue::UObject* ResourceDirector();
    ue::UObject* AmbienceManager();
    ue::UObject* HazardManager();
    ue::UObject* NuxManager();

    // For row locks on the render thread.
    bool HasPlayer();
    bool HasCarManager();
    bool HasCharacterManager();
    bool HasCar();
    bool HasController();
    bool HasTimeOfDay();
    bool HasEventDirector();
    bool HasInventoryManager();
    bool HasAutoSave();
    bool HasHud();
    bool HasProgressionManager();
    bool HasStatusEffectManager();
    bool HasStormManager();
    bool HasQuestManager();
    bool HasWaypoint();
    bool HasResourceDirector();
    bool HasAmbienceManager();
    bool HasHazardManager();
    bool HasNuxManager();

    // Calls a function with no parameters, like the game's debug actions. Takes the real name, which can have
    // spaces where the dump shows underscores. False when it doesn't exist.
    bool Call(ue::UObject* object, std::string_view function);

    // A function's parameters, set by name. Starts zeroed.
    class Params
    {
    public:
        explicit Params(ue::UFunction* function);

        template <class T>
        bool Set(std::string_view name, T value)
        {
            const auto offset = reflect::FieldOffset(function, name);
            if (!offset || *offset + sizeof(T) > buffer.size())
                return Missing(name);
            std::memcpy(buffer.data() + *offset, &value, sizeof(T));
            return true;
        }

        template <class T>
        std::optional<T> Get(std::string_view name)
        {
            const auto offset = reflect::FieldOffset(function, name);
            if (!offset || *offset + sizeof(T) > buffer.size())
            {
                Missing(name);
                return std::nullopt;
            }
            T value;
            std::memcpy(&value, buffer.data() + *offset, sizeof(T));
            return value;
        }

        // Copies an array the function filled in. The engine allocated it with its own allocator, which we
        // can't reach, so the array's few bytes are left behind on purpose.
        template <class T>
        std::vector<T> Array(std::string_view name)
        {
            const auto array = Get<ue::TArray<T>>(name);
            if (!array || !array->Data || array->Num <= 0)
                return {};
            return std::vector<T>(array->Data, array->Data + array->Num);
        }

        void* Data();

    private:
        bool Missing(std::string_view name) const;
        ue::UFunction* function;
        std::vector<uint8_t> buffer;
    };

    // For functions that take parameters. `fill` sets them and returns false to cancel the call. `after`
    // reads what the function wrote back.
    bool Call(ue::UObject* object, std::string_view function, const std::function<bool(Params&)>& fill,
        const std::function<void(Params&)>& after = {});

    // Calls a function and reads the one value it hands back. Empty when the function or the value is missing.
    template <class T>
    std::optional<T> Return(ue::UObject* object, std::string_view function, const std::function<bool(Params&)>& fill = {},
        std::string_view out = "ReturnValue")
    {
        std::optional<T> value;
        Call(object, function, fill, [&value, out](Params& params) { value = params.Get<T>(out); });
        return value;
    }

    // An actor of a class found by its short name, like "CameraActor". `context` is any object in the world to spawn
    // it in. It always spawns, so nothing in the way can stop it. Null when the engine is missing something.
    ue::UObject* Spawn(ue::UObject* context, std::string_view className, const ue::FTransform& transform);

    // The class default object, which static functions like GameplayStatics' are called on.
    ue::UObject* Defaults(std::string_view className);

    // An FName the engine finds or adds, through the game's own string library.
    std::optional<ue::FName> MakeName(std::wstring_view text);

    // An FText the engine makes, through the game's own text library.
    std::optional<ue::FText> MakeText(std::wstring_view text);

    // An FText as UTF-8, through the game's own text library. Every call leaves the engine's string behind, since its
    // buffer came from the engine's allocator, so cache what's read often.
    std::string TextString(const ue::FText& text);

    // The item in the player's active hand, or null.
    ue::UObject* HeldItem(ue::UObject* player);

    // The actor's components of one class, by its short name.
    std::vector<ue::UObject*> ComponentsOf(ue::UObject* actor, std::string_view className);

    template <class T>
    std::optional<T> Read(const ue::UObject* object, std::string_view className, std::string_view property)
    {
        const auto offset = reflect::Offset(className, property);
        if (!object || !offset)
            return std::nullopt;
        return ue::Read<T>(object, static_cast<size_t>(*offset));
    }
}
