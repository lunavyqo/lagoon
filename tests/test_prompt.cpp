#include "chaos/prompt.hpp"
#include "chaos/util.hpp"

#include "temp_dir.hpp"

#include <doctest/doctest.h>

namespace {

chaos::ProjectConfig sample_project() {
    chaos::ProjectConfig project;
    project.name = "demo";
    project.github = "https://github.com/you/demo";
    project.setup = "clone {github}";
    project.compiler = "cc -O2";
    project.verify_command = "python tools/match.py --func {name} --addr 0x{addrHex} --size 0x{sizeHex}";
    project.read_first = "README.md";
    project.rules = "no ROM";
    project.near_miss_note = "save drafts";
    return project;
}

chaos::ChaosFunction sample_fn() {
    chaos::ChaosFunction function;
    function.id = "mod:0x20009e0";
    function.module = "mod";
    function.name = "func_020009e0";
    function.addr = 0x020009e0ULL;
    function.size = 0x78;
    function.sim = 0.87;
    function.sibling = "func_scaffold";
    function.floor = "register allocation";
    return function;
}

}  // namespace

TEST_CASE("stock prompt is project-agnostic and supports quick addition") {
    chaos::FunctionDetail detail;
    std::vector<std::string> disasm;
    for (int i = 0; i < 100; ++i) {
        disasm.push_back("  020009e0:  nop");
    }
    detail.disasm = std::move(disasm);
    detail.draft = "int f(void) { return 0; }\n";
    detail.draft_div = 2;
    chaos::FunctionPrompt item{sample_fn(), detail};
    const auto text = chaos::build_prompt(sample_project(), {item}, {});

    CHECK(text.find("Match one demo function to the retail binary, byte-for-byte.") != std::string::npos);
    CHECK(text.find("FUNCTION: func_020009e0   module: mod   addr: 0x20009e0   size: 120 bytes") != std::string::npos);
    CHECK(text.find("NEAR-MISS DRAFT (2 instruction(s) from matching)") != std::string::npos);
    CHECK(text.find("NOTE: previously parked as \"register allocation\".") != std::string::npos);
    CHECK(text.find("DRAFT POLICY") != std::string::npos);
    CHECK(text.find("TARGET DISASSEMBLY (first 90 of 100 lines, annotated):") != std::string::npos);
    CHECK(text.find("10 more lines omitted to keep this prompt pasteable") != std::string::npos);
    CHECK(text.find("Rules: no ROM") != std::string::npos);
    CHECK(text.find("Matched means byte-identical") != std::string::npos);
    CHECK(text.find("Pull the latest changes, review, and work from there") != std::string::npos);
    CHECK(text.find("Assume all local files are stale") != std::string::npos);

    // Confirm legacy SM64DS / NDS / old-MCP / attempt-tree / PR-policy leftovers are gone.
    CHECK(text.find("MATCH_RESULT") == std::string::npos);
    CHECK(text.find("matchProvenance") == std::string::npos);
    CHECK(text.find("WHO vs HOW") == std::string::npos);
    CHECK(text.find("BEFORE YOU FINISH") == std::string::npos);
    CHECK(text.find("PR POLICY") == std::string::npos);
    CHECK(text.find("idb_list") == std::string::npos);
    CHECK(text.find("idb_open") == std::string::npos);
    CHECK(text.find("arm9_dec.bin") == std::string::npos);
    CHECK(text.find("overlays.yaml") == std::string::npos);
    CHECK(text.find("tools/abrow.py") == std::string::npos);
    CHECK(text.find("sec 6e-6g") == std::string::npos);
    CHECK(text.find("tools/permuter") == std::string::npos);
    CHECK(text.find("mwccarm") == std::string::npos);
    CHECK(text.find("nearmiss/db.jsonl") == std::string::npos);
    CHECK(text.find("tools/claims.py") == std::string::npos);
    CHECK(text.find("CLAIMS.md") == std::string::npos);
    CHECK(text.find("REQUIRED — CLAIMS") == std::string::npos);

    auto second = sample_fn();
    second.name = "func_b";
    second.id = "mod:0x2";
    const auto multi = chaos::build_prompt(sample_project(), {chaos::FunctionPrompt{sample_fn(), std::nullopt}, chaos::FunctionPrompt{second, std::nullopt}}, {});
    CHECK(multi.starts_with("Match 2 demo functions to the retail binary, byte-for-byte."));
    CHECK(multi.find("for each function, one at a time (verify before moving on)") != std::string::npos);

    chaos::PromptOptions quick;
    quick.quick_addition = "  Prefer -O2; keep signature intact.  ";
    const auto added = chaos::build_prompt(sample_project(), {chaos::FunctionPrompt{sample_fn(), std::nullopt}}, quick);
    CHECK(added.find("QUICK ADDITION") != std::string::npos);
    auto trimmed = chaos::trim_end_copy(added);
    CHECK(trimmed.ends_with("Prefer -O2; keep signature intact."));
    chaos::PromptOptions blank;
    blank.quick_addition = "   \n  ";
    CHECK(chaos::build_prompt(sample_project(), {chaos::FunctionPrompt{sample_fn(), std::nullopt}}, blank).find("QUICK ADDITION") == std::string::npos);
}

TEST_CASE("near-miss and decompiler draft toggles") {
    TempDir dir;
    const auto dump = dir.path / "0x020009e0.c";
    REQUIRE(chaos::write_text_file(dump, "/* DECOMPILER SCAFFOLD */\nint f(void) { return 0; }\n").ok());

    chaos::FunctionDetail detail;
    detail.draft = "int near_miss_f(void) { return 1; }\n";
    detail.draft_div = 1;

    chaos::PromptOptions on;
    on.decompiler_dir = dir.path;
    const auto text = chaos::build_builtin_prompt(sample_project(), {chaos::FunctionPrompt{sample_fn(), detail}}, on);
    CHECK(text.find("NEAR-MISS DRAFT") != std::string::npos);
    CHECK(text.find("int near_miss_f(void)") != std::string::npos);
    CHECK(text.find("DECOMPILER DRAFT") != std::string::npos);
    CHECK(text.find("int f(void)") != std::string::npos);

    chaos::PromptOptions off;
    off.include_near_miss_draft = false;
    off.include_decompiler_draft = false;
    off.decompiler_dir = dir.path;
    const auto hidden = chaos::build_builtin_prompt(sample_project(), {chaos::FunctionPrompt{sample_fn(), detail}}, off);
    CHECK(hidden.find("NEAR-MISS DRAFT") == std::string::npos);
    CHECK(hidden.find("DECOMPILER DRAFT") == std::string::npos);
    CHECK(hidden.find("Near-miss drafts:  OFF") != std::string::npos);
    CHECK(hidden.find("Decompiler drafts: OFF") != std::string::npos);
}

TEST_CASE("local lagoon config overrides the atlas pin") {
    TempDir dir;
    std::filesystem::create_directories(dir.path / "tools");
    auto project = sample_project();
    project.compiler = "cc 1.0 -O2";
    project.verify_command = "python tools/match.py --c yourfile.c --func {name} --addr 0x{addrHex} --size 0x{sizeHex} --module {module} --version 1.0";
    REQUIRE(chaos::write_text_file(dir.path / "tools" / "lagoon.config.json",
                                   "{\n"
                                   "  \"name\": \"demo\",\n"
                                   "  \"github\": \"https://github.com/you/demo\",\n"
                                   "  \"compiler\": \"cc 2.0 -O2\",\n"
                                   "  \"verifyCommand\": \"python tools/match.py --c yourfile.c --func {name} --addr 0x{addrHex} --size 0x{sizeHex} --module {module} --version 2.0\"\n"
                                   "}\n")
                .ok());
    chaos::PromptOptions opts;
    opts.local_repo = dir.path;
    const auto text = chaos::build_prompt(project, {chaos::FunctionPrompt{sample_fn(), std::nullopt}}, opts);
    CHECK(text.find("COMPILER: cc 2.0 -O2") != std::string::npos);
    CHECK(text.find("COMPILER: cc 1.0 -O2") == std::string::npos);
    CHECK(text.find("--version 2.0") != std::string::npos);
    CHECK(text.find("--version 1.0") == std::string::npos);
}

TEST_CASE("prompt claims block uses live claimsApi without legacy tool or CLAIMS.md references") {
    auto project = sample_project();
    project.claims_api = "https://claims.example/api/claims/";
    chaos::FunctionPrompt item{sample_fn(), std::nullopt};

    const auto no_session = chaos::build_prompt(project, {item}, {});
    CHECK(no_session.find("REQUIRED — CLAIMS") != std::string::npos);
    CHECK(no_session.find("https://claims.example/api/claims") != std::string::npos);
    CHECK(no_session.find("CLAIMS API KEY") == std::string::npos);
    CHECK(no_session.find("CLAIMS.md") == std::string::npos);
    CHECK(no_session.find("tools/claims.py") == std::string::npos);
    CHECK(no_session.find("tools/permuter") == std::string::npos);

    chaos::PromptOptions with_session;
    with_session.claims_session = chaos::ClaimsSession{"tok_secret", "lunavyqo"};
    const auto live = chaos::build_prompt(project, {item}, with_session);
    CHECK(live.find("REQUIRED — CLAIMS") != std::string::npos);
    CHECK(live.find("CLAIMS API KEY (send as X-Api-Key on every write): tok_secret") != std::string::npos);
    CHECK(live.find("POST https://claims.example/api/claims/try-lock") != std::string::npos);
    CHECK(live.find("CLAIMS.md") == std::string::npos);
    CHECK(live.find("tools/claims.py") == std::string::npos);
}
