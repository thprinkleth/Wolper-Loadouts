#pragma once

#include <cstdint>

#include "src/Runtime/ProductExtension.h"

// The Loadouts tab: the loadouts stored in Wolper beside the logged-in
// account's, and an editor laid out like the game's for both.
namespace LoadoutImportUi {
    std::uint32_t __cdecl RenderTab(ImGuiContext*, int, ImGuiMemAllocFunc, ImGuiMemFreeFunc, void*);
    bool __cdecl HandleWndProc(UINT, WPARAM, LPARAM);
    void __cdecl DrawGlyph(ImDrawList*, ImVec2, float, ImU32);
} // namespace LoadoutImportUi
