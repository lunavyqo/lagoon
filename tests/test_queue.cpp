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
    project.verify_command = "cmd.exe /d /c \"exit 1\"";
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

TEST_CASE("prepared slice without agent changes is failed, not needs_merge") {
    if (!chaos::which_cmd("git")) {
        return;
    }
    TempDir dir;
    const auto repo = dir.path / "primary";
    REQUIRE(init_repo(repo));
    const auto git = *chaos::which_cmd("git");
    const auto worktree = dir.path / "wt";
    REQUIRE(chaos::run_command(git, {"-C", chaos::path_to_utf8(repo), "worktree", "add", "--detach", chaos::path_to_utf8(worktree)}, nullptr, true).ok());
    REQUIRE(chaos::write_text_file(worktree / "build.json", "{}\n").ok());
    REQUIRE(chaos::write_text_file(worktree / "stub.c", "void stub(void) {}\n").ok());
    chaos::QueueJob job;
    job.function_ids = {"MOVIE.EXE:0x80090A2C"};
    job.function = "movie_fn";
    job.module = "MOVIE.EXE";
    job.addr = 0x80090A2C;
    job.worktree = chaos::path_to_utf8(worktree);
    job.start_sha = chaos::git_rev_parse(worktree, "HEAD").value();
    job.baseline = chaos::snapshot_worktree_baseline(worktree, {});
    job.started_at = chaos::now_millis();
    job.ended_at = job.started_at + 1000;
    job.exit_code = 1;
    chaos::ProjectConfig project;
    auto collected = chaos::collect_job_result(repo, job, project, "wave1", "", false);
    REQUIRE(collected.ok());
    CHECK(collected.value().status == chaos::JobStatus::Failed);

    REQUIRE(chaos::write_text_file(worktree / "stub.c", "void stub(void) { int x = 1; }\n").ok());
    auto changed = chaos::collect_job_result(repo, job, project, "wave1", "", false);
    REQUIRE(changed.ok());
    CHECK(changed.value().status == chaos::JobStatus::NeedsMerge);
    (void)chaos::run_command(git, {"-C", chaos::path_to_utf8(repo), "worktree", "remove", "--force", chaos::path_to_utf8(worktree)}, nullptr, true);
}

TEST_CASE("release clears needs_merge holds without deleting worktrees") {
    TempDir dir;
    chaos::set_env_var("LAGOON_HOME", chaos::path_to_utf8(dir.path / "home").c_str());
    const auto checkout = dir.path / "checkout";
    std::filesystem::create_directories(checkout / ".lagoon-worktrees" / "wt");
    chaos::RunState state;
    state.tag = "wave1";
    state.checkout = chaos::path_to_utf8(checkout);
    state.status = "finished";
    chaos::QueueJob job;
    job.id = "job-0001";
    job.function_ids = {"MOVIE.EXE:0x80090A2C"};
    job.module = "MOVIE.EXE";
    job.addr = 0x80090A2C;
    job.status = chaos::JobStatus::NeedsMerge;
    job.worktree = chaos::path_to_utf8(checkout / ".lagoon-worktrees" / "wt");
    state.jobs.push_back(job);
    REQUIRE(chaos::save_run_state(state).ok());
    auto before = chaos::collect_skip_function_ids(checkout, nullptr);
    CHECK(before.find("MOVIE.EXE:0x80090A2C") != before.end());
    auto released = chaos::release_held_jobs(checkout, "wave1", "needs_merge", {});
    REQUIRE(released.ok());
    CHECK(released.value().released.size() == 1);
    CHECK(std::filesystem::is_directory(checkout / ".lagoon-worktrees" / "wt"));
    auto after = chaos::collect_skip_function_ids(checkout, nullptr);
    CHECK(after.find("MOVIE.EXE:0x80090A2C") == after.end());
    chaos::unset_env_var("LAGOON_HOME");
}

TEST_CASE("branch skip accepts short module names and extra prefixes") {
    if (!chaos::which_cmd("git")) {
        return;
    }
    TempDir dir;
    chaos::set_env_var("LAGOON_HOME", chaos::path_to_utf8(dir.path / "home").c_str());
    std::filesystem::create_directories(dir.path / "home");
    REQUIRE(chaos::write_text_file(dir.path / "home" / "config.toml", "queue_branch_prefixes = [\"lagoon\", \"grok\", \"night\", \"match\"]\n").ok());
    const auto repo = dir.path / "primary";
    REQUIRE(init_repo(repo));
    const auto git = *chaos::which_cmd("git");
    CHECK(chaos::run_command(git, {"-C", chaos::path_to_utf8(repo), "branch", "grok/wave/movie-0x80090A2C"}, nullptr, true).ok());
    CHECK(chaos::run_command(git, {"-C", chaos::path_to_utf8(repo), "branch", "night/wave/end-80093950"}, nullptr, true).ok());
    CHECK(chaos::run_command(git, {"-C", chaos::path_to_utf8(repo), "branch", "match/wave/MOVIE.EXE-0x80090A2C"}, nullptr, true).ok());
    std::vector<chaos::ChaosFunction> functions = {
        fn("MOVIE.EXE:0x80090A2C", "MOVIE.EXE", "movie_fn", 0x80090A2C, 16, false),
        fn("END.EXE:0x80093950", "END.EXE", "end_fn", 0x80093950, 16, false),
    };
    const auto movie = chaos::parse_branch_module_addr("grok/wave/movie-0x80090A2C");
    REQUIRE(movie.has_value());
    CHECK(movie->first == "movie");
    CHECK(movie->second == 0x80090A2C);
    const auto end = chaos::parse_branch_module_addr("night/wave/end-80093950");
    REQUIRE(end.has_value());
    CHECK(end->second == 0x80093950);
    const auto skip = chaos::collect_skip_function_ids(repo, nullptr, functions);
    CHECK(skip.find("MOVIE.EXE:0x80090A2C") != skip.end());
    CHECK(skip.find("END.EXE:0x80093950") != skip.end());
    chaos::unset_env_var("LAGOON_HOME");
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

TEST_CASE("cli run pauses after repeated quick identical failures") {
    if (!chaos::which_cmd("git")) {
        return;
    }
    TempDir dir;
    const auto home = dir.path / "home";
    const auto repo = dir.path / "decomp";
    REQUIRE(init_repo(repo));
    std::filesystem::create_directories(home);
    const auto fake = dir.path / "fake-grok";
#ifdef _WIN32
    REQUIRE(chaos::write_text_file(dir.path / "fake-grok.cmd", "@echo off\r\necho boom\r\nexit /b 1\r\n").ok());
    const auto bin = dir.path / "fake-grok.cmd";
#else
    REQUIRE(chaos::write_text_file(fake, "#!/bin/sh\necho boom\nexit 1\n").ok());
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
                                        {"run", "--input", chaos::path_to_utf8(atlas_path), "--agent", "grok", "--parallel", "1", "--priority", "smallest",
                                         "--fail-fast", "3", "--tag", "fail-fast", "--json"},
                                        nullptr, false);
    if (!ran.ok()) {
        FAIL(ran.err.c_str());
    }
    const auto status = nlohmann::json::parse(ran.out);
    CHECK(status.at("status") == "paused");
    CHECK(status.at("counts").at("failed") == 3);
    CHECK(status.at("counts").at("needs_merge") == 0);
    REQUIRE(status.at("errors").is_array());
    CHECK_FALSE(status.at("errors").empty());
    CHECK(status.at("errors").at(0).contains("logTail"));
    chaos::unset_env_var("LAGOON_LOCAL_REPO");
    chaos::unset_env_var("LAGOON_HOME");
}

TEST_CASE("verify placeholders substitute slice paths") {
    chaos::ProjectConfig project;
    project.github = "https://github.com/you/demo";
    chaos::ChaosFunction function;
    function.name = "movie_fn";
    function.module = "MOVIE.EXE";
    function.addr = 0x80090A2C;
    function.size = 16;
    const auto filled = chaos::fill_verify_command("tools/bin/psd.exe exe unit <slice.c> --verify --func {name} --addr 0x{addrHex}", project, function,
                                                   "src/exe/movie/movie_80090A2C.c");
    CHECK(filled == "tools/bin/psd.exe exe unit src/exe/movie/movie_80090A2C.c --verify --func movie_fn --addr 0x80090a2c");
    CHECK(chaos::command_needs_shell("tools/bin/psd.exe exe unit <slice.c> --verify"));
    CHECK_FALSE(chaos::command_needs_shell(filled));
    const auto brace = chaos::fill_verify_command("verify {slice} {name}", project, function, "src/my module/movie_80090A2C.c");
    CHECK(brace.find("<slice.c>") == std::string::npos);
    CHECK(brace.find("{slice}") == std::string::npos);
    const auto argv = chaos::split_command_argv(brace);
    REQUIRE(argv.size() >= 2);
    CHECK(argv[1] == "src/my module/movie_80090A2C.c");
    const auto angle = chaos::fill_verify_command("verify <slice> --size 0x{sizeHex}", project, function, "src/adv/adv_80010000.c");
    CHECK(angle == "verify src/adv/adv_80010000.c --size 0x10");
}

namespace {

std::filesystem::path write_slice_checker(const std::filesystem::path& dir) {
    std::filesystem::create_directories(dir / "tools");
#ifdef _WIN32
    const auto script = dir / "tools" / "check.cmd";
    const std::string body = "@echo off\r\n"
                             "echo %~1> \"%~dp0..\\verify-arg.txt\"\r\n"
                             "if \"%~1\"==\"\" exit /b 1\r\n"
                             "if not exist \"%~1\" exit /b 1\r\n"
                             "echo %~1 | find \"<\" >nul && exit /b 1\r\n"
                             "exit /b 0\r\n";
    REQUIRE(chaos::write_text_file(script, body).ok());
    return script;
#else
    const auto script = dir / "tools" / "check.sh";
    const std::string body = "#!/bin/sh\n"
                             "printf '%s\\n' \"$1\" > \"$(dirname \"$0\")/../verify-arg.txt\"\n"
                             "case \"$1\" in *'<'*|'') exit 1 ;; esac\n"
                             "test -f \"$1\" || exit 1\n"
                             "exit 0\n";
    REQUIRE(chaos::write_text_file(script, body).ok());
    std::filesystem::permissions(script, std::filesystem::perms::owner_all | std::filesystem::perms::group_read | std::filesystem::perms::group_exec |
                                             std::filesystem::perms::others_read | std::filesystem::perms::others_exec);
    return script;
#endif
}

}  // namespace

TEST_CASE("verify substitutes slice path with spaces and does not use shell redirection") {
    if (!chaos::which_cmd("git")) {
        return;
    }
    TempDir dir;
    const auto repo = dir.path / "primary repo";
    REQUIRE(init_repo(repo));
    const auto git = *chaos::which_cmd("git");
    write_slice_checker(repo);
    REQUIRE(chaos::write_text_file(repo / "slice.c", "decoy\n").ok());
    CHECK(chaos::run_command(git, {"-C", chaos::path_to_utf8(repo), "add", "tools", "slice.c"}, nullptr, true).ok());
    CHECK(chaos::run_command(git, {"-C", chaos::path_to_utf8(repo), "-c", "commit.gpgsign=false", "commit", "-m", "checker"}, nullptr, true).ok());
    const auto worktree = dir.path / "job worktree";
    REQUIRE(chaos::run_command(git, {"-C", chaos::path_to_utf8(repo), "worktree", "add", "--detach", chaos::path_to_utf8(worktree)}, nullptr, true).ok());
    const auto slice_dir = worktree / "src" / "my module";
    std::filesystem::create_directories(slice_dir);
    REQUIRE(chaos::write_text_file(slice_dir / "movie_80090A2C.c", "int movie_fn(void) { return 1; }\n").ok());
    auto start = chaos::git_rev_parse(worktree, "HEAD");
    REQUIRE(start.ok());
    CHECK(chaos::run_command(git, {"-C", chaos::path_to_utf8(worktree), "add", "src/my module/movie_80090A2C.c"}, nullptr, true).ok());
    CHECK(chaos::run_command(git, {"-C", chaos::path_to_utf8(worktree), "-c", "commit.gpgsign=false", "commit", "-m", "match"}, nullptr, true).ok());

    chaos::QueueJob job;
    job.id = "job-0001";
    job.function_ids = {"MOVIE.EXE:0x80090A2C"};
    job.function = "movie_fn";
    job.module = "MOVIE.EXE";
    job.addr = 0x80090A2C;
    job.worktree = chaos::path_to_utf8(worktree);
    job.start_sha = start.value();
    job.branch = chaos::job_branch_name("wave1", job);
    job.log_path = chaos::path_to_utf8(dir.path / "job-0001.log");
    chaos::ProjectConfig project;
#ifdef _WIN32
    project.verify_command = "tools/check.cmd <slice.c> --verify";
#else
    project.verify_command = "tools/check.sh <slice.c> --verify";
#endif
    auto collected = chaos::collect_job_result(repo, job, project, "wave1", "", false);
    REQUIRE(collected.ok());
    if (collected.value().status != chaos::JobStatus::Matched) {
        FAIL(collected.value().error.c_str());
    }
    CHECK(collected.value().status == chaos::JobStatus::Matched);
    auto recorded = chaos::read_text_file(worktree / "verify-arg.txt");
    REQUIRE(recorded.ok());
    CHECK(recorded.value().find("src/my module/movie_80090A2C.c") != std::string::npos);
    CHECK(recorded.value().find("<slice.c>") == std::string::npos);
    CHECK(recorded.value().find("decoy") == std::string::npos);
    (void)chaos::run_command(git, {"-C", chaos::path_to_utf8(repo), "worktree", "remove", "--force", chaos::path_to_utf8(worktree)}, nullptr, true);
}

TEST_CASE("failed verify logs the command and output tail") {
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
    job.log_path = chaos::path_to_utf8(dir.path / "verify.log");
    chaos::ProjectConfig project;
#ifdef _WIN32
    project.verify_command = "cmd.exe /d /c \"echo verify-boom & exit 1\"";
#else
    project.verify_command = "sh -c \"echo verify-boom; exit 1\"";
#endif
    auto collected = chaos::collect_job_result(repo, job, project, "wave1", "", false);
    REQUIRE(collected.ok());
    CHECK(collected.value().status == chaos::JobStatus::NeedsMerge);
    CHECK(collected.value().error.find("verify failed") != std::string::npos);
    CHECK(collected.value().error.find("verify-boom") != std::string::npos);
    auto log = chaos::read_text_file(dir.path / "verify.log");
    REQUIRE(log.ok());
    CHECK(log.value().find("verify command:") != std::string::npos);
    CHECK(log.value().find("verify-boom") != std::string::npos);
    (void)chaos::run_command(git, {"-C", chaos::path_to_utf8(repo), "worktree", "remove", "--force", chaos::path_to_utf8(worktree)}, nullptr, true);
}

TEST_CASE("lagoon verify promotes needs_merge jobs that pass") {
    if (!chaos::which_cmd("git")) {
        return;
    }
    TempDir dir;
    chaos::set_env_var("LAGOON_HOME", chaos::path_to_utf8(dir.path / "home").c_str());
    const auto repo = dir.path / "primary";
    REQUIRE(init_repo(repo));
    const auto git = *chaos::which_cmd("git");
    write_slice_checker(repo);
    CHECK(chaos::run_command(git, {"-C", chaos::path_to_utf8(repo), "add", "tools"}, nullptr, true).ok());
    CHECK(chaos::run_command(git, {"-C", chaos::path_to_utf8(repo), "-c", "commit.gpgsign=false", "commit", "-m", "checker"}, nullptr, true).ok());
    const auto worktree = dir.path / "wt";
    REQUIRE(chaos::run_command(git, {"-C", chaos::path_to_utf8(repo), "worktree", "add", "--detach", chaos::path_to_utf8(worktree)}, nullptr, true).ok());
    std::filesystem::create_directories(worktree / "src" / "adv");
    REQUIRE(chaos::write_text_file(worktree / "src" / "adv" / "adv_80010000.c", "int small(void) { return 1; }\n").ok());
    CHECK(chaos::run_command(git, {"-C", chaos::path_to_utf8(worktree), "add", "src/adv/adv_80010000.c"}, nullptr, true).ok());
    CHECK(chaos::run_command(git, {"-C", chaos::path_to_utf8(worktree), "-c", "commit.gpgsign=false", "commit", "-m", "match"}, nullptr, true).ok());
    auto head = chaos::git_rev_parse(worktree, "HEAD");
    REQUIRE(head.ok());

    chaos::RunState state;
    state.tag = "wave1";
    state.checkout = chaos::path_to_utf8(repo);
    state.status = "finished";
    chaos::QueueJob job;
    job.id = "job-0001";
    job.function_ids = {"ADV.BIN:0x80010000"};
    job.function = "small";
    job.module = "ADV.BIN";
    job.addr = 0x80010000;
    job.status = chaos::JobStatus::NeedsMerge;
    job.commit = head.value();
    job.worktree = chaos::path_to_utf8(worktree);
    job.branch = "lagoon/wave1/ADV.BIN-0x80010000";
    job.log_path = chaos::path_to_utf8(dir.path / "job-0001.log");
    job.error = "verify failed";
    state.jobs.push_back(job);
    REQUIRE(chaos::save_run_state(state).ok());

    chaos::ProjectConfig project;
#ifdef _WIN32
    project.verify_command = "tools/check.cmd {slice} --verify";
#else
    project.verify_command = "tools/check.sh {slice} --verify";
#endif
    auto verified = chaos::reverify_needs_merge_jobs(repo, "wave1", project);
    REQUIRE(verified.ok());
    REQUIRE(verified.value().matched.size() == 1);
    CHECK(verified.value().matched.front() == "job-0001");
    auto loaded = chaos::load_run_state(repo, "wave1");
    REQUIRE(loaded.ok());
    CHECK(loaded.value().jobs.front().status == chaos::JobStatus::Matched);
    CHECK(std::filesystem::is_directory(worktree));
    CHECK(chaos::run_command(git, {"-C", chaos::path_to_utf8(repo), "rev-parse", "--verify", "HEAD"}, nullptr, true).ok());
    chaos::unset_env_var("LAGOON_HOME");
    (void)chaos::run_command(git, {"-C", chaos::path_to_utf8(repo), "worktree", "remove", "--force", chaos::path_to_utf8(worktree)}, nullptr, true);
}

TEST_CASE("branch file scan learns ids when enabled and caches by tip sha") {
    if (!chaos::which_cmd("git")) {
        return;
    }
    TempDir dir;
    chaos::set_env_var("LAGOON_HOME", chaos::path_to_utf8(dir.path / "home").c_str());
    std::filesystem::create_directories(dir.path / "home");
    const auto repo = dir.path / "primary";
    REQUIRE(init_repo(repo));
    const auto git = *chaos::which_cmd("git");
    CHECK(chaos::run_command(git, {"-C", chaos::path_to_utf8(repo), "checkout", "-b", "grok/job/g0337-dng"}, nullptr, true).ok());
    std::filesystem::create_directories(repo / "src" / "dng");
    REQUIRE(chaos::write_text_file(repo / "src" / "dng" / "dng_80068E94.c", "int dng_fn(void) { return 1; }\n").ok());
    CHECK(chaos::run_command(git, {"-C", chaos::path_to_utf8(repo), "add", "src/dng/dng_80068E94.c"}, nullptr, true).ok());
    CHECK(chaos::run_command(git, {"-C", chaos::path_to_utf8(repo), "-c", "commit.gpgsign=false", "commit", "-m", "match dng"}, nullptr, true).ok());
    CHECK(chaos::run_command(git, {"-C", chaos::path_to_utf8(repo), "checkout", "-"}, nullptr, true).ok());
    std::vector<chaos::ChaosFunction> functions = {
        fn("DNG.BIN:0x80068E94", "DNG.BIN", "dng_fn", 0x80068E94, 16, false),
    };
    REQUIRE(chaos::write_text_file(dir.path / "home" / "config.toml", "queue_branch_prefixes = [\"grok\"]\nqueue_branch_scan_files = false\n").ok());
    auto skipped_off = chaos::collect_skip_function_ids(repo, nullptr, functions);
    CHECK(skipped_off.find("DNG.BIN:0x80068E94") == skipped_off.end());
    REQUIRE(chaos::write_text_file(dir.path / "home" / "config.toml", "queue_branch_prefixes = [\"grok\"]\nqueue_branch_scan_files = true\n").ok());
    auto skipped_on = chaos::collect_skip_function_ids(repo, nullptr, functions);
    CHECK(skipped_on.find("DNG.BIN:0x80068E94") != skipped_on.end());
    auto cache = chaos::read_text_file(repo / ".lagoon-worktrees" / "branch-scan-cache.json");
    REQUIRE(cache.ok());
    CHECK(cache.value().find("dng:0x80068e94") != std::string::npos);
    auto skipped_cached = chaos::collect_skip_function_ids(repo, nullptr, functions);
    CHECK(skipped_cached.find("DNG.BIN:0x80068E94") != skipped_cached.end());
    chaos::unset_env_var("LAGOON_HOME");
}
