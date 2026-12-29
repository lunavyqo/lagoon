#include "chaos/queue.hpp"

#include "chaos/claims.hpp"
#include "chaos/prompt.hpp"
#include "chaos/util.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <iostream>
#include <thread>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace chaos {
namespace {

std::string next_job_id(const RunState& state) {
    int max_n = 0;
    for (const auto& job : state.jobs) {
        if (starts_with(job.id, "job-")) {
            try {
                max_n = std::max(max_n, std::stoi(job.id.substr(4)));
            } catch (...) {
            }
        }
    }
    const int next = max_n + 1;
    std::string text = std::to_string(next);
    while (text.size() < 4) {
        text.insert(text.begin(), '0');
    }
    return "job-" + text;
}

std::optional<std::filesystem::path> existing_decompiler_dir(const std::string& configured) {
    if (!configured.empty()) {
        const auto path = path_from_utf8(configured);
        std::error_code error;
        if (std::filesystem::is_directory(path, error)) {
            return path;
        }
    }
    if (const auto value = product_env("DECOMPILER_DIR")) {
        const auto path = path_from_utf8(trim_copy(*value));
        std::error_code error;
        if (std::filesystem::is_directory(path, error)) {
            return path;
        }
    }
    for (const char* fallback : {"hexrays_out", "ghidra_out", "build/ida/decompiled"}) {
        const auto local = path_from_utf8(fallback);
        std::error_code error;
        if (std::filesystem::is_directory(local, error)) {
            return local;
        }
    }
    return std::nullopt;
}

PromptOptions make_opts(const QueueRunOptions& options, const std::filesystem::path& cwd) {
    PromptOptions opts;
    opts.claims_session = ClaimsSession::from_env();
    opts.include_near_miss_draft = !options.no_drafts;
    opts.include_decompiler_draft = !options.no_decompiler;
    opts.decompiler_dir = existing_decompiler_dir(options.decompiler_dir);
    opts.local_repo = options.checkout;
    opts.context_cwd = cwd;
    if (!trim_copy(options.append).empty()) {
        opts.quick_addition = trim_copy(options.append);
    }
    return opts;
}

Result<FunctionPrompt> load_item(const HttpClient& client, const ChaosDb& db, const DataSource& source, const std::string& id) {
    const auto* function = db.find_by_id(id);
    if (function == nullptr) {
        return Result<FunctionPrompt>::failure("function id not found: " + id);
    }
    DetailCache cache(details_base_from_source(source));
    FunctionPrompt item;
    item.function = *function;
    auto detail = cache.load_function(client, function->module, function->name);
    if (detail && detail.value()) {
        item.detail = std::move(*detail.value());
    }
    return item;
}

std::unordered_map<std::string, std::string> load_locked(const HttpClient& client, const ChaosDb& db) {
    const std::string* api = db.project && db.project->claims_api ? &*db.project->claims_api : nullptr;
    std::vector<Claim> claim_rows;
    auto claims_loaded = load_claims(client, api);
    if (claims_loaded) {
        claim_rows = std::move(claims_loaded.value().first);
    }
    return merge_locked_map(db.functions, claim_rows);
}

QueueSelectOptions make_select(const QueueRunOptions& options, const RunState* state) {
    QueueSelectOptions select;
    select.priority = options.priority;
    select.modules = options.modules;
    select.exclude_modules = options.exclude_modules;
    for (const auto& id : options.exclude_ids) {
        select.exclude_ids.insert(id);
    }
    select.skip_ids = collect_skip_function_ids(options.checkout, state, options.db.functions, options.retry_failed);
    return select;
}

void persist(RunState& state) {
    state.updated_at = now_millis();
    (void)save_run_state(state);
    (void)write_last_run_pointer(path_from_utf8(state.checkout), state.tag);
}

int running_count(const RunState& state) {
    int count = 0;
    for (const auto& job : state.jobs) {
        if (job.status == JobStatus::Running) {
            ++count;
        }
    }
    return count;
}

int started_count(const RunState& state) {
    int count = 0;
    for (const auto& job : state.jobs) {
        if (job.status != JobStatus::Queued) {
            ++count;
        }
    }
    return count;
}

Result<void> start_job(const HttpClient& client, const QueueRunOptions& options, TemplateStore& store, RunState& state, QueueJob& job) {
    const std::string template_name = options.template_id.empty() ? store.default_id() : options.template_id;
    std::vector<FunctionPrompt> items;
    for (const auto& id : job.function_ids) {
        auto item = load_item(client, options.db, options.source, id);
        if (!item) {
            return Result<void>::failure(item.message());
        }
        items.push_back(std::move(item.value()));
    }
    const std::string handoff = state.tag + "-" + job.id;
    LaunchOptions launch;
    launch.agent = options.agent;
    launch.bin_override = options.bin_override;
    launch.repo_cwd = options.checkout;
    launch.extra_args = options.extra_args;
    launch.terminal = options.terminal;
    launch.grok_mode = options.headless ? GrokLaunchMode::Run : options.mode;
    launch.handoff_tag = &handoff;
    launch.project = options.db.project.value_or(ProjectConfig{});
    launch.function = items.front().function;
    launch.disable_mcp = options.disable_mcp;
    launch.dry_run = false;
    launch.headless = options.headless;
    launch.log_path = run_dir(options.checkout, state.tag) / "logs" / (job.id + ".log");
    launch.render_prompt = [&](const std::filesystem::path& effective_cwd) {
        std::string body;
        const auto prompt_opts = make_opts(options, effective_cwd);
        const auto project = options.db.project.value_or(ProjectConfig{});
        if (items.size() > 1 && project.prepare_command && !trim_copy(*project.prepare_command).empty()) {
            for (std::size_t index = 1; index < items.size(); ++index) {
                const std::string cmd = fill_template(trim_copy(*project.prepare_command), project, items[index].function);
                (void)run_shell_command(cmd, &effective_cwd, false);
            }
        }
        for (std::size_t index = 0; index < items.size(); ++index) {
            auto text = store.render(template_name, project, items[index], prompt_opts);
            if (!text) {
                return std::string{};
            }
            if (index != 0) {
                body += "\n\n======================================================================\n";
                body += "NEXT FUNCTION IN THIS BATCH (" + std::to_string(index + 1) + "/" + std::to_string(items.size()) + ")\n";
                body += "======================================================================\n\n";
            }
            body += text.value();
        }
        return body;
    };
    auto report = launch_agent_with_options(launch);
    if (!report) {
        return Result<void>::failure(report.message());
    }
    job.worktree = report.value().repo_cwd ? path_to_utf8(*report.value().repo_cwd) : path_to_utf8(options.checkout);
    job.pid = report.value().pid;
    job.log_path = path_to_utf8(report.value().log_path.empty() ? launch.log_path : report.value().log_path);
    job.prompt_path = path_to_utf8(report.value().prompt_path);
    job.started_at = now_millis();
    job.status = JobStatus::Running;
    job.branch = job_branch_name(state.tag, job);
    job.baseline = report.value().baseline;
    if (job.start_sha.empty()) {
        if (auto sha = git_rev_parse(path_from_utf8(job.worktree), "HEAD")) {
            job.start_sha = sha.value();
        }
    }
    if (!options.headless) {
        job.error = "terminal launch is not pid-tracked; use headless mode for queue supervision";
    }
    return Result<void>::success();
}

void fmt_progress(const QueueJob& job) {
    std::cerr << job.id << " " << job_status_str(job.status) << " " << job.function;
    if (!job.branch.empty()) {
        std::cerr << " " << job.branch;
    }
    if (!job.commit.empty()) {
        std::cerr << " " << job.commit.substr(0, std::min<std::size_t>(12, job.commit.size()));
    }
    std::cerr << "\n";
}

void finish_job(const QueueRunOptions& options, QueueJob& job, JobStatus fallback, int exit_code, std::string_view error) {
    job.exit_code = exit_code;
    job.ended_at = now_millis();
    job.pid = 0;
    const auto project = ProjectConfig::resolve_for_prompt(options.db.project.value_or(ProjectConfig{}), &options.checkout);
    auto collected = collect_job_result(options.checkout, job, project, options.tag, options.integrate_branch, options.push);
    if (!collected) {
        job.status = fallback;
        job.error = collected.message();
        return;
    }
    job.branch = collected.value().branch.empty() ? job.branch : collected.value().branch;
    job.commit = collected.value().commit;
    if (collected.value().status == JobStatus::Matched || collected.value().status == JobStatus::NeedsMerge) {
        job.status = collected.value().status;
        job.error = collected.value().error;
        return;
    }
    job.status = fallback;
    if (!error.empty()) {
        job.error = std::string(error);
    } else if (!collected.value().error.empty()) {
        job.error = collected.value().error;
    }
}

void reap_jobs(const QueueRunOptions& options, RunState& state, bool kill_now) {
    const auto now = now_millis();
    const auto project = ProjectConfig::resolve_for_prompt(options.db.project.value_or(ProjectConfig{}), &options.checkout);
    const auto ignores = worktree_ignore_paths(options.checkout, project);
    for (auto& job : state.jobs) {
        if (job.status != JobStatus::Running) {
            continue;
        }
        if (kill_now && job.pid != 0) {
            kill_process_tree(job.pid);
        }
        bool timed_out = false;
        if (options.timeout_ms > 0 && job.started_at != 0 && now >= job.started_at + options.timeout_ms) {
            timed_out = true;
            if (job.pid != 0) {
                kill_process_tree(job.pid);
            }
        }
        if (!options.headless) {
            // Tab launches are not pid-tracked. A clean new commit is the completion signal.
            if (!kill_now && !timed_out) {
                if (job.worktree.empty()) {
                    continue;
                }
                const auto worktree = path_from_utf8(job.worktree);
                auto commits = git_new_commits(worktree, job.start_sha);
                if (!commits || commits.value().empty() || git_worktree_dirty(worktree, ignores)) {
                    continue;
                }
            }
            const JobStatus fallback = timed_out ? JobStatus::Timeout : JobStatus::Failed;
            std::string error;
            if (timed_out) {
                error = "timeout";
            } else if (kill_now) {
                error = "stopped";
            }
            finish_job(options, job, fallback, timed_out || kill_now ? 1 : 0, error);
            if (!options.json) {
                fmt_progress(job);
            }
            continue;
        }
        auto exit_code = reap_child_process(job.pid);
        if (!exit_code && process_is_running(job.pid) && !timed_out && !kill_now) {
            continue;
        }
        if (!exit_code) {
            exit_code = 1;
        }
        const JobStatus fallback = timed_out ? JobStatus::Timeout : JobStatus::Failed;
        std::string error;
        if (timed_out) {
            error = "timeout";
        } else if (kill_now) {
            error = "stopped";
        } else if (*exit_code != 0) {
            error = "agent exited " + std::to_string(*exit_code);
        }
        finish_job(options, job, fallback, *exit_code, error);
        if (!options.json) {
            fmt_progress(job);
        }
    }
}

bool deadline_reached(const QueueRunOptions& options) {
    return options.until_ms != 0 && now_millis() >= options.until_ms;
}

}  // namespace

std::filesystem::path current_executable_path() {
#ifdef _WIN32
    wchar_t buffer[MAX_PATH];
    const DWORD n = GetModuleFileNameW(nullptr, buffer, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) {
        return path_from_utf8("lagoon.exe");
    }
    return std::filesystem::path(std::wstring(buffer, n));
#else
    std::error_code error;
    const auto self = std::filesystem::read_symlink("/proc/self/exe", error);
    if (!error) {
        return self;
    }
    return path_from_utf8("lagoon");
#endif
}

Result<void> detach_queue_run(const std::vector<std::string>& args) {
    const auto exe = current_executable_path();
    AgentInvoke invoke;
    invoke.bin = exe;
    invoke.args = args;
    const auto log = chaos_home() / "last-run-supervisor.log";
    auto spawned = spawn_headless_process(invoke, log);
    if (!spawned) {
        return Result<void>::failure(spawned.message());
    }
    return Result<void>::success();
}

Result<QueueDryRun> preview_queue(const QueueRunOptions& options, const std::unordered_map<std::string, std::string>& locked) {
    auto selected = select_queue_functions(options.db.functions, locked, make_select(options, nullptr));
    QueueDryRun preview;
    const int batch = std::max(1, options.batch);
    std::vector<std::string> current;
    int jobs = 0;
    for (const auto* function : selected) {
        current.push_back(function->id);
        if (static_cast<int>(current.size()) >= batch) {
            preview.batches.push_back(current);
            current.clear();
            ++jobs;
            if (options.max_jobs > 0 && jobs >= options.max_jobs) {
                break;
            }
        }
    }
    if (!current.empty() && (options.max_jobs <= 0 || jobs < options.max_jobs)) {
        preview.batches.push_back(current);
    }
    return preview;
}

Result<RunState> execute_queue_run(const HttpClient& client, QueueRunOptions options) {
    if (options.parallel < 1) {
        return Result<RunState>::failure("--parallel must be at least 1");
    }
    if (options.batch < 1) {
        return Result<RunState>::failure("--batch must be at least 1");
    }
    if (options.tag.empty()) {
        options.tag = options.resume ? std::string() : ("run-" + std::to_string(now_millis()));
    }
    if (options.resume) {
        auto target = resolve_run_target(&options.checkout, options.tag);
        if (!target) {
            return Result<RunState>::failure(target.message());
        }
        options.checkout = target.value().first;
        options.tag = target.value().second;
    }
    if (options.dry_run) {
        auto preview = preview_queue(options, load_locked(client, options.db));
        if (!preview) {
            return Result<RunState>::failure(preview.message());
        }
        RunState state;
        state.tag = options.tag.empty() ? "dry-run" : options.tag;
        state.checkout = path_to_utf8(options.checkout);
        state.status = "dry-run";
        state.agent = agent_id(options.agent);
        state.priority = priority_mode_str(options.priority);
        state.parallel = options.parallel;
        state.batch = options.batch;
        int index = 1;
        for (const auto& batch : preview.value().batches) {
            QueueJob job;
            std::string id = std::to_string(index++);
            while (id.size() < 4) {
                id.insert(id.begin(), '0');
            }
            job.id = "job-" + id;
            job.function_ids = batch;
            job.status = JobStatus::Queued;
            if (!batch.empty()) {
                if (const auto* function = options.db.find_by_id(batch.front())) {
                    job.function = function->name;
                    job.module = function->module;
                    job.addr = function->addr;
                    job.size = function->size;
                }
            }
            state.jobs.push_back(std::move(job));
        }
        return state;
    }

    RunState state;
    if (options.resume) {
        auto loaded = load_run_state(options.checkout, options.tag);
        if (!loaded) {
            return Result<RunState>::failure(loaded.message());
        }
        state = std::move(loaded.value());
        if (process_is_running(state.supervisor_pid) && state.supervisor_pid != current_process_id()) {
            return Result<RunState>::failure("run " + state.tag + " is already active (pid " + std::to_string(state.supervisor_pid) +
                                             "); use `lagoon status`");
        }
        options.agent = parse_agent_kind(state.agent).value_or(options.agent);
        options.parallel = state.parallel > 0 ? state.parallel : options.parallel;
        options.batch = state.batch > 0 ? state.batch : options.batch;
        options.priority = parse_priority_mode(state.priority).value_or(options.priority);
        options.modules = state.modules;
        options.exclude_modules = state.exclude_modules;
        options.exclude_ids = state.exclude_ids;
        options.integrate_branch = state.integrate_branch;
        options.push = state.push;
        options.headless = state.headless;
        options.timeout_ms = state.timeout_ms;
        options.max_jobs = state.max_jobs;
        options.fail_fast = state.fail_fast;
        if (state.until_ms != 0) {
            options.until_ms = state.until_ms;
        }
        clear_stop_request(options.checkout, state.tag);
        state.status = "running";
    } else {
        if (auto existing = load_run_state(options.checkout, options.tag); existing && existing.value().status == "running" &&
                                                                        process_is_running(existing.value().supervisor_pid)) {
            return Result<RunState>::failure("run " + options.tag + " is already active; pass --resume after it stops, or choose another --tag");
        }
        state.tag = options.tag;
        state.checkout = path_to_utf8(options.checkout);
        state.agent = agent_id(options.agent);
        state.mode = grok_launch_mode_str(options.mode);
        state.priority = priority_mode_str(options.priority);
        state.parallel = options.parallel;
        state.batch = options.batch;
        state.max_jobs = options.max_jobs;
        state.timeout_ms = options.timeout_ms;
        state.until_ms = options.until_ms;
        state.fail_fast = options.fail_fast;
        state.headless = options.headless;
        state.integrate = !options.integrate_branch.empty();
        state.integrate_branch = options.integrate_branch;
        state.push = options.push;
        state.modules = options.modules;
        state.exclude_modules = options.exclude_modules;
        state.exclude_ids = options.exclude_ids;
        state.started_at = now_millis();
        state.status = "running";
        clear_stop_request(options.checkout, state.tag);
    }
    state.supervisor_pid = current_process_id();
    persist(state);

    auto store = TemplateStore::load();
    bool stopping = false;
    bool kill_now = false;
    std::uint64_t last_reload = now_millis();
    int last_matched = count_jobs(state).matched;

    while (true) {
        const auto matched_now = count_jobs(state).matched;
        if (matched_now != last_matched || now_millis() >= last_reload + 30000) {
            if (auto loaded = load_lagoon_db(client, options.load_request)) {
                options.db = std::move(loaded.value().first);
                options.source = std::move(loaded.value().second);
            }
            last_reload = now_millis();
            last_matched = matched_now;
        }
        if (const auto stop = read_stop_request(options.checkout, state.tag)) {
            stopping = true;
            kill_now = ascii_lower(*stop) == "now";
        }
        if (deadline_reached(options)) {
            stopping = true;
        }
        reap_jobs(options, state, kill_now);
        if (!stopping && options.fail_fast > 0 && static_cast<int>(state.jobs.size()) >= options.fail_fast) {
            bool trip = true;
            std::string same_error;
            for (int index = 0; index < options.fail_fast; ++index) {
                const auto& job = state.jobs[static_cast<std::size_t>(index)];
                const bool failed = job.status == JobStatus::Failed || job.status == JobStatus::Timeout;
                const std::uint64_t elapsed = job.started_at != 0 && job.ended_at >= job.started_at ? job.ended_at - job.started_at : queue_quick_fail_ms + 1;
                if (!failed || elapsed > queue_quick_fail_ms || job.error.empty()) {
                    trip = false;
                    break;
                }
                if (index == 0) {
                    same_error = job.error;
                } else if (job.error != same_error) {
                    trip = false;
                    break;
                }
            }
            if (trip) {
                stopping = true;
                state.pause_reason = "first " + std::to_string(options.fail_fast) + " jobs failed quickly with the same error: " + same_error;
                if (!options.json) {
                    std::cerr << "paused: " << state.pause_reason << "\n";
                }
            }
        }
        persist(state);

        if (!stopping) {
            const auto locked = load_locked(client, options.db);
            auto selected = select_queue_functions(options.db.functions, locked, make_select(options, &state));
            state.queue_head.clear();
            for (const auto* function : selected) {
                if (state.queue_head.size() >= 8) {
                    break;
                }
                state.queue_head.push_back(function->id);
            }
            std::size_t cursor = 0;
            while (running_count(state) < options.parallel && cursor < selected.size()) {
                if (options.max_jobs > 0 && started_count(state) >= options.max_jobs) {
                    break;
                }
                QueueJob job;
                job.id = next_job_id(state);
                job.agent = agent_id(options.agent);
                job.model = model_from_extra_args(options.extra_args);
                const int batch = std::max(1, options.batch);
                for (int slot = 0; slot < batch && cursor < selected.size(); ++slot, ++cursor) {
                    job.function_ids.push_back(selected[cursor]->id);
                }
                if (const auto* function = options.db.find_by_id(job.function_ids.front())) {
                    job.function = function->name;
                    job.module = function->module;
                    job.addr = function->addr;
                    job.size = function->size;
                }
                job.status = JobStatus::Queued;
                job.started_at = now_millis();
                if (auto sha = git_rev_parse(options.checkout, "HEAD")) {
                    job.start_sha = sha.value();
                }
                state.jobs.push_back(job);
                persist(state);
                auto started = start_job(client, options, store, state, state.jobs.back());
                if (!started) {
                    state.jobs.back().status = JobStatus::Failed;
                    state.jobs.back().error = started.message();
                    state.jobs.back().ended_at = now_millis();
                    if (!options.json) {
                        std::cerr << state.jobs.back().id << " failed " << started.message() << "\n";
                    }
                } else if (!options.json) {
                    std::cerr << state.jobs.back().id << " running " << state.jobs.back().function << " pid=" << state.jobs.back().pid << "\n";
                }
                persist(state);
            }
        }

        const bool any_running = running_count(state) > 0;
        if (stopping && !any_running) {
            break;
        }
        if (!stopping && !any_running) {
            const auto locked = load_locked(client, options.db);
            auto selected = select_queue_functions(options.db.functions, locked, make_select(options, &state));
            const bool maxed = options.max_jobs > 0 && started_count(state) >= options.max_jobs;
            if (selected.empty() || maxed) {
                break;
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
    }

    state.status = !state.pause_reason.empty() ? "paused" : stopping ? "stopped" : "finished";
    state.supervisor_pid = 0;
    state.queue_head.clear();
    persist(state);
    return state;
}

Result<void> wait_for_detached_run(const std::filesystem::path& checkout, std::string_view tag, std::uint64_t started_ms, std::uint64_t timeout_ms) {
    const auto deadline = now_millis() + timeout_ms;
    while (now_millis() <= deadline) {
        if (auto loaded = load_run_state(checkout, tag)) {
            const bool fresh = loaded.value().updated_at >= started_ms || loaded.value().started_at >= started_ms;
            if (fresh && loaded.value().status == "running" && loaded.value().supervisor_pid != 0 &&
                process_is_running(loaded.value().supervisor_pid) && !loaded.value().jobs.empty()) {
                return Result<void>::success();
            }
            if (fresh && loaded.value().supervisor_pid == 0 && (loaded.value().status == "finished" || loaded.value().status == "stopped")) {
                return Result<void>::success();
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    return Result<void>::failure("detached run " + std::string(tag) + " did not start; see " + path_to_utf8(chaos_home() / "last-run-supervisor.log"));
}

}  // namespace chaos
