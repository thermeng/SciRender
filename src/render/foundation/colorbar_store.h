#pragma once

// Colorbar placement persistence over ISettingsStore. Key generations,
// read order and sanitize-and-migrate behaviour reproduce the legacy
// QSettings code in Renderer (see design spec, Host contract 4).

#include "render/foundation/host_services.h"

#include <string>

namespace colorbar_store {

struct PosResult {
    float x = 1.0f;
    float y = 1.0f;
    bool hadValid = false;
};

std::string posKey(const std::string& subtitle);

// Tries key, then byField (subtitle/title), then legacy (title-only).
// Missing/invalid values fall back to (defX, defY), sanitized, and are
// written back under the canonical key when a store is present.
PosResult loadPos(ISettingsStore* store, const std::string& key, const std::string& byField,
                  const std::string& legacy, float defX, float defY);

// Orientation as int (ColorbarStyle::Orientation values). Defaults Horizontal.
int loadOrient(ISettingsStore* store, const std::string& key, const std::string& byField);

// Visibility, default true.
bool loadVisible(ISettingsStore* store, const std::string& key);

void savePos(ISettingsStore* store, const std::string& key, float x, float y);
void saveOrient(ISettingsStore* store, const std::string& key, int orient);
void saveVisible(ISettingsStore* store, const std::string& key, bool visible);

// Removes every key under prefix ("colorbarPos" by default).
void resetAll(ISettingsStore* store, const std::string& prefix = "colorbarPos");

} // namespace colorbar_store
