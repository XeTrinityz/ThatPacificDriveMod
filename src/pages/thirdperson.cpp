#include "pages/thirdperson.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <optional>
#include <string>
#include <unordered_set>
#include <vector>

#include "core/engine.h"
#include "features/track.h"
#include "game/travel.h"
#include "tpdm.h"
#include "xt/core/hooks.h"
#include "xt/core/log.h"

namespace tpdm::pages::thirdperson
{
    namespace
    {
        constexpr const char* Character = "PDP_MainCharacter_C";

        void SetActive(ue::UObject* component, bool active)
        {
            game::Call(component, "SetActive",
                [active](game::Params& params) { return params.Set<bool>("bNewActive", active); });
        }

        // What third person changed, so it can all go back.
        struct Shown
        {
            engine::Weak mesh;
            std::vector<ue::UObject*> materials;
            // The tool in your hand, the parts of it we hid, and our copy of it on the body.
            engine::Weak item;
            std::vector<engine::Weak> hidden;
            engine::Weak copy;
        };

        std::vector<ue::UObject*> Materials(ue::UObject* mesh)
        {
            int32_t count = game::Return<int32_t>(mesh, "GetNumMaterials").value_or(0);
            std::vector<ue::UObject*> materials;
            for (int32_t i = 0; i < count; ++i)
                game::Call(
                    mesh, "GetMaterial", [i](game::Params& params) { return params.Set<int32_t>("ElementIndex", i); },
                    [&materials](game::Params& params) { materials.push_back(params.Get<ue::UObject*>("ReturnValue").value_or(nullptr)); });
            return materials;
        }

        void SetMaterial(ue::UObject* mesh, int32_t index, ue::UObject* material)
        {
            game::Call(mesh, "SetMaterial", [index, material](game::Params& params) {
                return params.Set<int32_t>("ElementIndex", index) && params.Set<ue::UObject*>("Material", material);
            });
        }

        // The engine's plain grey material, which is always loaded.
        ue::UObject* PlainMaterial()
        {
            static engine::Weak plain;
            if (!plain.Get())
                plain = engine::MakeWeak(engine::FindObject("Material /Engine/EngineMaterials/DefaultMaterial.DefaultMaterial"));
            return plain.Get();
        }

        // FBoxSphereBounds.
        struct Bounds
        {
            ue::FVector origin;
            ue::FVector extent;
            float radius;
        };

        struct Part
        {
            ue::UObject* component;
            ue::UObject* mesh;
            float scale;
            float size;
        };

        // The meshes a held item shows, biggest first. Some tools carry an effects volume (SM_bboxTube) or a plain
        // engine shape, like the Impact Hammer's cylinder, which aren't part of how the tool looks.
        std::vector<Part> HeldParts(ue::UObject* item)
        {
            std::vector<Part> parts;
            for (const auto component : game::ComponentsOf(item, "StaticMeshComponent"))
            {
                const auto mesh = game::Read<ue::UObject*>(component, "StaticMeshComponent", "StaticMesh");
                if (!mesh || !*mesh || !Ask(component, "IsVisible", "ReturnValue").value_or(false))
                    continue;
                const auto name = engine::FullName(*mesh);
                if (name.find("bboxTube") != std::string::npos || name.find(" /Engine/") != std::string::npos)
                    continue;
                Bounds bounds{};
                bounds = game::Return<Bounds>(*mesh, "GetBounds").value_or(bounds);
                ue::FVector scale{1, 1, 1};
                scale = game::Return<ue::FVector>(component, "K2_GetComponentScale").value_or(scale);
                parts.push_back({component, *mesh, scale.X, bounds.radius * scale.X});
            }
            std::ranges::sort(parts, std::greater{}, &Part::size);
            return parts;
        }

        // A static mesh by its path, loaded if it isn't yet. A path that turns out not to exist is only tried once.
        ue::UObject* LoadMesh(const std::string& path)
        {
            static std::unordered_set<std::string> missing;
            if (missing.contains(path))
                return nullptr;
            const auto library = game::Defaults("KismetSystemLibrary");
            const auto name = game::MakeName(std::wstring(path.begin(), path.end()));
            ue::UObject* loaded = nullptr;
            if (library && name)
            {
                ue::FSoftObjectPtr soft;
                soft.asset = *name;
                loaded = game::Return<ue::UObject*>(library, "LoadAsset_Blocking",
                    [&soft](game::Params& params) { return params.Set("Asset", soft); }).value_or(nullptr);
            }
            if (!loaded || !engine::ClassIs(loaded, "StaticMesh"))
            {
                missing.insert(path);
                return nullptr;
            }
            return loaded;
        }

        // The tool as it lies on the ground: one mesh at its true size, which reads better in a hand than the
        // first-person parts. It's named like the first-person mesh with _World on the end, or for the Scrapper
        // also without its _Base_.
        ue::UObject* WorldMesh(ue::UObject* mesh)
        {
            const auto full = engine::FullName(mesh);
            const auto path = full.substr(full.find(' ') + 1);
            const auto dot = path.rfind('.');
            if (dot == std::string::npos)
                return nullptr;
            const auto twin = path.substr(0, dot) + "_World." + path.substr(dot + 1) + "_World";
            if (const auto found = LoadMesh(twin))
                return found;
            auto plain = twin;
            for (size_t at; (at = plain.find("_Base_")) != std::string::npos;)
                plain.replace(at, 6, "_");
            return plain != twin ? LoadMesh(plain) : nullptr;
        }

        void SetVisible(ue::UObject* component, bool visible)
        {
            game::Call(component, "SetVisibility", [visible](game::Params& params) { return params.Set<bool>("bNewVisibility", visible); });
        }

        constexpr uint8_t SnapToTarget = 2;

        void Attach(ue::UObject* actor, ue::UObject* parent, ue::FName socket)
        {
            game::Call(actor, "K2_AttachToComponent", [&](game::Params& params) {
                return params.Set<ue::UObject*>("Parent", parent) && params.Set("SocketName", socket) &&
                       params.Set<uint8_t>("LocationRule", SnapToTarget) && params.Set<uint8_t>("RotationRule", SnapToTarget) &&
                       params.Set<uint8_t>("ScaleRule", SnapToTarget);
            });
        }

        void PlaceRelative(ue::UObject* actor, const ue::FTransform& relative)
        {
            game::Call(actor, "K2_SetActorRelativeTransform", [&relative](game::Params& params) {
                return params.Set("NewRelativeTransform", relative) && params.Set<bool>("bTeleport", true);
            });
        }

        // Level, with its front where you face and its pivot in the hand. Worked out once, after which the copy
        // rides along on the hand bone.
        std::optional<ue::FTransform> LevelHold(ue::UObject* player, ue::UObject* body, ue::FName hand, float scale)
        {
            std::optional<ue::FTransform> bone = game::Return<ue::FTransform>(body, "GetSocketTransform",
                [hand](game::Params& params) { return params.Set("InSocketName", hand); });
            const auto math = game::Defaults("KismetMathLibrary");
            if (!bone || !math)
                return std::nullopt;
            const auto want = travel::Turned(travel::RotationOf(player).Yaw, bone->Translation);
            std::optional<ue::FTransform> relative = game::Return<ue::FTransform>(math, "MakeRelativeTransform",
                [&](game::Params& params) { return params.Set("A", want) && params.Set("RelativeTo", *bone); });
            if (relative)
                relative->Scale3D = {scale, scale, scale};
            return relative;
        }

        void DropCopy(Shown& shown)
        {
            if (const auto copy = shown.copy.Get())
                game::Call(copy, "K2_DestroyActor");
            for (const auto& part : shown.hidden)
                if (const auto component = part.Get())
                    SetVisible(component, true);
            shown.item = {};
            shown.hidden.clear();
            shown.copy = {};
        }

        // The real tool hangs where the first-person camera is, so a copy of it goes on the body. The game has no
        // third person holding animation, so the copy is simply carried in the right hand, or in front of the chest
        // for big two-handed parts. The real tool's meshes are hidden, but it keeps working, light and all.
        bool BuildCopy(ue::UObject* player, ue::UObject* body, ue::UObject* item, Shown& shown)
        {
            const auto parts = HeldParts(item);
            if (parts.empty())
                return false;
            const auto world = WorldMesh(parts.front().mesh);
            const auto shape = world ? world : parts.front().mesh;
            const float scale = world ? 1.0f : parts.front().scale;

            const auto actor = game::Spawn(player, "StaticMeshActor", {});
            const auto component = actor ? game::Read<ue::UObject*>(actor, "StaticMeshActor", "StaticMeshComponent") : std::nullopt;
            if (!component || !*component)
            {
                if (actor)
                    game::Call(actor, "K2_DestroyActor");
                return false;
            }
            constexpr uint8_t Movable = 2;
            constexpr uint8_t NoCollision = 0;
            game::Call(*component, "SetMobility", [](game::Params& params) { return params.Set<uint8_t>("NewMobility", Movable); });
            game::Call(*component, "SetStaticMesh", [shape](game::Params& params) { return params.Set<ue::UObject*>("NewMesh", shape); });
            game::Call(*component, "SetCollisionEnabled", [](game::Params& params) { return params.Set<uint8_t>("NewType", NoCollision); });
            game::Call(*component, "SetCastShadow", [](game::Params& params) { return params.Set<bool>("NewCastShadow", false); });

            const auto instance = game::Read<ue::UObject*>(item, "ItemActorManifestation", "Instance");
            const auto archetype = instance && *instance ? game::Read<ue::UObject*>(*instance, "ItemInstance", "Archetype") : std::nullopt;
            const auto size = archetype && *archetype ? game::Read<uint8_t>(*archetype, "ItemArchetype", "Size") : std::nullopt;
            constexpr uint8_t Large = 1;
            if (size == Large)
            {
                if (const auto root = game::Read<ue::UObject*>(player, "Actor", "RootComponent"); root && *root)
                    Attach(actor, *root, {});
                ue::FTransform front;
                front.Translation = {45.0f, 0.0f, 0.0f};
                front.Scale3D = {scale, scale, scale};
                PlaceRelative(actor, front);
            }
            else if (const auto hand = game::MakeName(L"hand_r"))
            {
                Attach(actor, body, *hand);
                if (const auto hold = LevelHold(player, body, *hand, scale))
                    PlaceRelative(actor, *hold);
            }

            for (const auto& part : parts)
            {
                SetVisible(part.component, false);
                shown.hidden.push_back(engine::MakeWeak(part.component));
            }
            // Effects like the Scrapper's flame would stay floating where the real tool is.
            for (const auto effect : game::ComponentsOf(item, "FXSystemComponent"))
                if (Ask(effect, "IsVisible", "ReturnValue").value_or(false))
                {
                    SetVisible(effect, false);
                    shown.hidden.push_back(engine::MakeWeak(effect));
                }
            shown.item = engine::MakeWeak(item);
            shown.copy = engine::MakeWeak(actor);
            log::Info("third person holds {} as {}", engine::Name(item), engine::Name(shape));
            return true;
        }

        // The kick, the highlight that picks what you can interact with, and dropping an item all take their view from
        // CalculateCameraView, which in third person is the camera behind you. The view's start moves forward along
        // the same line to level with your head, so what's under the crosshair is still what gets picked, and reach
        // counts from you.
        struct Aim
        {
            std::atomic<bool> on = false;
            engine::Weak third;
            engine::Weak first;
            ue::UFunction* function = nullptr;
            // Never cleared, since a call can still be on its way through the detour after the swap back.
            engine::NativeFn original = nullptr;
            bool swapped = false;
        };
        Aim aim;

        std::optional<ue::FVector> ComponentLocation(ue::UObject* component)
        {
            return game::Return<ue::FVector>(component, "K2_GetComponentLocation");
        }

        void CalculateCameraViewDetour(ue::UObject* context, void* stack, void* result)
        {
            hooks::Guard guard;
            aim.original(context, stack, result);
            if (!aim.on || !gamethread::IsGameThread())
                return;
            const auto pov = ue::Read<uint8_t*>(stack, ue::off::FrameMostRecentPropertyAddress);
            const auto third = aim.third.Get();
            const auto first = aim.first.Get();
            if (!pov || !third || !first)
                return;
            const auto camera = ComponentLocation(third);
            const auto head = ComponentLocation(first);
            if (!camera || !head)
                return;
            // FMinimalViewInfo starts with the location and the rotation. Any other actor's view is left alone.
            auto view = ue::Read<ue::FVector>(pov, 0);
            const float dx = view.X - camera->X, dy = view.Y - camera->Y, dz = view.Z - camera->Z;
            if (dx * dx + dy * dy + dz * dz > 4.0f)
                return;
            const auto forward = travel::Forward(ue::Read<ue::FRotator>(pov, sizeof(ue::FVector)));
            const float along = (head->X - camera->X) * forward.X + (head->Y - camera->Y) * forward.Y +
                                (head->Z - camera->Z) * forward.Z;
            view = {camera->X + forward.X * along, camera->Y + forward.Y * along, camera->Z + forward.Z * along};
            std::memcpy(pov, &view, sizeof(view));
        }

        void AimFromHead(ue::UObject* third, ue::UObject* first, bool wanted)
        {
            aim.third = engine::MakeWeak(third);
            aim.first = engine::MakeWeak(first);
            aim.on = wanted;
            if (wanted && !aim.swapped)
            {
                if (const auto library = game::Defaults("BlueprintGameUtilities"))
                    aim.function = engine::FindFunction(library, "CalculateCameraView");
                if (aim.function)
                {
                    engine::SwapNative(aim.function, &CalculateCameraViewDetour, aim.original);
                    aim.swapped = true;
                }
            }
            else if (!wanted && aim.swapped)
            {
                engine::RestoreNative(aim.function);
                aim.swapped = false;
            }
        }

        // The character still has the camera kit's third person camera, switched off. With no camera manager of
        // its own, the view goes to the first camera that's on, so only one of the two may be on. The body is
        // there but drawn with an invisible material, so it gets a plain one while the camera is behind you.
        void KeepThirdPerson(const Feature* row, const Missing& missing, Shown& shown, bool wanted)
        {
            // Before anything can return early, since the swapped function must never outlive the module.
            if (!wanted)
                AimFromHead(nullptr, nullptr, false);
            const auto player = game::Player();
            if (!player)
                return;
            const auto first = game::Read<ue::UObject*>(player, Character, "FP_Camera");
            const auto third = game::Read<ue::UObject*>(player, Character, "TP_Camera");
            const auto mesh = game::Read<ue::UObject*>(player, "Character", "Mesh");
            if (!first || !third || !mesh || !*first || !*third || !*mesh)
            {
                *missing = true;
                return;
            }
            const auto firstOn = Ask(*first, "IsActive", "ReturnValue");
            const auto thirdOn = Ask(*third, "IsActive", "ReturnValue");
            if (!firstOn || !thirdOn)
            {
                *missing = true;
                return;
            }

            if (*thirdOn != wanted || *firstOn == wanted)
            {
                SetActive(*third, wanted);
                SetActive(*first, !wanted);
                log::Info("third person {}", wanted ? "on" : "off");
            }
            AimFromHead(*third, *first, wanted);

            if (wanted)
            {
                // The arm trails the body by default. A lag speed of 0 makes the engine skip the easing. The tracker
                // puts the speeds back when third person goes off.
                if (const auto arm = game::Read<ue::UObject*>(player, Character, "TP_SpringArm"); arm && *arm)
                    for (const char* field : {"CameraLagSpeed", "CameraRotationLagSpeed"})
                        if (const auto offset = reflect::Offset("SpringArmComponent", field))
                            track::Write<float>(row, *arm, *offset, 0.0f);

                const auto plain = PlainMaterial();
                if (!plain)
                {
                    *missing = true;
                    return;
                }
                const auto now = Materials(*mesh);
                if (shown.mesh.Get() != *mesh)
                {
                    DropCopy(shown);
                    shown = {engine::MakeWeak(*mesh), now};
                }
                for (int32_t i = 0; i < static_cast<int32_t>(now.size()); ++i)
                    if (now[i] != plain)
                        SetMaterial(*mesh, i, plain);

                const auto item = game::HeldItem(player);
                if (item != shown.item.Get() || (item && !shown.copy.Get()))
                {
                    DropCopy(shown);
                    if (item)
                        BuildCopy(player, *mesh, item, shown);
                }
                // The game can show a part again, like when the tool is used.
                for (const auto& part : shown.hidden)
                    if (const auto component = part.Get())
                        SetVisible(component, false);
            }
            else
            {
                DropCopy(shown);
                if (shown.mesh.Get() == *mesh)
                    for (int32_t i = 0; i < static_cast<int32_t>(shown.materials.size()); ++i)
                        SetMaterial(*mesh, i, shown.materials[i]);
                shown = {};
            }
        }
    }

    void Keep(const Feature* row, const Missing& missing, bool wanted)
    {
        static Shown shown;
        KeepThirdPerson(row, missing, shown, wanted);
    }
}
