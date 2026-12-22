#include "pages/finish.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>
#include <windows.h>

#include "core/engine.h"
#include "core/reflect.h"
#include "game/game.h"
#include "pages/common.h"
#include "tpdm.h"
#include "xt/core/log.h"

namespace tpdm::pages::finish
{
    namespace
    {
        using Icon = ui::icons::Icon;

        // Every car part is drawn with the layered master M_LMaster_ItemOrCar. Its rust is the ML_Metal_Rust_01 layer,
        // height blended over the layers below it, and with no vertex colour pull one end of the transition point
        // leaves none of it. Which end depends on the height it blends against. Over a height layer it's 1, and laid
        // straight on the base it's 0. Bare metal is a base layer whose colour is Color1 and Color2. Each instance stacks its layers its own
        // way, so the rust blend is read from its layer stack.

        struct FMaterialParameterInfo
        {
            ue::FName name{};
            uint8_t association = 0;
            uint8_t pad[3]{};
            int32_t index = 0;
        };
        static_assert(sizeof(FMaterialParameterInfo) == 16);

        // FScalarParameterValue and FVectorParameterValue in a cooked 4.27 game: the info, the value, the expression GUID.
        struct ScalarValue
        {
            FMaterialParameterInfo info;
            float value;
            uint8_t guid[16];
        };
        static_assert(sizeof(ScalarValue) == 36);

        struct FLinearColor
        {
            float r = 1, g = 1, b = 1, a = 1;
            bool operator==(const FLinearColor&) const = default;
        };

        struct VectorValue
        {
            FMaterialParameterInfo info;
            FLinearColor value;
            uint8_t guid[16];
        };
        static_assert(sizeof(VectorValue) == 48);

        constexpr uint8_t LayerParameter = 0;
        constexpr uint8_t BlendParameter = 1;

        // A blend that lays rust on, and the transition point that leaves none of it.
        struct RustBlend
        {
            int32_t index = 0;
            float clean = 1;
        };

        // What a material instance's parents say about it, worked out once per parent.
        struct Shape
        {
            std::vector<RustBlend> rustBlends;
            bool bareMetal = false;
        };

        bool Excluded(std::string_view name)
        {
            for (const auto word : {"Chrome", "Window", "Glass", "Light", "Plastic", "Rubber", "Mirror"})
                if (name.find(word) != std::string_view::npos)
                    return true;
            return false;
        }

        // Game thread. The blends that lay rust on, from the first layer stack in the material or its parents. Layer n
        // is blended in by blend n - 1.
        std::vector<RustBlend> RustBlends(ue::UObject* material)
        {
            static const auto stacks = reflect::NestedOffset("MaterialInstance", {"StaticParameters", "MaterialLayersParameters"});
            static const auto stackType = engine::FindObject("ScriptStruct /Script/Engine.StaticMaterialLayersParameter");
            static const auto layersType = engine::FindObject("ScriptStruct /Script/Engine.MaterialLayersFunctions");
            static const auto value = stackType ? reflect::FieldOffset(stackType, "Value") : std::nullopt;
            static const auto layers = layersType ? reflect::FieldOffset(layersType, "Layers") : std::nullopt;
            static const auto blendList = layersType ? reflect::FieldOffset(layersType, "Blends") : std::nullopt;
            static const auto stride = stackType ? ue::Read<int32_t>(stackType, ue::off::StructSize) : 0;
            std::vector<RustBlend> blends;
            if (!stacks || !value || !layers || !blendList || stride <= 0)
                return blends;
            for (auto at = material; at && (engine::ClassIs(at, "MaterialInstanceConstant") || engine::ClassIs(at, "MaterialInstanceDynamic"));
                 at = game::Read<ue::UObject*>(at, "MaterialInstance", "Parent").value_or(nullptr))
            {
                const auto found = ue::Read<ue::TArray<uint8_t>>(at, static_cast<size_t>(*stacks));
                if (!found.Data || found.Num <= 0)
                    continue;
                const auto stack = ue::Read<ue::TArray<ue::UObject*>>(found.Data, static_cast<size_t>(*value + *layers));
                const auto blenders = ue::Read<ue::TArray<ue::UObject*>>(found.Data, static_cast<size_t>(*value + *blendList));
                bool overHeight = false;
                for (int32_t i = 1; stack.Data && i < stack.Num; ++i)
                {
                    const auto blender = blenders.Data && i - 1 < blenders.Num ? blenders.Data[i - 1] : nullptr;
                    if (stack.Data[i] && engine::Name(stack.Data[i]).find("Rust") != std::string::npos)
                        blends.push_back({i - 1, overHeight ? 1.0f : 0.0f});
                    if (blender)
                    {
                        const auto name = engine::Name(blender);
                        overHeight |= name == "MLB_InjectHeight" || name == "MLB_HeightBlend";
                    }
                }
                return blends;
            }
            return blends;
        }

        // Game thread. Walks the constant instances the artists set up, the material's own first when it is one. A
        // dynamic copy starts at its parent.
        const Shape& ShapeOf(ue::UObject* material)
        {
            static std::unordered_map<ue::UObject*, Shape> known;
            const auto parent = engine::ClassIs(material, "MaterialInstanceDynamic")
                                    ? game::Read<ue::UObject*>(material, "MaterialInstance", "Parent").value_or(nullptr)
                                    : material;
            if (const auto found = known.find(parent); found != known.end())
                return found->second;
            Shape shape;
            shape.rustBlends = RustBlends(parent);
            bool excluded = false;
            bool metal = false;
            static const auto scalars = reflect::Offset("MaterialInstance", "ScalarParameterValues");
            for (auto at = parent; at && engine::ClassIs(at, "MaterialInstanceConstant") && scalars;
                 at = game::Read<ue::UObject*>(at, "MaterialInstance", "Parent").value_or(nullptr))
            {
                excluded |= Excluded(engine::Name(at));
                const auto values = ue::Read<ue::TArray<ScalarValue>>(at, static_cast<size_t>(*scalars));
                for (int32_t i = 0; values.Data && i < values.Num; ++i)
                {
                    const auto& info = values.Data[i].info;
                    if (info.association == LayerParameter && info.index == 0 &&
                        (engine::NameEquals(info.name, "Metalness1") || engine::NameEquals(info.name, "Color Darkness")))
                        metal = true;
                }
            }
            shape.bareMetal = metal && !excluded;
            return known.emplace(parent, std::move(shape)).first->second;
        }

        std::optional<ue::FName> Named(const wchar_t* text)
        {
            return game::MakeName(text);
        }

        // One value this changed, with what it was so it can go back.
        struct Changed
        {
            engine::Weak material;
            FMaterialParameterInfo info;
            bool colour = false;
            float scalar = 0;
            FLinearColor vector;
        };

        // What each row changed, and the materials it has done, by the colour it gave them.
        struct Held
        {
            std::vector<Changed> changed;
            std::unordered_map<ue::UObject*, FLinearColor> done;
            ULONGLONG next = 0;
        };

        void SetScalar(Held& held, ue::UObject* material, const FMaterialParameterInfo& info, float value)
        {
            const bool known = std::ranges::any_of(held.changed, [&](const Changed& change) {
                return change.material.Get() == material && !change.colour && change.info.index == info.index &&
                       change.info.name.ComparisonIndex == info.name.ComparisonIndex;
            });
            if (!known)
            {
                const auto was = game::Return<float>(material, "K2_GetScalarParameterValueByInfo",
                    [&info](game::Params& params) { return params.Set("ParameterInfo", info); });
                held.changed.push_back({engine::MakeWeak(material), info, false, was.value_or(0)});
            }
            game::Call(material, "SetScalarParameterValueByInfo",
                [&info, value](game::Params& params) { return params.Set("ParameterInfo", info) && params.Set("Value", value); });
        }

        void SetColour(Held& held, ue::UObject* material, const FMaterialParameterInfo& info, const FLinearColor& value)
        {
            const bool known = std::ranges::any_of(held.changed, [&](const Changed& change) {
                return change.material.Get() == material && change.colour && change.info.name.ComparisonIndex == info.name.ComparisonIndex;
            });
            if (!known)
            {
                const auto was = game::Return<FLinearColor>(material, "K2_GetVectorParameterValueByInfo",
                    [&info](game::Params& params) { return params.Set("ParameterInfo", info); });
                held.changed.push_back({engine::MakeWeak(material), info, true, 0, was.value_or(FLinearColor{})});
            }
            game::Call(material, "SetVectorParameterValueByInfo",
                [&info, &value](game::Params& params) { return params.Set("ParameterInfo", info) && params.Set("Value", value); });
        }

        void Restore(Held& held)
        {
            for (const auto& change : held.changed)
                if (const auto material = change.material.Get())
                {
                    if (change.colour)
                        game::Call(material, "SetVectorParameterValueByInfo", [&change](game::Params& params) {
                            return params.Set("ParameterInfo", change.info) && params.Set("Value", change.vector);
                        });
                    else
                        game::Call(material, "SetScalarParameterValueByInfo", [&change](game::Params& params) {
                            return params.Set("ParameterInfo", change.info) && params.Set("Value", change.scalar);
                        });
                }
            held = {};
        }

        // Game thread. The paint colour on a part, from its palette's own defaults. Empty when it has none.
        std::optional<FLinearColor> PaintOf(ue::UObject* actor)
        {
            const auto tints = actor ? game::ComponentsOf(actor, "BP_TintableComponent_C") : std::vector<ue::UObject*>{};
            if (tints.empty())
                return std::nullopt;
            ue::UObject* palette = nullptr;
            game::Call(tints.front(), "GetTintableProperties", {},
                [&palette](game::Params& params) { palette = params.Get<ue::UObject*>("Paint").value_or(nullptr); });
            const auto defaults = palette ? ue::Read<ue::UObject*>(palette, ue::off::ClassDefaultObject) : nullptr;
            const auto offset = defaults ? reflect::Offset(engine::Name(palette), "Paint Color Tint") : std::nullopt;
            if (!offset)
                return std::nullopt;
            return ue::Read<FLinearColor>(defaults, static_cast<size_t>(*offset));
        }

        // Game thread. Each mesh worth looking at, with the paint colour of the part it belongs to: the chassis, painted
        // through the hidden Soul part, and every fitted part.
        std::vector<std::pair<ue::UObject*, std::optional<FLinearColor>>> Meshes()
        {
            std::vector<std::pair<ue::UObject*, std::optional<FLinearColor>>> meshes;
            const auto manager = game::CarManager();
            const auto car = game::Car();
            if (!manager || !car)
                return meshes;
            std::vector<ue::UObject*> parts;
            game::Call(manager, "GetAllAttachedEquipment", {},
                [&parts](game::Params& params) { parts = params.Array<ue::UObject*>("Equipment_Manifestations"); });
            static const auto soul = Named(L"Car.Equip.Internal.Soul");
            ue::UObject* soulActor = nullptr;
            if (soul)
                game::Call(
                    manager, "GetItemManifestationEquippedInSlot", [](game::Params& params) { return params.Set("Slot", *soul); },
                    [&soulActor](game::Params& params) { soulActor = params.Get<ue::UObject*>("Manifestation").value_or(nullptr); });
            if (const auto chassis = game::Read<ue::UObject*>(car, "NewVehiclePawn", "Chassis"); chassis && *chassis)
                meshes.emplace_back(*chassis, PaintOf(soulActor));
            for (const auto part : parts)
            {
                if (!part)
                    continue;
                const auto paint = PaintOf(part);
                for (const auto mesh : game::ComponentsOf(part, "StaticMeshComponent"))
                    meshes.emplace_back(mesh, paint);
            }
            return meshes;
        }

        // Game thread, a second apart. Every material that needs it gets a dynamic copy, the way the game makes one to
        // paint a part, then the change.
        void Apply(Held& held, bool rust)
        {
            const ULONGLONG now = GetTickCount64();
            if (now < held.next)
                return;
            held.next = now + 1000;
            static const auto transition = Named(L"Transition Point");
            static const auto pull = Named(L"Vertex Color Transition Mult");
            static const auto colour1 = Named(L"Color1");
            static const auto colour2 = Named(L"Color2");
            if (!transition || !pull || !colour1 || !colour2)
                return;
            int touched = 0;
            for (const auto& [mesh, paint] : Meshes())
            {
                if (!rust && !paint)
                    continue;
                const auto count = game::Return<int32_t>(mesh, "GetNumMaterials").value_or(0);
                for (int32_t element = 0; element < count; ++element)
                {
                    auto material = game::Return<ue::UObject*>(mesh, "GetMaterial",
                        [element](game::Params& params) { return params.Set("ElementIndex", element); }).value_or(nullptr);
                    if (!material || !engine::ClassIs(material, "MaterialInstanceDynamic"))
                    {
                        if (!material || !engine::ClassIs(material, "MaterialInstanceConstant"))
                            continue;
                        // Only an instance that has something to change is worth a dynamic copy.
                        const auto& shape = ShapeOf(material);
                        if (rust ? shape.rustBlends.empty() : !shape.bareMetal)
                            continue;
                    }
                    if (engine::ClassIs(material, "MaterialInstanceConstant"))
                        material = game::Return<ue::UObject*>(mesh, "CreateDynamicMaterialInstance", [element, material](game::Params& params) {
                            return params.Set("ElementIndex", element) && params.Set<ue::UObject*>("SourceMaterial", material);
                        }).value_or(nullptr);
                    if (!material)
                        continue;
                    const FLinearColor target = paint.value_or(FLinearColor{});
                    if (const auto found = held.done.find(material); found != held.done.end() && found->second == target)
                        continue;
                    const auto& shape = ShapeOf(material);
                    if (rust)
                        for (const auto& blend : shape.rustBlends)
                        {
                            SetScalar(held, material, {*transition, BlendParameter, {}, blend.index}, blend.clean);
                            SetScalar(held, material, {*pull, BlendParameter, {}, blend.index}, 0.0f);
                        }
                    else if (shape.bareMetal && paint)
                    {
                        SetColour(held, material, {*colour1, LayerParameter, {}, 0}, *paint);
                        SetColour(held, material, {*colour2, LayerParameter, {}, 0}, *paint);
                    }
                    held.done[material] = target;
                    ++touched;
                }
            }
            if (touched)
                log::Info("finish: {} {} material(s)", rust ? "cleaned the rust off" : "painted the bare metal on", touched);
        }

        Toggle* FinishToggle(const char* id, const char* label, const char* help, bool rust, Icon icon)
        {
            auto* row = catalog::Make<Toggle>(id, label, help);
            row->block = NeedsGame(NewMissing(), &game::HasCar);
            auto held = std::make_shared<Held>();
            row->tick = [held, rust] { Apply(*held, rust); };
            row->restore = [held] { Restore(*held); };
            row->icon = icon;
            return row;
        }
    }

    std::vector<Feature*> Rows()
    {
        return {FinishToggle("car.looks.norust", "No Rust", "Clears the rust off every part.", true, Icon::Repair),
            FinishToggle("car.looks.baremetal", "Paint Bare Metal", "Bare steel takes its part's paint.", false, Icon::Brush)};
    }
}
