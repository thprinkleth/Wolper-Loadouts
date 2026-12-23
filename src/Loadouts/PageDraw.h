#pragma once

#include <string>

#include "ext/imgui/imgui.h"
#include "src/Overlay/OverlayMenuTheme.h"

// Drawing pieces the Loadouts page's lists and cards share: clipped text,
// champion portraits, clickable rows and empty states.
namespace PageDraw {
    float TextWidth(const std::string& text, bool strong = false, float scale = 1.0f);
    // Text cut to `width` with an ellipsis.
    void TextAt(ImVec2 position, float width, const std::string& text, ImU32 color = OverlayMenuTheme::Palette::Text, bool strong = false, float scale = 1.0f);
    void RightText(float right, float y, const std::string& text, ImU32 color, bool strong = false, float scale = 1.0f);
    void Hairline(ImVec2 at, float width);
    // Shows `text` while the pointer is on the area.
    void Tooltip(ImVec2 at, ImVec2 size, const std::string& text);

    // The champion's portrait, or a lettered tile while it loads.
    void Portrait(int championId, ImVec2 at, float size);
    // A rounded tile with the first letter of `name`.
    void Monogram(const std::string& name, ImVec2 at, float size);

    // A row that can be clicked. Begin draws its hover or selected fill under
    // the content; End places the hit area and returns true when clicked.
    void BeginClickRow(ImVec2 at, float width, float height, bool selected);
    bool EndClickRow(const char* id, ImVec2 at, float width, float height);

    // Centred in the space left: a title and a muted line. `busy` pulses a
    // dot before the title while an answer is awaited.
    void EmptyState(const char* title, const char* body, bool busy = false);
} // namespace PageDraw
