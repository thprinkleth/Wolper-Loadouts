#include "LoadoutsProductExtension.h"

#include "src/Loadouts/GameData.h"
#include "src/Loadouts/LoadoutImport.h"
#include "src/Loadouts/LoadoutImportUi.h"
#include "src/Loadouts/PlayerLookup.h"
#include "src/Runtime/BuildConfig.h"
#include "src/Runtime/ProductExtension.h"
#include "src/Runtime/ProductRuntimeContext.h"
#include "src/Settings/Settings.h"

namespace {
    void OnFrameUpdate(const ProductFrameUpdate* frame) {
        ProductRuntimeContext::Update update;
        if (!ProductRuntimeContext::BeginUpdate(*frame, &update)) return;
        if (ProductRuntimeContext::ConsumeMenuClosed()) SaveSettings();
        // Nothing is hooked or read before the page is first opened.
        if (!LoadoutImport::PageShown()) return;
        LoadoutsProduct::ImportEarlierList();
        PlayerLookup::Update();
        GameData::EnsureLoaded();
        LoadoutImport::Update();
    }

    const ProductExtensionApi kApi{
        .structSize = sizeof(ProductExtensionApi),
        .apiVersion = ProductExtension::ApiVersion,
        .productFlag = BuildConfig::ProductFlag,
        .tabId = BuildConfig::ProductTab,
        .tabLabel = "Loadouts",
        .drawRailGlyph = LoadoutImportUi::DrawGlyph,
        .isReady = ProductRuntimeContext::IsReady,
        .onFrameUpdate = OnFrameUpdate,
        .handleWndProc = LoadoutImportUi::HandleWndProc,
        .renderTab = LoadoutImportUi::RenderTab,
    };
} // namespace

namespace LoadoutsProduct {
    void RegisterExtension() {
        RegisterSettings();
        ProductExtension::RegisterBuiltIn(&kApi);
    }
} // namespace LoadoutsProduct
