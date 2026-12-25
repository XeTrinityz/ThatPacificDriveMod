#include "game/game.h"

#include <algorithm>
#include <atomic>
#include <format>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <windows.h>

#include "core/engine.h"
#include "core/gamethread.h"
#include "tpdm.h"
#include "xt/core/log.h"

namespace tpdm::game
{
    namespace
    {
        struct Cached
        {
            const char* className;
            engine::Weak weak;
            std::atomic<bool> present = false;
            ULONGLONG lastSearch = 0;
        };

        Cached player{"PDP_MainCharacter_C"};
        Cached carManager{"BP_CarManager_C"};
        Cached characterManager{"BP_MainCharacterManager_C"};
        Cached statusEffectManager{"BP_StatusEffectManager_C"};
        Cached car{"BP_PlayerCarNew_C"};
        Cached controller{"BP_PlayerController_MainCharacter_C"};
        Cached timeOfDay{"BP_ToDManager_C"};
        Cached eventDirector{"BP_GameplayEventDirector_C"};
        Cached inventoryManager{"BP_InventoryManager_C"};
        Cached autoSave{"BP_AutoSaveDirector_C"};
        Cached hud{"PDP_Game_Hud_C"};
        Cached progressionManager{"BP_ProgressionManager_C"};
        Cached stormManager{"BP_StormManager_C"};
        Cached questManager{"BP_QuestManager_C"};
        // Keeps the run in progress, whose route holds the map's board.
        Cached chartManager{"BP_ChartManager_C"};
        Cached gameInstance{"DrivingGameInstance"};
        // The pin the player puts on the map.
        Cached waypoint{"BP_WaypointActor_C"};
        // Runs health regen and the other resources over time.
        Cached resourceDirector{"BP_ResourceDirector_C"};
        // Birds, fireflies, Bigfoot and the other sights the Zone shows now and then.
        Cached ambienceManager{"BP_AmbienceManager_C"};
        // Spawns single anomalies, like a landmine by you.
        Cached hazardManager{"BP_HazardManager_C"};
        // The tutorial pop-ups.
        Cached nuxManager{"BP_NUXManager_C"};

        // Looked for by Refresh, so their row locks are right while the menu is open.
        Cached* const refreshed[] = {&player, &carManager, &characterManager, &car, &controller, &timeOfDay,
            &eventDirector, &inventoryManager, &autoSave, &hud, &progressionManager, &statusEffectManager, &stormManager,
            &questManager, &waypoint, &resourceDirector, &ambienceManager, &hazardManager, &nuxManager};

        // Game thread. A broken name would otherwise log on every tick that runs into it.
        void WarnOnce(std::string text)
        {
            static std::unordered_set<std::string> said;
            if (said.insert(text).second)
                log::Warn("{}", text);
        }

        void NoFunction(const ue::UObject* object, std::string_view function)
        {
            WarnOnce(std::format("{} has no function {}",
                object ? engine::Name(reinterpret_cast<const ue::UObject*>(ue::ClassOf(object))) : "null", function));
        }

        ue::UObject* Resolve(Cached& cached, bool search)
        {
            if (const auto object = cached.weak.Get())
            {
                cached.present = true;
                return object;
            }
            cached.present = false;
            if (!search || !engine::Ready())
                return nullptr;

            const ULONGLONG now = GetTickCount64();
            if (now - cached.lastSearch < 1000)
                return nullptr;
            cached.lastSearch = now;

            const auto object = engine::FindInstance(cached.className);
            if (!object)
                return nullptr;
            cached.weak = engine::MakeWeak(object);
            cached.present = true;
            log::Info("found {} at {}", cached.className, static_cast<void*>(object));
            return object;
        }

        // The game holds over a million objects, and going over them all at once drops frames. So everything missing is
        // looked for in one walk, some objects a tick. With no player nothing is being played, so it can hurry.
        constexpr int32_t SearchSlice = 20000;
        constexpr int32_t LoadingSlice = 200000;
        constexpr ULONGLONG SearchRest = 1000;
        int32_t searchAt = 0;
        ULONGLONG searchAgain = 0;
        // Which of `refreshed` a class is, or null. Only good for one walk, since a class can be unloaded and its memory
        // go to another.
        std::unordered_map<const ue::UObject*, Cached*> kindOf;

        void Search(ULONGLONG now)
        {
            if (searchAt == 0)
            {
                if (now < searchAgain)
                    return;
                kindOf.clear();
            }
            const int32_t count = engine::ObjectCount();
            const int32_t end = std::min(count, searchAt + (player.present ? SearchSlice : LoadingSlice));
            for (; searchAt < end; ++searchAt)
            {
                const auto object = engine::ObjectAt(searchAt);
                if (!object)
                    continue;
                const auto type = reinterpret_cast<const ue::UObject*>(ue::ClassOf(object));
                const auto [it, added] = kindOf.try_emplace(type, nullptr);
                if (added)
                    for (const auto cached : refreshed)
                        if (engine::NameEquals(ue::NameOf(type), cached->className))
                            it->second = cached;
                const auto cached = it->second;
                if (!cached || cached->present || engine::IsTemplate(object) || !engine::ClassIs(object, cached->className))
                    continue;
                cached->weak = engine::MakeWeak(object);
                cached->present = true;
                log::Info("found {} at {}", cached->className, static_cast<void*>(object));
            }
            if (searchAt < count)
                return;
            searchAt = 0;
            searchAgain = now + SearchRest;
        }
    }

    void Refresh(bool search)
    {
        bool missing = false;
        for (const auto cached : refreshed)
            missing |= !Resolve(*cached, false);
        if (!search || !missing || !engine::Ready())
        {
            searchAt = 0;
            return;
        }
        const ULONGLONG now = GetTickCount64();
        // Keeps Resolve from going over every object for one of these while the walk is at it.
        for (const auto cached : refreshed)
            if (!cached->present)
                cached->lastSearch = now;
        Search(now);
    }

    ue::UObject* StatusEffectManager()
    {
        return Resolve(statusEffectManager, true);
    }

    ue::UObject* Player()
    {
        return Resolve(player, true);
    }

    ue::UObject* CarManager()
    {
        return Resolve(carManager, true);
    }

    ue::UObject* CharacterManager()
    {
        return Resolve(characterManager, true);
    }

    ue::UObject* Car()
    {
        return Resolve(car, true);
    }

    // The one possessing the player, since a level can hold more than one of these.
    ue::UObject* Controller()
    {
        if (const auto pawn = Player())
            if (const auto owner = Read<ue::UObject*>(pawn, "Pawn", "Controller"); owner && *owner)
            {
                if (controller.weak.Get() != *owner)
                    log::Info("player controller is {}", engine::FullName(*owner));
                controller.weak = engine::MakeWeak(*owner);
                controller.present = true;
                return *owner;
            }
        return Resolve(controller, true);
    }

    ue::UObject* TimeOfDay()
    {
        return Resolve(timeOfDay, true);
    }

    ue::UObject* EventDirector()
    {
        return Resolve(eventDirector, true);
    }

    ue::UObject* InventoryManager()
    {
        return Resolve(inventoryManager, true);
    }

    ue::UObject* AutoSave()
    {
        return Resolve(autoSave, true);
    }

    // The player controller's own, since an old one can linger after a load.
    ue::UObject* Hud()
    {
        if (const auto owner = Controller())
            if (const auto mine = Read<ue::UObject*>(owner, "PlayerController", "MyHUD"); mine && *mine)
            {
                if (hud.weak.Get() != *mine)
                    log::Info("player HUD is {}", engine::FullName(*mine));
                hud.weak = engine::MakeWeak(*mine);
                hud.present = true;
                return *mine;
            }
        return Resolve(hud, true);
    }

    ue::UObject* ProgressionManager()
    {
        return Resolve(progressionManager, true);
    }

    ue::UObject* StormManager()
    {
        return Resolve(stormManager, true);
    }

    ue::UObject* QuestManager()
    {
        return Resolve(questManager, true);
    }

    ue::UObject* ChartManager()
    {
        return Resolve(chartManager, true);
    }

    ue::UObject* GameInstance()
    {
        return Resolve(gameInstance, true);
    }

    ue::UObject* Waypoint()
    {
        return Resolve(waypoint, true);
    }

    bool HasWaypoint()
    {
        return waypoint.present;
    }

    ue::UObject* ResourceDirector()
    {
        return Resolve(resourceDirector, true);
    }

    bool HasResourceDirector()
    {
        return resourceDirector.present;
    }

    ue::UObject* AmbienceManager()
    {
        return Resolve(ambienceManager, true);
    }

    bool HasAmbienceManager()
    {
        return ambienceManager.present;
    }

    ue::UObject* HazardManager()
    {
        return Resolve(hazardManager, true);
    }

    bool HasHazardManager()
    {
        return hazardManager.present;
    }

    ue::UObject* NuxManager()
    {
        return Resolve(nuxManager, true);
    }

    bool HasNuxManager()
    {
        return nuxManager.present;
    }

    bool HasQuestManager()
    {
        return questManager.present;
    }

    bool HasStatusEffectManager()
    {
        return statusEffectManager.present;
    }

    bool HasStormManager()
    {
        return stormManager.present;
    }

    bool HasCar()
    {
        return car.present;
    }

    bool HasController()
    {
        return controller.present;
    }

    bool HasTimeOfDay()
    {
        return timeOfDay.present;
    }

    bool HasEventDirector()
    {
        return eventDirector.present;
    }

    bool HasInventoryManager()
    {
        return inventoryManager.present;
    }

    bool HasAutoSave()
    {
        return autoSave.present;
    }

    bool HasHud()
    {
        return hud.present;
    }

    bool HasProgressionManager()
    {
        return progressionManager.present;
    }

    bool HasPlayer()
    {
        return player.present;
    }

    bool HasCarManager()
    {
        return carManager.present;
    }

    bool HasCharacterManager()
    {
        return characterManager.present;
    }

    ue::UObject* Defaults(std::string_view className)
    {
        const auto type = engine::FindClass(className);
        return type ? ue::Read<ue::UObject*>(type, ue::off::ClassDefaultObject) : nullptr;
    }

    ue::UObject* Spawn(ue::UObject* context, std::string_view className, const ue::FTransform& transform)
    {
        const auto defaults = Defaults("GameplayStatics");
        const auto type = engine::FindClass(className);
        if (!defaults || !type)
            return nullptr;
        constexpr uint8_t AlwaysSpawn = 1;
        const auto actor = Return<ue::UObject*>(defaults, "BeginDeferredActorSpawnFromClass", [&](Params& params) {
            return params.Set<ue::UObject*>("WorldContextObject", context) && params.Set<ue::UObject*>("ActorClass", type) &&
                   params.Set("SpawnTransform", transform) && params.Set("CollisionHandlingOverride", AlwaysSpawn);
        }).value_or(nullptr);
        if (!actor)
            return nullptr;
        Call(defaults, "FinishSpawningActor", [&](Params& params) {
            return params.Set<ue::UObject*>("Actor", actor) && params.Set("SpawnTransform", transform);
        });
        return actor;
    }

    std::optional<ue::FName> MakeName(std::wstring_view text)
    {
        const auto library = Defaults("KismetStringLibrary");
        if (!library)
            return std::nullopt;
        const std::wstring terminated(text);
        const auto size = static_cast<int32_t>(terminated.size() + 1);
        const ue::FString string{terminated.c_str(), size, size};
        return Return<ue::FName>(library, "Conv_StringToName", [&string](Params& params) { return params.Set("inString", string); });
    }

    std::optional<ue::FText> MakeText(std::wstring_view text)
    {
        const auto library = Defaults("KismetTextLibrary");
        if (!library)
            return std::nullopt;
        const std::wstring terminated(text);
        const auto size = static_cast<int32_t>(terminated.size() + 1);
        const ue::FString string{terminated.c_str(), size, size};
        return Return<ue::FText>(library, "Conv_StringToText", [&string](Params& params) { return params.Set("inString", string); });
    }

    std::string TextString(const ue::FText& text)
    {
        const auto library = Defaults("KismetTextLibrary");
        const auto string = library ? Return<ue::FString>(library, "Conv_TextToString",
                                          [&text](Params& params) { return params.Set("InText", text); })
                                    : std::nullopt;
        if (!string || !string->Data)
            return {};
        int length = 0;
        while (length < string->Num && string->Data[length])
            ++length;
        const int size = WideCharToMultiByte(CP_UTF8, 0, string->Data, length, nullptr, 0, nullptr, nullptr);
        std::string out(static_cast<size_t>(std::max(size, 0)), '\0');
        if (size > 0)
            WideCharToMultiByte(CP_UTF8, 0, string->Data, length, out.data(), size, nullptr, nullptr);
        return out;
    }

    ue::UObject* HeldItem(ue::UObject* pawn)
    {
        return Return<ue::UObject*>(pawn, "GetActiveHandItem",
            [](Params& params) { return params.Set<bool>("Ignore Lifespan", false); }, "Hand Item")
            .value_or(nullptr);
    }

    std::vector<ue::UObject*> ComponentsOf(ue::UObject* actor, std::string_view className)
    {
        const auto type = engine::FindClass(className);
        std::vector<ue::UObject*> components;
        Call(
            actor, "K2_GetComponentsByClass", [type](Params& params) { return type && params.Set<ue::UObject*>("ComponentClass", type); },
            [&components](Params& params) { components = params.Array<ue::UObject*>("ReturnValue"); });
        return components;
    }

    Params::Params(ue::UFunction* target)
        // The game reads the parameters buffer even for functions that take none.
        : function(target), buffer(static_cast<size_t>(std::max(ue::Read<int32_t>(target, ue::off::StructSize), 1)))
    {
    }

    void* Params::Data()
    {
        return buffer.data();
    }

    bool Params::Missing(std::string_view name) const
    {
        WarnOnce(std::format("{} has no parameter {}", engine::Name(reinterpret_cast<const ue::UObject*>(function)), name));
        return false;
    }

    bool Call(ue::UObject* object, std::string_view function, const std::function<bool(Params&)>& fill,
        const std::function<void(Params&)>& after)
    {
        const auto target = engine::FindFunction(object, function);
        if (!target)
        {
            NoFunction(object, function);
            return false;
        }
        Params params(target);
        if (fill && !fill(params))
            return false;
        gamethread::ProcessEvent(object, target, params.Data());
        if (after)
            after(params);
        return true;
    }

    bool Call(ue::UObject* object, std::string_view function)
    {
        return Call(object, function, {}, {});
    }
}
