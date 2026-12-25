#include "doctest/doctest.h"
#include "render/foundation/colorbar_store.h"
#include "render/foundation/host_services.h"
#include "render/overlays/colorbar_overlay.h"

#include <map>
#include <variant>

namespace {

class FakeStore : public ISettingsStore {
public:
    bool getFloat(const std::string& k, double& v) const override { return get(k, v); }
    void setFloat(const std::string& k, double v) override { m_data[k] = v; }
    bool getInt(const std::string& k, int& v) const override { return get(k, v); }
    void setInt(const std::string& k, int v) override { m_data[k] = v; }
    bool getBool(const std::string& k, bool& v) const override { return get(k, v); }
    void setBool(const std::string& k, bool v) override { m_data[k] = v; }
    bool getString(const std::string& k, std::string& v) const override { return get(k, v); }
    void setString(const std::string& k, const std::string& v) override { m_data[k] = v; }
    std::vector<std::string> keysWithPrefix(const std::string& prefix) const override {
        std::vector<std::string> out;
        for (const auto& [k, _] : m_data)
            if (k.rfind(prefix, 0) == 0) out.push_back(k);
        return out;
    }
    void remove(const std::string& k) override { m_data.erase(k); }
    bool contains(const std::string& k) const { return m_data.count(k) != 0; }

private:
    template<typename T> bool get(const std::string& k, T& v) const {
        auto it = m_data.find(k);
        if (it == m_data.end() || !std::holds_alternative<T>(it->second)) return false;
        v = std::get<T>(it->second);
        return true;
    }
    std::map<std::string, std::variant<double, int, bool, std::string>> m_data;
};

} // namespace

TEST_CASE("render.renderer_store.legacy_colorbar_keys") {
    FakeStore s;
    // Only the oldest generation exists: colorbarPos_<title>_x/_y.
    s.setFloat("colorbarPos_Pressure_x", 0.25);
    s.setFloat("colorbarPos_Pressure_y", 0.75);

    const auto pos = colorbar_store::loadPos(&s, "colorbarPos/Scalar", "colorbarPos/Scalar/Pressure",
                                             "colorbarPos_Pressure", 1.0f, 0.06f);
    CHECK(pos.x == 0.25f);
    CHECK(pos.y == 0.75f);
    CHECK(pos.hadValid);
}

TEST_CASE("render.renderer_store.byfield_precedence_and_sanitize") {
    FakeStore s;
    s.setFloat("colorbarPos/Scalar/Pressure_x", 5.0);   // out of range -> sanitize + rewrite
    s.setFloat("colorbarPos/Scalar/Pressure_y", -1.0);

    const auto pos = colorbar_store::loadPos(&s, "colorbarPos/Scalar", "colorbarPos/Scalar/Pressure",
                                             "colorbarPos_Pressure", 1.0f, 0.06f);
    CHECK(pos.x == 1.0f);
    CHECK(pos.y == 0.0f);
    CHECK_FALSE(pos.hadValid);

    // Sanitized values migrated back to the canonical (subtitle) key.
    double x = 0, y = 0;
    REQUIRE(s.getFloat("colorbarPos/Scalar_x", x));
    REQUIRE(s.getFloat("colorbarPos/Scalar_y", y));
    CHECK(x == 1.0);
    CHECK(y == 0.0);
}

TEST_CASE("render.renderer_store.missing_uses_defaults_and_writes") {
    FakeStore s;
    const auto pos = colorbar_store::loadPos(&s, "colorbarPos/Scalar", "colorbarPos/Scalar/Pressure",
                                             "colorbarPos_Pressure", 0.5f, 0.25f);
    CHECK(pos.x == 0.5f);
    CHECK(pos.y == 0.25f);
    CHECK_FALSE(pos.hadValid);
    CHECK(s.contains("colorbarPos/Scalar_x"));

    // No store at all: defaults, sanitized, no crash.
    const auto pos2 = colorbar_store::loadPos(nullptr, "k", "b", "l", 2.0f, -3.0f);
    CHECK(pos2.x == 1.0f);
    CHECK(pos2.y == 0.0f);
}

TEST_CASE("render.renderer_store.orient_and_visible_defaults") {
    FakeStore s;
    CHECK(colorbar_store::loadOrient(&s, "colorbarPos/Scalar", "colorbarPos/Scalar/Pressure") ==
          static_cast<int>(ColorbarStyle::Horizontal));
    s.setInt("colorbarPos/Scalar/Pressure_orient", 1);
    CHECK(colorbar_store::loadOrient(&s, "colorbarPos/Scalar", "colorbarPos/Scalar/Pressure") ==
          static_cast<int>(ColorbarStyle::Vertical));
    CHECK(colorbar_store::loadVisible(&s, "colorbarPos/Scalar")); // default true
    s.setBool("colorbarPos/Scalar_visible", false);
    CHECK_FALSE(colorbar_store::loadVisible(&s, "colorbarPos/Scalar"));
}

TEST_CASE("render.renderer_store.reset_removes_prefix") {
    FakeStore s;
    s.setFloat("colorbarPos/Scalar_x", 0.1);
    s.setFloat("colorbarPos/Vector_y", 0.2);
    s.setString("unrelated", "keep");
    colorbar_store::resetAll(&s);
    CHECK_FALSE(s.contains("colorbarPos/Scalar_x"));
    CHECK_FALSE(s.contains("colorbarPos/Vector_y"));
    CHECK(s.contains("unrelated"));
}
