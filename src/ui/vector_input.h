#pragma once

// Shared [x, y, z] vector-input formatting/parsing and axis-preset mapping
// used by plane editors, plot line points, gravity, and other vector fields.

#include <glm/vec3.hpp>

#include <QString>

namespace sb {

QString formatVec3(const glm::vec3& v);
bool parseVec3(const QString& text, glm::vec3& out);

// 0 = X, 1 = Y, 2 = Z; any other index returns the zero vector (Custom keeps
// the current normal, so callers only use this for 0..2).
glm::vec3 presetNormal(int preset);
// 0/1/2 when the normal is a positive world axis, 3 otherwise.
int presetForNormal(const glm::vec3& normal);

} // namespace sb
