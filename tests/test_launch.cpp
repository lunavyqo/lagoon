#include "chaos/launch.hpp"
#include "chaos/util.hpp"

#include "temp_dir.hpp"

#include <doctest/doctest.h>

#include <algorithm>

TEST_CASE("agent command lines") {
    CHECK(chaos::parse_grok_launch_mode("run") == chaos::GrokLaunchMode::Run);
    CHECK(chaos::parse_grok_launch_mode("interactive") == chaos::GrokLaunchMode::Interactive);
    CHECK(chaos::parse_agent_kind("grok") == chaos::AgentKind::Grok);
    CHECK(chaos::parse_agent_kind("codex") == chaos::AgentKind::Codex);
    CHECK(chaos::parse_agent_kind("claude-code") == chaos::AgentKind::Claude);
    CHECK(chaos::parse_agent_kind("agy") == chaos::AgentKind::Antigravity);
    CHECK(chaos::parse_agent_kind("cursor-agent") == chaos::AgentKind::Cursor);
    CHECK(chaos::parse_agent_kind("opencode") == chaos::AgentKind::OpenCode);

    const auto repo = chaos::path_from_utf8("/tmp/my-decomp");
    const auto preamble = chaos::with_repo_preamble("BODY", &repo);
    CHECK(preamble.find("LOCAL DECOMP REPOSITORY") != std::string::npos);
    CHECK(preamble.find("my-decomp") != std::string::npos);
    CHECK(preamble.find("BODY") != std::string::npos);

    const auto bin = chaos::path_from_utf8("/usr/bin/grok");
    const auto prompt = chaos::path_from_utf8("/tmp/p.md");
    const auto cwd = chaos::path_from_utf8("/repo");
    const auto run = chaos::grok_shell_command(bin, chaos::GrokLaunchMode::Run, prompt, &cwd, {});
    CHECK(run.find("cd '/repo'") != std::string::npos);
    CHECK(run.find("--prompt-file") != std::string::npos);
    CHECK(run.find("/tmp/p.md") != std::string::npos);
    CHECK(run.find("--cwd") != std::string::npos);
    CHECK(run.find("press return to close") != std::string::npos);
    CHECK(run.find("exec ") == std::string::npos);

    const auto interactive = chaos::grok_shell_command(bin, chaos::GrokLaunchMode::Interactive, prompt, &cwd, {});
    CHECK(interactive.find("cd '/repo'") != std::string::npos);
    CHECK(interactive.find("--fullscreen") != std::string::npos);
    CHECK(interactive.find("exec ") != std::string::npos);
    CHECK(interactive.find("--prompt-file") == std::string::npos);

    const auto codex = chaos::agent_shell_command(chaos::AgentKind::Codex, chaos::path_from_utf8("/usr/bin/codex"), prompt, &cwd, {}, chaos::GrokLaunchMode::Interactive);
    CHECK(codex.find("-C '/repo'") != std::string::npos);
    CHECK(codex.find("exec ") != std::string::npos);
    const auto claude = chaos::agent_shell_command(chaos::AgentKind::Claude, chaos::path_from_utf8("/usr/bin/claude"), prompt, &cwd, {}, chaos::GrokLaunchMode::Interactive);
    CHECK(claude.find("--add-dir '/repo'") != std::string::npos);
    const auto agy = chaos::agent_shell_command(chaos::AgentKind::Antigravity, chaos::path_from_utf8("/usr/bin/agy"), prompt, &cwd, {}, chaos::GrokLaunchMode::Interactive);
    CHECK(agy.find("--prompt-interactive") != std::string::npos);
    const auto cursor = chaos::agent_shell_command(chaos::AgentKind::Cursor, chaos::path_from_utf8("/usr/bin/cursor-agent"), prompt, &cwd, {}, chaos::GrokLaunchMode::Interactive);
    CHECK(cursor.find("--approve-mcps") != std::string::npos);
    CHECK(cursor.find("--trust") != std::string::npos);
    CHECK(cursor.find("cursor-agent") != std::string::npos);
    const auto opencode = chaos::agent_shell_command(chaos::AgentKind::OpenCode, chaos::path_from_utf8("/usr/bin/opencode"), prompt, &cwd, {}, chaos::GrokLaunchMode::Interactive);
    CHECK(opencode.find("--auto") != std::string::npos);
    CHECK(opencode.find("--prompt ") != std::string::npos);

    const auto boot = chaos::bootstrap_message(prompt);
    const auto headless_plain = chaos::agent_invoke(chaos::AgentKind::OpenCode, chaos::path_from_utf8("/usr/bin/opencode"), prompt, &cwd, {},
                                                    chaos::GrokLaunchMode::Run);
    REQUIRE(headless_plain.args.size() >= 3);
    CHECK(headless_plain.args[0] == "run");
    CHECK(headless_plain.args[1] == "--auto");
    CHECK(headless_plain.args.back() == boot);
    CHECK(std::count(headless_plain.args.begin(), headless_plain.args.end(), "run") == 1);

    const std::vector<std::string> extras_with_run = {"run", "--auto", "-m", "opencode-go/hy4-flash#high", "--"};
    const auto headless_run = chaos::agent_invoke(chaos::AgentKind::OpenCode, chaos::path_from_utf8("/usr/bin/opencode"), prompt, &cwd, extras_with_run,
                                                  chaos::GrokLaunchMode::Run);
    REQUIRE(headless_run.args.size() >= 6);
    CHECK(headless_run.args[0] == "run");
    CHECK(headless_run.args[1] == "--auto");
    CHECK(headless_run.args[2] == "-m");
    CHECK(headless_run.args[3] == "opencode-go/hy4-flash#high");
    CHECK(headless_run.args[4] == "--");
    CHECK(headless_run.args.back() == boot);
    CHECK(std::count(headless_run.args.begin(), headless_run.args.end(), "run") == 1);
    CHECK(std::count(headless_run.args.begin(), headless_run.args.end(), "--auto") == 1);

    const std::vector<std::string> extras_no_run = {"--auto", "-m", "opencode-go/hy4-flash#high"};
    const auto headless_model = chaos::agent_invoke(chaos::AgentKind::OpenCode, chaos::path_from_utf8("/usr/bin/opencode"), prompt, &cwd, extras_no_run,
                                                    chaos::GrokLaunchMode::Run);
    REQUIRE(headless_model.args.size() >= 5);
    CHECK(headless_model.args[0] == "run");
    CHECK(headless_model.args[1] == "--auto");
    CHECK(headless_model.args[2] == "-m");
    CHECK(std::count(headless_model.args.begin(), headless_model.args.end(), "--auto") == 1);

    const auto ps_opencode = chaos::agent_powershell_script(chaos::AgentKind::OpenCode, chaos::path_from_utf8("C:/Users/me/opencode.cmd"), prompt, &cwd, {},
                                                            chaos::GrokLaunchMode::Interactive);
    CHECK(ps_opencode.find("Set-Location -LiteralPath '") != std::string::npos);
    CHECK(ps_opencode.find("& '") != std::string::npos);
    CHECK(ps_opencode.find("'--auto'") != std::string::npos);
    CHECK(ps_opencode.find("'--prompt'") != std::string::npos);
    const auto quoted_cwd = chaos::path_from_utf8("/tmp/it's a repo");
    const auto ps_escaped = chaos::agent_powershell_script(chaos::AgentKind::Grok, bin, prompt, &quoted_cwd, {}, chaos::GrokLaunchMode::Run);
    CHECK(ps_escaped.find("it''s a repo") != std::string::npos);
    CHECK(ps_escaped.find("'--prompt-file'") != std::string::npos);
    CHECK(ps_escaped.find("$LASTEXITCODE") != std::string::npos);

    CHECK(chaos::applescript_string("say \"hi\"") == "\"say \\\"hi\\\"\"");
    const auto spaced_prompt = chaos::path_from_utf8("/tmp/my prompt.md");
    const auto spaced_cwd = chaos::path_from_utf8("/Users/me/my decomp");
    const auto spaced = chaos::grok_shell_command(bin, chaos::GrokLaunchMode::Run, spaced_prompt, &spaced_cwd, {});
    CHECK(spaced.find("cd '/Users/me/my decomp'") != std::string::npos);
    CHECK(spaced.find("--prompt-file '/tmp/my prompt.md'") != std::string::npos);
    const auto quoted = chaos::applescript_string(spaced);
    CHECK(quoted.front() == '"');
    CHECK(quoted.back() == '"');

    const auto primary = chaos::path_from_utf8("/tmp/primary-decomp");
    const auto work = chaos::path_from_utf8("/tmp/lagoon-agent-batch3");
    const auto isolated = chaos::with_repo_preamble_ex("BODY", &work, &primary);
    CHECK(isolated.find("isolated git worktree") != std::string::npos);
    CHECK(isolated.find("PRIMARY CLONE") != std::string::npos);
    CHECK(isolated.find("primary-decomp") != std::string::npos);
    CHECK(chaos::sanitize_worktree_slug("batch 3!") == "batch-3");
    CHECK(chaos::sanitize_worktree_slug("///") == "solo");
}

TEST_CASE("prompt files and worktree isolation") {
    TempDir dir;
    chaos::set_env_var("LAGOON_HOME", chaos::path_to_utf8(dir.path).c_str());
    chaos::set_env_var("LAGOON_AGENT_ISOLATE_WORKTREES", "0");
    CHECK_FALSE(chaos::agent_isolate_worktrees_enabled());
    chaos::set_env_var("LAGOON_AGENT_ISOLATE_WORKTREES", "true");
    CHECK(chaos::agent_isolate_worktrees_enabled());
    chaos::unset_env_var("LAGOON_AGENT_ISOLATE_WORKTREES");

    auto prompt = chaos::write_prompt_file("hello match");
    REQUIRE(prompt.ok());
    auto body = chaos::read_text_file(prompt.value());
    REQUIRE(body.ok());
    CHECK(body.value() == "hello match");
    const std::string batch1 = "batch1";
    const std::string batch2 = "batch2";
    auto first = chaos::write_prompt_file_tagged("batch one", &batch1);
    auto second = chaos::write_prompt_file_tagged("batch two", &batch2);
    REQUIRE(first.ok());
    REQUIRE(second.ok());
    CHECK(chaos::path_to_utf8(first.value()).find("last-agent-prompt-batch1.md") != std::string::npos);
    CHECK(chaos::read_text_file(first.value()).value() == "batch one");
    CHECK(chaos::read_text_file(dir.path / "last-agent-prompt.md").value() == "batch two");
    auto script = chaos::write_run_script("echo hello");
    REQUIRE(script.ok());
    auto script_body = chaos::read_text_file(script.value());
    REQUIRE(script_body.ok());
    CHECK(script_body.value().starts_with("#!/bin/zsh"));
    CHECK(script_body.value().find("echo hello") != std::string::npos);

    auto ps_script = chaos::write_windows_run_script_tagged("& 'opencode.cmd' '--auto'\n", &batch1);
    REQUIRE(ps_script.ok());
    CHECK(chaos::path_to_utf8(ps_script.value()).find("last-agent-run-batch1.ps1") != std::string::npos);
    CHECK(chaos::read_text_file(ps_script.value()).value().find("opencode.cmd") != std::string::npos);
    CHECK(chaos::read_text_file(dir.path / "last-agent-run.ps1").value().find("opencode.cmd") != std::string::npos);

    if (chaos::which_cmd("git")) {
        const auto repo = dir.path / "primary";
        std::filesystem::create_directories(repo / "extracted");
        REQUIRE(chaos::write_text_file(repo / "README", "hi").ok());
        REQUIRE(chaos::write_binary_file(repo / "extracted" / "x.bin", std::vector<std::uint8_t>{'r', 'o', 'm'}).ok());
        const auto git = *chaos::which_cmd("git");
        CHECK(chaos::run_command(git, {"-C", chaos::path_to_utf8(repo), "init"}, nullptr, true).ok());
        CHECK(chaos::run_command(git, {"-C", chaos::path_to_utf8(repo), "config", "user.email", "test@example.com"}, nullptr, true).ok());
        CHECK(chaos::run_command(git, {"-C", chaos::path_to_utf8(repo), "config", "user.name", "test"}, nullptr, true).ok());
        CHECK(chaos::run_command(git, {"-C", chaos::path_to_utf8(repo), "add", "."}, nullptr, true).ok());
        CHECK(chaos::run_command(git, {"-C", chaos::path_to_utf8(repo), "-c", "commit.gpgsign=false", "commit", "-m", "init"}, nullptr, true).ok());
        const std::string tag = "batch9";
        auto worktree = chaos::prepare_agent_worktree(repo, &tag);
        REQUIRE(worktree.ok());
        CHECK(std::filesystem::is_directory(worktree.value()));
        CHECK(chaos::path_to_utf8(worktree.value()).find("lagoon-agent-batch9") != std::string::npos);
        CHECK(std::filesystem::is_regular_file(worktree.value() / "README"));
        CHECK(std::filesystem::exists(worktree.value() / "extracted"));
        const auto exclude = chaos::run_command(git, {"-C", chaos::path_to_utf8(repo), "rev-parse", "--git-path", "info/exclude"}, nullptr, false);
        REQUIRE(exclude.ok());
        auto exclude_path = chaos::path_from_utf8(chaos::trim_copy(exclude.out));
        if (!exclude_path.is_absolute()) {
            exclude_path = repo / exclude_path;
        }
        const auto text = chaos::read_text_file(exclude_path);
        REQUIRE(text.ok());
        CHECK(text.value().find(".lagoon-worktrees/") != std::string::npos);
        (void)chaos::run_command(git, {"-C", chaos::path_to_utf8(repo), "worktree", "remove", "--force", chaos::path_to_utf8(worktree.value())}, nullptr, true);
    }
    chaos::unset_env_var("LAGOON_HOME");
}

TEST_CASE("repo resolution prefers the profile path") {
    TempDir dir;
    const auto repo = dir.path / "decomp";
    std::filesystem::create_directories(repo);
    const auto raw = chaos::path_to_utf8(repo);
    const std::string missing = "/nonexistent";
    const std::string url = "https://github.com/x/y";
    const auto got = chaos::resolve_repo_cwd(&raw, &missing, &url, nullptr);
    REQUIRE(got.has_value());
    CHECK(std::filesystem::equivalent(*got, repo));
}

TEST_CASE("custom worktreeLinks with nested dirs and headless MCP suppression") {
    TempDir dir;
    chaos::set_env_var("LAGOON_HOME", chaos::path_to_utf8(dir.path).c_str());

    chaos::set_env_var("LAGOON_DISABLE_MCP", "1");
    CHECK(chaos::disable_mcp_enabled());
    chaos::set_env_var("LAGOON_DISABLE_MCP", "0");
    CHECK_FALSE(chaos::disable_mcp_enabled());
    chaos::unset_env_var("LAGOON_DISABLE_MCP");

    const auto oc_cfg = chaos::write_opencode_no_mcp_config();
    REQUIRE(oc_cfg.ok());
    const auto oc_body = chaos::read_text_file(oc_cfg.value());
    REQUIRE(oc_body.ok());
    CHECK(oc_body.value().find("\"compaction\"") != std::string::npos);

    const auto prompt = chaos::path_from_utf8("/tmp/p.md");
    const auto cwd = chaos::path_from_utf8("/repo");
    const auto ps_oc = chaos::agent_powershell_script(chaos::AgentKind::OpenCode, chaos::path_from_utf8("opencode.cmd"), prompt, &cwd, {},
                                                      chaos::GrokLaunchMode::Interactive, &oc_cfg.value());
    CHECK(ps_oc.find("$env:OPENCODE_CONFIG = '") != std::string::npos);
    const auto sh_oc = chaos::agent_shell_command(chaos::AgentKind::OpenCode, chaos::path_from_utf8("/usr/bin/opencode"), prompt, &cwd, {},
                                                  chaos::GrokLaunchMode::Interactive, &oc_cfg.value());
    CHECK(sh_oc.find("OPENCODE_CONFIG='") != std::string::npos);

    if (chaos::which_cmd("git")) {
        const auto repo = dir.path / "primary-nested";
        std::filesystem::create_directories(repo / "asm");
        std::filesystem::create_directories(repo / "build" / "ida");
        std::filesystem::create_directories(repo / "build" / "other");
        REQUIRE(chaos::write_text_file(repo / "README", "hi").ok());
        REQUIRE(chaos::write_text_file(repo / "asm" / "text.s", "nop\n").ok());
        REQUIRE(chaos::write_text_file(repo / "build" / "ida" / "sample.c", "void f(void){}\n").ok());
        REQUIRE(chaos::write_text_file(repo / "build" / "other" / "local.o", "obj").ok());
        const auto git = *chaos::which_cmd("git");
        CHECK(chaos::run_command(git, {"-C", chaos::path_to_utf8(repo), "init"}, nullptr, true).ok());
        CHECK(chaos::run_command(git, {"-C", chaos::path_to_utf8(repo), "config", "user.email", "test@example.com"}, nullptr, true).ok());
        CHECK(chaos::run_command(git, {"-C", chaos::path_to_utf8(repo), "config", "user.name", "test"}, nullptr, true).ok());
        CHECK(chaos::run_command(git, {"-C", chaos::path_to_utf8(repo), "add", "README"}, nullptr, true).ok());
        CHECK(chaos::run_command(git, {"-C", chaos::path_to_utf8(repo), "-c", "commit.gpgsign=false", "commit", "-m", "init"}, nullptr, true).ok());

        const std::vector<std::string> links = {"asm", "build/ida"};
        const std::string tag = "nested";
        auto worktree = chaos::prepare_agent_worktree(repo, &tag, &links);
        REQUIRE(worktree.ok());
        CHECK(std::filesystem::exists(worktree.value() / "asm" / "text.s"));
        CHECK(std::filesystem::exists(worktree.value() / "build" / "ida" / "sample.c"));
        // build/ itself must NOT be symlinked to primary/build so parallel builds stay isolated.
        CHECK_FALSE(std::filesystem::exists(worktree.value() / "build" / "other" / "local.o"));

        REQUIRE(chaos::write_grok_no_mcp_config(worktree.value(), repo).ok());
        CHECK(std::filesystem::is_regular_file(worktree.value() / ".grok" / "config.toml"));
        const auto exclude = chaos::run_command(git, {"-C", chaos::path_to_utf8(repo), "rev-parse", "--git-path", "info/exclude"}, nullptr, false);
        REQUIRE(exclude.ok());
        auto exclude_path = chaos::path_from_utf8(chaos::trim_copy(exclude.out));
        if (!exclude_path.is_absolute()) {
            exclude_path = repo / exclude_path;
        }
        const auto ex_text = chaos::read_text_file(exclude_path);
        REQUIRE(ex_text.ok());
        CHECK(ex_text.value().find(".grok/") != std::string::npos);

        // Cleanly unlink junctions before removing the worktree.
        std::error_code ec;
        std::filesystem::remove(worktree.value() / "build" / "ida", ec);
        std::filesystem::remove(worktree.value() / "asm", ec);
        (void)chaos::run_command(git, {"-C", chaos::path_to_utf8(repo), "worktree", "remove", "--force", chaos::path_to_utf8(worktree.value())}, nullptr, true);
    }
    chaos::unset_env_var("LAGOON_HOME");
}
