#include "CardText.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string_view>

namespace {
    constexpr std::string_view kScale = "scale=";

    std::string Number(const double value) {
        char text[32];
        std::snprintf(text, sizeof(text), "%g", std::round(value * 100.0) / 100.0);
        return text;
    }

    // The unit right after a value: "%", or "s" for seconds when it is not
    // the start of a word.
    std::string_view UnitAt(const std::string_view text, const std::size_t position) {
        if (position >= text.size()) return {};
        if (text[position] == '%') return text.substr(position, 1);
        const bool wordGoesOn = position + 1 < text.size() && std::isalpha(static_cast<unsigned char>(text[position + 1]));
        return text[position] == 's' && !wordGoesOn ? text.substr(position, 1) : std::string_view{};
    }
} // namespace

namespace CardText {
    Text At(const std::string& description, const int level) {
        Text result;
        std::string_view text = description;
        while (!text.empty() && text.front() == ' ')
            text.remove_prefix(1);
        if (!text.empty() && text.front() == '[') {
            if (const std::size_t close = text.find(']'); close != std::string_view::npos) {
                result.ability = text.substr(1, close - 1);
                text.remove_prefix(close + 1);
                while (!text.empty() && text.front() == ' ')
                    text.remove_prefix(1);
            }
        }

        const int steps = (std::max)(level - 1, 0);
        std::size_t position = 0;
        while (position < text.size()) {
            const std::size_t open = text.find('{', position);
            const std::size_t bar = open == std::string_view::npos ? open : text.find('|', open);
            const std::size_t close = bar == std::string_view::npos ? bar : text.find('}', bar);
            if (close == std::string_view::npos) break;
            result.text.append(text, position, open - position);
            position = close + 1;

            std::size_t first = open + 1;
            if (text.substr(first, kScale.size()) == kScale) first += kScale.size();
            // strtod needs an end; the description outlives the views into it.
            const std::string base(text.substr(first, bar - first)), step(text.substr(bar + 1, close - bar - 1));
            char* baseEnd = nullptr;
            char* stepEnd = nullptr;
            const double baseValue = std::strtod(base.c_str(), &baseEnd);
            const double stepValue = std::strtod(step.c_str(), &stepEnd);
            if (baseEnd == base.c_str() || *baseEnd != '\0' || stepEnd == step.c_str()) {
                result.text.append(text, open, close + 1 - open);
                continue;
            }
            // A few cards write the unit inside the braces: {scale=0.5|0.5s}.
            const std::string_view unitInside = stepEnd;
            const std::string_view unit = unitInside.empty() ? UnitAt(text, position) : unitInside;

            const std::size_t valueStart = result.text.size();
            result.text += Number(baseValue + stepValue * steps);
            result.text += unitInside;
            result.values.emplace_back(valueStart, result.text.size() + (unitInside.empty() ? unit.size() : 0));

            if (stepValue != 0.0) {
                if (!result.perLevel.empty()) result.perLevel += ", ";
                if (stepValue > 0.0) result.perLevel += '+';
                result.perLevel += Number(stepValue);
                result.perLevel += unit;
            }
        }
        result.text.append(text, (std::min)(position, text.size()));
        return result;
    }
} // namespace CardText
