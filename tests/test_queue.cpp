#include "chaos/launch.hpp"
#include "chaos/prioritize.hpp"
#include "chaos/queue.hpp"
#include "chaos/schema.hpp"
#include "chaos/util.hpp"

#include "temp_dir.hpp"

#include <doctest/doctest.h>
#include <nlohmann/json.hpp>

#include <chrono>
#include <thread>

namespace {

chaos::ChaosFunction fn(std::string id, std::string module, std::string name, std::uint64_t addr, std::uint64_t size, bool matched) {
    chaos::ChaosFunction function;
    function.id = std::move(id);
    function.module = std::move(module);
    function.name = std::move(name);
    function.addr = addr;
    function.size = size;
    function.matched = matched;
    return function;
}

bool init_repo(const std::filesystem::path& repo) {
    if (!chaos::which_cmd("git")) {
        return false;
    }
    std::filesystem::create_directories(repo);
    REQUIRE(chaos::write_text_file(repo / "README", "base\n").ok());
    const auto git = *chaos::which_cmd("git");
    CHECK(chaos::run_command(git, {"-C", chaos::path_to_utf8(repo), "init"}, nullptr, true).ok());
    CHECK(chaos::run_command(git, {"-C", chaos::path_to_utf8(repo), "config", "user.email", "test@example.com"}, nullptr, true).ok());
    CHECK(chaos::run_command(git, {"-C", chaos::path_to_utf8(repo), "config", "user.name", "test"}, nullptr, true).ok());
    CHECK(chaos::run_command(git, {"-C", chaos::path_to_utf8(repo), "add", "."}, nullptr, true).ok());
    CHECK(chaos::run_command(git, {"-C", chaos::path_to_utf8(repo), "-c", "commit.gpgsign=false", "commit", "-m", "init"}, nullptr, true).ok());
    return true;
}

}  // namespace

TEST_CASE("duration and until parsing") {
    CHECK(chaos::parse_duration_ms("45m") == 45ULL * 60ULL * 1000ULL);
    CHECK(chaos::parse_duration_ms("2h") == 2ULL * 60ULL * 60ULL * 1000ULL);
    CHECK(chaos::parse_duration_ms("30s") == 30000);
    CHECK(chaos::parse_duration_ms("1500ms") == 1500);
    CHECK_FALSE(chaos::parse_duration_ms("soon").has_value());
    const auto until = chaos::parse_until_ms("10s", 1000);
    REQUIRE(until.has_value());
    CHECK(*until == 11000);
    CHECK(chaos::split_csv("ADV.BIN, BTLP.BIN,CASINO.BIN") == std::vector<std::string>{"ADV.BIN", "BTLP.BIN", "CASINO.BIN"});
    CHECK(chaos::model_from_extra_args({"run", "-m", "opencode-go/hy4-flash#high"}) == "opencode-go/hy4-flash#high");
}

TEST_CASE("queue selection skips matched, modules, and in-flight ids") {
    std::vector<chaos::ChaosFunction> functions = {
        fn("ADV.BIN:0x80010000", "ADV.BIN", "small", 0x80010000, 16, false),
        fn("ADV.BIN:0x80010010", "ADV.BIN", "matched", 0x80010010, 8, true),
        fn("BTLP.BIN:0x80020000", "BTLP.BIN", "mid", 0x80020000, 32, false),
        fn("CASINO.BIN:0x80030000", "CASINO.BIN", "big", 0x80030000, 64, false),
        fn("END.EXE:0x80040000", "END.EXE", "skipme", 0x80040000, 4, false),
    };
    chaos::QueueSelectOptions options;
    options.priority = chaos::PriorityMode::Smallest;
    options.modules = {"ADV.BIN", "BTLP.BIN", "CASINO.BIN"};
    options.exclude_ids.insert("BTLP.BIN:0x80020000");
    options.skip_ids.insert("ADV.BIN:0x80010000");
    const auto selected = chaos::select_queue_functions(functions, {}, options);
    REQUIRE(selected.size() == 1);
    CHECK(selected.front()->id == "CASINO.BIN:0x80030000");

    const auto ranked = chaos::priority_rank(functions, {}, chaos::PriorityMode::Smallest, 0);
    REQUIRE(ranked.size() >= 3);
    CHECK(ranked.front()->size <= ranked.back()->size);
}

TEST_CASE("run state json roundtrip and skip ids") {
    TempDir dir;
    chaos::set_env_var("LAGOON_HOME", chaos::path_to_utf8(dir.path).c_str());
    chaos::RunState state;
    state.tag = "wave1";
    state.checkout = chaos::path_to_utf8(dir.path / "checkout");
    state.agent = "opencode";
    state.parallel = 4;
    state.priority = "smallest";
    state.modules = {"ADV.BIN", "BTLP.BIN"};
    chaos::QueueJob job;
    job.id = "job-0001";
    job.function_ids = {"ADV.BIN:0x80010000"};
    job.function = "small";
    job.module = "ADV.BIN";
    job.addr = 0x80010000;
    job.status = chaos::JobStatus::Matched;
    job.branch = "lagoon/wave1/ADV.BIN-0x80010000";
    job.commit = "abc123";
    job.worktree = chaos::path_to_utf8(dir.path / "wt");
    job.log_path = chaos::path_to_utf8(dir.path / "job-0001.log");
    state.jobs.push_back(job);
    std::filesystem::create_directories(dir.path / "checkout");
    REQUIRE(chaos::save_run_state(state).ok());
    auto loaded = chaos::load_run_state(dir.path / "checkout", "wave1");
    REQUIRE(loaded.ok());
    CHECK(loaded.value().parallel == 4);
    REQUIRE(loaded.value().jobs.size() == 1);
    CHECK(loaded.value().jobs.front().status == chaos::JobStatus::Matched);
    CHECK(loaded.value().jobs.front().commit == "abc123");
    const auto skip = chaos::collect_skip_function_ids(dir.path / "checkout", &loaded.value());
    CHECK(skip.find("ADV.BIN:0x80010000") != skip.end());
    const auto json = nlohmann::json::parse(chaos::status_to_json(loaded.value(), chaos::now_millis()));
    CHECK(json.at("counts").at("matched") == 1);
    CHECK(json.contains("recentMatches"));
    chaos::unset_env_var("LAGOON_HOME");
}

TEST_CASE("result collection saves a named branch and can integrate") {
    if (!chaos::which_cmd("git")) {
        return;
    }
    TempDir dir;
    const auto repo = dir.path / "primary";
    REQUIRE(init_repo(repo));
    const auto git = *chaos::which_cmd("git");
    const auto worktree = dir.path / "wt";
    REQUIRE(chaos::run_command(git, {"-C", chaos::path_to_utf8(repo), "worktree", "add", "--detach", chaos::path_to_utf8(worktree)}, nullptr, true).ok());
    auto start = chaos::git_rev_parse(worktree, "HEAD");
    REQUIRE(start.ok());
    REQUIRE(chaos::write_text_file(worktree / "match.c", "int matched(void) { return 1; }\n").ok());
    CHECK(chaos::run_command(git, {"-C", chaos::path_to_utf8(worktree), "add", "match.c"}, nullptr, true).ok());
    CHECK(chaos::run_command(git, {"-C", chaos::path_to_utf8(worktree), "-c", "commit.gpgsign=false", "commit", "-m", "match small"}, nullptr, true).ok());

    chaos::QueueJob job;
    job.id = "job-0001";
    job.function_ids = {"ADV.BIN:0x80010000"};
    job.function = "small";
    job.module = "ADV.BIN";
    job.addr = 0x80010000;
    job.worktree = chaos::path_to_utf8(worktree);
    job.start_sha = start.value();
    job.branch = chaos::job_branch_name("wave1", job);
    chaos::ProjectConfig project;
    auto collected = chaos::collect_job_result(repo, job, project, "wave1", "", false);
    REQUIRE(collected.ok());
    CHECK(collected.value().status == chaos::JobStatus::Matched);
    CHECK_FALSE(collected.value().commit.empty());
    const auto branch = chaos::run_command(git, {"-C", chaos::path_to_utf8(repo), "rev-parse", "--verify", job.branch}, nullptr, false);
    CHECK(branch.ok());

    auto integrated = chaos::collect_job_result(repo, job, project, "wave1", "lagoon-integrate", false);
    REQUIRE(integrated.ok());
    CHECK(integrated.value().status == chaos::JobStatus::Matched);
    const auto integrate_head = chaos::run_command(git, {"-C", chaos::path_to_utf8(repo), "rev-parse", "--verify", "lagoon-integrate"}, nullptr, false);
    CHECK(integrate_head.ok());

    const auto worktree_b = dir.path / "wt-b";
    REQUIRE(chaos::run_command(git, {"-C", chaos::path_to_utf8(repo), "worktree", "add", "--detach", chaos::path_to_utf8(worktree_b)}, nullptr, true).ok());
    auto start_b = chaos::git_rev_parse(worktree_b, "HEAD");
    REQUIRE(start_b.ok());
    REQUIRE(chaos::write_text_file(worktree_b / "match-b.c", "int matched_b(void) { return 2; }\n").ok());
    CHECK(chaos::run_command(git, {"-C", chaos::path_to_utf8(worktree_b), "add", "match-b.c"}, nullptr, true).ok());
    CHECK(chaos::run_command(git, {"-C", chaos::path_to_utf8(worktree_b), "-c", "commit.gpgsign=false", "commit", "-m", "match mid"}, nullptr, true).ok());
    chaos::QueueJob job_b;
    job_b.id = "job-0002";
    job_b.function_ids = {"BTLP.BIN:0x80020000"};
    job_b.function = "mid";
    job_b.module = "BTLP.BIN";
    job_b.addr = 0x80020000;
    job_b.worktree = chaos::path_to_utf8(worktree_b);
    job_b.start_sha = start_b.value();
    job_b.branch = chaos::job_branch_name("wave1", job_b);
    auto integrated_b = chaos::collect_job_result(repo, job_b, project, "wave1", "lagoon-integrate", false);
    REQUIRE(integrated_b.ok());
    CHECK(integrated_b.value().status == chaos::JobStatus::Matched);
    (void)chaos::run_command(git, {"-C", chaos::path_to_utf8(repo), "worktree", "remove", "--force", chaos::path_to_utf8(worktree_b)}, nullptr, true);

    (void)chaos::run_command(git, {"-C", chaos::path_to_utf8(repo), "worktree", "remove", "--force", chaos::path_to_utf8(worktree)}, nullptr, true);
}

TEST_CASE("failed verify marks needs_merge and keeps the branch") {
    if (!chaos::which_cmd("git")) {
        return;
    }
    TempDir dir;
    const auto repo = dir.path / "primary";
    REQUIRE(init_repo(repo));
    const auto git = *chaos::which_cmd("git");
    const auto worktree = dir.path / "wt";
    REQUIRE(chaos::run_command(git, {"-C", chaos::path_to_utf8(repo), "worktree", "add", "--detach", chaos::path_to_utf8(worktree)}, nullptr, true).ok());
    auto start = chaos::git_rev_parse(worktree, "HEAD");
    REQUIRE(start.ok());
    REQUIRE(chaos::write_text_file(worktree / "match.c", "int matched(void) { return 0; }\n").ok());
    CHECK(chaos::run_command(git, {"-C", chaos::path_to_utf8(worktree), "add", "match.c"}, nullptr, true).ok());
    CHECK(chaos::run_command(git, {"-C", chaos::path_to_utf8(worktree), "-c", "commit.gpgsign=false", "commit", "-m", "attempt"}, nullptr, true).ok());

    chaos::QueueJob job;
    job.function_ids = {"ADV.BIN:0x80010000"};
    job.function = "small";
    job.module = "ADV.BIN";
    job.addr = 0x80010000;
    job.worktree = chaos::path_to_utf8(worktree);
    job.start_sha = start.value();
    job.branch = chaos::job_branch_name("wave1", job);
    chaos::ProjectConfig project;
#ifdef _WIN32
    project.verify_command = "exit 1";
#else
    project.verify_command = "false";
#endif
    auto collected = chaos::collect_job_result(repo, job, project, "wave1", "", false);
    REQUIRE(collected.ok());
    CHECK(collected.value().status == chaos::JobStatus::NeedsMerge);
    const auto branch = chaos::run_command(git, {"-C", chaos::path_to_utf8(repo), "rev-parse", "--verify", job.branch}, nullptr, false);
    CHECK(branch.ok());
    (void)chaos::run_command(git, {"-C", chaos::path_to_utf8(repo), "worktree", "remove", "--force", chaos::path_to_utf8(worktree)}, nullptr, true);
}

TEST_CASE("worktree copies skip-worktree untracked local files") {
    if (!chaos::which_cmd("git")) {
        return;
    }
    TempDir dir;
    chaos::set_env_var("LAGOON_HOME", chaos::path_to_utf8(dir.path / "home").c_str());
    const auto repo = dir.path / "primary";
    REQUIRE(init_repo(repo));
    REQUIRE(chaos::write_text_file(repo / "AGENTS.md", "local notes\n").ok());
    std::filesystem::create_directories(repo / "tools");
    REQUIRE(chaos::write_text_file(repo / "tools" / "lagoon.config.json", "{\n  \"worktreeCopies\": [\"AGENTS.md\"]\n}\n").ok());
    const std::string tag = "copy";
    auto worktree = chaos::prepare_agent_worktree(repo, &tag);
    REQUIRE(worktree.ok());
    CHECK(std::filesystem::is_regular_file(worktree.value() / "AGENTS.md"));
    CHECK(chaos::read_text_file(worktree.value() / "AGENTS.md").value() == "local notes\n");
    const auto git = *chaos::which_cmd("git");
    (void)chaos::run_command(git, {"-C", chaos::path_to_utf8(repo), "worktree", "remove", "--force", chaos::path_to_utf8(worktree.value())}, nullptr, true);
    chaos::unset_env_var("LAGOON_HOME");
}

TEST_CASE("worktree links do not make a matched job dirty") {
    if (!chaos::which_cmd("git")) {
        return;
    }
    TempDir dir;
    const auto repo = dir.path / "primary";
    REQUIRE(init_repo(repo));
    std::filesystem::create_directories(repo / "extracted");
    REQUIRE(chaos::write_text_file(repo / "extracted" / "blob.bin", "shared\n").ok());
    const auto git = *chaos::which_cmd("git");
    const auto worktree = dir.path / "wt";
    REQUIRE(chaos::run_command(git, {"-C", chaos::path_to_utf8(repo), "worktree", "add", "--detach", chaos::path_to_utf8(worktree)}, nullptr, true).ok());
    std::error_code error;
    std::filesystem::create_directory_symlink(repo / "extracted", worktree / "extracted", error);
    if (error) {
        return;
    }
    auto start = chaos::git_rev_parse(worktree, "HEAD");
    REQUIRE(start.ok());
    REQUIRE(chaos::write_text_file(worktree / "match.c", "int matched(void) { return 1; }\n").ok());
    CHECK(chaos::run_command(git, {"-C", chaos::path_to_utf8(worktree), "add", "match.c"}, nullptr, true).ok());
    CHECK(chaos::run_command(git, {"-C", chaos::path_to_utf8(worktree), "-c", "commit.gpgsign=false", "commit", "-m", "match"}, nullptr, true).ok());
    chaos::QueueJob job;
    job.function_ids = {"ADV.BIN:0x80010000"};
    job.function = "small";
    job.module = "ADV.BIN";
    job.addr = 0x80010000;
    job.worktree = chaos::path_to_utf8(worktree);
    job.start_sha = start.value();
    job.branch = chaos::job_branch_name("wave1", job);
    chaos::ProjectConfig project;
    auto collected = chaos::collect_job_result(repo, job, project, "wave1", "", false);
    REQUIRE(collected.ok());
    CHECK(collected.value().status == chaos::JobStatus::Matched);
    (void)chaos::run_command(git, {"-C", chaos::path_to_utf8(repo), "worktree", "remove", "--force", chaos::path_to_utf8(worktree)}, nullptr, true);
}

TEST_CASE("clean keeps worktrees with unsaved commits") {
    if (!chaos::which_cmd("git")) {
        return;
    }
    TempDir dir;
    const auto repo = dir.path / "primary";
    REQUIRE(init_repo(repo));
    const auto git = *chaos::which_cmd("git");
    const std::string tag = "clean";
    auto worktree = chaos::prepare_agent_worktree(repo, &tag);
    REQUIRE(worktree.ok());
    REQUIRE(chaos::write_text_file(worktree.value() / "orphan.c", "int x;\n").ok());
    CHECK(chaos::run_command(git, {"-C", chaos::path_to_utf8(worktree.value()), "add", "orphan.c"}, nullptr, true).ok());
    CHECK(chaos::run_command(git, {"-C", chaos::path_to_utf8(worktree.value()), "-c", "commit.gpgsign=false", "commit", "-m", "orphan"}, nullptr, true).ok());
    auto cleaned = chaos::clean_finished_worktrees(repo, false);
    REQUIRE(cleaned.ok());
    CHECK(std::filesystem::is_directory(worktree.value()));
    bool kept = false;
    for (const auto& path : cleaned.value().kept) {
        if (path.find("unsaved commits") != std::string::npos) {
            kept = true;
        }
    }
    CHECK(kept);
    (void)chaos::run_command(git, {"-C", chaos::path_to_utf8(repo), "worktree", "remove", "--force", chaos::path_to_utf8(worktree.value())}, nullptr, true);
}

TEST_CASE("headless process spawn writes a log") {
    TempDir dir;
    const auto log = dir.path / "job.log";
#ifdef _WIN32
    chaos::AgentInvoke invoke;
    invoke.bin = chaos::path_from_utf8("cmd.exe");
    invoke.args = {"/d", "/c", "echo hello-headless"};
#else
    chaos::AgentInvoke invoke;
    invoke.bin = chaos::path_from_utf8("/bin/echo");
    invoke.args = {"hello-headless"};
#endif
    auto spawned = chaos::spawn_headless_process(invoke, log);
    REQUIRE(spawned.ok());
    for (int attempt = 0; attempt < 50; ++attempt) {
        auto exit_code = chaos::reap_child_process(spawned.value().pid);
        if (exit_code) {
            break;
        }
        (void)chaos::process_is_running(spawned.value().pid);
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    auto text = chaos::read_text_file(log);
    REQUIRE(text.ok());
    CHECK(text.value().find("hello-headless") != std::string::npos);
}

TEST_CASE("cli run dry-run json lists smallest unmatched jobs") {
    TempDir dir;
    chaos::set_env_var("LAGOON_HOME", chaos::path_to_utf8(dir.path / "home").c_str());
    chaos::set_env_var("LAGOON_LOCAL_REPO", chaos::path_to_utf8(dir.path).c_str());
    const auto ran = chaos::run_command(chaos::path_from_utf8(LAGOON_TEST_BIN),
                                        {"run", "--input", LAGOON_TEST_FIXTURE, "--dry-run", "--json", "--modules", "arm9", "--priority", "smallest",
                                         "--max-jobs", "2"},
                                        nullptr, false);
    REQUIRE(ran.ok());
    const auto parsed = nlohmann::json::parse(ran.out);
    REQUIRE(parsed.at("jobs").is_array());
    CHECK(parsed.at("jobs").size() == 2);
    CHECK(parsed.at("jobs").at(0).at("ids").at(0) == "arm9:0x02000100");
    chaos::unset_env_var("LAGOON_LOCAL_REPO");
    chaos::unset_env_var("LAGOON_HOME");
}

TEST_CASE("cli run supervises a fake headless agent and saves a branch") {
    if (!chaos::which_cmd("git")) {
        return;
    }
    TempDir dir;
    const auto home = dir.path / "home";
    const auto repo = dir.path / "decomp";
    REQUIRE(init_repo(repo));
    std::filesystem::create_directories(home);
    const auto fake_dir = dir.path / "fake agent";
    std::filesystem::create_directories(fake_dir);
    const auto fake = fake_dir / "fake-grok";
#ifdef _WIN32
    REQUIRE(chaos::write_text_file(fake_dir / "fake-grok.cmd",
                                   "@echo off\r\n"
                                   "setlocal enabledelayedexpansion\r\n"
                                   "set CWD=\r\n"
                                   ":loop\r\n"
                                   "if \"%~1\"==\"\" goto run\r\n"
                                   "if \"%~1\"==\"--cwd\" (\r\n"
                                   "  set CWD=%~2\r\n"
                                   "  shift\r\n"
                                   ")\r\n"
                                   "shift\r\n"
                                   "goto loop\r\n"
                                   ":run\r\n"
                                   "echo matched> \"%CWD%\\matched.c\"\r\n"
                                   "git -C \"%CWD%\" add matched.c\r\n"
                                   "git -C \"%CWD%\" -c commit.gpgsign=false commit -m match\r\n")
                .ok());
    const auto bin = fake_dir / "fake-grok.cmd";
#else
    REQUIRE(chaos::write_text_file(fake, "#!/bin/sh\n"
                                         "cwd=\n"
                                         "while [ $# -gt 0 ]; do\n"
                                         "  if [ \"$1\" = \"--cwd\" ]; then cwd=$2; shift 2; continue; fi\n"
                                         "  shift\n"
                                         "done\n"
                                         "echo matched > \"$cwd/matched.c\"\n"
                                         "git -C \"$cwd\" add matched.c\n"
                                         "git -C \"$cwd\" -c commit.gpgsign=false commit -m match\n")
                .ok());
    std::filesystem::permissions(fake, std::filesystem::perms::owner_all | std::filesystem::perms::group_read | std::filesystem::perms::group_exec);
    const auto bin = fake;
#endif
    std::string grok_bin = chaos::path_to_utf8(bin);
    std::string escaped;
    for (char ch : grok_bin) {
        if (ch == '\\' || ch == '"') {
            escaped.push_back('\\');
        }
        escaped.push_back(ch);
    }
    REQUIRE(chaos::write_text_file(home / "config.toml", "grok_bin = \"" + escaped + "\"\n").ok());
    auto atlas = chaos::read_text_file(chaos::path_from_utf8(LAGOON_TEST_FIXTURE));
    REQUIRE(atlas.ok());
    std::string atlas_text = atlas.value();
    const std::string verify = "\"verifyCommand\": \"verify --func {name} --addr 0x{addrHex} --size 0x{sizeHex}\",";
    const auto verify_pos = atlas_text.find(verify);
    REQUIRE(verify_pos != std::string::npos);
    atlas_text.replace(verify_pos, verify.size(), "");
    const auto atlas_path = dir.path / "lagoon-db.json";
    REQUIRE(chaos::write_text_file(atlas_path, atlas_text).ok());
    chaos::set_env_var("LAGOON_HOME", chaos::path_to_utf8(home).c_str());
    chaos::set_env_var("LAGOON_LOCAL_REPO", chaos::path_to_utf8(repo).c_str());
    const auto ran = chaos::run_command(chaos::path_from_utf8(LAGOON_TEST_BIN),
                                        {"run", "--input", chaos::path_to_utf8(atlas_path), "--agent", "grok", "--parallel", "1", "--max-jobs", "1",
                                         "--modules", "arm9", "--priority", "smallest", "--tag", "wave-test", "--json"},
                                        nullptr, false);
    if (!ran.ok()) {
        FAIL(ran.err.c_str());
    }
    const auto status = nlohmann::json::parse(ran.out);
    CHECK(status.at("counts").at("matched") == 1);
    const auto jobs = chaos::run_command(chaos::path_from_utf8(LAGOON_TEST_BIN), {"jobs", "--tag", "wave-test", "--json"}, nullptr, false);
    REQUIRE(jobs.ok());
    const auto job_rows = nlohmann::json::parse(jobs.out);
    REQUIRE(job_rows.at("jobs").size() == 1);
    CHECK(job_rows.at("jobs").at(0).at("status") == "matched");
    const std::string branch = job_rows.at("jobs").at(0).at("branch").get<std::string>();
    const auto git = *chaos::which_cmd("git");
    CHECK(chaos::run_command(git, {"-C", chaos::path_to_utf8(repo), "rev-parse", "--verify", branch}, nullptr, true).ok());
    const auto shown = chaos::run_command(chaos::path_from_utf8(LAGOON_TEST_BIN), {"status", "--tag", "wave-test", "--json"}, nullptr, false);
    REQUIRE(shown.ok());
    chaos::unset_env_var("LAGOON_LOCAL_REPO");
    chaos::unset_env_var("LAGOON_HOME");
}
