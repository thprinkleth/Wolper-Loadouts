#include "LoadoutsProductExtension.h"

#include <cstdlib>
#include <filesystem>
#include <fstream>

#include "ext/json.hpp"
#include "src/Loadouts/LoadoutImport.h"
#include "src/Settings/Settings.h"

namespace {
    using Json = nlohmann::json;

    // Whether this product's own file held a list, or the earlier one was
    // looked for already.
    bool g_listKnown = false;

    void Reset() {
        LoadoutImport::Clear();
        g_listKnown = false;
    }

    void Load(const Json& root) {
        if (!root.contains("list")) return;
        LoadoutImport::FromJson(root.at("list"));
        g_listKnown = true;
    }

    void Save(Json& root, Json&, Json&) {
        root["list"] = LoadoutImport::ToJson();
    }
} // namespace

namespace LoadoutsProduct {
    void RegisterSettings() {
        Settings::RegisterProduct({Reset, Load, Save});
    }

    void ImportEarlierList() {
        if (g_listKnown) return;
        g_listKnown = true;
        wchar_t appData[32768]{};
        std::size_t length = 0;
        if (_wgetenv_s(&length, appData, _countof(appData), L"APPDATA") != 0 || length == 0) return;
        // The list was in this file before Loadouts was a product of its own.
        // It keeps its copy.
        std::ifstream file(std::filesystem::path(appData) / L"Wolper" / L"private.json", std::ios::binary);
        if (!file) return;
        const Json earlier = Json::parse(file, nullptr, false);
        if (!earlier.is_object() || !earlier.contains("loadoutImports")) return;
        LoadoutImport::FromJson(earlier.at("loadoutImports"));
        SaveSettings();
    }
} // namespace LoadoutsProduct
