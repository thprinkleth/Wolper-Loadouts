# The player lookup behind Import lives in a private repository checked out at
# playerlookup/, whose PlayerLookup.cmake sets the list below. Without it, a
# placeholder stands in and the page has no Import.
set(WOLPER_LOADOUTS_PLAYER_LOOKUP "${WOLPER_RUNTIME_ROOT}/products/loadouts/playerlookup/PlayerLookup.cmake")
if(EXISTS "${WOLPER_LOADOUTS_PLAYER_LOOKUP}")
    include("${WOLPER_LOADOUTS_PLAYER_LOOKUP}")
else()
    set(WOLPER_LOADOUTS_PLAYER_LOOKUP_SOURCES
        "${WOLPER_RUNTIME_ROOT}/products/loadouts/src/Loadouts/PlayerLookupPlaceholder.cpp")
endif()

set(WOLPER_LOADOUTS_SOURCES
    ${WOLPER_LOADOUTS_PLAYER_LOOKUP_SOURCES}
    "${WOLPER_RUNTIME_ROOT}/src/Overlay/PlayerAvatars.cpp"
    "${WOLPER_RUNTIME_ROOT}/products/loadouts/src/Loadouts/CardArt.cpp"
    "${WOLPER_RUNTIME_ROOT}/products/loadouts/src/Loadouts/CardGroups.cpp"
    "${WOLPER_RUNTIME_ROOT}/products/loadouts/src/Loadouts/CardText.cpp"
    "${WOLPER_RUNTIME_ROOT}/products/loadouts/src/Loadouts/GameData.cpp"
    "${WOLPER_RUNTIME_ROOT}/products/loadouts/src/Loadouts/LoadoutImport.cpp"
    "${WOLPER_RUNTIME_ROOT}/products/loadouts/src/Loadouts/LoadoutImportUi.cpp"
    "${WOLPER_RUNTIME_ROOT}/products/loadouts/src/Loadouts/PageDraw.cpp"
    "${WOLPER_RUNTIME_ROOT}/products/loadouts/src/LoadoutsSettings.cpp"
    "${WOLPER_RUNTIME_ROOT}/products/loadouts/src/LoadoutsProductExtension.cpp")
set(WOLPER_LOADOUTS_COMPOSITION_SOURCE
    "${WOLPER_RUNTIME_ROOT}/products/loadouts/src/LoadoutsProductComposition.cpp")

wolper_add_product(
    TARGET WolperLoadouts OUTPUT WolperLoadouts
    SETTINGS_FILE "loadouts.json" MENU_ID "WolperLoadoutsMenu"
    VERSION 5.2.0-beta
    PRODUCT_BIT 13 TAB 13
    PACKAGE WOLPER-LOADOUTS.tempest ALL_IN_ONE PUBLIC
    COMPOSITION_SOURCE "${WOLPER_LOADOUTS_COMPOSITION_SOURCE}"
    EXTRA_SOURCES
        ${WOLPER_LOADOUTS_SOURCES}
    EXTRA_INCLUDE_DIRECTORIES
        "${WOLPER_RUNTIME_ROOT}/products/loadouts"
    EXTRA_LIBRARIES WolperUpkTool)
