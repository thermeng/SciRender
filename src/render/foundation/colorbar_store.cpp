#include "render/foundation/colorbar_store.h"

#include "render/overlays/colorbar_overlay.h"

#include <cmath>

namespace colorbar_store {

std::string posKey(const std::string& subtitle) {
    return "colorbarPos/" + subtitle;
}

PosResult loadPos(ISettingsStore* store, const std::string& key, const std::string& byField,
                  const std::string& legacy, float defX, float defY) {
    PosResult result;
    float fx = 1.0f, fy = 1.0f;
    bool found = false;
    bool hadValid = false;

    auto read = [&](const std::string& base) -> bool {
        double dx = 0.0, dy = 0.0;
        if (!store->getFloat(base + "_x", dx)) return false;
        fx = static_cast<float>(dx);
        fy = 1.0f;
        if (store->getFloat(base + "_y", dy)) fy = static_cast<float>(dy);
        hadValid = ColorbarOverlay::sanitizeFrac(fx) == fx
                   && ColorbarOverlay::sanitizeFrac(fy) == fy
                   && std::isfinite(fx) && std::isfinite(fy);
        return true;
    };

    if (store) {
        found = read(key) || read(byField) || read(legacy);
    }
    if (!found) {
        fx = defX;
        fy = defY;
    }
    fx = ColorbarOverlay::sanitizeFrac(fx, defX);
    fy = ColorbarOverlay::sanitizeFrac(fy, defY);
    if (store && !hadValid) {
        // Sanitize any persisted bad value and migrate it back under the
        // canonical key.
        store->setFloat(key + "_x", fx);
        store->setFloat(key + "_y", fy);
    }
    result.x = fx;
    result.y = fy;
    result.hadValid = hadValid;
    return result;
}

int loadOrient(ISettingsStore* store, const std::string& key, const std::string& byField) {
    int o = -1;
    if (store) {
        if (!store->getInt(key + "_orient", o)) o = -1;
        if (o < 0) {
            int ob = static_cast<int>(ColorbarStyle::Horizontal);
            if (store->getInt(byField + "_orient", ob)) o = ob;
        }
    }
    if (o < 0) o = static_cast<int>(ColorbarStyle::Horizontal);
    return o == static_cast<int>(ColorbarStyle::Vertical)
               ? static_cast<int>(ColorbarStyle::Vertical)
               : static_cast<int>(ColorbarStyle::Horizontal);
}

bool loadVisible(ISettingsStore* store, const std::string& key) {
    bool v = true;
    if (store) store->getBool(key + "_visible", v);
    return v;
}

void savePos(ISettingsStore* store, const std::string& key, float x, float y) {
    if (!store) return;
    store->setFloat(key + "_x", x);
    store->setFloat(key + "_y", y);
}

void saveOrient(ISettingsStore* store, const std::string& key, int orient) {
    if (!store) return;
    store->setInt(key + "_orient", orient);
}

void saveVisible(ISettingsStore* store, const std::string& key, bool visible) {
    if (!store) return;
    store->setBool(key + "_visible", visible);
}

void resetAll(ISettingsStore* store, const std::string& prefix) {
    if (!store) return;
    for (const std::string& k : store->keysWithPrefix(prefix))
        store->remove(k);
}

} // namespace colorbar_store
