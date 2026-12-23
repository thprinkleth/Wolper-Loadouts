#include "CardArt.h"

#include <algorithm>
#include <cctype>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "src/Game/GameArtLoader.h"
#include "src/Game/LoadoutCatalogue.h"
#include "src/Loadouts/GameData.h"
#include "src/Overlay/OverlayTexture.h"

namespace {
    struct Source {
        std::string package;
        std::string texture;
    };

    struct Entry {
        std::vector<Source> sources;
        std::size_t next = 0;
        OverlayTexture texture;
        float aspect = 1.0f;
        bool done = false;
    };

    // Only the presentation thread draws, so these need no lock.
    std::unordered_map<int, Entry> g_entries;
    IUnknown* g_device = nullptr;

    std::string Folded(const std::string& text) {
        std::string folded;
        for (const unsigned char c : text)
            if (std::isalnum(c)) folded += static_cast<char>(std::tolower(c));
        return folded;
    }

    std::string Upper(std::string text) {
        for (char& c : text)
            c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        return text;
    }

    // Where the catalogue says the card's art is, when it knows.
    std::optional<Source> Catalogued(const int itemId) {
        const LoadoutCatalogue::Entry* entry = LoadoutCatalogue::Find(itemId);
        if (!entry || !entry->artPackage || !*entry->artPackage || !entry->artTexture || !*entry->artTexture) return std::nullopt;
        return Source{entry->artPackage, entry->artTexture};
    }

    // The catalogue's art first. After it, guesses from the art's database
    // name, which reads <Kind>_<Champion>_<Art>, such as
    // Card_Androxus_QuickDraw: its texture is mostly ca_androxus_quickdraw
    // in ANDROXUS_UI_ASSETS_SF, and some use the card's own name, the
    // database name or a _256 suffix, so each guess is tried in turn.
    std::vector<Source> Sources(const int itemId, const int championId) {
        const GameData::Card card = GameData::CardInfo(itemId);
        std::string art;
        for (const unsigned char c : card.art)
            art += static_cast<char>(std::tolower(c));
        if (const auto dot = art.rfind('.'); dot != std::string::npos) art.erase(0, dot + 1);

        std::vector<std::string> parts;
        for (std::size_t start = 0; parts.size() < 3;) {
            const std::size_t end = parts.size() == 2 ? std::string::npos : art.find('_', start);
            parts.push_back(art.substr(start, end - start));
            if (end == std::string::npos) break;
            start = end + 1;
        }
        const std::string internal = parts.size() == 3 ? parts[1] : std::string{};
        const std::string champion = Folded(GameData::ChampionName(championId));

        std::vector<std::string> names;
        for (const std::string& name : {internal, champion})
            if (!name.empty() && std::find(names.begin(), names.end(), name) == names.end()) names.push_back(name);
        std::vector<std::string> textures;
        const auto addTexture = [&](const std::string& texture) {
            if (texture.empty() || std::find(textures.begin(), textures.end(), texture) != textures.end()) return;
            textures.push_back(texture);
        };
        for (const std::string& name : names) {
            if (parts.size() == 3) addTexture("ca_" + name + "_" + parts[2]);
            addTexture("ca_" + name + "_" + Folded(card.name));
        }
        addTexture(art);
        for (std::size_t index = 0, count = textures.size(); index < count; ++index)
            addTexture(textures[index] + "_256");

        std::vector<Source> sources;
        if (const std::optional<Source> known = Catalogued(itemId)) sources.push_back(*known);
        for (const std::string& name : names)
            for (const std::string& texture : textures)
                sources.push_back({Upper(name) + "_UI_ASSETS_SF", texture});
        return sources;
    }
} // namespace

namespace CardArt {
    Art Get(const int itemId, const int championId) {
        if (IUnknown* device = OverlayTexture::CurrentDevice(); device != g_device) {
            g_entries.clear();
            g_device = device;
        }
        if (!g_device || itemId <= 0) return {};

        auto found = g_entries.find(itemId);
        if (found == g_entries.end()) {
            // A card the catalogue does not know gets its art name with the
            // game's champion data; wait for it.
            if (!Catalogued(itemId) && GameData::CardInfo(itemId).name.empty()) return {ImTextureID_Invalid, 1.0f, true};
            found = g_entries.emplace(itemId, Entry{Sources(itemId, championId)}).first;
        }
        Entry& entry = found->second;
        while (!entry.done) {
            if (entry.next >= entry.sources.size()) {
                entry.done = true;
                break;
            }
            const Source& source = entry.sources[entry.next];
            const std::optional<GamePackage::Image> image = GameArtLoader::Take(source.package, source.texture);
            if (!image) return {ImTextureID_Invalid, 1.0f, true};
            if (image->pixels.empty()) {
                ++entry.next;
                continue;
            }
            entry.texture = OverlayTexture::Create(image->pixels.data(), image->width, image->height);
            entry.aspect = static_cast<float>(image->width) / static_cast<float>(image->height);
            entry.done = true;
        }
        return {entry.texture.Id(), entry.aspect, false};
    }
} // namespace CardArt
