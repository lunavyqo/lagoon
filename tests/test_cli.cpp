#include "chaos/util.hpp"

#include <doctest/doctest.h>
#include <nlohmann/json.hpp>

#include <string>
#include <vector>

namespace {

chaos::CommandOutput run_lagoon(const std::vector<std::string>& args) {
    return chaos::run_command(chaos::path_from_utf8(LAGOON_TEST_BIN), args, nullptr, false);
}

}  // namespace

TEST_CASE("cli help lists launch and query commands") {
    const auto help = run_lagoon({"--help"});
    REQUIRE(help.ok());
    CHECK(help.out.find("launch") != std::string::npos);
    CHECK(help.out.find("modules") != std::string::npos);
    CHECK(help.out.find("show") != std::string::npos);
    CHECK(help.out.find("agents") != std::string::npos);
    CHECK(help.out.find("run") != std::string::npos);
    CHECK(help.out.find("status") != std::string::npos);
    CHECK(help.out.find("stop") != std::string::npos);
    CHECK(help.out.find("release") != std::string::npos);
    CHECK(help.out.find("verify") != std::string::npos);
}

TEST_CASE("cli agents json lists grok") {
    const auto ran = run_lagoon({"agents", "--json"});
    REQUIRE(ran.ok());
    const auto parsed = nlohmann::json::parse(ran.out);
    REQUIRE(parsed.is_array());
    bool saw_grok = false;
    for (const auto& row : parsed) {
        if (row.value("id", "") == "grok") {
            saw_grok = true;
        }
    }
    CHECK(saw_grok);
}

TEST_CASE("cli list show modules and prompt against fixture atlas") {
    const std::string fixture = LAGOON_TEST_FIXTURE;
    const auto listed = run_lagoon({"list", "--input", fixture, "--status", "all", "--limit", "0", "--json"});
    REQUIRE(listed.ok());
    const auto rows = nlohmann::json::parse(listed.out);
    REQUIRE(rows.is_array());
    CHECK(rows.size() == 5);

    const auto unmatched = run_lagoon({"list", "--input", fixture, "--module", "arm9", "--json"});
    REQUIRE(unmatched.ok());
    const auto unmatched_rows = nlohmann::json::parse(unmatched.out);
    REQUIRE(unmatched_rows.is_array());
    CHECK_FALSE(unmatched_rows.empty());
    for (const auto& row : unmatched_rows) {
        CHECK(row.at("module") == "arm9");
        CHECK(row.at("matched") == false);
    }

    const auto shown = run_lagoon({"show", "--input", fixture, "--id", "arm9:0x02000000", "--json"});
    REQUIRE(shown.ok());
    const auto fn = nlohmann::json::parse(shown.out);
    CHECK(fn.at("name") == "func_matched_a");
    CHECK(fn.at("matched") == true);

    const auto modules = run_lagoon({"modules", "--input", fixture, "--json"});
    REQUIRE(modules.ok());
    const auto module_rows = nlohmann::json::parse(modules.out);
    REQUIRE(module_rows.is_array());
    CHECK(module_rows.size() == 2);

    const auto prompt = run_lagoon({"prompt", "--input", fixture, "--id", "arm9:0x02000000", "--no-decompiler"});
    REQUIRE(prompt.ok());
    CHECK(prompt.out.find("func_matched_a") != std::string::npos);
    CHECK(prompt.out.find("func_near") == std::string::npos);

    const auto multi = run_lagoon({"prompt", "--input", fixture, "--id", "arm9:0x02000000", "--id", "arm9:0x02000100", "--no-decompiler"});
    CHECK_FALSE(multi.ok());

    const auto stats = run_lagoon({"stats", "--input", fixture, "--json"});
    REQUIRE(stats.ok());
    const auto stats_json = nlohmann::json::parse(stats.out);
    CHECK(stats_json.at("totalFunctions") == 5);
}
