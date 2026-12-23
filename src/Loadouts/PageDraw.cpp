#include "PageDraw.h"

#include <algorithm>
#include <cctype>
#include <cfloat>
#include <cmath>

#include "src/Loadouts/GameData.h"
#include "src/Overlay/ChampionPortraits.h"
#include "src/Overlay/UiColor.h"
#include "src/Overlay/UiWidgets.h"

namespace {
    namespace Palette = OverlayMenuTheme::Palette;
    namespace Metrics = OverlayMenuTheme::Metrics;

    ImU32 Faded(const ImU32 color) {
        return UiColor::ScaleAlpha(color, ImGui::GetStyle().Alpha);
    }

    ImFont* Font(const bool strong) {
        return strong ? OverlayMenuTheme::StrongFont() : ImGui::GetFont();
    }

    void CenterText(const float left, const float width, const float y, const std::string& text, const ImU32 color, const bool strong, const float scale = 1.0f) {
        const float shown = (std::min)(width, PageDraw::TextWidth(text, strong, scale) + 2.0f);
        PageDraw::TextAt(ImVec2(left + (width - shown) * 0.5f, y), shown + 1.0f, text, color, strong, scale);
    }

    // The first character of a UTF-8 name, in upper case where it is a letter.
    std::string Initial(const std::string& name) {
        if (name.empty()) return "?";
        std::size_t length = 1;
        while (length < name.size() && (static_cast<unsigned char>(name[length]) & 0xC0) == 0x80)
            ++length;
        std::string initial = name.substr(0, length);
        if (length == 1) initial[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(initial[0])));
        return initial;
    }
} // namespace

namespace PageDraw {
    float TextWidth(const std::string& text, const bool strong, const float scale) {
        return Font(strong)->CalcTextSizeA(ImGui::GetFontSize() * scale, FLT_MAX, 0.0f, text.c_str()).x;
    }

    void TextAt(const ImVec2 position, const float width, const std::string& text, const ImU32 color, const bool strong, const float scale) {
        if (width <= 1.0f || text.empty()) return;
        const float size = ImGui::GetFontSize() * scale;
        ImFont* font = Font(strong);
        std::string visible = text;
        if (font->CalcTextSizeA(size, FLT_MAX, 0.0f, text.c_str()).x > width) {
            const float dots = font->CalcTextSizeA(size, FLT_MAX, 0.0f, "...").x;
            const char* end = text.c_str();
            if (width > dots) font->CalcTextSizeA(size, width - dots, 0.0f, text.c_str(), nullptr, &end);
            visible.assign(text.c_str(), end);
            visible += "...";
        }
        ImDrawList* draw = ImGui::GetWindowDrawList();
        const ImVec2 at(std::floor(position.x), std::floor(position.y));
        draw->PushClipRect(at, ImVec2(at.x + width, at.y + size * 1.4f), true);
        draw->AddText(font, size, at, Faded(color), visible.c_str());
        draw->PopClipRect();
    }

    void RightText(const float right, const float y, const std::string& text, const ImU32 color, const bool strong, const float scale) {
        const float width = TextWidth(text, strong, scale) + 2.0f;
        TextAt(ImVec2(right - width, y), width + 1.0f, text, color, strong, scale);
    }

    void Hairline(const ImVec2 at, const float width) {
        const float y = std::floor(at.y) + 0.5f;
        ImGui::GetWindowDrawList()->AddLine(ImVec2(at.x, y), ImVec2(at.x + width, y), Faded(Palette::Divider));
    }

    void Tooltip(const ImVec2 at, const ImVec2 size, const std::string& text) {
        if (text.empty() || !ImGui::IsWindowHovered() || !ImGui::IsMouseHoveringRect(at, ImVec2(at.x + size.x, at.y + size.y))) return;
        UiWidgets::Tooltip(text.c_str());
    }

    void Portrait(const int championId, const ImVec2 at, const float size) {
        const std::string champion = GameData::ChampionName(championId);
        const ImTextureID texture = champion.empty() ? ImTextureID_Invalid : ChampionPortraits::Get(champion);
        if (texture == ImTextureID_Invalid) return Monogram(champion, at, size);
        const float rounding = (std::min)(Metrics::ControlRounding, size * 0.25f);
        ImGui::GetWindowDrawList()->AddImageRounded(texture, at, ImVec2(at.x + size, at.y + size), ImVec2(0.0f, 0.0f), ImVec2(1.0f, 1.0f), Faded(IM_COL32_WHITE), rounding);
    }

    void Monogram(const std::string& name, const ImVec2 at, const float size) {
        const float rounding = (std::min)(Metrics::ControlRounding, size * 0.25f);
        ImGui::GetWindowDrawList()->AddRectFilled(at, ImVec2(at.x + size, at.y + size), Faded(Palette::Raised), rounding);
        const float scale = size >= ImGui::GetFontSize() * 2.5f ? 1.5f : 1.0f;
        const float lineHeight = ImGui::GetFontSize() * scale;
        CenterText(at.x, size, at.y + (size - lineHeight) * 0.5f, Initial(name), Palette::Text, true, scale);
    }

    void BeginClickRow(const ImVec2 at, const float width, const float height, const bool selected) {
        const bool hovered = ImGui::IsWindowHovered() && ImGui::IsMouseHoveringRect(at, ImVec2(at.x + width, at.y + height));
        if (!selected && !hovered) return;
        const ImU32 fill = selected ? Palette::Fill : Palette::BoxHover;
        ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(at.x - 6.0f, at.y), ImVec2(at.x + width + 6.0f, at.y + height), Faded(fill), Metrics::ControlRounding);
    }

    bool EndClickRow(const char* id, const ImVec2 at, const float width, const float height) {
        ImGui::SetCursorScreenPos(at);
        const bool pressed = ImGui::InvisibleButton(id, ImVec2(width, height));
        if (ImGui::IsItemHovered()) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        return pressed;
    }

    void EmptyState(const char* title, const char* body, const bool busy) {
        const ImVec2 at = ImGui::GetCursorScreenPos();
        const ImVec2 room = ImGui::GetContentRegionAvail();
        const float font = ImGui::GetFontSize(), line = ImGui::GetTextLineHeight();
        const float top = at.y + (std::max)(0.0f, (room.y - line * 2.3f) * 0.45f);
        if (busy) {
            const float dot = std::round(font * 0.25f), gap = std::round(font * 0.55f);
            const float textWidth = (std::min)(room.x - dot * 2.0f - gap, TextWidth(title, true) + 2.0f);
            const float left = at.x + (room.x - textWidth - dot * 2.0f - gap) * 0.5f;
            const float breathe = 0.35f + 0.65f * (0.5f + 0.5f * std::sin(static_cast<float>(ImGui::GetTime()) * 3.0f));
            ImGui::GetWindowDrawList()->AddCircleFilled(ImVec2(left + dot, top + line * 0.5f), dot, ImGui::GetColorU32(Palette::Info, breathe), 16);
            TextAt(ImVec2(left + dot * 2.0f + gap, top), textWidth + 1.0f, title, Palette::Text, true);
        } else {
            CenterText(at.x, room.x, top, title, Palette::Text, true);
        }
        CenterText(at.x, room.x, top + line * 1.3f, body, Palette::TextMuted, false, 0.86f);
        ImGui::Dummy(ImVec2(room.x, (std::max)(1.0f, room.y)));
    }
} // namespace PageDraw
