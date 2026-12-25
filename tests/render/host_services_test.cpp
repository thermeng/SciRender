#include "doctest/doctest.h"
#include "render/foundation/host_services.h"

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
        if (it == m_data.end()) return false;
        if (!std::holds_alternative<T>(it->second)) return false;
        v = std::get<T>(it->second);
        return true;
    }
    std::map<std::string, std::variant<double, int, bool, std::string>> m_data;
};

} // namespace

TEST_CASE("render.host_services.fake_store_roundtrip") {
    FakeStore s;
    s.setFloat("a/x", 1.5);
    s.setInt("a/n", 42);
    s.setBool("a/b", true);
    s.setString("other", "hi");

    double f = 0; int i = 0; bool b = false; std::string str;
    REQUIRE(s.getFloat("a/x", f)); CHECK(f == 1.5);
    REQUIRE(s.getInt("a/n", i)); CHECK(i == 42);
    REQUIRE(s.getBool("a/b", b)); CHECK(b);
    REQUIRE(s.getString("other", str)); CHECK(str == "hi");
    CHECK_FALSE(s.getFloat("missing", f));
    CHECK_FALSE(s.getInt("a/x", i)); // wrong type

    auto keys = s.keysWithPrefix("a/");
    CHECK(keys.size() == 3);

    s.remove("a/x");
    CHECK_FALSE(s.getFloat("a/x", f));
    CHECK(s.keysWithPrefix("a/").size() == 2);
}

TEST_CASE("render.host_services.log_sink_receives") {
    std::vector<std::pair<LogLevel, std::string>> seen;
    setLogSink([&](LogLevel lvl, const std::string& msg) { seen.emplace_back(lvl, msg); });
    logMsg(LogLevel::Warning, "hello");
    setLogSink({}); // restore default stderr sink
    REQUIRE(seen.size() == 1);
    CHECK(seen[0].first == LogLevel::Warning);
    CHECK(seen[0].second == "hello");
}
