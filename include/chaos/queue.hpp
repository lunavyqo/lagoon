#pragma once

#include "chaos/http.hpp"
#include "chaos/launch.hpp"
#include "chaos/load.hpp"
#include "chaos/prioritize.hpp"
#include "chaos/result.hpp"
#include "chaos/schema.hpp"
#include "chaos/templates.hpp"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace chaos {

enum class JobStatus { Queued, Running, Matched, Failed, Timeout, NeedsMerge };

[[nodiscard]] const char* job_status_str(JobStatus status);
[[nodiscard]] std::optional<JobStatus> parse_job_status(std::string_view text);
[[nodiscard]] bool job_status_terminal(JobStatus status);
[[nodiscard]] bool job_status_holds_function(JobStatus status);

struct QueueJob {
    std::string id;
    std::vector<std::string> function_ids;
    std::string function;
    std::string module;
    std::uint64_t addr = 0;
    std::uint64_t size = 0;
    std::string agent;
    std::string model;
    std::string worktree;
    std::string branch;
    std::uint64_t pid = 0;
    JobStatus status = JobStatus::Queued;
    std::uint64_t started_at = 0;
    std::uint64_t ended_at = 0;
    std::string log_path;
    std::string prompt_path;
    std::string commit;
    std::string start_sha;
    std::string baseline;
    std::string error;
    int exit_code = 0;
    bool released = false;
};

struct RunCounts {
    int queued = 0;
    int running = 0;
    int matched = 0;
    int failed = 0;
    int timeout = 0;
    int needs_merge = 0;
};

struct RunState {
    int version = 1;
    std::string tag;
    std::string status = "running";
    std::string checkout;
    std::string agent;
    std::string mode = "run";
    std::string priority = "smallest";
    int parallel = 1;
    int batch = 1;
    int max_jobs = 0;
    std::uint64_t timeout_ms = 0;
    std::uint64_t until_ms = 0;
    bool headless = true;
    bool integrate = false;
    std::string integrate_branch;
    bool push = false;
    std::vector<std::string> modules;
    std::vector<std::string> exclude_modules;
    std::vector<std::string> exclude_ids;
    std::uint64_t started_at = 0;
    std::uint64_t updated_at = 0;
    std::uint64_t supervisor_pid = 0;
    int fail_fast = 3;
    std::string pause_reason;
    std::vector<std::string> queue_head;
    std::vector<QueueJob> jobs;
};

struct QueueSelectOptions {
    PriorityMode priority = PriorityMode::Smallest;
    std::vector<std::string> modules;
    std::vector<std::string> exclude_modules;
    std::unordered_set<std::string> exclude_ids;
    std::unordered_set<std::string> skip_ids;
};

struct CollectResult {
    JobStatus status = JobStatus::Failed;
    std::string branch;
    std::string commit;
    std::string error;
    bool dirty = false;
};

struct CleanReport {
    std::vector<std::string> removed;
    std::vector<std::string> kept;
};

struct ReleaseReport {
    std::vector<std::string> released;
    std::vector<std::string> kept;
};

struct VerifyReport {
    std::vector<std::string> matched;
    std::vector<std::string> failed;
    std::vector<std::string> skipped;
};

inline constexpr std::uint64_t queue_quick_fail_ms = 60000;

[[nodiscard]] std::vector<std::string> split_csv(std::string_view text);
[[nodiscard]] std::optional<std::uint64_t> parse_duration_ms(std::string_view text);
[[nodiscard]] std::optional<std::uint64_t> parse_until_ms(std::string_view text, std::uint64_t now_ms);
[[nodiscard]] std::string iso_utc_from_ms(std::uint64_t ms);
[[nodiscard]] std::string model_from_extra_args(const std::vector<std::string>& extra_args);

[[nodiscard]] bool module_in_list(std::string_view module, const std::vector<std::string>& list);
[[nodiscard]] std::vector<const ChaosFunction*> select_queue_functions(const std::vector<ChaosFunction>& functions,
                                                                      const std::unordered_map<std::string, std::string>& locked,
                                                                      const QueueSelectOptions& options);

[[nodiscard]] std::filesystem::path worktrees_root(const std::filesystem::path& checkout);
[[nodiscard]] std::filesystem::path runs_root(const std::filesystem::path& checkout);
[[nodiscard]] std::filesystem::path run_dir(const std::filesystem::path& checkout, std::string_view tag);
[[nodiscard]] std::filesystem::path run_state_path(const std::filesystem::path& checkout, std::string_view tag);
[[nodiscard]] std::filesystem::path run_stop_path(const std::filesystem::path& checkout, std::string_view tag);
[[nodiscard]] std::filesystem::path last_run_pointer_path();
[[nodiscard]] std::string sanitize_branch_token(std::string_view text);
[[nodiscard]] std::string job_branch_name(std::string_view tag, const QueueJob& job);

[[nodiscard]] Result<void> write_text_file_retry(const std::filesystem::path& path, std::string_view text);
[[nodiscard]] Result<std::string> read_text_file_retry(const std::filesystem::path& path);
[[nodiscard]] Result<void> save_run_state(const RunState& state);
[[nodiscard]] Result<RunState> load_run_state(const std::filesystem::path& checkout, std::string_view tag);
[[nodiscard]] Result<void> write_last_run_pointer(const std::filesystem::path& checkout, std::string_view tag);
[[nodiscard]] std::optional<std::pair<std::filesystem::path, std::string>> read_last_run_pointer();
[[nodiscard]] Result<std::pair<std::filesystem::path, std::string>> resolve_run_target(const std::filesystem::path* checkout, std::string_view tag);

[[nodiscard]] RunCounts count_jobs(const RunState& state);
[[nodiscard]] std::string run_state_to_json(const RunState& state);
[[nodiscard]] Result<RunState> run_state_from_json(std::string_view text);
[[nodiscard]] std::string status_to_json(const RunState& state, std::uint64_t now_ms);
[[nodiscard]] std::string jobs_to_json(const RunState& state);
[[nodiscard]] std::string format_status_text(const RunState& state, std::uint64_t now_ms);
[[nodiscard]] std::string format_jobs_text(const RunState& state);

[[nodiscard]] std::string module_short_name(std::string_view module);
[[nodiscard]] std::optional<std::pair<std::string, std::uint64_t>> parse_branch_module_addr(std::string_view branch);
[[nodiscard]] std::vector<std::string> configured_branch_prefixes();
[[nodiscard]] std::unordered_set<std::string> collect_skip_function_ids(const std::filesystem::path& checkout, const RunState* current,
                                                                      const std::vector<ChaosFunction>& functions = {}, bool retry_failed = false);
[[nodiscard]] Result<std::string> git_rev_parse(const std::filesystem::path& repo, std::string_view rev);
[[nodiscard]] std::vector<std::string> worktree_ignore_paths(const std::filesystem::path& checkout, const ProjectConfig& project);
[[nodiscard]] bool git_worktree_dirty(const std::filesystem::path& worktree, const std::vector<std::string>& ignore_paths = {});
[[nodiscard]] Result<std::vector<std::string>> git_new_commits(const std::filesystem::path& worktree, std::string_view start_sha);
[[nodiscard]] Result<CollectResult> collect_job_result(const std::filesystem::path& checkout, QueueJob& job, const ProjectConfig& project,
                                                       std::string_view run_tag, std::string_view integrate_branch, bool push);
[[nodiscard]] Result<void> request_stop(const std::filesystem::path& checkout, std::string_view tag, bool now);
[[nodiscard]] std::optional<std::string> read_stop_request(const std::filesystem::path& checkout, std::string_view tag);
void clear_stop_request(const std::filesystem::path& checkout, std::string_view tag);
[[nodiscard]] Result<CleanReport> clean_finished_worktrees(const std::filesystem::path& checkout, bool dry_run);
[[nodiscard]] Result<ReleaseReport> release_held_jobs(const std::filesystem::path& checkout, std::string_view tag, std::string_view status,
                                                     const std::vector<std::string>& ids);
[[nodiscard]] Result<VerifyReport> reverify_needs_merge_jobs(const std::filesystem::path& checkout, std::string_view tag,
                                                            const ProjectConfig& project,
                                                            const std::vector<ChaosFunction>& functions = {});
[[nodiscard]] std::string log_tail(const std::filesystem::path& path, std::size_t lines);
[[nodiscard]] std::optional<QueueJob*> find_job(RunState& state, std::string_view id);
[[nodiscard]] std::optional<const QueueJob*> find_job(const RunState& state, std::string_view id);

struct QueueRunOptions {
    std::filesystem::path checkout;
    std::string tag;
    AgentKind agent = AgentKind::Grok;
    GrokLaunchMode mode = GrokLaunchMode::Run;
    TerminalHost terminal = TerminalHost::Auto;
    PriorityMode priority = PriorityMode::Smallest;
    int parallel = 1;
    int batch = 1;
    int max_jobs = 0;
    std::uint64_t timeout_ms = 0;
    std::uint64_t until_ms = 0;
    bool dry_run = false;
    bool resume = false;
    bool detach = false;
    bool headless = true;
    bool json = false;
    bool push = false;
    bool no_drafts = false;
    bool no_decompiler = false;
    bool retry_failed = false;
    int fail_fast = 3;
    std::string integrate_branch;
    std::string template_id;
    std::string decompiler_dir;
    std::string append;
    std::vector<std::string> modules;
    std::vector<std::string> exclude_modules;
    std::vector<std::string> exclude_ids;
    const std::string* bin_override = nullptr;
    std::vector<std::string> extra_args;
    std::optional<bool> disable_mcp;
    ChaosDb db;
    DataSource source;
    LoadRequest load_request;
};

struct QueueDryRun {
    std::vector<std::vector<std::string>> batches;
};

[[nodiscard]] Result<QueueDryRun> preview_queue(const QueueRunOptions& options, const std::unordered_map<std::string, std::string>& locked);
[[nodiscard]] Result<RunState> execute_queue_run(const HttpClient& client, QueueRunOptions options);
[[nodiscard]] Result<void> detach_queue_run(const std::vector<std::string>& args);
[[nodiscard]] Result<void> wait_for_detached_run(const std::filesystem::path& checkout, std::string_view tag, std::uint64_t started_ms,
                                                 std::uint64_t timeout_ms);
[[nodiscard]] std::filesystem::path current_executable_path();

}  // namespace chaos
