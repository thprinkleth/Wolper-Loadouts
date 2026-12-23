#pragma once

#include "ext/imgui/imgui.h"

namespace CardArt {
    struct Art {
        ImTextureID texture = ImTextureID_Invalid;
        float aspect = 1.0f;
        // Still being read from the game's packages.
        bool loading = false;
    };

    // A champion card's art from the champion's UI package, read on a worker
    // thread. Presentation thread only.
    Art Get(int itemId, int championId);
} // namespace CardArt
