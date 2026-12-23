#pragma once

namespace LoadoutsProduct {
    void RegisterExtension();
    void RegisterSettings();
    // Reads the list from the settings file it was in before, once, when this
    // product has none of its own yet.
    void ImportEarlierList();
} // namespace LoadoutsProduct
