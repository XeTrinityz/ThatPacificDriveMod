#include "pages/crafting.h"

#include <cstdint>
#include <windows.h>

#include "core/engine.h"
#include "core/gamethread.h"
#include "core/reflect.h"
#include "features/track.h"
#include "game/game.h"
#include "tpdm.h"
#include "xt/core/hooks.h"

namespace tpdm::pages::crafting
{
    namespace
    {
        constexpr const char* RecipeRow = "UMG_CraftingUI_Recipe_C";

        struct Colour
        {
            float r, g, b, a;
        };

        constexpr const char* MaterialRow = "UMG_CraftingUI_Component_C";

        // Made once and kept, so every SetText can share it without the engine's reference count ever dropping to
        // zero under us.
        ue::FText infinity{};
        bool haveInfinity = false;

        bool MakeInfinity()
        {
            if (haveInfinity)
                return true;
            if (const auto made = game::MakeText(L"\u221E"))
            {
                infinity = *made;
                haveInfinity = true;
            }
            return haveInfinity;
        }

        engine::NativeFn originalSetText = nullptr;
        bool replacing = false;

        // The bench's material row this count text belongs to, or null.
        ue::UObject* MaterialRowOf(ue::UObject* text)
        {
            const auto tree = ue::OuterOf(text);
            const auto row = tree ? ue::OuterOf(tree) : nullptr;
            if (!row || !engine::ClassIs(row, MaterialRow))
                return nullptr;
            // Only looked up once a row exists, since the class isn't loaded before that.
            static const auto amounts = reflect::Offset(MaterialRow, "Amounts");
            return amounts && ue::Read<ue::UObject*>(row, static_cast<size_t>(*amounts)) == text ? row : nullptr;
        }

        // Every TextBlock SetText comes through here while Free crafting is on. The game writes a material count
        // from several places, so it's replaced in the same call, before anything draws it.
        void SetTextDetour(ue::UObject* context, void* stack, void* result)
        {
            hooks::Guard guard;
            originalSetText(context, stack, result);
            if (replacing || !haveInfinity || !gamethread::IsGameThread())
                return;
            const auto row = MaterialRowOf(context);
            if (!row)
                return;
            replacing = true;
            game::Call(context, "SetText", [](game::Params& params) { return params.Set("InText", infinity); });
            replacing = false;

            // The row works out whether it's missing from the amount it needs, on every update. With nothing
            // needed it draws like a row you have. Crafting reads the recipe, not this row.
            static const auto needed = reflect::NestedOffset(MaterialRow, {"Component", "Item", "Quantity"});
            static const auto shown = reflect::Offset(MaterialRow, "Quantity");
            for (const auto offset : {needed, shown})
                if (offset)
                    *reinterpret_cast<int32_t*>(reinterpret_cast<uint8_t*>(row) + *offset) = 0;
        }

        ULONGLONG lastLookup = 0;
        // TextBlock's SetText while its thunk is swapped.
        ue::UFunction* setText = nullptr;
    }

    // The stations' recipe lists ask the game whether each recipe can be made, and that check doesn't know about
    // the switch. Rows built while it's on use the normal colour in place of the red. The row class only loads
    // with a station's screen, so it's looked for every few seconds until then.
    void Keep(const Feature* row)
    {
        const ULONGLONG now = GetTickCount64();
        ue::UObject* type = nullptr;
        if (now - lastLookup > 2000)
        {
            lastLookup = now;
            type = engine::FindClass(RecipeRow);
        }
        if (const auto defaults = type ? ue::Read<ue::UObject*>(type, ue::off::ClassDefaultObject) : nullptr)
        {
            const auto invalid = reflect::Offset(RecipeRow, "InvalidColor");
            const auto normal = reflect::Offset(RecipeRow, "NormalColor");
            if (invalid && normal)
                track::Write(row, defaults, *invalid, ue::Read<Colour>(defaults, *normal));
        }

        if (!setText && MakeInfinity())
            if (const auto found = engine::FindFunction(game::Defaults("TextBlock"), "SetText"))
            {
                engine::SwapNative(found, &SetTextDetour, originalSetText);
                setText = found;
            }
    }

    void Drop()
    {
        if (setText)
            engine::RestoreNative(setText);
        setText = nullptr;
        lastLookup = 0;
    }
}
