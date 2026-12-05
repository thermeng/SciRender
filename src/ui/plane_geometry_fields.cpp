#include "plane_geometry_fields.h"

#include <glm/geometric.hpp>

#include <QRegularExpression>
#include <QStringList>

#include <cmath>

namespace sb {

QString formatVec3(const glm::vec3& v) {
    return QString("[%1, %2, %3]").arg(v.x, 0, 'f', 3).arg(v.y, 0, 'f', 3).arg(v.z, 0, 'f', 3);
}

bool parseVec3(const QString& text, glm::vec3& out) {
    QString cleaned = text;
    cleaned.remove(QRegularExpression(R"([\[\]\s])"));
    const QStringList parts = cleaned.split(',', Qt::SkipEmptyParts);
    if (parts.size() != 3) return false;
    bool okX = false, okY = false, okZ = false;
    const glm::vec3 parsed(parts[0].toFloat(&okX), parts[1].toFloat(&okY), parts[2].toFloat(&okZ));
    if (!okX || !okY || !okZ) return false;
    if (!std::isfinite(parsed.x) || !std::isfinite(parsed.y) || !std::isfinite(parsed.z)) return false;
    out = parsed;
    return true;
}

glm::vec3 presetNormal(int preset) {
    switch (preset) {
    case 0: return {1.0f, 0.0f, 0.0f};
    case 1: return {0.0f, 1.0f, 0.0f};
    case 2: return {0.0f, 0.0f, 1.0f};
    default: return {0.0f, 0.0f, 0.0f};
    }
}

int presetForNormal(const glm::vec3& normal) {
    if (glm::length(normal) < 1e-8f) return 3;
    const glm::vec3 n = glm::normalize(normal);
    if (n.x > 0.999f) return 0;
    if (n.y > 0.999f) return 1;
    if (n.z > 0.999f) return 2;
    return 3;
}

} // namespace sb
