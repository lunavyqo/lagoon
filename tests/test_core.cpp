#include "chaos/attempts.hpp"
#include "chaos/claims.hpp"
#include "chaos/discover.hpp"
#include "chaos/generate.hpp"
#include "chaos/load.hpp"
#include "chaos/modules.hpp"
#include "chaos/schema.hpp"
#include "chaos/templates.hpp"
#include "chaos/tui.hpp"
#include "chaos/util.hpp"

#include "temp_dir.hpp"

#include <doctest/doctest.h>

TEST_CASE("github parse and source equivalence") {
    const auto parsed = chaos::parse_github("https://github.com/tangosdev/sm64ds-decomp");
    REQUIRE(parsed.has_value());
    CHECK(parsed->first == "tangosdev");
    CHECK(parsed->second == "sm64ds-decomp");
    const auto dotted = chaos::parse_github("https://github.com/tangosdev/sm64ds-decomp.git");
    REQUIRE(dotted.has_value());
    CHECK(dotted->second == "sm64ds-decomp");
    const auto ssh = chaos::parse_github("git@github.com:tangosdev/sm64ds-decomp.git");
    REQUIRE(ssh.has_value());
    CHECK(ssh->first == "tangosdev");
    CHECK(ssh->second == "sm64ds-decomp");
    const auto ssh_url = chaos::parse_github("ssh://git@github.com:22/tangosdev/sm64ds-decomp.git");
    REQUIRE(ssh_url.has_value());
    CHECK(ssh_url->first == "tangosdev");
    CHECK(ssh_url->second == "sm64ds-decomp");
    CHECK_FALSE(chaos::parse_github("https://notgithub.com/owner/repo").has_value());
    CHECK(chaos::github_repo_url("tangosdev", "sm64ds-decomp") == "https://github.com/tangosdev/sm64ds-decomp");
    CHECK(chaos::sources_equivalent("https://github.com/You/Demo/", "https://github.com/you/demo"));
    CHECK(chaos::sources_equivalent("git@github.com:You/Demo.git", "https://github.com/you/demo"));
}

TEST_CASE("details base keeps a trailing separator") {
    const auto path = chaos::DataSource::from_input("C:/atlas/lagoon-db.json");
    const auto base = chaos::details_base_from_source(path);
    CHECK((base.ends_with("details/") || base.ends_with("details\\")));
    chaos::DataSource url;
    url.kind = chaos::DataSourceKind::Url;
    url.text = "https://raw.githubusercontent.com/o/r/lagoon-data/lagoon-db.json";
    CHECK(chaos::details_base_from_source(url) == "https://raw.githubusercontent.com/o/r/lagoon-data/details/");
}

TEST_CASE("numeric matched flags") {
    const char* text = R"({
      "stats": {"totalFunctions": 2, "matchedFunctions": 1, "totalBytes": 2, "matchedBytes": 1, "moduleCount": 1},
      "functions": [
        {"id": "a", "module": "arm9", "name": "one", "addr": 1, "size": 1, "matched": 1},
        {"id": "b", "module": "arm9", "name": "zero", "addr": 2, "size": 1, "matched": 0}
      ]
    })";
    auto parsed = chaos::parse_lagoon_db_json(text);
    REQUIRE(parsed.ok());
    REQUIRE(parsed.value().functions.size() == 2);
    CHECK(parsed.value().functions[0].matched);
    CHECK_FALSE(parsed.value().functions[1].matched);
}

TEST_CASE("provenance json roundtrip") {
    chaos::MatchProvenance ai;
    ai.kind = chaos::ProvenanceKind::Ai;
    ai.model = "grok-4.5";
    ai.reasoning = "high";
    ai.harness = "grok-build";
    const auto encoded = chaos::match_provenance_to_json(ai);
    auto decoded = chaos::match_provenance_from_json(encoded);
    REQUIRE(decoded.ok());
    CHECK(decoded.value() == ai);
    chaos::MatchProvenance human;
    human.kind = chaos::ProvenanceKind::Human;
    human.by = "ada";
    auto human_decoded = chaos::match_provenance_from_json(chaos::match_provenance_to_json(human));
    REQUIRE(human_decoded.ok());
    CHECK(human_decoded.value().kind == chaos::ProvenanceKind::Human);
    CHECK(human_decoded.value().by == "ada");

    auto inferred = chaos::match_provenance_from_json(R"({"model":"SWE-2.1","reasoning":"max","harness":"Devin CLI"})");
    REQUIRE(inferred.ok());
    CHECK(inferred.value().kind == chaos::ProvenanceKind::Ai);
    CHECK(inferred.value().model == "SWE-2.1");
    CHECK(inferred.value().reasoning == "max");
    CHECK(inferred.value().harness == "Devin CLI");
    CHECK(inferred.value().summary() == "ai · model=SWE-2.1 · reasoning=max · harness=Devin CLI");

    auto harness_only = chaos::match_provenance_from_json(R"({"kind":"ai","harness":"Grok Build"})");
    REQUIRE(harness_only.ok());
    CHECK(harness_only.value().kind == chaos::ProvenanceKind::Ai);
    CHECK(harness_only.value().model.empty());
    CHECK(harness_only.value().summary() == "ai · harness=Grok Build");
}

TEST_CASE("local atlas lives with the checkout") {
    TempDir dir;
    REQUIRE(std::filesystem::create_directories(dir.path / "data"));
    REQUIRE(chaos::write_text_file(dir.path / "data" / "lagoon-db.json", "{}\n").ok());
    const auto nested = chaos::find_local_atlas(dir.path);
    REQUIRE(nested.has_value());
    CHECK(std::filesystem::weakly_canonical(*nested) == std::filesystem::weakly_canonical(dir.path / "data" / "lagoon-db.json"));
    CHECK(std::filesystem::weakly_canonical(chaos::checkout_for_atlas(*nested)) == std::filesystem::weakly_canonical(dir.path));

    TempDir docs;
    REQUIRE(std::filesystem::create_directories(docs.path / "docs"));
    REQUIRE(chaos::write_text_file(docs.path / "docs" / "lagoon-db.json", "{}\n").ok());
    const auto documented = chaos::find_local_atlas(docs.path);
    REQUIRE(documented.has_value());
    CHECK(std::filesystem::weakly_canonical(chaos::checkout_for_atlas(*documented)) == std::filesystem::weakly_canonical(docs.path));

    TempDir flat;
    REQUIRE(chaos::write_text_file(flat.path / "lagoon-db.json", "{}\n").ok());
    const auto root = chaos::find_local_atlas(flat.path);
    REQUIRE(root.has_value());
    CHECK(std::filesystem::weakly_canonical(chaos::checkout_for_atlas(*root)) == std::filesystem::weakly_canonical(flat.path));

    TempDir empty;
    CHECK_FALSE(chaos::find_local_atlas(empty.path).has_value());

    TempDir project;
    REQUIRE(std::filesystem::create_directories(project.path / "tools" / "bin"));
    REQUIRE(std::filesystem::create_directories(project.path / "data"));
    REQUIRE(chaos::write_text_file(project.path / "data" / "lagoon-db.json", "{}\n").ok());
    const auto from_bin = chaos::find_local_atlas_above(project.path / "tools" / "bin");
    REQUIRE(from_bin.has_value());
    CHECK(std::filesystem::weakly_canonical(*from_bin) == std::filesystem::weakly_canonical(project.path / "data" / "lagoon-db.json"));
    CHECK(std::filesystem::weakly_canonical(chaos::checkout_for_atlas(*from_bin)) == std::filesystem::weakly_canonical(project.path));
}

#ifdef _WIN32
TEST_CASE("windows cmd editor is launched") {
    TempDir dir;
    const auto script = dir.path / "editor.cmd";
    const auto marker = dir.path / "ran.txt";
    const auto target = dir.path / "note.toml";
    REQUIRE(chaos::write_text_file(target, "x\n").ok());
    REQUIRE(chaos::write_text_file(script, "@echo off\r\necho ok> \"%~dp0ran.txt\"\r\nexit /b 0\r\n").ok());
    const auto old_path = chaos::env_var("PATH");
    const auto old_editor = chaos::env_var("EDITOR");
    const auto old_visual = chaos::env_var("VISUAL");
    chaos::set_env_var("PATH", "C:\\Windows\\System32");
    chaos::set_env_var("VISUAL", chaos::path_to_utf8(script).c_str());
    chaos::unset_env_var("EDITOR");
    const auto opened = chaos::open_in_editor(target);
    if (old_path) {
        chaos::set_env_var("PATH", old_path->c_str());
    }
    if (old_editor) {
        chaos::set_env_var("EDITOR", old_editor->c_str());
    } else {
        chaos::unset_env_var("EDITOR");
    }
    if (old_visual) {
        chaos::set_env_var("VISUAL", old_visual->c_str());
    } else {
        chaos::unset_env_var("VISUAL");
    }
    REQUIRE_MESSAGE(opened.ok(), opened.message());
    CHECK(chaos::read_text_file(marker).ok());
}
#endif

TEST_CASE("claims markdown and locks") {
    const char* sm64 = R"(
| Range | Who | Date | Status |
|-------|-----|------|--------|
| ov002 func_x (0x021019d0, size 0x100) | alice | 2026-07-02 | active |
| ov002 func_y (0x02102000, size 0x80) | bob | 2026-07-02 | done |
)";
    const auto active = chaos::parse_claims_md(sm64);
    REQUIRE(active.size() == 1);
    CHECK(active[0].module == "ov002");
    CHECK(active[0].start == 0x021019d0ULL);
    CHECK(active[0].end == 0x021019d0ULL + 0x100ULL);
    CHECK(active[0].handle == "alice");

    const char* empty = R"(
| Module | Range (inclusive) | Claimant | Date (UTC) | Status | Notes |
|--------|-------------------|----------|------------|--------|-------|
| —      | —                 | —        | —          | —      | empty |
)";
    CHECK(chaos::parse_claims_md(empty).empty());

    const char* electro = R"(
| Module | Range (inclusive) | Claimant | Date (UTC) | Status | Notes |
|--------|-------------------|----------|------------|--------|-------|
| arm9   | 0x02000000-0x02001000 | alice | 2026-07-12 | active | working |
)";
    const auto rows = chaos::parse_claims_md(electro);
    REQUIRE(rows.size() == 1);
    CHECK(rows[0].module == "arm9");
    CHECK(rows[0].start == 0x02000000ULL);
    CHECK(rows[0].end == 0x02001000ULL);
    CHECK(rows[0].handle == "alice");

    chaos::ChaosFunction function;
    function.id = "ov002:0x21019d0";
    function.module = "ov002";
    function.name = "func_x";
    function.addr = 0x021019d0ULL;
    function.size = 0x10;
    const auto locked = chaos::merge_locked_map({function}, active);
    CHECK(locked.at(function.id) == "alice");
}

TEST_CASE("lock ownership and module sort") {
    const std::string handle = "lunavyqo";
    CHECK(chaos::lock_is_mine("lunavyqo", &handle));
    CHECK(chaos::lock_is_mine("Lunavyqo/agent", &handle));
    CHECK(chaos::lock_is_mine("lunavyqo (notes)", &handle));
    CHECK(chaos::lock_is_mine("LUNAVYQO (Grok)", &handle));
    CHECK_FALSE(chaos::lock_is_mine("lunavyqo-imposter", &handle));
    std::vector<std::string> modules = {"a", "b", "c"};
    std::vector<std::pair<std::string, chaos::ModuleAgg>> rows = {{"a", {1, 2, 10}}, {"b", {1, 99, 20}}, {"c", {5, 5, 30}}};
    chaos::sort_modules(modules, rows, chaos::ModuleSort::OpenDesc);
    CHECK(modules == std::vector<std::string>{"b", "a", "c"});
    modules = {"a", "b", "c"};
    chaos::sort_modules(modules, rows, chaos::ModuleSort::OpenAsc);
    CHECK(modules == std::vector<std::string>{"c", "a", "b"});
    CHECK(chaos::cycle_module_sort(chaos::ModuleSort::Name) == chaos::ModuleSort::OpenDesc);
    CHECK(chaos::cycle_module_sort(chaos::ModuleSort::OpenDesc) == chaos::ModuleSort::OpenAsc);
    CHECK(chaos::cycle_module_sort(chaos::ModuleSort::OpenAsc) == chaos::ModuleSort::Count);
    CHECK(chaos::cycle_module_sort(chaos::ModuleSort::Count) == chaos::ModuleSort::Bytes);
    CHECK(chaos::cycle_module_sort(chaos::ModuleSort::Bytes) == chaos::ModuleSort::Name);
    CHECK(chaos::contains_ignore_ascii_case("Arm9 Func", "arm9"));
}

TEST_CASE("templates") {
    TempDir dir;
    chaos::set_env_var("LAGOON_HOME", chaos::path_to_utf8(dir.path).c_str());
    auto store = chaos::TemplateStore::load();
    CHECK(store.get(chaos::builtin_template_id) != nullptr);
    const auto* alias = store.get("lagoon-experimental");
    REQUIRE(alias != nullptr);
    CHECK(alias->id == chaos::builtin_template_id);
    CHECK(store.default_id() == chaos::builtin_template_id);
    CHECK(std::filesystem::exists(dir.path / "templates" / "short.toml"));
    chaos::UserTemplateFile file;
    file.header = "H {n} {project_name}";
    file.function = "F {name} 0x{addrHex} {section_verify}";
    file.footer = "Foot {rules}";
    chaos::ProjectConfig project;
    project.name = "demo";
    project.github = "https://github.com/you/demo";
    project.setup = "clone {github}";
    project.compiler = "cc";
    project.verify_command = "verify {name} 0x{addrHex}";
    project.rules = "no ROM";
    chaos::ChaosFunction function;
    function.id = "arm9:0x1";
    function.module = "arm9";
    function.name = "foo";
    function.addr = 0x100;
    function.size = 16;
    chaos::FunctionPrompt item{function, std::nullopt};
    const auto text = chaos::render_user_template(file, project, {item}, {});
    CHECK(text.find("H 1 demo") != std::string::npos);
    CHECK(text.find("F foo 0x100") != std::string::npos);
    CHECK(text.find("VERIFY:\n  verify foo 0x100") != std::string::npos);
    CHECK(text.find("Foot no ROM") != std::string::npos);
    project.name = "exp-demo";
    const auto experimental = store.render("lagoon-experimental", project, {item}, {});
    REQUIRE(experimental.ok());
    CHECK(experimental.value().find("MATCH_RESULT") != std::string::npos);
    CHECK(experimental.value().find("matchProvenance") != std::string::npos);
    const std::string copy_name = "My Copy";
    auto created = store.create_from_builtin("my-copy", &copy_name);
    REQUIRE(created.ok());
    const auto body = chaos::read_text_file(created.value());
    REQUIRE(body.ok());
    CHECK(body.value().find("name = \"My Copy\"") != std::string::npos);
    CHECK(body.value().find("section_disasm") != std::string::npos);
    CHECK_FALSE(chaos::sanitize_template_id("bad id").ok());
    CHECK(store.provenance_reasoning() == "high");
    CHECK(store.provenance_harness() == "grok-build");
    CHECK(store.cycle_provenance_reasoning(1).value() == "medium");
    CHECK(store.cycle_provenance_harness(1).value() == "cursor-agent");
    auto saved = chaos::load_user_config(store.config_path);
    CHECK(saved.provenance_reasoning == "medium");
    CHECK(saved.provenance_harness == "cursor-agent");
    chaos::unset_env_var("LAGOON_HOME");
}

TEST_CASE("generate lagoon-db from function and data lists") {
    TempDir dir;
    const auto asm_dir = dir.path / "asm";
    std::filesystem::create_directories(asm_dir / "SLUS");
    std::filesystem::create_directories(asm_dir / "OPEN");
    REQUIRE(chaos::write_text_file(asm_dir / "SLUS" / "functions.txt", "80010000 00000010 func_80010000\n80010010 00000008 entry_80010010\n").ok());
    REQUIRE(chaos::write_text_file(asm_dir / "SLUS" / "data.txt", "80020000 00000008 str_80020000\n").ok());
    REQUIRE(chaos::write_text_file(asm_dir / "OPEN" / "functions.txt", "80080000 0000000C func_80080000\n").ok());
    const auto out = chaos::default_atlas_path(asm_dir);
    CHECK(out.filename() == "lagoon-db.json");
    CHECK(out.parent_path().filename() == "data");

    chaos::GenerateOptions options;
    options.asm_dir = asm_dir;
    options.name = "persona-decomp";
    options.github = "https://github.com/lunavyqo/persona-decomp";
    options.compiler = "PsyQ 3.5 / 3.6 CC1PSX";
    options.setup = "See CONTRIBUTING.md";
    options.generated_at = "2026-12-08 16:33";
    auto generated = chaos::generate_lagoon_db(options);
    REQUIRE(generated.ok());
    CHECK(generated.value().functions == 3);
    CHECK(generated.value().function_bytes == 0x10 + 0x08 + 0x0C);
    CHECK(generated.value().data == 1);
    CHECK(generated.value().data_bytes == 8);
    CHECK(generated.value().modules == 2);

    auto parsed = chaos::parse_lagoon_db_json(generated.value().json);
    REQUIRE(parsed.ok());
    CHECK(parsed.value().generated_at == "2026-12-08 16:33");
    CHECK(parsed.value().project_name() == "persona-decomp");
    REQUIRE(parsed.value().project.has_value());
    CHECK(parsed.value().project->compiler == std::optional<std::string>("PsyQ 3.5 / 3.6 CC1PSX"));
    CHECK(parsed.value().project->setup == std::optional<std::string>("See CONTRIBUTING.md"));
    REQUIRE(parsed.value().functions.size() == 3);
    CHECK(parsed.value().functions[0].id == "OPEN:0x80080000");
    CHECK(parsed.value().functions[1].id == "SLUS:0x80010000");
    CHECK(parsed.value().functions[1].name == "func_80010000");
    CHECK(parsed.value().functions[1].size == 16);
    CHECK_FALSE(parsed.value().functions[1].matched);
    REQUIRE(parsed.value().data.size() == 1);
    CHECK(parsed.value().data[0].name == "str_80020000");
    CHECK(parsed.value().data[0].floor == "data");
    CHECK(parsed.value().stats.total_functions == 3);
    CHECK(parsed.value().stats.module_count == 2);

    auto array_parsed = chaos::parse_lagoon_db_json(R"({
        "generatedAt": "2026-12-08 16:33",
        "project": {
            "name": "persona-decomp",
            "github": "https://github.com/lunavyqo/persona-decomp",
            "readFirst": ["CONTRIBUTING.md", "README.md"],
            "rules": ["No GPL.", "The original disc stays local."]
        },
        "stats": {
            "totalFunctions": 0,
            "matchedFunctions": 0,
            "totalBytes": 0,
            "matchedBytes": 0,
            "moduleCount": 0
        },
        "functions": []
    })");
    REQUIRE(array_parsed.ok());
    REQUIRE(array_parsed.value().project.has_value());
    CHECK(array_parsed.value().project->read_first == std::optional<std::string>("CONTRIBUTING.md\nREADME.md"));
    CHECK(array_parsed.value().project->rules == std::optional<std::string>("No GPL.\nThe original disc stays local."));

    REQUIRE(chaos::write_text_file(asm_dir / "OPEN" / "data.txt", "not a symbol\n").ok());
    auto rejected = chaos::generate_lagoon_db(options);
    CHECK_FALSE(rejected.ok());
}

TEST_CASE("function detail parses decompiled source fields") {
    auto string_source = chaos::parse_function_detail_json(R"({
        "source": "void func_80079834(void) {\n}",
        "srcPath": "src/casino/casino_80079834.c",
        "srcLine": 4,
        "callees": ["helper"]
    })");
    REQUIRE(string_source.ok());
    CHECK(string_source.value().source == std::optional<std::string>("void func_80079834(void) {\n}"));
    CHECK(string_source.value().src_path == std::optional<std::string>("src/casino/casino_80079834.c"));
    CHECK(string_source.value().src_line == std::optional<std::uint64_t>(4));
    REQUIRE(string_source.value().callees.has_value());
    CHECK(string_source.value().callees->size() == 1);

    auto array_source = chaos::parse_function_detail_json(R"({
        "source": ["int f(void) {", "", "    return 0;", "}"]
    })");
    REQUIRE(array_source.ok());
    CHECK(array_source.value().source == std::optional<std::string>("int f(void) {\n\n    return 0;\n}"));
}

TEST_CASE("batch slots overflow past 16 and switch without going out of bounds") {
    chaos::BatchSlots batches;
    CHECK(batches.slot_count() == 1);
    CHECK(batches.active == 0);

    // Fill slot 1 to batch_max (16), then add items 17..33 across slots 2 and 3.
    for (std::size_t i = 0; i < 33; ++i) {
        const auto [added, slot_number] = batches.toggle("mod:0x" + std::to_string(i));
        CHECK(added);
        CHECK(slot_number == (i / chaos::batch_max) + 1);
        CHECK(batches.active < batches.slot_count());
    }
    CHECK(batches.slot_count() == 3);
    CHECK(batches.slots[0].size() == chaos::batch_max);
    CHECK(batches.slots[1].size() == chaos::batch_max);
    CHECK(batches.slots[2].size() == 1);
    CHECK(batches.total_items() == 33);
    CHECK(batches.find("mod:0x16") == std::optional<std::pair<std::size_t, std::size_t>>({2, 1}));
    CHECK(batches.find("mod:0x32") == std::optional<std::pair<std::size_t, std::size_t>>({3, 1}));

    // Toggling an item that lives in another slot removes it without duplicating.
    const auto [removed, removed_slot] = batches.toggle("mod:0x0");
    CHECK_FALSE(removed);
    CHECK(removed_slot == 1);
    CHECK(batches.slots[0].size() == chaos::batch_max - 1);
    CHECK(batches.total_items() == 32);

    // Switching slots wraps cleanly and opening a new empty slot stays in bounds.
    CHECK(batches.prev() == 2);
    CHECK(batches.prev() == 1);
    CHECK(batches.prev() == 3);
    CHECK(batches.next() == 1);
    CHECK(batches.open_new() == 2);
    CHECK(batches.slot_count() == 4);
    CHECK(batches.active == 1);
    CHECK(batches.current().empty());

    const auto [added_new, added_slot] = batches.toggle("mod:0xnew");
    CHECK(added_new);
    CHECK(added_slot == 2);
    CHECK(batches.current().size() == 1);

    batches.clear_all();
    CHECK(batches.slot_count() == 1);
    CHECK(batches.active == 0);
    CHECK(batches.total_items() == 0);
    CHECK(batches.non_empty_indices().empty());
}

TEST_CASE("batch slots non_empty_indices skips empty slots in order") {
    chaos::BatchSlots batches;
    CHECK(batches.non_empty_indices().empty());

    batches.toggle("mod:0x1");
    batches.open_new();  // slot 2 left empty
    batches.open_new();  // slot 3
    batches.toggle("mod:0x2");
    batches.open_new();  // slot 4
    batches.toggle("mod:0x3");

    const auto non_empty = batches.non_empty_indices();
    REQUIRE(non_empty.size() == 3);
    CHECK(non_empty[0] == 0);
    CHECK(non_empty[1] == 2);
    CHECK(non_empty[2] == 3);
}

TEST_CASE("repo atlas resolution prefers remote config and git remotes over local lagoon-db") {
    // A local lagoon-db.json alone without lagoon.config.json or a GitHub remote does not resolve.
    TempDir local_only;
    REQUIRE(std::filesystem::create_directories(local_only.path / "data"));
    REQUIRE(chaos::write_text_file(local_only.path / "data" / "lagoon-db.json", "{}\n").ok());
    CHECK_FALSE(chaos::resolve_repo_atlas_in(local_only.path).has_value());

    // tools/lagoon.config.json supplies dataUrl and github (and finds checkout from nested subdirs).
    TempDir configured;
    REQUIRE(std::filesystem::create_directories(configured.path / "tools"));
    REQUIRE(std::filesystem::create_directories(configured.path / "src" / "module"));
    REQUIRE(chaos::write_text_file(configured.path / "tools" / "lagoon.config.json",
                                   R"({"name":"demo","github":"git@github.com:You/Demo.git","dataUrl":"https://example.com/lagoon-db.json"})")
                .ok());
    const auto found_checkout = chaos::find_checkout_above(configured.path / "src" / "module");
    REQUIRE(found_checkout.has_value());
    CHECK(std::filesystem::weakly_canonical(*found_checkout) == std::filesystem::weakly_canonical(configured.path));

    const auto target = chaos::resolve_repo_atlas_in(*found_checkout);
    REQUIRE(target.has_value());
    CHECK(target->data_url == std::optional<std::string>("https://example.com/lagoon-db.json"));
    CHECK(target->repo_url == std::optional<std::string>("https://github.com/You/Demo"));

    // Git remote lookup resolves SSH origin and falls back to upstream when origin is non-GitHub.
    if (const auto git = chaos::which_cmd("git")) {
        TempDir repo;
        REQUIRE(chaos::run_command(*git, {"-C", chaos::path_to_utf8(repo.path), "init"}, nullptr, false).ok());
        REQUIRE(chaos::run_command(*git, {"-C", chaos::path_to_utf8(repo.path), "remote", "add", "origin", "git@github.com:org/decomp.git"},
                                   nullptr, false)
                    .ok());
        REQUIRE(std::filesystem::create_directories(repo.path / "data"));
        REQUIRE(chaos::write_text_file(repo.path / "data" / "lagoon-db.json", "{}\n").ok());
        REQUIRE(std::filesystem::create_directories(repo.path / "src" / "sub"));

        const auto git_checkout = chaos::find_checkout_above(repo.path / "src" / "sub");
        REQUIRE(git_checkout.has_value());
        CHECK(std::filesystem::weakly_canonical(*git_checkout) == std::filesystem::weakly_canonical(repo.path));

        const auto from_origin = chaos::resolve_repo_atlas_in(*git_checkout);
        REQUIRE(from_origin.has_value());
        CHECK_FALSE(from_origin->data_url.has_value());
        CHECK(from_origin->repo_url == std::optional<std::string>("https://github.com/org/decomp"));

        // Non-GitHub origin falls back to GitHub upstream.
        REQUIRE(chaos::run_command(*git, {"-C", chaos::path_to_utf8(repo.path), "remote", "set-url", "origin", "https://gitlab.com/org/decomp.git"},
                                   nullptr, false)
                    .ok());
        REQUIRE(chaos::run_command(*git, {"-C", chaos::path_to_utf8(repo.path), "remote", "add", "upstream", "https://github.com/up/decomp.git"},
                                   nullptr, false)
                    .ok());
        const auto from_upstream = chaos::resolve_repo_atlas_in(*git_checkout);
        REQUIRE(from_upstream.has_value());
        CHECK(from_upstream->repo_url == std::optional<std::string>("https://github.com/up/decomp"));

        // tools/lagoon.config.json github wins over git remote when both exist.
        REQUIRE(std::filesystem::create_directories(repo.path / "tools"));
        REQUIRE(chaos::write_text_file(repo.path / "tools" / "lagoon.config.json", R"({"github":"https://github.com/canon/decomp"})").ok());
        const auto from_config = chaos::resolve_repo_atlas_in(*git_checkout);
        REQUIRE(from_config.has_value());
        CHECK(from_config->repo_url == std::optional<std::string>("https://github.com/canon/decomp"));
    }
}
