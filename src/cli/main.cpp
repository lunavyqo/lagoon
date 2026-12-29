#include "chaos/attempts.hpp"
#include "chaos/claims.hpp"
#include "chaos/clipboard.hpp"
#include "chaos/generate.hpp"
#include "chaos/http.hpp"
#include "chaos/launch.hpp"
#include "chaos/load.hpp"
#include "chaos/modules.hpp"
#include "chaos/prioritize.hpp"
#include "chaos/queue.hpp"
#include "chaos/prompt.hpp"
#include "chaos/templates.hpp"
#include "chaos/tui.hpp"
#include "chaos/util.hpp"

#include <CLI/CLI.hpp>
#include <fmt/core.h>
#include <nlohmann/json.hpp>

#include <filesystem>
#include <iostream>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <shellapi.h>
#include <windows.h>
#endif

namespace {

#ifdef _WIN32
std::vector<std::string> utf8_command_line() {
    int count = 0;
    wchar_t** wide = CommandLineToArgvW(GetCommandLineW(), &count);
    std::vector<std::string> args;
    if (wide == nullptr) {
        return args;
    }
    for (int index = 0; index < count; ++index) {
        const auto needed = WideCharToMultiByte(CP_UTF8, 0, wide[index], -1, nullptr, 0, nullptr, nullptr);
        if (needed <= 1) {
            args.emplace_back();
            continue;
        }
        std::string text(static_cast<std::size_t>(needed), '\0');
        WideCharToMultiByte(CP_UTF8, 0, wide[index], -1, text.data(), needed, nullptr, nullptr);
        text.resize(static_cast<std::size_t>(needed - 1));
        args.push_back(std::move(text));
    }
    LocalFree(wide);
    return args;
}
#endif

const std::string* ptr_if(const std::string& text) { return text.empty() ? nullptr : &text; }

void enable_parent_options(CLI::App* command) {
    for (auto* sub : command->get_subcommands({})) {
        sub->fallthrough();
        enable_parent_options(sub);
    }
}

std::optional<std::filesystem::path> existing_decompiler_dir() {
    if (const auto value = chaos::product_env("DECOMPILER_DIR")) {
        const auto path = chaos::path_from_utf8(chaos::trim_copy(*value));
        std::error_code error;
        if (std::filesystem::is_directory(path, error)) {
            return path;
        }
    }
    for (const char* fallback : {"hexrays_out", "ghidra_out", "build/ida/decompiled"}) {
        const auto local = chaos::path_from_utf8(fallback);
        std::error_code error;
        if (std::filesystem::is_directory(local, error)) {
            return local;
        }
    }
    return std::nullopt;
}

const char* function_flag(const chaos::ChaosFunction& function, const std::unordered_map<std::string, std::string>& locked) {
    if (function.matched) {
        return "M";
    }
    if (locked.find(function.id) != locked.end()) {
        return "L";
    }
    if (function.div) {
        return "N";
    }
    return "U";
}

void print_fn_line(const chaos::ChaosFunction& function, const std::unordered_map<std::string, std::string>& locked) {
    fmt::print("[{}] {:<40}  {:>10}  0x{:08x}  {:>6}B  {}\n", function_flag(function, locked), function.name, function.module, function.addr,
               function.size, function.id);
}

nlohmann::json function_json(const chaos::ChaosFunction& function, const std::unordered_map<std::string, std::string>& locked) {
    nlohmann::json row = {{"id", function.id},
                          {"module", function.module},
                          {"name", function.name},
                          {"addr", function.addr},
                          {"addrHex", chaos::format_hex_pad(function.addr, 8)},
                          {"size", function.size},
                          {"matched", function.matched},
                          {"flag", function_flag(function, locked)}};
    if (function.src_path) {
        row["srcPath"] = *function.src_path;
    }
    if (function.author) {
        row["author"] = *function.author;
    }
    if (function.div) {
        row["div"] = *function.div;
    }
    if (function.sibling) {
        row["sibling"] = *function.sibling;
    }
    if (function.sim) {
        row["sim"] = *function.sim;
    }
    if (const auto found = locked.find(function.id); found != locked.end()) {
        row["lockedBy"] = found->second;
    }
    return row;
}

bool module_matches(std::string_view module, std::string_view filter) {
    if (filter.empty()) {
        return true;
    }
    return chaos::ascii_lower(std::string(module)) == chaos::ascii_lower(std::string(filter)) ||
           chaos::contains_ignore_ascii_case(module, chaos::ascii_lower(std::string(filter)));
}

bool query_matches(const chaos::ChaosFunction& function, std::string_view query) {
    if (query.empty()) {
        return true;
    }
    const std::string needle = chaos::ascii_lower(std::string(query));
    return chaos::contains_ignore_ascii_case(function.name, needle) || chaos::contains_ignore_ascii_case(function.module, needle) ||
           chaos::contains_ignore_ascii_case(function.id, needle);
}

std::vector<std::pair<std::string, chaos::ModuleAgg>> module_rows(const chaos::ChaosDb& db) {
    std::unordered_map<std::string, chaos::ModuleAgg> aggs;
    std::vector<std::string> names;
    for (const auto& function : db.functions) {
        auto& agg = aggs[function.module];
        if (agg.total == 0) {
            names.push_back(function.module);
        }
        ++agg.total;
        agg.bytes += function.size;
        if (function.matched) {
            ++agg.matched;
        }
    }
    std::vector<std::pair<std::string, chaos::ModuleAgg>> rows;
    rows.reserve(names.size());
    for (const auto& name : names) {
        rows.emplace_back(name, aggs[name]);
    }
    chaos::sort_modules(names, rows, chaos::ModuleSort::Name);
    std::vector<std::pair<std::string, chaos::ModuleAgg>> sorted;
    sorted.reserve(names.size());
    for (const auto& name : names) {
        sorted.emplace_back(name, aggs[name]);
    }
    return sorted;
}

chaos::Result<chaos::FunctionPrompt> load_prompt_item(const chaos::HttpClient& client, const chaos::ChaosDb& db, const chaos::DataSource& source,
                                                     const std::string& id) {
    if (id.empty()) {
        return chaos::Result<chaos::FunctionPrompt>::failure("pass --id");
    }
    const auto* function = db.find_by_id(id);
    if (function == nullptr) {
        return chaos::Result<chaos::FunctionPrompt>::failure("function id not found: " + id);
    }
    chaos::DetailCache cache(chaos::details_base_from_source(source));
    chaos::FunctionPrompt item;
    item.function = *function;
    auto detail = cache.load_function(client, function->module, function->name);
    if (detail && detail.value()) {
        item.detail = std::move(*detail.value());
    }
    return item;
}

chaos::PromptOptions make_prompt_options(const std::optional<std::filesystem::path>& local_repo, bool no_drafts, bool no_decompiler,
                                         const std::string& decompiler_dir, const std::string& append, const std::filesystem::path* context_cwd) {
    chaos::PromptOptions opts;
    opts.claims_session = chaos::ClaimsSession::from_env();
    opts.include_near_miss_draft = !no_drafts;
    opts.include_decompiler_draft = !no_decompiler;
    if (!decompiler_dir.empty()) {
        opts.decompiler_dir = chaos::path_from_utf8(decompiler_dir);
    } else {
        opts.decompiler_dir = existing_decompiler_dir();
    }
    opts.local_repo = local_repo;
    if (context_cwd != nullptr) {
        opts.context_cwd = *context_cwd;
    }
    if (!chaos::trim_copy(append).empty()) {
        opts.quick_addition = chaos::trim_copy(append);
    }
    return opts;
}

const std::vector<std::string>* extra_args_for(const chaos::UserConfig& config, chaos::AgentKind kind) {
    if (kind == chaos::AgentKind::Codex) {
        return &config.codex_extra_args;
    }
    if (kind == chaos::AgentKind::Claude) {
        return &config.claude_extra_args;
    }
    if (kind == chaos::AgentKind::Cursor) {
        return &config.cursor_extra_args;
    }
    if (kind == chaos::AgentKind::OpenCode) {
        return &config.opencode_extra_args;
    }
    if (kind == chaos::AgentKind::Antigravity) {
        return &config.antigravity_extra_args;
    }
    return &config.grok_extra_args;
}

std::optional<std::string> bin_override_for(const chaos::UserConfig& config, chaos::AgentKind kind) {
    if (kind == chaos::AgentKind::Codex) {
        return config.codex_bin;
    }
    if (kind == chaos::AgentKind::Claude) {
        return config.claude_bin;
    }
    if (kind == chaos::AgentKind::Cursor) {
        return config.cursor_bin;
    }
    if (kind == chaos::AgentKind::OpenCode) {
        return config.opencode_bin;
    }
    if (kind == chaos::AgentKind::Antigravity) {
        return config.antigravity_bin;
    }
    return config.grok_bin;
}

struct AtlasArgs {
    std::string input;
    std::string repo;
    std::string branch;
    std::string preferred_atlas_url;
    std::optional<std::filesystem::path> checkout;
};

std::optional<std::filesystem::path> local_checkout(const AtlasArgs& args) {
    if (const auto value = chaos::product_env("LOCAL_REPO")) {
        const auto path = chaos::path_from_utf8(chaos::trim_copy(*value));
        std::error_code error;
        if (std::filesystem::is_directory(path, error)) {
            return path;
        }
    }
    if (args.checkout) {
        return *args.checkout;
    }
    if (!args.input.empty()) {
        const auto source = chaos::DataSource::from_input(args.input);
        if (source.kind == chaos::DataSourceKind::Path) {
            return chaos::checkout_for_atlas(chaos::path_from_utf8(source.text));
        }
    }
    if (const auto found = chaos::find_project_checkout()) {
        return *found;
    }
    return std::filesystem::current_path();
}

AtlasArgs resolve_atlas(const std::string& input, const std::string& repo, const std::string& branch) {
    if (!input.empty() || !repo.empty()) {
        return AtlasArgs{input, repo, branch, "", std::nullopt};
    }
    const auto found = chaos::find_project_repo_atlas();
    if (!found) {
        return {};
    }
    AtlasArgs args;
    args.branch = branch;
    args.checkout = found->checkout;
    if (branch.empty() && found->data_url && !found->data_url->empty()) {
        if (found->repo_url && !found->repo_url->empty()) {
            args.preferred_atlas_url = *found->data_url;
            args.repo = *found->repo_url;
        } else {
            args.input = *found->data_url;
        }
    } else if (found->repo_url && !found->repo_url->empty()) {
        args.repo = *found->repo_url;
    } else if (found->data_url && !found->data_url->empty()) {
        args.input = *found->data_url;
    }
    return args;
}

bool atlas_missing(const AtlasArgs& args) {
    return args.input.empty() && args.repo.empty() && args.preferred_atlas_url.empty();
}

chaos::Result<std::pair<chaos::ChaosDb, chaos::DataSource>> load_db(const chaos::HttpClient& client, const AtlasArgs& args) {
    chaos::LoadRequest request;
    request.input = ptr_if(args.input);
    request.repo = ptr_if(args.repo);
    request.branch = ptr_if(args.branch);
    request.preferred_atlas_url = ptr_if(args.preferred_atlas_url);
    return chaos::load_lagoon_db(client, request);
}

chaos::Result<std::string> resolve_claims_api(const chaos::HttpClient& client, const AtlasArgs& args, const std::string& api_flag) {
    if (!api_flag.empty()) {
        return api_flag;
    }
    auto loaded = load_db(client, args);
    if (!loaded) {
        return chaos::Result<std::string>::failure(loaded.message());
    }
    if (loaded.value().first.project && loaded.value().first.project->claims_api && !loaded.value().first.project->claims_api->empty()) {
        return *loaded.value().first.project->claims_api;
    }
    return chaos::Result<std::string>::failure("no claimsApi in project config; pass --api https://host/api/claims or publish project.claimsApi in lagoon-db.json");
}

chaos::Result<chaos::ClaimsSession> require_session() {
    if (auto session = chaos::ClaimsSession::from_env()) {
        return *session;
    }
    return chaos::Result<chaos::ClaimsSession>::failure(
        "set LAGOON_CLAIMS_API_KEY (or LAGOON_CLAIMS_SESSION / LAGOON_CLAIMS_KEY) and optionally LAGOON_CLAIMS_HANDLE");
}

int fail(const std::string& message) {
    fmt::print(stderr, "{}\n", message);
    return 1;
}

}  // namespace

int main(int argc, char** argv) {
    CLI::App app{"Lagoon — decomp progress atlas in the terminal"};
    app.set_version_flag("--version", std::string(LAGOON_VERSION));
    std::string input;
    std::string repo;
    std::string branch;
    app.add_option("-i,--input", input, "Local path or raw URL to lagoon-db.json");
    app.add_option("--repo", repo, "GitHub repo URL to discover lagoon-db.json");
    app.add_option("--branch", branch, "Branch override for --repo discovery");

    auto* tui = app.add_subcommand("tui", "Open the interactive TUI (default)");
    auto* stats = app.add_subcommand("stats", "Print match stats");
    bool stats_json = false;
    stats->add_flag("--json", stats_json, "Print JSON");
    auto* modules = app.add_subcommand("modules", "List modules");
    std::string modules_sort;
    bool modules_json = false;
    modules->add_option("--sort", modules_sort, "name | open | open-asc | count | bytes")->default_val("name");
    modules->add_flag("--json", modules_json, "Print JSON");
    auto* list = app.add_subcommand("list", "List functions");
    std::string priority;
    std::string list_module;
    std::string list_query;
    std::string list_status = "unmatched";
    int limit = 25;
    bool list_json = false;
    list->add_option("--priority", priority, "nearly | scaffolded | biggest | smallest");
    list->add_option("--module", list_module, "Filter by module name");
    list->add_option("--query", list_query, "Filter by name, module, or id");
    list->add_option("--status", list_status, "unmatched | matched | locked | all")->default_val("unmatched");
    list->add_option("--limit", limit, "Maximum rows (0 = all)")->default_val(25);
    list->add_flag("--json", list_json, "Print JSON");
    auto* show = app.add_subcommand("show", "Show one function");
    std::string show_id;
    bool show_json = false;
    show->add_option("--id", show_id, "Function id")->required();
    show->add_flag("--json", show_json, "Print JSON");
    auto* agents = app.add_subcommand("agents", "List launchable coding agents");
    bool agents_json = false;
    agents->add_flag("--json", agents_json, "Print JSON");

    auto* generate = app.add_subcommand("generate", "Build lagoon-db.json from functions.txt and data.txt");
    std::string generate_asm;
    std::string generate_out;
    std::string generate_name;
    std::string generate_github;
    std::string generate_compiler;
    std::string generate_setup;
    std::string generate_read_first;
    std::string generate_rules;
    std::string generate_verify;
    generate->add_option("--asm", generate_asm, "Directory of disassembly lists")->required();
    generate->add_option("-o,--out", generate_out, "Output path");
    generate->add_option("--name", generate_name, "Project name");
    generate->add_option("--github", generate_github, "Project URL");
    generate->add_option("--compiler", generate_compiler, "project.compiler");
    generate->add_option("--setup", generate_setup, "project.setup");
    generate->add_option("--read-first", generate_read_first, "project.readFirst");
    generate->add_option("--rules", generate_rules, "project.rules");
    generate->add_option("--verify", generate_verify, "project.verifyCommand");

    auto* prompt = app.add_subcommand("prompt", "Build a matching prompt for one function id");
    std::vector<std::string> prompt_ids;
    std::string template_id;
    std::string out_path;
    bool copy = false;
    bool no_drafts = false;
    bool no_decompiler = false;
    std::string decompiler_dir;
    std::string append;
    prompt->add_option("--id", prompt_ids, "Function id")->required()->expected(1);
    prompt->add_option("--template", template_id, "Template id");
    prompt->add_option("--out", out_path, "Write prompt to a file");
    prompt->add_flag("--copy", copy, "Also copy to the clipboard");
    prompt->add_flag("--no-drafts", no_drafts, "Do not attach near-miss drafts");
    prompt->add_flag("--no-decompiler", no_decompiler, "Do not attach decompiler drafts");
    prompt->add_option("--decompiler-dir", decompiler_dir, "Directory of decompiler C dumps");
    prompt->add_option("-A,--append,--quick-addition", append, "Append free text to the prompt");

    auto* launch = app.add_subcommand("launch", "Slice, prompt, and launch a coding agent");
    std::vector<std::string> launch_ids;
    std::string launch_agent_name;
    std::string launch_mode;
    std::string launch_terminal;
    std::string launch_template;
    std::string launch_tag;
    std::string launch_decompiler_dir;
    std::string launch_append;
    bool launch_json = false;
    bool launch_dry_run = false;
    bool launch_no_drafts = false;
    bool launch_no_decompiler = false;
    launch->add_option("--id", launch_ids, "Function id (repeatable; each id is its own chat)")->required();
    launch->add_option("--agent", launch_agent_name, "grok | codex | claude | cursor | opencode | antigravity");
    launch->add_option("--mode", launch_mode, "interactive | run");
    launch->add_option("--terminal", launch_terminal, "auto | windows | linux | terminal | iterm");
    launch->add_option("--template", launch_template, "Template id");
    launch->add_option("--tag", launch_tag, "Handoff/worktree tag");
    launch->add_flag("--dry-run", launch_dry_run, "Prepare worktree, slice, and write the prompt without spawning");
    launch->add_flag("--json", launch_json, "Print JSON");
    launch->add_flag("--no-drafts", launch_no_drafts, "Do not attach near-miss drafts");
    launch->add_flag("--no-decompiler", launch_no_decompiler, "Do not attach decompiler drafts");
    launch->add_option("--decompiler-dir", launch_decompiler_dir, "Directory of decompiler C dumps");
    launch->add_option("-A,--append,--quick-addition", launch_append, "Append free text to the prompt");
    bool launch_headless = false;
    std::string launch_log;
    launch->add_flag("--headless", launch_headless, "Spawn the agent in the background and write stdout/stderr to a log file");
    launch->add_option("--log", launch_log, "Log path for --headless");

    auto* run = app.add_subcommand("run", "Keep N matching agents busy from the priority queue");
    auto* queue = app.add_subcommand("queue", "Alias for run");
    int run_parallel = 1;
    int run_batch = 1;
    int run_max_jobs = 0;
    std::string run_priority = "smallest";
    std::string run_modules;
    std::string run_exclude_modules;
    std::vector<std::string> run_exclude_ids;
    std::string run_agent_name;
    std::string run_mode;
    std::string run_terminal;
    std::string run_template;
    std::string run_tag;
    std::string run_timeout;
    std::string run_until;
    std::string run_run_for;
    std::string run_integrate;
    std::string run_decompiler_dir;
    std::string run_append;
    bool run_json = false;
    bool run_dry_run = false;
    bool run_resume = false;
    bool run_detach = false;
    bool run_tabs = false;
    bool run_push = false;
    bool run_no_drafts = false;
    bool run_no_decompiler = false;
    bool run_retry_failed = false;
    int run_fail_fast = 3;
    auto add_run_options = [&](CLI::App* command) {
        command->add_option("--parallel", run_parallel, "Concurrent agents")->default_val(1);
        command->add_option("--batch", run_batch, "Function ids per agent prompt")->default_val(1);
        command->add_option("--max-jobs", run_max_jobs, "Stop after starting this many jobs (0 = no cap)");
        command->add_option("--priority", run_priority, "smallest | biggest | nearly | scaffolded")->default_val("smallest");
        command->add_option("--modules", run_modules, "Comma-separated module names to include");
        command->add_option("--exclude-modules", run_exclude_modules, "Comma-separated module names to skip");
        command->add_option("--exclude-id", run_exclude_ids, "Function id to skip (repeatable)");
        command->add_option("--agent", run_agent_name, "grok | codex | claude | cursor | opencode | antigravity");
        command->add_option("--mode", run_mode, "interactive | run");
        command->add_option("--terminal", run_terminal, "auto | windows | linux | terminal | iterm");
        command->add_option("--template", run_template, "Template id");
        command->add_option("--tag", run_tag, "Run tag (state lives under .lagoon-worktrees/runs/<tag>)");
        command->add_option("--timeout", run_timeout, "Per-job timeout, e.g. 45m or 2h");
        command->add_option("--until", run_until, "Stop starting work after a duration or timestamp");
        command->add_option("--run-for", run_run_for, "Alias for --until with a duration");
        command->add_option("--integrate-branch", run_integrate, "Cherry-pick matched commits onto this branch");
        command->add_flag("--push", run_push, "Push saved branches (never force-push; off by default)");
        command->add_flag("--dry-run", run_dry_run, "Show the jobs that would start");
        command->add_flag("--json", run_json, "Print JSON");
        command->add_flag("--resume", run_resume, "Resume the last run, or --tag");
        command->add_flag("--retry-failed", run_retry_failed, "Ignore needs_merge and failed holds from earlier jobs");
        command->add_option("--fail-fast", run_fail_fast, "Pause after this many quick identical failures (0 disables)")->default_val(3);
        command->add_flag("--detach", run_detach, "Start the supervisor in the background");
        command->add_flag("--tabs", run_tabs, "Open a terminal tab per agent instead of headless logs");
        command->add_flag("--no-drafts", run_no_drafts, "Do not attach near-miss drafts");
        command->add_flag("--no-decompiler", run_no_decompiler, "Do not attach decompiler drafts");
        command->add_option("--decompiler-dir", run_decompiler_dir, "Directory of decompiler C dumps");
        command->add_option("-A,--append,--quick-addition", run_append, "Append free text to the prompt");
    };
    add_run_options(run);
    add_run_options(queue);

    auto* status_cmd = app.add_subcommand("status", "Show the current or last queue run");
    std::string status_tag;
    bool status_json = false;
    status_cmd->add_option("--tag", status_tag, "Run tag");
    status_cmd->add_flag("--json", status_json, "Print JSON");

    auto* jobs_cmd = app.add_subcommand("jobs", "List jobs for the current or last queue run");
    std::string jobs_tag;
    bool jobs_json = false;
    jobs_cmd->add_option("--tag", jobs_tag, "Run tag");
    jobs_cmd->add_flag("--json", jobs_json, "Print JSON");

    auto* logs_cmd = app.add_subcommand("logs", "Print a job log");
    std::string logs_job;
    std::string logs_tag;
    bool logs_json = false;
    logs_cmd->add_option("job", logs_job, "Job id")->required();
    logs_cmd->add_option("--tag", logs_tag, "Run tag");
    logs_cmd->add_flag("--json", logs_json, "Print JSON");

    auto* stop_cmd = app.add_subcommand("stop", "Ask the queue supervisor to pause");
    std::string stop_tag;
    bool stop_now = false;
    bool stop_json = false;
    stop_cmd->add_option("--tag", stop_tag, "Run tag");
    stop_cmd->add_flag("--now", stop_now, "Kill running agents instead of waiting for them to finish");
    stop_cmd->add_flag("--json", stop_json, "Print JSON");

    auto* verify_cmd = app.add_subcommand("verify", "Re-run verify for needs_merge jobs that have a commit");
    std::string verify_tag;
    bool verify_json = false;
    verify_cmd->add_option("--tag", verify_tag, "Run tag");
    verify_cmd->add_flag("--json", verify_json, "Print JSON");

    auto* release_cmd = app.add_subcommand("release", "Release held queue functions without deleting branches or worktrees");
    std::string release_tag;
    std::string release_status;
    std::vector<std::string> release_ids;
    bool release_json = false;
    release_cmd->add_option("--tag", release_tag, "Run tag");
    release_cmd->add_option("--status", release_status, "Job status to release (default needs_merge)");
    release_cmd->add_option("--id", release_ids, "Job id or function id to release (repeatable)");
    release_cmd->add_flag("--json", release_json, "Print JSON");

    auto* clean_cmd = app.add_subcommand("clean", "Remove finished agent worktrees that have no unsaved commits");
    bool clean_json = false;
    bool clean_dry_run = false;
    clean_cmd->add_flag("--json", clean_json, "Print JSON");
    clean_cmd->add_flag("--dry-run", clean_dry_run, "Show worktrees that would be removed");

    auto* templates = app.add_subcommand("templates", "List and manage prompt templates");
    auto* templates_list = templates->add_subcommand("list", "List templates");
    auto* templates_dir = templates->add_subcommand("dir", "Show template paths");
    auto* templates_default = templates->add_subcommand("default", "Show or set the default template");
    std::string default_template;
    templates_default->add_option("id", default_template, "Template id");
    auto* templates_new = templates->add_subcommand("new", "Create a template from the Lagoon stock prompt");
    std::string new_id;
    std::string new_name;
    bool no_edit = false;
    templates_new->add_option("id", new_id, "Template id")->required();
    templates_new->add_option("--name", new_name, "Display name");
    templates_new->add_flag("--no-edit", no_edit, "Do not open an editor");
    auto* templates_edit = templates->add_subcommand("edit", "Open a user template in $EDITOR");
    std::string edit_id;
    templates_edit->add_option("id", edit_id, "Template id");
    templates->require_subcommand(1);

    auto* claims = app.add_subcommand("claims", "Talk to the project claims coordinator");
    auto* claims_list = claims->add_subcommand("list", "List active locks");
    std::string list_api;
    bool claims_json = false;
    claims_list->add_option("--api", list_api, "Override claimsApi");
    claims_list->add_flag("--json", claims_json, "Print JSON");
    auto* claims_instructions = claims->add_subcommand("instructions", "Print coordinator instructions");
    std::string instructions_api;
    claims_instructions->add_option("--api", instructions_api, "Override claimsApi");
    auto* claims_lock = claims->add_subcommand("try-lock", "Acquire a lock");
    std::string lock_module;
    std::string lock_start;
    std::string lock_end;
    std::string lock_note;
    std::string lock_api;
    claims_lock->add_option("--module", lock_module, "Module")->required();
    claims_lock->add_option("--start", lock_start, "Start address")->required();
    claims_lock->add_option("--end", lock_end, "End address")->required();
    claims_lock->add_option("--note", lock_note, "Note");
    claims_lock->add_option("--api", lock_api, "Override claimsApi");
    auto* claims_renew = claims->add_subcommand("renew", "Renew a claim");
    std::string renew_id;
    std::string renew_api;
    claims_renew->add_option("--id", renew_id, "Claim id")->required();
    claims_renew->add_option("--api", renew_api, "Override claimsApi");
    auto* claims_release = claims->add_subcommand("release", "Release a claim");
    std::string release_id;
    std::string release_api;
    claims_release->add_option("--id", release_id, "Claim id")->required();
    claims_release->add_option("--api", release_api, "Override claimsApi");
    auto* claims_exchange = claims->add_subcommand("github-exchange", "Exchange a GitHub token for a session");
    std::string github_token;
    std::string exchange_api;
    claims_exchange->add_option("--github-token", github_token, "GitHub access token")->required();
    claims_exchange->add_option("--api", exchange_api, "claimsApi base URL")->required();
    claims->require_subcommand(1);

    enable_parent_options(&app);

    try {
#ifdef _WIN32
        (void)argc;
        (void)argv;
        auto args = utf8_command_line();
        std::vector<char*> pointers;
        pointers.reserve(args.size());
        for (auto& arg : args) {
            pointers.push_back(arg.data());
        }
        app.parse(static_cast<int>(pointers.size()), pointers.data());
#else
        app.parse(argc, argv);
#endif
    } catch (const CLI::ParseError& error) {
        const auto code = app.exit(error);
        return code == 0 ? 0 : 2;
    }

    try {
        auto http = chaos::build_client();
        if (!http) {
            return fail(http.message());
        }
        const auto client = std::move(http.value());
        const auto atlas = resolve_atlas(input, repo, branch);
        const bool opening_tui = tui->parsed() || app.get_subcommands([](const CLI::App* sub) { return sub->parsed(); }).empty();
        if (atlas_missing(atlas) && (opening_tui || stats->parsed() || modules->parsed() || list->parsed() || show->parsed() || prompt->parsed() ||
                                     launch->parsed() || ((run->parsed() || queue->parsed()) && !run_resume))) {
            return fail(chaos::missing_atlas_message);
        }
        if (generate->parsed()) {
            chaos::GenerateOptions options;
            options.asm_dir = chaos::path_from_utf8(generate_asm);
            options.name = generate_name;
            options.github = generate_github;
            if (!generate_compiler.empty()) {
                options.compiler = generate_compiler;
            }
            if (!generate_setup.empty()) {
                options.setup = generate_setup;
            }
            if (!generate_read_first.empty()) {
                options.read_first = generate_read_first;
            }
            if (!generate_rules.empty()) {
                options.rules = generate_rules;
            }
            if (!generate_verify.empty()) {
                options.verify_command = generate_verify;
            }
            auto generated = chaos::generate_lagoon_db(options);
            if (!generated) {
                return fail(generated.message());
            }
            const auto out = generate_out.empty() ? chaos::default_atlas_path(options.asm_dir) : chaos::path_from_utf8(generate_out);
            if (out.has_parent_path() && !out.parent_path().empty()) {
                std::error_code error;
                std::filesystem::create_directories(out.parent_path(), error);
                if (error) {
                    return fail("cannot create " + chaos::path_to_utf8(out.parent_path()));
                }
            }
            auto written = chaos::write_text_file(out, generated.value().json);
            if (!written) {
                return fail(written.message());
            }
            fmt::print("functions:      {}\n", generated.value().functions);
            fmt::print("function bytes: {}\n", generated.value().function_bytes);
            fmt::print("data:           {}\n", generated.value().data);
            fmt::print("data bytes:     {}\n", generated.value().data_bytes);
            fmt::print("modules:        {}\n", generated.value().modules);
            fmt::print("wrote {}\n", chaos::path_to_utf8(out));
            return 0;
        }
        if (opening_tui) {
            return chaos::run_tui(ptr_if(atlas.input), ptr_if(atlas.repo), ptr_if(branch), ptr_if(atlas.preferred_atlas_url),
                                  atlas.checkout ? &*atlas.checkout : nullptr);
        }
        if (stats->parsed()) {
            auto loaded = load_db(client, atlas);
            if (!loaded) {
                return fail(loaded.message());
            }
            const auto& db = loaded.value().first;
            std::uint64_t data_bytes = 0;
            for (const auto& symbol : db.data) {
                data_bytes += symbol.size;
            }
            if (stats_json) {
                nlohmann::json out = {{"source", loaded.value().second.display()},
                                      {"project", db.project_name()},
                                      {"generatedAt", db.generated_at},
                                      {"matchedFunctions", db.stats.matched_functions},
                                      {"totalFunctions", db.stats.total_functions},
                                      {"matchedBytes", db.stats.matched_bytes},
                                      {"totalBytes", db.stats.total_bytes},
                                      {"modules", db.stats.module_count},
                                      {"functions", db.functions.size()},
                                      {"data", db.data.size()},
                                      {"dataBytes", data_bytes}};
                if (db.project && db.project->claims_api) {
                    out["claimsApi"] = *db.project->claims_api;
                }
                fmt::print("{}\n", out.dump(2));
                return 0;
            }
            fmt::print("source:          {}\n", loaded.value().second.display());
            fmt::print("project:         {}\n", db.project_name());
            fmt::print("generatedAt:     {}\n", db.generated_at);
            fmt::print("functions:       {} / {} ({}%)\n", db.stats.matched_functions, db.stats.total_functions,
                       chaos::format_pct(db.stats.matched_functions, db.stats.total_functions));
            fmt::print("bytes:           {} / {} ({}%)\n", db.stats.matched_bytes, db.stats.total_bytes,
                       chaos::format_pct(db.stats.matched_bytes, db.stats.total_bytes));
            fmt::print("modules:         {}\n", db.stats.module_count);
            fmt::print("functions array: {}\n", db.functions.size());
            fmt::print("data:            {} ({} bytes)\n", db.data.size(), data_bytes);
            if (db.project && db.project->claims_api) {
                fmt::print("claimsApi:       {}\n", *db.project->claims_api);
            } else {
                fmt::print("claimsApi:       (none)\n");
            }
            return 0;
        }
        if (modules->parsed()) {
            auto loaded = load_db(client, atlas);
            if (!loaded) {
                return fail(loaded.message());
            }
            auto rows = module_rows(loaded.value().first);
            const std::string sort = chaos::ascii_lower(modules_sort);
            chaos::ModuleSort mode = chaos::ModuleSort::Name;
            if (sort == "open" || sort == "unmatched") {
                mode = chaos::ModuleSort::OpenDesc;
            } else if (sort == "open-asc") {
                mode = chaos::ModuleSort::OpenAsc;
            } else if (sort == "count") {
                mode = chaos::ModuleSort::Count;
            } else if (sort == "bytes") {
                mode = chaos::ModuleSort::Bytes;
            } else if (sort != "name") {
                return fail("unknown module sort: " + modules_sort);
            }
            std::vector<std::string> names;
            names.reserve(rows.size());
            for (const auto& row : rows) {
                names.push_back(row.first);
            }
            chaos::sort_modules(names, rows, mode);
            std::unordered_map<std::string, chaos::ModuleAgg> by_name;
            for (const auto& row : rows) {
                by_name.emplace(row.first, row.second);
            }
            if (modules_json) {
                nlohmann::json out = nlohmann::json::array();
                for (const auto& name : names) {
                    const auto& agg = by_name[name];
                    out.push_back({{"module", name},
                                   {"matched", agg.matched},
                                   {"total", agg.total},
                                   {"open", agg.open()},
                                   {"bytes", agg.bytes}});
                }
                fmt::print("{}\n", out.dump(2));
                return 0;
            }
            for (const auto& name : names) {
                const auto& agg = by_name[name];
                fmt::print("{:<16}  {:>5} / {:<5}  open {:>5}  {:>8}B\n", name, agg.matched, agg.total, agg.open(), agg.bytes);
            }
            return 0;
        }
        if (agents->parsed()) {
            if (agents_json) {
                nlohmann::json out = nlohmann::json::array();
                for (const auto kind : chaos::agent_kinds) {
                    out.push_back({{"id", chaos::agent_id(kind)}, {"label", chaos::agent_label(kind)}, {"bin", chaos::agent_short_bin(kind)}});
                }
                fmt::print("{}\n", out.dump(2));
                return 0;
            }
            for (const auto kind : chaos::agent_kinds) {
                fmt::print("{:<12}  {:<14}  {}\n", chaos::agent_id(kind), chaos::agent_label(kind), chaos::agent_short_bin(kind));
            }
            return 0;
        }
        if (list->parsed()) {
            if (limit < 0) {
                return fail("--limit must be zero or positive");
            }
            auto loaded = load_db(client, atlas);
            if (!loaded) {
                return fail(loaded.message());
            }
            const auto& db = loaded.value().first;
            const std::string* api = db.project && db.project->claims_api ? &*db.project->claims_api : nullptr;
            std::vector<chaos::Claim> claim_rows;
            auto claims_loaded = chaos::load_claims(client, api);
            if (claims_loaded) {
                claim_rows = std::move(claims_loaded.value().first);
            }
            const auto locked = chaos::merge_locked_map(db.functions, claim_rows);
            const std::string status = chaos::ascii_lower(list_status);
            if (status != "unmatched" && status != "matched" && status != "locked" && status != "all") {
                return fail("unknown --status: " + list_status);
            }
            const std::string mode = chaos::ascii_lower(priority);
            std::vector<const chaos::ChaosFunction*> rows;
            if (!mode.empty()) {
                auto parsed = chaos::parse_priority_mode(mode);
                if (!parsed) {
                    return fail("unknown priority mode: " + priority);
                }
                rows = chaos::priority_rows(db.functions, locked, *parsed);
            } else {
                for (const auto& function : db.functions) {
                    rows.push_back(&function);
                }
            }
            std::vector<const chaos::ChaosFunction*> filtered;
            for (const auto* function : rows) {
                if (!module_matches(function->module, list_module) || !query_matches(*function, list_query)) {
                    continue;
                }
                if (status == "unmatched" && function->matched) {
                    continue;
                }
                if (status == "matched" && !function->matched) {
                    continue;
                }
                if (status == "locked" && locked.find(function->id) == locked.end()) {
                    continue;
                }
                filtered.push_back(function);
            }
            nlohmann::json json_rows = nlohmann::json::array();
            int shown = 0;
            for (const auto* function : filtered) {
                if (limit > 0 && shown >= limit) {
                    break;
                }
                if (list_json) {
                    json_rows.push_back(function_json(*function, locked));
                } else {
                    print_fn_line(*function, locked);
                }
                ++shown;
            }
            if (list_json) {
                fmt::print("{}\n", json_rows.dump(2));
            }
            return 0;
        }
        if (show->parsed()) {
            auto loaded = load_db(client, atlas);
            if (!loaded) {
                return fail(loaded.message());
            }
            const auto& db = loaded.value().first;
            const auto* function = db.find_by_id(show_id);
            if (function == nullptr) {
                return fail("function id not found: " + show_id);
            }
            const std::string* api = db.project && db.project->claims_api ? &*db.project->claims_api : nullptr;
            std::vector<chaos::Claim> claim_rows;
            auto claims_loaded = chaos::load_claims(client, api);
            if (claims_loaded) {
                claim_rows = std::move(claims_loaded.value().first);
            }
            const auto locked = chaos::merge_locked_map(db.functions, claim_rows);
            chaos::DetailCache cache(chaos::details_base_from_source(loaded.value().second));
            auto detail = cache.load_function(client, function->module, function->name);
            if (show_json) {
                nlohmann::json out = function_json(*function, locked);
                if (detail && detail.value()) {
                    const auto& info = *detail.value();
                    if (info.callees) {
                        out["callees"] = *info.callees;
                    }
                    if (info.called_by) {
                        out["calledBy"] = *info.called_by;
                    }
                    if (info.src_path) {
                        out["detailSrcPath"] = *info.src_path;
                    }
                    if (info.disasm) {
                        out["disasm"] = *info.disasm;
                    }
                    if (info.draft) {
                        out["draft"] = *info.draft;
                    }
                }
                fmt::print("{}\n", out.dump(2));
                return 0;
            }
            print_fn_line(*function, locked);
            if (function->src_path) {
                fmt::print("src:     {}\n", *function->src_path);
            }
            if (detail && detail.value()) {
                const auto& info = *detail.value();
                if (info.callees && !info.callees->empty()) {
                    fmt::print("callees: {}\n", chaos::join_strings(*info.callees, ", "));
                }
                if (info.called_by && !info.called_by->empty()) {
                    fmt::print("called:  {}\n", chaos::join_strings(*info.called_by, ", "));
                }
            }
            return 0;
        }
        if (prompt->parsed()) {
            auto loaded = load_db(client, atlas);
            if (!loaded) {
                return fail(loaded.message());
            }
            const auto& db = loaded.value().first;
            if (prompt_ids.size() != 1) {
                return fail("pass exactly one --id");
            }
            auto item = load_prompt_item(client, db, loaded.value().second, prompt_ids.front());
            if (!item) {
                return fail(item.message());
            }
            auto store = chaos::TemplateStore::load();
            const std::string id = template_id.empty() ? store.default_id() : template_id;
            const auto local = local_checkout(atlas);
            auto opts = make_prompt_options(local, no_drafts, no_decompiler, decompiler_dir, append, local ? &*local : nullptr);
            auto text = store.render(id, db.project.value_or(chaos::ProjectConfig{}), item.value(), opts);
            if (!text) {
                return fail(text.message());
            }
            if (!out_path.empty()) {
                auto wrote = chaos::write_text_file(chaos::path_from_utf8(out_path), text.value());
                if (!wrote) {
                    return fail(wrote.message());
                }
                fmt::print(stderr, "wrote {}\n", out_path);
            } else {
                fmt::print("{}\n", text.value());
            }
            if (copy) {
                auto copied = chaos::copy_text(text.value());
                if (!copied) {
                    return fail(copied.message());
                }
                fmt::print(stderr, "copied to clipboard\n");
            }
            return 0;
        }
        if (launch->parsed()) {
            auto loaded = load_db(client, atlas);
            if (!loaded) {
                return fail(loaded.message());
            }
            const auto& db = loaded.value().first;
            if (launch_ids.empty()) {
                return fail("pass at least one --id");
            }
            auto store = chaos::TemplateStore::load();
            chaos::AgentKind kind = chaos::AgentKind::Grok;
            const std::string agent_name = launch_agent_name.empty() ? store.config.default_agent.value_or("grok") : launch_agent_name;
            auto parsed_agent = chaos::parse_agent_kind(agent_name);
            if (!parsed_agent) {
                return fail("unknown agent: " + agent_name);
            }
            kind = *parsed_agent;
            chaos::GrokLaunchMode mode = chaos::GrokLaunchMode::Interactive;
            const std::string mode_text = launch_mode.empty() ? store.config.grok_mode.value_or("interactive") : launch_mode;
            auto parsed_mode = chaos::parse_grok_launch_mode(mode_text);
            if (!parsed_mode) {
                return fail("unknown --mode: " + mode_text);
            }
            mode = *parsed_mode;
            chaos::TerminalHost host = chaos::TerminalHost::Auto;
            const std::string terminal_text = launch_terminal.empty() ? store.config.grok_terminal.value_or("auto") : launch_terminal;
            auto parsed_terminal = chaos::parse_terminal_host(terminal_text);
            if (!parsed_terminal) {
                return fail("unknown --terminal: " + terminal_text);
            }
            host = *parsed_terminal;
            const auto local = local_checkout(atlas);
            const std::string* profile_repo = nullptr;
            std::string local_text;
            if (local) {
                local_text = chaos::path_to_utf8(*local);
                profile_repo = &local_text;
            }
            const std::string* config_repo = store.config.grok_default_repo ? &*store.config.grok_default_repo : nullptr;
            const std::string* load_input = atlas.input.empty() ? nullptr : &atlas.input;
            const auto cwd = chaos::resolve_repo_cwd(profile_repo, config_repo, load_input, nullptr);
            const std::string template_name = launch_template.empty() ? store.default_id() : launch_template;
            auto stored_bin = bin_override_for(store.config, kind);
            const std::string* override_bin = stored_bin && !stored_bin->empty() ? &*stored_bin : nullptr;
            const bool multi = launch_ids.size() > 1;
            nlohmann::json reports = nlohmann::json::array();
            for (std::size_t index = 0; index < launch_ids.size(); ++index) {
                auto item = load_prompt_item(client, db, loaded.value().second, launch_ids[index]);
                if (!item) {
                    return fail(item.message());
                }
                std::string tag = launch_tag;
                if (multi) {
                    tag = launch_tag.empty() ? "batch" + std::to_string(index + 1) : launch_tag + "-" + std::to_string(index + 1);
                }
                chaos::LaunchOptions launch_opts;
                launch_opts.agent = kind;
                launch_opts.bin_override = override_bin;
                launch_opts.repo_cwd = cwd;
                launch_opts.extra_args = *extra_args_for(store.config, kind);
                launch_opts.terminal = host;
                launch_opts.grok_mode = mode;
                launch_opts.handoff_tag = tag.empty() ? nullptr : &tag;
                launch_opts.project = db.project.value_or(chaos::ProjectConfig{});
                launch_opts.function = item.value().function;
                launch_opts.disable_mcp = store.config.disable_mcp;
                launch_opts.dry_run = launch_dry_run;
                launch_opts.headless = launch_headless;
                if (!launch_log.empty()) {
                    launch_opts.log_path = chaos::path_from_utf8(launch_log);
                }
                std::string last_rendered;
                launch_opts.render_prompt = [&](const std::filesystem::path& effective_cwd) {
                    auto opts = make_prompt_options(local, launch_no_drafts, launch_no_decompiler, launch_decompiler_dir, launch_append, &effective_cwd);
                    auto text = store.render(template_name, db.project.value_or(chaos::ProjectConfig{}), item.value(), opts);
                    last_rendered = text ? text.value() : std::string{};
                    return last_rendered;
                };
                if (!cwd) {
                    auto opts = make_prompt_options(local, launch_no_drafts, launch_no_decompiler, launch_decompiler_dir, launch_append, nullptr);
                    auto text = store.render(template_name, db.project.value_or(chaos::ProjectConfig{}), item.value(), opts);
                    if (!text) {
                        return fail(text.message());
                    }
                    last_rendered = text.value();
                    launch_opts.prompt = last_rendered;
                    launch_opts.render_prompt = nullptr;
                }
                auto report = chaos::launch_agent_with_options(launch_opts);
                if (!report) {
                    return fail(report.message());
                }
                nlohmann::json out = {{"agent", chaos::agent_id(report.value().agent)},
                                      {"mode", chaos::grok_launch_mode_str(report.value().grok_mode)},
                                      {"promptPath", chaos::path_to_utf8(report.value().prompt_path)},
                                      {"terminal", report.value().terminal},
                                      {"dryRun", launch_dry_run},
                                      {"id", launch_ids[index]}};
                if (report.value().repo_cwd) {
                    out["cwd"] = chaos::path_to_utf8(*report.value().repo_cwd);
                }
                if (!report.value().bin.empty()) {
                    out["bin"] = chaos::path_to_utf8(report.value().bin);
                }
                if (report.value().headless) {
                    out["pid"] = report.value().pid;
                    out["logPath"] = chaos::path_to_utf8(report.value().log_path);
                    out["headless"] = true;
                }
                reports.push_back(std::move(out));
                if (!launch_json) {
                    fmt::print("agent:   {}\n", chaos::agent_label(report.value().agent));
                    fmt::print("mode:    {}\n", chaos::grok_launch_mode_str(report.value().grok_mode));
                    fmt::print("id:      {}\n", launch_ids[index]);
                    fmt::print("prompt:  {}\n", chaos::path_to_utf8(report.value().prompt_path));
                    if (report.value().repo_cwd) {
                        fmt::print("cwd:     {}\n", chaos::path_to_utf8(*report.value().repo_cwd));
                    }
                    fmt::print("host:    {}\n", report.value().terminal);
                    if (report.value().headless) {
                        fmt::print("pid:     {}\n", report.value().pid);
                        fmt::print("log:     {}\n", chaos::path_to_utf8(report.value().log_path));
                    }
                    if (index + 1 < launch_ids.size()) {
                        fmt::print("\n");
                    }
                }
            }
            if (launch_json) {
                if (multi) {
                    fmt::print("{}\n", reports.dump(2));
                } else {
                    fmt::print("{}\n", reports.front().dump(2));
                }
            }
            return 0;
        }
        if (run->parsed() || queue->parsed()) {
            auto store = chaos::TemplateStore::load();
            chaos::QueueRunOptions options;
            const auto local = local_checkout(atlas);
            if (!local) {
                return fail("cannot resolve local checkout; set LAGOON_LOCAL_REPO");
            }
            options.checkout = *local;
            options.tag = run_tag;
            options.parallel = run_parallel;
            options.batch = run_batch;
            options.max_jobs = run_max_jobs;
            options.dry_run = run_dry_run;
            options.resume = run_resume;
            options.detach = run_detach;
            options.headless = !run_tabs;
            options.json = run_json;
            options.push = run_push;
            options.no_drafts = run_no_drafts;
            options.no_decompiler = run_no_decompiler;
            options.retry_failed = run_retry_failed;
            options.fail_fast = run_fail_fast;
            options.integrate_branch = run_integrate;
            options.template_id = run_template;
            options.decompiler_dir = run_decompiler_dir;
            options.append = run_append;
            options.modules = chaos::split_csv(run_modules);
            options.exclude_modules = chaos::split_csv(run_exclude_modules);
            options.exclude_ids = run_exclude_ids;
            auto parsed_priority = chaos::parse_priority_mode(run_priority);
            if (!parsed_priority) {
                return fail("unknown priority mode: " + run_priority);
            }
            options.priority = *parsed_priority;
            const std::string agent_name = run_agent_name.empty() ? store.config.default_agent.value_or("grok") : run_agent_name;
            auto parsed_agent = chaos::parse_agent_kind(agent_name);
            if (!parsed_agent) {
                return fail("unknown agent: " + agent_name);
            }
            options.agent = *parsed_agent;
            const std::string mode_text = run_mode.empty() ? "run" : run_mode;
            auto parsed_mode = chaos::parse_grok_launch_mode(mode_text);
            if (!parsed_mode) {
                return fail("unknown --mode: " + mode_text);
            }
            options.mode = *parsed_mode;
            const std::string terminal_text = run_terminal.empty() ? store.config.grok_terminal.value_or("auto") : run_terminal;
            auto parsed_terminal = chaos::parse_terminal_host(terminal_text);
            if (!parsed_terminal) {
                return fail("unknown --terminal: " + terminal_text);
            }
            options.terminal = *parsed_terminal;
            if (!run_timeout.empty()) {
                auto timeout = chaos::parse_duration_ms(run_timeout);
                if (!timeout) {
                    return fail("bad --timeout: " + run_timeout);
                }
                options.timeout_ms = *timeout;
            }
            const std::string until_text = !run_until.empty() ? run_until : run_run_for;
            if (!until_text.empty()) {
                auto until = chaos::parse_until_ms(until_text, chaos::now_millis());
                if (!until) {
                    return fail("bad --until/--run-for: " + until_text);
                }
                options.until_ms = *until;
            }
            auto stored_bin = bin_override_for(store.config, options.agent);
            options.bin_override = stored_bin && !stored_bin->empty() ? &*stored_bin : nullptr;
            options.extra_args = *extra_args_for(store.config, options.agent);
            options.disable_mcp = store.config.disable_mcp;
            if (!atlas_missing(atlas)) {
                auto loaded = load_db(client, atlas);
                if (!loaded) {
                    return fail(loaded.message());
                }
                options.db = std::move(loaded.value().first);
                options.source = std::move(loaded.value().second);
            } else if (!run_resume) {
                return fail(chaos::missing_atlas_message);
            }
            options.load_request.input = ptr_if(atlas.input);
            options.load_request.repo = ptr_if(atlas.repo);
            options.load_request.branch = ptr_if(atlas.branch);
            options.load_request.preferred_atlas_url = ptr_if(atlas.preferred_atlas_url);
            if (options.tag.empty() && !options.resume) {
                options.tag = "run-" + std::to_string(chaos::now_millis());
            }
            if (options.detach && !options.dry_run) {
                std::vector<std::string> child;
#ifdef _WIN32
                auto raw_args = utf8_command_line();
                if (!raw_args.empty()) {
                    raw_args.erase(raw_args.begin());
                }
#else
                std::vector<std::string> raw_args;
                for (int index = 1; index < argc; ++index) {
                    raw_args.emplace_back(argv[index]);
                }
#endif
                bool saw_tag = false;
                for (const auto& arg : raw_args) {
                    if (arg == "--detach") {
                        continue;
                    }
                    if (arg == "--tag") {
                        saw_tag = true;
                    }
                    child.push_back(arg);
                }
                if (!saw_tag) {
                    child.emplace_back("--tag");
                    child.push_back(options.tag);
                }
                const auto detach_started = chaos::now_millis();
                auto detached = chaos::detach_queue_run(child);
                if (!detached) {
                    return fail(detached.message());
                }
                auto started = chaos::wait_for_detached_run(options.checkout, options.tag, detach_started, 90000);
                if (!started) {
                    return fail(started.message());
                }
                if (run_json) {
                    nlohmann::json out = {{"detached", true},
                                          {"tag", options.tag},
                                          {"checkout", chaos::path_to_utf8(options.checkout)},
                                          {"statePath", chaos::path_to_utf8(chaos::run_state_path(options.checkout, options.tag))},
                                          {"logPath", chaos::path_to_utf8(chaos::chaos_home() / "last-run-supervisor.log")}};
                    fmt::print("{}\n", out.dump(2));
                } else {
                    fmt::print("detached run {}\n", options.tag);
                    fmt::print("state: {}\n", chaos::path_to_utf8(chaos::run_state_path(options.checkout, options.tag)));
                    fmt::print("status: lagoon status --tag {} --json\n", options.tag);
                }
                return 0;
            }
            auto executed = chaos::execute_queue_run(client, std::move(options));
            if (!executed) {
                return fail(executed.message());
            }
            if (run_json) {
                if (executed.value().status == "dry-run") {
                    fmt::print("{}\n", chaos::jobs_to_json(executed.value()));
                } else {
                    fmt::print("{}\n", chaos::status_to_json(executed.value(), chaos::now_millis()));
                }
            } else if (executed.value().status == "dry-run") {
                fmt::print("{}", chaos::format_jobs_text(executed.value()));
            } else {
                fmt::print("{}", chaos::format_status_text(executed.value(), chaos::now_millis()));
            }
            return 0;
        }
        if (status_cmd->parsed() || jobs_cmd->parsed() || logs_cmd->parsed() || stop_cmd->parsed() || clean_cmd->parsed() || release_cmd->parsed() ||
            verify_cmd->parsed()) {
            const auto local = local_checkout(atlas);
            const std::filesystem::path* checkout = local ? &*local : nullptr;
            if (verify_cmd->parsed()) {
                auto target = chaos::resolve_run_target(checkout, verify_tag);
                if (!target) {
                    return fail(target.message());
                }
                chaos::ProjectConfig project;
                std::vector<chaos::ChaosFunction> functions;
                if (!atlas_missing(atlas)) {
                    auto loaded = load_db(client, atlas);
                    if (!loaded) {
                        return fail(loaded.message());
                    }
                    project = loaded.value().first.project.value_or(chaos::ProjectConfig{});
                    functions = loaded.value().first.functions;
                }
                project = chaos::ProjectConfig::resolve_for_prompt(project, &target.value().first);
                auto verified = chaos::reverify_needs_merge_jobs(target.value().first, target.value().second, project, functions);
                if (!verified) {
                    return fail(verified.message());
                }
                if (verify_json) {
                    nlohmann::json out = {{"tag", target.value().second},
                                          {"matched", verified.value().matched},
                                          {"failed", verified.value().failed},
                                          {"skipped", verified.value().skipped},
                                          {"ok", verified.value().failed.empty()}};
                    fmt::print("{}\n", out.dump(2));
                } else {
                    for (const auto& id : verified.value().matched) {
                        fmt::print("matched {}\n", id);
                    }
                    auto loaded = chaos::load_run_state(target.value().first, target.value().second);
                    for (const auto& id : verified.value().failed) {
                        fmt::print("failed  {}\n", id);
                        if (loaded) {
                            if (auto job = chaos::find_job(loaded.value(), id); job && !(*job)->error.empty()) {
                                fmt::print("{}\n", (*job)->error);
                            }
                        }
                    }
                }
                return verified.value().failed.empty() ? 0 : 1;
            }
            if (release_cmd->parsed()) {
                auto target = chaos::resolve_run_target(checkout, release_tag);
                if (!target) {
                    return fail(target.message());
                }
                auto released = chaos::release_held_jobs(target.value().first, target.value().second, release_status, release_ids);
                if (!released) {
                    return fail(released.message());
                }
                if (release_json) {
                    nlohmann::json out = {{"tag", target.value().second},
                                          {"released", released.value().released},
                                          {"kept", released.value().kept},
                                          {"ok", true}};
                    fmt::print("{}\n", out.dump(2));
                } else {
                    for (const auto& id : released.value().released) {
                        fmt::print("released {}\n", id);
                    }
                }
                return 0;
            }
            if (clean_cmd->parsed()) {
                if (checkout == nullptr) {
                    return fail("cannot resolve local checkout; set LAGOON_LOCAL_REPO");
                }
                auto cleaned = chaos::clean_finished_worktrees(*checkout, clean_dry_run);
                if (!cleaned) {
                    return fail(cleaned.message());
                }
                if (clean_json) {
                    nlohmann::json out = {{"removed", cleaned.value().removed}, {"kept", cleaned.value().kept}, {"dryRun", clean_dry_run}};
                    fmt::print("{}\n", out.dump(2));
                } else {
                    for (const auto& path : cleaned.value().removed) {
                        fmt::print("removed {}\n", path);
                    }
                    for (const auto& path : cleaned.value().kept) {
                        fmt::print("kept    {}\n", path);
                    }
                }
                return 0;
            }
            const std::string tag = status_cmd->parsed() ? status_tag : jobs_cmd->parsed() ? jobs_tag : logs_cmd->parsed() ? logs_tag : stop_tag;
            auto target = chaos::resolve_run_target(checkout, tag);
            if (!target) {
                return fail(target.message());
            }
            if (stop_cmd->parsed()) {
                auto requested = chaos::request_stop(target.value().first, target.value().second, stop_now);
                if (!requested) {
                    return fail(requested.message());
                }
                if (stop_now) {
                    if (auto loaded = chaos::load_run_state(target.value().first, target.value().second)) {
                        for (const auto& job : loaded.value().jobs) {
                            if (job.status == chaos::JobStatus::Running && job.pid != 0) {
                                chaos::kill_process_tree(job.pid);
                            }
                        }
                    }
                }
                if (stop_json) {
                    nlohmann::json out = {{"tag", target.value().second}, {"stop", stop_now ? "now" : "graceful"}, {"ok", true}};
                    fmt::print("{}\n", out.dump(2));
                } else {
                    fmt::print("stop requested for {} ({})\n", target.value().second, stop_now ? "now" : "graceful");
                }
                return 0;
            }
            auto loaded = chaos::load_run_state(target.value().first, target.value().second);
            if (!loaded) {
                return fail(loaded.message());
            }
            if (logs_cmd->parsed()) {
                auto job = chaos::find_job(loaded.value(), logs_job);
                if (!job) {
                    return fail("job not found: " + logs_job);
                }
                if ((*job)->log_path.empty()) {
                    return fail("job has no log path: " + logs_job);
                }
                auto text = chaos::read_text_file_retry(chaos::path_from_utf8((*job)->log_path));
                if (!text) {
                    return fail(text.message());
                }
                if (logs_json) {
                    nlohmann::json out = {{"id", (*job)->id}, {"logPath", (*job)->log_path}, {"log", text.value()}};
                    fmt::print("{}\n", out.dump(2));
                } else {
                    fmt::print("{}", text.value());
                    if (!text.value().empty() && text.value().back() != '\n') {
                        fmt::print("\n");
                    }
                }
                return 0;
            }
            if (jobs_cmd->parsed()) {
                if (jobs_json) {
                    fmt::print("{}", chaos::jobs_to_json(loaded.value()));
                } else {
                    fmt::print("{}", chaos::format_jobs_text(loaded.value()));
                }
                return 0;
            }
            if (status_json) {
                fmt::print("{}", chaos::status_to_json(loaded.value(), chaos::now_millis()));
            } else {
                fmt::print("{}", chaos::format_status_text(loaded.value(), chaos::now_millis()));
            }
            return 0;
        }
        if (templates->parsed()) {
            auto store = chaos::TemplateStore::load();
            if (templates_list->parsed()) {
                const auto def = store.default_id();
                fmt::print("dir: {}\n", chaos::path_to_utf8(store.templates_dir));
                fmt::print("default: {}\n\n", def);
                for (const auto& entry : store.entries) {
                    const char* mark = entry.id == def ? "*" : " ";
                    const auto src = entry.path ? chaos::path_to_utf8(*entry.path) : std::string("builtin");
                    fmt::print("{} {:<20}  {}  ({})\n", mark, entry.id, entry.name, src);
                    if (!entry.description.empty()) {
                        fmt::print("    {}\n", entry.description);
                    }
                }
                return 0;
            }
            if (templates_dir->parsed()) {
                fmt::print("home:      {}\n", chaos::path_to_utf8(chaos::chaos_home()));
                fmt::print("config:    {}\n", chaos::path_to_utf8(store.config_path));
                fmt::print("templates: {}\n", chaos::path_to_utf8(store.templates_dir));
                return 0;
            }
            if (templates_default->parsed()) {
                if (default_template.empty()) {
                    fmt::print("{}\n", store.default_id());
                } else {
                    auto saved = store.set_default(default_template);
                    if (!saved) {
                        return fail(saved.message());
                    }
                    fmt::print("default_template = {}\n", default_template);
                    fmt::print("wrote {}\n", chaos::path_to_utf8(store.config_path));
                }
                return 0;
            }
            if (templates_new->parsed()) {
                const std::string* name = new_name.empty() ? nullptr : &new_name;
                auto path = store.create_from_builtin(new_id, name);
                if (!path) {
                    return fail(path.message());
                }
                fmt::print("created {}\n", chaos::path_to_utf8(path.value()));
                fmt::print("editor: {}\n", chaos::preferred_editor());
                if (!no_edit) {
                    auto opened = chaos::open_in_editor(path.value());
                    if (!opened) {
                        return fail(opened.message());
                    }
                    fmt::print("saved — run `lagoon templates list` to see it\n");
                } else {
                    fmt::print("skipped editor (--no-edit); open the file yourself when ready\n");
                }
                return 0;
            }
            if (templates_edit->parsed()) {
                const auto id = edit_id.empty() ? store.default_id() : edit_id;
                auto path = store.editable_path(id);
                if (!path) {
                    return fail(path.message());
                }
                fmt::print("editing {}\n", chaos::path_to_utf8(path.value()));
                fmt::print("editor: {}\n", chaos::preferred_editor());
                auto opened = chaos::open_in_editor(path.value());
                if (!opened) {
                    return fail(opened.message());
                }
                return 0;
            }
        }
        if (claims->parsed()) {
            const AtlasArgs& args = atlas;
            if (claims_list->parsed()) {
                std::string api;
                if (auto resolved = resolve_claims_api(client, args, list_api)) {
                    api = resolved.value();
                }
                auto listed = chaos::load_claims(client, api.empty() ? nullptr : &api);
                if (!listed) {
                    return fail(listed.message());
                }
                if (claims_json) {
                    nlohmann::json out = {{"live", listed.value().second}, {"claims", nlohmann::json::array()}};
                    if (!api.empty()) {
                        out["claimsApi"] = api;
                    }
                    for (const auto& claim : listed.value().first) {
                        nlohmann::json row = {{"module", claim.module}, {"start", claim.start}, {"end", claim.end}};
                        if (claim.handle) {
                            row["handle"] = *claim.handle;
                        }
                        if (claim.id) {
                            row["id"] = *claim.id;
                        }
                        out["claims"].push_back(std::move(row));
                    }
                    fmt::print("{}\n", out.dump(2));
                    return 0;
                }
                fmt::print("source: {} · {} claim(s)\n", listed.value().second ? "live" : "unavailable", listed.value().first.size());
                if (!api.empty()) {
                    fmt::print("claimsApi: {}\n", api);
                }
                for (const auto& claim : listed.value().first) {
                    fmt::print("{:<12}  0x{:08x}-0x{:08x}  {}  {}\n", claim.module, claim.start, claim.end, claim.handle.value_or("-"), claim.id.value_or("-"));
                }
                return 0;
            }
            if (claims_instructions->parsed()) {
                auto api = resolve_claims_api(client, args, instructions_api);
                if (!api) {
                    return fail(api.message());
                }
                chaos::ClaimsClient coordinator(client, api.value());
                auto text = coordinator.instructions();
                if (!text) {
                    return fail(text.message());
                }
                fmt::print("{}\n", text.value());
                return 0;
            }
            if (claims_lock->parsed() || claims_renew->parsed() || claims_release->parsed()) {
                const std::string flag = claims_lock->parsed() ? lock_api : claims_renew->parsed() ? renew_api : release_api;
                auto api = resolve_claims_api(client, args, flag);
                if (!api) {
                    return fail(api.message());
                }
                auto session = require_session();
                if (!session) {
                    return fail(session.message());
                }
                chaos::ClaimsClient coordinator(client, api.value());
                if (claims_lock->parsed()) {
                    auto start = chaos::parse_u64_flexible(lock_start);
                    auto end = chaos::parse_u64_flexible(lock_end);
                    if (!start || !end) {
                        return fail("bad address");
                    }
                    if (*end <= *start) {
                        return fail("end must be > start (half-open range)");
                    }
                    const std::string* note = lock_note.empty() ? nullptr : &lock_note;
                    auto response = coordinator.try_lock(session.value(), lock_module, *start, *end, note);
                    if (!response) {
                        return fail(response.message());
                    }
                    if (response.value().claim && response.value().claim->id) {
                        fmt::print(stderr, "locked id={} as {}\n", *response.value().claim->id, session.value().handle);
                    }
                    fmt::print("{}\n", response.value().raw.empty() ? "ok" : response.value().raw);
                    return 0;
                }
                const auto id = claims_renew->parsed() ? renew_id : release_id;
                auto response = claims_renew->parsed() ? coordinator.renew(session.value(), id) : coordinator.release(session.value(), id);
                if (!response) {
                    return fail(response.message());
                }
                fmt::print("{}\n", response.value().raw.empty() ? "ok" : response.value().raw);
                fmt::print(stderr, "{} {}\n", claims_renew->parsed() ? "renewed" : "released", id);
                return 0;
            }
            if (claims_exchange->parsed()) {
                chaos::ClaimsClient coordinator(client, exchange_api);
                auto session = coordinator.exchange_github_token(github_token);
                if (!session) {
                    return fail(session.message());
                }
                fmt::print("export LAGOON_CLAIMS_SESSION='{}'\n", session.value().token);
                fmt::print("export LAGOON_CLAIMS_HANDLE='{}'\n", session.value().handle);
                fmt::print(stderr, "session ready for handle={} (paste exports into your shell)\n", session.value().handle);
                return 0;
            }
        }
    } catch (const std::exception& error) {
        return fail(error.what());
    }
    return 2;
}
