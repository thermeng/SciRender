#include "doctest/doctest.h"
#include "render/foundation/host_services.h"
#include "render/foundation/renderer.h"
#include "render/settings/render_settings_core.h"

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

private:
    template<typename T> bool get(const std::string& k, T& v) const {
        auto it = m_data.find(k);
        if (it == m_data.end() || !std::holds_alternative<T>(it->second)) return false;
        v = std::get<T>(it->second);
        return true;
    }
    std::map<std::string, std::variant<double, int, bool, std::string>> m_data;
};

bool endsWith(const std::string& s, const std::string& suf) {
    return s.size() >= suf.size() && s.compare(s.size() - suf.size(), suf.size(), suf) == 0;
}

} // namespace

TEST_CASE("render.settings_core.recent_files_cap8_mru") {
    Renderer renderer;
    RenderSettingsCore core(renderer);
    FakeStore store;
    core.setStore(&store);

    for (int i = 0; i < 10; ++i)
        core.addRecent("some/dir/mesh" + std::to_string(i) + ".vtk");

    REQUIRE(core.recentFiles().size() == 8);
    CHECK(endsWith(core.recentFiles().front(), "mesh9.vtk")); // MRU first
    CHECK(endsWith(core.recentFiles().back(), "mesh2.vtk"));  // oldest evicted

    // Re-adding an existing path moves it to the front, no duplicate.
    core.addRecent("some/dir/mesh5.vtk");
    REQUIRE(core.recentFiles().size() == 8);
    CHECK(endsWith(core.recentFiles().front(), "mesh5.vtk"));
}

TEST_CASE("render.settings_core.recent_roundtrip_via_store") {
    Renderer renderer;
    FakeStore store;
    {
        RenderSettingsCore core(renderer);
        core.setStore(&store);
        core.addRecent("some/dir/a.vtk");
        core.addRecent("some/dir/b.vtk");
    }
    RenderSettingsCore core2(renderer);
    core2.setStore(&store);
    core2.loadRecent();
    REQUIRE(core2.recentFiles().size() == 2);
    CHECK(endsWith(core2.recentFiles().front(), "b.vtk"));
    CHECK(endsWith(core2.recentFiles().back(), "a.vtk"));

    core2.clearRecent();
    CHECK(core2.recentFiles().empty());
}
