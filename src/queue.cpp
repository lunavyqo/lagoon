#include "chaos/queue.hpp"

#include "chaos/util.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <ctime>
#include <sstream>
#include <thread>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace chaos {
namespace {

std::filesystem::path git_program() {
    if (const auto found = which_cmd("git")) {
        return *found;
    }
    return path_from_utf8("git");
}

CommandOutput git(const std::filesystem::path& repo, const std::vector<std::string>& args) {
    std::vector<std::string> full = {"-C", path_to_utf8(repo)};
    full.insert(full.end(), args.begin(), args.end());
    return run_command(git_program(), full, nullptr, false);
}

bool retryable_io_error() {
#ifdef _WIN32
    const DWORD code = GetLastError();
    return code == ERROR_SHARING_VIOLATION || code == ERROR_LOCK_VIOLATION || code == ERROR_ACCESS_DENIED || code == ERROR_USER_MAPPED_FILE;
#else
    return false;
#endif
}

template <typename Fn>
auto retry_io(Fn&& fn) -> decltype(fn()) {
    for (int attempt = 0; attempt < 12; ++attempt) {
        auto result = fn();
        if (result) {
            return result;
        }
        if (attempt + 1 < 12) {
            std::this_thread::sleep_for(std::chrono::milliseconds(25 * (attempt + 1)));
        }
        (void)retryable_io_error;
    }
    return fn();
}

std::string json_escape_dump(const nlohmann::json& value) { return value.dump(2) + "\n"; }

nlohmann::json job_to_json(const QueueJob& job) {
    nlohmann::json ids = nlohmann::json::array();
    for (const auto& id : job.function_ids) {
        ids.push_back(id);
    }
    nlohmann::json out = {{"id", job.id},
                          {"ids", std::move(ids)},
                          {"function", job.function},
                          {"module", job.module},
                          {"addr", job.addr},
                          {"addrHex", format_hex(job.addr)},
                          {"size", job.size},
                          {"agent", job.agent},
                          {"model", job.model},
                          {"worktree", job.worktree},
                          {"branch", job.branch},
                          {"pid", job.pid},
                          {"status", job_status_str(job.status)},
                          {"startedAt", job.started_at},
                          {"endedAt", job.ended_at},
                          {"logPath", job.log_path},
                          {"promptPath", job.prompt_path},
                          {"commit", job.commit},
                          {"startSha", job.start_sha},
                          {"baseline", job.baseline},
                          {"error", job.error},
                          {"exitCode", job.exit_code},
                          {"released", job.released}};
    if (job.started_at != 0) {
        out["startedAtIso"] = iso_utc_from_ms(job.started_at);
    }
    if (job.ended_at != 0) {
        out["endedAtIso"] = iso_utc_from_ms(job.ended_at);
    }
    return out;
}

QueueJob job_from_json(const nlohmann::json& object) {
    QueueJob job;
    job.id = object.value("id", "");
    if (object.contains("ids") && object.at("ids").is_array()) {
        for (const auto& item : object.at("ids")) {
            if (item.is_string()) {
                job.function_ids.push_back(item.get<std::string>());
            }
        }
    }
    job.function = object.value("function", "");
    job.module = object.value("module", "");
    job.addr = object.value("addr", static_cast<std::uint64_t>(0));
    job.size = object.value("size", static_cast<std::uint64_t>(0));
    job.agent = object.value("agent", "");
    job.model = object.value("model", "");
    job.worktree = object.value("worktree", "");
    job.branch = object.value("branch", "");
    job.pid = object.value("pid", static_cast<std::uint64_t>(0));
    job.status = parse_job_status(object.value("status", "queued")).value_or(JobStatus::Queued);
    job.started_at = object.value("startedAt", static_cast<std::uint64_t>(0));
    job.ended_at = object.value("endedAt", static_cast<std::uint64_t>(0));
    job.log_path = object.value("logPath", "");
    job.prompt_path = object.value("promptPath", "");
    job.commit = object.value("commit", "");
    job.start_sha = object.value("startSha", "");
    job.baseline = object.value("baseline", "");
    job.error = object.value("error", "");
    job.exit_code = object.value("exitCode", 0);
    job.released = object.value("released", false);
    return job;
}

void add_ids_from_state(const RunState& state, std::unordered_set<std::string>& skip, bool include_failed, bool retry_failed) {
    for (const auto& job : state.jobs) {
        if (job.released) {
            continue;
        }
        const bool hold = job_status_holds_function(job.status);
        const bool failed = job.status == JobStatus::Failed || job.status == JobStatus::Timeout;
        if (retry_failed && (job.status == JobStatus::NeedsMerge || failed)) {
            continue;
        }
        if (!hold && !(include_failed && failed)) {
            continue;
        }
        for (const auto& id : job.function_ids) {
            skip.insert(id);
        }
        skip.insert(job.module + ":0x" + format_hex(job.addr));
    }
}

bool parse_hex_addr(std::string_view text, std::uint64_t& addr) {
    std::string raw = ascii_lower(trim_copy(text));
    if (starts_with(raw, "0x")) {
        raw = raw.substr(2);
    }
    if (raw.empty()) {
        return false;
    }
    for (char ch : raw) {
        if (!std::isxdigit(static_cast<unsigned char>(ch))) {
            return false;
        }
    }
    try {
        addr = std::stoull(raw, nullptr, 16);
    } catch (...) {
        return false;
    }
    return true;
}

std::optional<std::pair<std::string, std::uint64_t>> parse_branch_leaf(std::string_view branch) {
    const std::string text(branch);
    const auto slash = text.rfind('/');
    std::string leaf = slash == std::string::npos ? text : text.substr(slash + 1);
    const auto batch = leaf.rfind("-b");
    if (batch != std::string::npos && batch + 2 < leaf.size()) {
        bool digits = true;
        for (std::size_t index = batch + 2; index < leaf.size(); ++index) {
            if (!std::isdigit(static_cast<unsigned char>(leaf[index]))) {
                digits = false;
                break;
            }
        }
        if (digits) {
            leaf = leaf.substr(0, batch);
        }
    }
    const std::string lower = ascii_lower(leaf);
    auto marker = lower.rfind("-0x");
    std::string module;
    std::string addr_text;
    if (marker != std::string::npos) {
        module = leaf.substr(0, marker);
        addr_text = leaf.substr(marker + 1);
    } else {
        const auto dash = leaf.rfind('-');
        if (dash == std::string::npos || dash == 0 || dash + 1 >= leaf.size()) {
            return std::nullopt;
        }
        module = leaf.substr(0, dash);
        addr_text = leaf.substr(dash + 1);
    }
    std::uint64_t addr = 0;
    if (module.empty() || !parse_hex_addr(addr_text, addr)) {
        return std::nullopt;
    }
    return std::make_pair(module, addr);
}

std::optional<std::pair<std::string, std::uint64_t>> parse_added_source_id(std::string_view path) {
    std::string text(path);
    for (char& ch : text) {
        if (ch == '\\') {
            ch = '/';
        }
    }
    const auto slash = text.rfind('/');
    const std::string file = slash == std::string::npos ? text : text.substr(slash + 1);
    const std::string lower = ascii_lower(file);
    if (!ends_with(lower, ".c") && !ends_with(lower, ".cpp")) {
        return std::nullopt;
    }
    const auto dot = file.rfind('.');
    if (dot == std::string::npos || dot == 0) {
        return std::nullopt;
    }
    const std::string stem = file.substr(0, dot);
    const auto under = stem.rfind('_');
    if (under == std::string::npos || under == 0 || under + 1 >= stem.size()) {
        return std::nullopt;
    }
    std::uint64_t addr = 0;
    if (!parse_hex_addr(stem.substr(under + 1), addr)) {
        return std::nullopt;
    }
    std::string module = stem.substr(0, under);
    if (module.empty() && slash != std::string::npos) {
        const auto parent = text.rfind('/', slash - 1);
        module = parent == std::string::npos ? text.substr(0, slash) : text.substr(parent + 1, slash - parent - 1);
    }
    if (module.empty()) {
        return std::nullopt;
    }
    return std::make_pair(module, addr);
}

std::filesystem::path branch_scan_cache_path(const std::filesystem::path& checkout) {
    return worktrees_root(checkout) / "branch-scan-cache.json";
}

nlohmann::json load_branch_scan_cache(const std::filesystem::path& checkout) {
    auto text = read_text_file(branch_scan_cache_path(checkout));
    if (!text) {
        return nlohmann::json::object();
    }
    try {
        auto parsed = nlohmann::json::parse(text.value());
        if (parsed.is_object()) {
            return parsed;
        }
    } catch (const std::exception&) {
    }
    return nlohmann::json::object();
}

void save_branch_scan_cache(const std::filesystem::path& checkout, const nlohmann::json& cache) {
    std::error_code error;
    std::filesystem::create_directories(worktrees_root(checkout), error);
    (void)write_text_file(branch_scan_cache_path(checkout), cache.dump(2) + "\n");
}

std::vector<std::pair<std::string, std::uint64_t>> scan_branch_added_ids(const std::filesystem::path& checkout, std::string_view branch,
                                                                        nlohmann::json& cache) {
    std::vector<std::pair<std::string, std::uint64_t>> found;
    const auto tip = git(checkout, {"rev-parse", std::string(branch)});
    if (!tip.ok()) {
        return found;
    }
    const std::string sha = trim_copy(tip.out);
    if (sha.empty()) {
        return found;
    }
    if (cache.contains(sha) && cache.at(sha).is_array()) {
        for (const auto& item : cache.at(sha)) {
            if (!item.is_string()) {
                continue;
            }
            const std::string token = item.get<std::string>();
            const auto colon = token.rfind(':');
            if (colon == std::string::npos) {
                continue;
            }
            std::uint64_t addr = 0;
            if (!parse_hex_addr(token.substr(colon + 1), addr)) {
                continue;
            }
            found.emplace_back(token.substr(0, colon), addr);
        }
        return found;
    }
    auto base = git(checkout, {"merge-base", "HEAD", std::string(branch)});
    if (!base.ok()) {
        base = git(checkout, {"merge-base", "main", std::string(branch)});
    }
    if (!base.ok()) {
        base = git(checkout, {"merge-base", "master", std::string(branch)});
    }
    if (!base.ok()) {
        return found;
    }
    const auto diff = git(checkout, {"diff", "--name-only", "--diff-filter=A", trim_copy(base.out) + ".." + sha});
    if (!diff.ok()) {
        return found;
    }
    nlohmann::json rows = nlohmann::json::array();
    std::istringstream in(diff.out);
    std::string line;
    while (std::getline(in, line)) {
        line = trim_copy(line);
        if (const auto parsed = parse_added_source_id(line)) {
            found.push_back(*parsed);
            rows.push_back(parsed->first + ":0x" + format_hex(parsed->second));
        }
    }
    cache[sha] = std::move(rows);
    return found;
}

void insert_branch_skip_ids(const std::pair<std::string, std::uint64_t>& parsed, const std::vector<ChaosFunction>& functions,
                            std::unordered_set<std::string>& skip) {
    const std::string token = ascii_lower(parsed.first);
    const std::string hex = format_hex(parsed.second);
    skip.insert(parsed.first + ":0x" + hex);
    skip.insert(token + ":0x" + hex);
    for (const auto& function : functions) {
        if (function.addr != parsed.second) {
            continue;
        }
        const std::string module = ascii_lower(function.module);
        if (module == token || module_short_name(function.module) == token) {
            skip.insert(function.id);
            skip.insert(function.module + ":0x" + hex);
        }
    }
}

bool commits_are_saved(const std::filesystem::path& checkout, const std::filesystem::path& worktree) {
    auto head = git_rev_parse(worktree, "HEAD");
    if (!head) {
        return true;
    }
    const auto contained = git(checkout, {"branch", "--contains", head.value()});
    if (!contained.ok()) {
        return false;
    }
    return !trim_copy(contained.out).empty();
}

}  // namespace

const char* job_status_str(JobStatus status) {
    switch (status) {
    case JobStatus::Queued:
        return "queued";
    case JobStatus::Running:
        return "running";
    case JobStatus::Matched:
        return "matched";
    case JobStatus::Failed:
        return "failed";
    case JobStatus::Timeout:
        return "timeout";
    case JobStatus::NeedsMerge:
        return "needs_merge";
    }
    return "queued";
}

std::optional<JobStatus> parse_job_status(std::string_view text) {
    const std::string lower = ascii_lower(trim_copy(text));
    if (lower == "queued") {
        return JobStatus::Queued;
    }
    if (lower == "running") {
        return JobStatus::Running;
    }
    if (lower == "matched") {
        return JobStatus::Matched;
    }
    if (lower == "failed") {
        return JobStatus::Failed;
    }
    if (lower == "timeout") {
        return JobStatus::Timeout;
    }
    if (lower == "needs_merge" || lower == "needs-merge") {
        return JobStatus::NeedsMerge;
    }
    return std::nullopt;
}

bool job_status_terminal(JobStatus status) {
    return status == JobStatus::Matched || status == JobStatus::Failed || status == JobStatus::Timeout || status == JobStatus::NeedsMerge;
}

bool job_status_holds_function(JobStatus status) {
    return status == JobStatus::Queued || status == JobStatus::Running || status == JobStatus::Matched || status == JobStatus::NeedsMerge;
}

std::vector<std::string> split_csv(std::string_view text) {
    std::vector<std::string> out;
    std::string current;
    for (char ch : text) {
        if (ch == ',') {
            const std::string item = trim_copy(current);
            if (!item.empty()) {
                out.push_back(item);
            }
            current.clear();
        } else {
            current.push_back(ch);
        }
    }
    const std::string item = trim_copy(current);
    if (!item.empty()) {
        out.push_back(item);
    }
    return out;
}

std::optional<std::uint64_t> parse_duration_ms(std::string_view text) {
    const std::string raw = ascii_lower(trim_copy(text));
    if (raw.empty()) {
        return std::nullopt;
    }
    std::size_t index = 0;
    while (index < raw.size() && (std::isdigit(static_cast<unsigned char>(raw[index])) || raw[index] == '.')) {
        ++index;
    }
    if (index == 0) {
        return std::nullopt;
    }
    double value = 0;
    try {
        value = std::stod(raw.substr(0, index));
    } catch (...) {
        return std::nullopt;
    }
    if (value < 0) {
        return std::nullopt;
    }
    const std::string unit = raw.substr(index);
    double ms = 0;
    if (unit.empty() || unit == "s" || unit == "sec" || unit == "secs" || unit == "second" || unit == "seconds") {
        ms = value * 1000.0;
    } else if (unit == "ms" || unit == "msec") {
        ms = value;
    } else if (unit == "m" || unit == "min" || unit == "mins" || unit == "minute" || unit == "minutes") {
        ms = value * 60.0 * 1000.0;
    } else if (unit == "h" || unit == "hr" || unit == "hrs" || unit == "hour" || unit == "hours") {
        ms = value * 60.0 * 60.0 * 1000.0;
    } else if (unit == "d" || unit == "day" || unit == "days") {
        ms = value * 24.0 * 60.0 * 60.0 * 1000.0;
    } else {
        return std::nullopt;
    }
    return static_cast<std::uint64_t>(ms);
}

std::optional<std::uint64_t> parse_until_ms(std::string_view text, std::uint64_t now_ms) {
    if (const auto duration = parse_duration_ms(text)) {
        return now_ms + *duration;
    }
    const std::string raw = trim_copy(text);
    std::tm tm{};
    const char* formats[] = {"%Y-%m-%dT%H:%M:%S", "%Y-%m-%dT%H:%M", "%Y-%m-%d %H:%M:%S", "%Y-%m-%d"};
    for (const char* format : formats) {
        std::istringstream in(raw);
        in >> std::get_time(&tm, format);
        if (!in.fail()) {
            tm.tm_isdst = -1;
            const bool utc = !raw.empty() && (raw.back() == 'Z' || raw.back() == 'z');
#ifdef _WIN32
            const std::time_t when = utc ? _mkgmtime(&tm) : std::mktime(&tm);
#else
            const std::time_t when = utc ? timegm(&tm) : std::mktime(&tm);
#endif
            if (when < 0) {
                return std::nullopt;
            }
            return static_cast<std::uint64_t>(when) * 1000ULL;
        }
        tm = {};
    }
    return std::nullopt;
}

std::string iso_utc_from_ms(std::uint64_t ms) {
    const std::time_t seconds = static_cast<std::time_t>(ms / 1000ULL);
    std::tm tm{};
#ifdef _WIN32
    gmtime_s(&tm, &seconds);
#else
    gmtime_r(&seconds, &tm);
#endif
    char buffer[32];
    std::strftime(buffer, sizeof(buffer), "%Y-%m-%dT%H:%M:%SZ", &tm);
    return buffer;
}

std::string model_from_extra_args(const std::vector<std::string>& extra_args) {
    for (std::size_t index = 0; index < extra_args.size(); ++index) {
        const std::string& arg = extra_args[index];
        if ((arg == "-m" || arg == "--model") && index + 1 < extra_args.size()) {
            return extra_args[index + 1];
        }
        if (starts_with(arg, "--model=")) {
            return arg.substr(8);
        }
        if (starts_with(arg, "-m") && arg.size() > 2 && arg[2] != '-') {
            return arg.substr(2);
        }
    }
    return {};
}

bool module_in_list(std::string_view module, const std::vector<std::string>& list) {
    if (list.empty()) {
        return false;
    }
    const std::string lower = ascii_lower(std::string(module));
    for (const auto& item : list) {
        if (ascii_lower(item) == lower) {
            return true;
        }
    }
    return false;
}

std::vector<const ChaosFunction*> select_queue_functions(const std::vector<ChaosFunction>& functions,
                                                         const std::unordered_map<std::string, std::string>& locked,
                                                         const QueueSelectOptions& options) {
    auto ranked = priority_rank(functions, locked, options.priority, 0);
    std::vector<const ChaosFunction*> out;
    for (const auto* function : ranked) {
        if (!options.modules.empty() && !module_in_list(function->module, options.modules)) {
            continue;
        }
        if (module_in_list(function->module, options.exclude_modules)) {
            continue;
        }
        if (options.exclude_ids.find(function->id) != options.exclude_ids.end()) {
            continue;
        }
        if (options.skip_ids.find(function->id) != options.skip_ids.end() ||
            options.skip_ids.find(function->module + ":0x" + format_hex(function->addr)) != options.skip_ids.end()) {
            continue;
        }
        out.push_back(function);
    }
    return out;
}

std::filesystem::path worktrees_root(const std::filesystem::path& checkout) { return checkout / agent_worktree_dir; }

std::filesystem::path runs_root(const std::filesystem::path& checkout) { return worktrees_root(checkout) / "runs"; }

std::filesystem::path run_dir(const std::filesystem::path& checkout, std::string_view tag) {
    return runs_root(checkout) / sanitize_worktree_slug(tag);
}

std::filesystem::path run_state_path(const std::filesystem::path& checkout, std::string_view tag) { return run_dir(checkout, tag) / "state.json"; }

std::filesystem::path run_stop_path(const std::filesystem::path& checkout, std::string_view tag) { return run_dir(checkout, tag) / "STOP"; }

std::filesystem::path last_run_pointer_path() { return chaos_home() / "last-run.json"; }

std::string sanitize_branch_token(std::string_view text) {
    std::string out;
    for (char raw : text) {
        const auto ch = static_cast<unsigned char>(raw);
        if (std::isalnum(ch) || ch == '-' || ch == '_' || ch == '.') {
            out.push_back(static_cast<char>(ch));
        } else {
            out.push_back('-');
        }
    }
    while (!out.empty() && (out.front() == '-' || out.front() == '.')) {
        out.erase(out.begin());
    }
    while (!out.empty() && (out.back() == '-' || out.back() == '.')) {
        out.pop_back();
    }
    if (out.empty()) {
        return "job";
    }
    return out;
}

std::string job_branch_name(std::string_view tag, const QueueJob& job) {
    std::string leaf = sanitize_branch_token(job.module) + "-0x" + format_hex(job.addr);
    if (job.function_ids.size() > 1) {
        leaf += "-b" + std::to_string(job.function_ids.size());
    }
    return "lagoon/" + sanitize_branch_token(tag) + "/" + leaf;
}

Result<void> write_text_file_retry(const std::filesystem::path& path, std::string_view text) {
    return retry_io([&]() { return write_text_file(path, text); });
}

Result<std::string> read_text_file_retry(const std::filesystem::path& path) {
    return retry_io([&]() { return read_text_file(path); });
}

Result<void> save_run_state(const RunState& state) {
    const auto checkout = path_from_utf8(state.checkout);
    const auto path = run_state_path(checkout, state.tag);
    const auto tmp = path_from_utf8(path_to_utf8(path) + ".tmp");
    auto wrote = write_text_file_retry(tmp, run_state_to_json(state));
    if (!wrote) {
        return wrote;
    }
    for (int attempt = 0; attempt < 12; ++attempt) {
        std::error_code error;
#ifdef _WIN32
        if (MoveFileExW(tmp.wstring().c_str(), path.wstring().c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            return Result<void>::success();
        }
#else
        std::filesystem::rename(tmp, path, error);
        if (!error) {
            return Result<void>::success();
        }
#endif
        std::this_thread::sleep_for(std::chrono::milliseconds(25 * (attempt + 1)));
    }
    return Result<void>::failure("cannot replace " + path_to_utf8(path));
}

Result<RunState> load_run_state(const std::filesystem::path& checkout, std::string_view tag) {
    auto text = read_text_file_retry(run_state_path(checkout, tag));
    if (!text) {
        return Result<RunState>::failure("no run state at " + path_to_utf8(run_state_path(checkout, tag)));
    }
    return run_state_from_json(text.value());
}

Result<void> write_last_run_pointer(const std::filesystem::path& checkout, std::string_view tag) {
    nlohmann::json out = {{"checkout", path_to_utf8(checkout)}, {"tag", std::string(tag)}, {"statePath", path_to_utf8(run_state_path(checkout, tag))}};
    return write_text_file_retry(last_run_pointer_path(), json_escape_dump(out));
}

std::optional<std::pair<std::filesystem::path, std::string>> read_last_run_pointer() {
    auto text = read_text_file_retry(last_run_pointer_path());
    if (!text) {
        return std::nullopt;
    }
    try {
        const auto parsed = nlohmann::json::parse(text.value());
        const auto checkout = parsed.value("checkout", "");
        const auto tag = parsed.value("tag", "");
        if (checkout.empty() || tag.empty()) {
            return std::nullopt;
        }
        return std::make_pair(path_from_utf8(checkout), tag);
    } catch (...) {
        return std::nullopt;
    }
}

Result<std::pair<std::filesystem::path, std::string>> resolve_run_target(const std::filesystem::path* checkout, std::string_view tag) {
    std::filesystem::path resolved_checkout;
    std::string resolved_tag(tag);
    if (checkout != nullptr) {
        resolved_checkout = *checkout;
    }
    if (resolved_checkout.empty() || resolved_tag.empty()) {
        if (const auto last = read_last_run_pointer()) {
            if (resolved_checkout.empty()) {
                resolved_checkout = last->first;
            }
            if (resolved_tag.empty()) {
                resolved_tag = last->second;
            }
        }
    }
    if (resolved_checkout.empty()) {
        if (const auto found = product_env("LOCAL_REPO")) {
            resolved_checkout = path_from_utf8(trim_copy(*found));
        }
    }
    if (resolved_checkout.empty()) {
        resolved_checkout = std::filesystem::current_path();
    }
    if (resolved_tag.empty()) {
        std::error_code error;
        if (std::filesystem::is_directory(runs_root(resolved_checkout), error)) {
            std::filesystem::file_time_type newest{};
            for (const auto& entry : std::filesystem::directory_iterator(runs_root(resolved_checkout), error)) {
                if (!entry.is_directory()) {
                    continue;
                }
                const auto state = entry.path() / "state.json";
                if (!std::filesystem::is_regular_file(state, error)) {
                    continue;
                }
                const auto stamp = std::filesystem::last_write_time(state, error);
                if (resolved_tag.empty() || stamp > newest) {
                    newest = stamp;
                    resolved_tag = path_to_utf8(entry.path().filename());
                }
            }
        }
    }
    if (resolved_tag.empty()) {
        return Result<std::pair<std::filesystem::path, std::string>>::failure("no Lagoon run found; start one with `lagoon run`");
    }
    return std::make_pair(resolved_checkout, resolved_tag);
}

RunCounts count_jobs(const RunState& state) {
    RunCounts counts;
    for (const auto& job : state.jobs) {
        switch (job.status) {
        case JobStatus::Queued:
            ++counts.queued;
            break;
        case JobStatus::Running:
            ++counts.running;
            break;
        case JobStatus::Matched:
            ++counts.matched;
            break;
        case JobStatus::Failed:
            ++counts.failed;
            break;
        case JobStatus::Timeout:
            ++counts.timeout;
            break;
        case JobStatus::NeedsMerge:
            ++counts.needs_merge;
            break;
        }
    }
    return counts;
}

std::string run_state_to_json(const RunState& state) {
    nlohmann::json jobs = nlohmann::json::array();
    for (const auto& job : state.jobs) {
        jobs.push_back(job_to_json(job));
    }
    const auto counts = count_jobs(state);
    nlohmann::json out = {{"version", state.version},
                          {"tag", state.tag},
                          {"status", state.status},
                          {"checkout", state.checkout},
                          {"agent", state.agent},
                          {"mode", state.mode},
                          {"priority", state.priority},
                          {"parallel", state.parallel},
                          {"batch", state.batch},
                          {"maxJobs", state.max_jobs},
                          {"timeoutMs", state.timeout_ms},
                          {"untilMs", state.until_ms},
                          {"headless", state.headless},
                          {"integrate", state.integrate},
                          {"integrateBranch", state.integrate_branch},
                          {"push", state.push},
                          {"modules", state.modules},
                          {"excludeModules", state.exclude_modules},
                          {"excludeIds", state.exclude_ids},
                          {"startedAt", state.started_at},
                          {"updatedAt", state.updated_at},
                          {"supervisorPid", state.supervisor_pid},
                          {"failFast", state.fail_fast},
                          {"pauseReason", state.pause_reason},
                          {"queueHead", state.queue_head},
                          {"counts",
                           {{"queued", counts.queued},
                            {"running", counts.running},
                            {"matched", counts.matched},
                            {"failed", counts.failed},
                            {"timeout", counts.timeout},
                            {"needs_merge", counts.needs_merge}}},
                          {"jobs", std::move(jobs)}};
    return json_escape_dump(out);
}

Result<RunState> run_state_from_json(std::string_view text) {
    try {
        const auto parsed = nlohmann::json::parse(text);
        if (!parsed.is_object()) {
            return Result<RunState>::failure("run state is not an object");
        }
        RunState state;
        state.version = parsed.value("version", 1);
        state.tag = parsed.value("tag", "");
        state.status = parsed.value("status", "running");
        state.checkout = parsed.value("checkout", "");
        state.agent = parsed.value("agent", "");
        state.mode = parsed.value("mode", "run");
        state.priority = parsed.value("priority", "smallest");
        state.parallel = parsed.value("parallel", 1);
        state.batch = parsed.value("batch", 1);
        state.max_jobs = parsed.value("maxJobs", 0);
        state.timeout_ms = parsed.value("timeoutMs", static_cast<std::uint64_t>(0));
        state.until_ms = parsed.value("untilMs", static_cast<std::uint64_t>(0));
        state.headless = parsed.value("headless", true);
        state.integrate = parsed.value("integrate", false);
        state.integrate_branch = parsed.value("integrateBranch", "");
        state.push = parsed.value("push", false);
        if (parsed.contains("modules") && parsed.at("modules").is_array()) {
            for (const auto& item : parsed.at("modules")) {
                if (item.is_string()) {
                    state.modules.push_back(item.get<std::string>());
                }
            }
        }
        if (parsed.contains("excludeModules") && parsed.at("excludeModules").is_array()) {
            for (const auto& item : parsed.at("excludeModules")) {
                if (item.is_string()) {
                    state.exclude_modules.push_back(item.get<std::string>());
                }
            }
        }
        if (parsed.contains("excludeIds") && parsed.at("excludeIds").is_array()) {
            for (const auto& item : parsed.at("excludeIds")) {
                if (item.is_string()) {
                    state.exclude_ids.push_back(item.get<std::string>());
                }
            }
        }
        state.started_at = parsed.value("startedAt", static_cast<std::uint64_t>(0));
        state.updated_at = parsed.value("updatedAt", static_cast<std::uint64_t>(0));
        state.supervisor_pid = parsed.value("supervisorPid", static_cast<std::uint64_t>(0));
        state.fail_fast = parsed.value("failFast", 3);
        state.pause_reason = parsed.value("pauseReason", "");
        if (parsed.contains("queueHead") && parsed.at("queueHead").is_array()) {
            for (const auto& item : parsed.at("queueHead")) {
                if (item.is_string()) {
                    state.queue_head.push_back(item.get<std::string>());
                }
            }
        }
        if (parsed.contains("jobs") && parsed.at("jobs").is_array()) {
            for (const auto& item : parsed.at("jobs")) {
                if (item.is_object()) {
                    state.jobs.push_back(job_from_json(item));
                }
            }
        }
        return state;
    } catch (const std::exception& error) {
        return Result<RunState>::failure(std::string("parse run state: ") + error.what());
    }
}

std::string status_to_json(const RunState& state, std::uint64_t now_ms) {
    const auto counts = count_jobs(state);
    const std::uint64_t elapsed = state.started_at == 0 || now_ms < state.started_at ? 0 : now_ms - state.started_at;
    const double hours = elapsed == 0 ? 0.0 : static_cast<double>(elapsed) / 3600000.0;
    const double rate = hours <= 0.0 ? 0.0 : static_cast<double>(counts.matched) / hours;
    nlohmann::json running = nlohmann::json::array();
    nlohmann::json recent = nlohmann::json::array();
    nlohmann::json errors = nlohmann::json::array();
    nlohmann::json queue_head = nlohmann::json::array();
    std::vector<const QueueJob*> matched;
    for (const auto& job : state.jobs) {
        if (job.status == JobStatus::Running) {
            nlohmann::json row = job_to_json(job);
            row["elapsedMs"] = job.started_at == 0 || now_ms < job.started_at ? 0 : now_ms - job.started_at;
            row["alive"] = process_is_running(job.pid);
            running.push_back(std::move(row));
        }
        if (job.status == JobStatus::Matched || job.status == JobStatus::NeedsMerge) {
            matched.push_back(&job);
        }
        if (!job.error.empty()) {
            nlohmann::json row = {{"id", job.id}, {"status", job_status_str(job.status)}, {"error", job.error}};
            if (!job.log_path.empty() && (job.status == JobStatus::Failed || job.status == JobStatus::Timeout || job.status == JobStatus::NeedsMerge)) {
                row["logTail"] = log_tail(path_from_utf8(job.log_path), 20);
            }
            errors.push_back(std::move(row));
        }
        if (job.status == JobStatus::Queued && queue_head.size() < 8) {
            queue_head.push_back({{"id", job.id}, {"ids", job.function_ids}, {"function", job.function}});
        }
    }
    if (queue_head.empty()) {
        for (const auto& id : state.queue_head) {
            if (queue_head.size() >= 8) {
                break;
            }
            queue_head.push_back({{"id", id}});
        }
    }
    std::sort(matched.begin(), matched.end(), [](const QueueJob* lhs, const QueueJob* rhs) { return lhs->ended_at > rhs->ended_at; });
    for (std::size_t index = 0; index < matched.size() && index < 8; ++index) {
        recent.push_back({{"id", matched[index]->id},
                          {"ids", matched[index]->function_ids},
                          {"function", matched[index]->function},
                          {"commit", matched[index]->commit},
                          {"branch", matched[index]->branch},
                          {"status", job_status_str(matched[index]->status)}});
    }
    nlohmann::json out = {{"tag", state.tag},
                          {"status", state.status},
                          {"checkout", state.checkout},
                          {"agent", state.agent},
                          {"priority", state.priority},
                          {"parallel", state.parallel},
                          {"elapsedMs", elapsed},
                          {"supervisorPid", state.supervisor_pid},
                          {"supervisorAlive", process_is_running(state.supervisor_pid)},
                          {"counts",
                           {{"queued", counts.queued},
                            {"running", counts.running},
                            {"matched", counts.matched},
                            {"failed", counts.failed},
                            {"timeout", counts.timeout},
                            {"needs_merge", counts.needs_merge}}},
                          {"matchesPerHour", rate},
                          {"running", std::move(running)},
                          {"recentMatches", std::move(recent)},
                          {"queueHead", std::move(queue_head)},
                          {"errors", std::move(errors)},
                          {"pauseReason", state.pause_reason},
                          {"statePath", path_to_utf8(run_state_path(path_from_utf8(state.checkout), state.tag))}};
    return json_escape_dump(out);
}

std::string jobs_to_json(const RunState& state) {
    nlohmann::json jobs = nlohmann::json::array();
    for (const auto& job : state.jobs) {
        jobs.push_back(job_to_json(job));
    }
    nlohmann::json out = {{"tag", state.tag}, {"jobs", std::move(jobs)}};
    return json_escape_dump(out);
}

std::string format_status_text(const RunState& state, std::uint64_t now_ms) {
    const auto counts = count_jobs(state);
    const std::uint64_t elapsed = state.started_at == 0 || now_ms < state.started_at ? 0 : now_ms - state.started_at;
    std::ostringstream out;
    out << "tag:        " << state.tag << "\n";
    out << "status:     " << state.status << "\n";
    out << "agent:      " << state.agent << "\n";
    out << "priority:   " << state.priority << "\n";
    out << "parallel:   " << state.parallel << "\n";
    out << "elapsed:    " << (elapsed / 1000ULL) << "s\n";
    out << "running:    " << counts.running << "\n";
    out << "matched:    " << counts.matched << "\n";
    out << "failed:     " << counts.failed << "\n";
    out << "timeout:    " << counts.timeout << "\n";
    out << "needs_merge:" << counts.needs_merge << "\n";
    out << "queued:     " << counts.queued << "\n";
    if (!state.pause_reason.empty()) {
        out << "pause:      " << state.pause_reason << "\n";
    }
    for (const auto& job : state.jobs) {
        if (job.status != JobStatus::Failed && job.status != JobStatus::Timeout && job.status != JobStatus::NeedsMerge) {
            continue;
        }
        if (!job.error.empty()) {
            out << "error " << job.id << ": " << job.error << "\n";
        }
        if (job.log_path.empty()) {
            continue;
        }
        const std::string tail = log_tail(path_from_utf8(job.log_path), 12);
        if (tail.empty()) {
            continue;
        }
        out << "log " << job.id << ":\n" << tail;
        if (tail.back() != '\n') {
            out << "\n";
        }
    }
    for (const auto& job : state.jobs) {
        if (job.status != JobStatus::Running) {
            continue;
        }
        const std::uint64_t job_elapsed = job.started_at == 0 || now_ms < job.started_at ? 0 : now_ms - job.started_at;
        out << "  " << job.id << "  " << job.function << "  pid=" << job.pid << "  " << (job_elapsed / 1000ULL) << "s  " << job.worktree << "\n";
    }
    return out.str();
}

std::string format_jobs_text(const RunState& state) {
    std::ostringstream out;
    for (const auto& job : state.jobs) {
        out << job.id << "  " << job_status_str(job.status) << "  " << job.function << "  " << job.module << "  " << job.branch << "  " << job.commit
            << "\n";
    }
    return out.str();
}

std::string module_short_name(std::string_view module) {
    std::string text = ascii_lower(std::string(module));
    const auto dot = text.find('.');
    if (dot != std::string::npos) {
        text = text.substr(0, dot);
    }
    return text;
}

std::optional<std::pair<std::string, std::uint64_t>> parse_branch_module_addr(std::string_view branch) { return parse_branch_leaf(branch); }

std::vector<std::string> configured_branch_prefixes() {
    auto prefixes = load_user_config(chaos_home() / "config.toml").queue_branch_prefixes;
    if (prefixes.empty()) {
        prefixes.emplace_back("lagoon");
    }
    return prefixes;
}

std::unordered_set<std::string> collect_skip_function_ids(const std::filesystem::path& checkout, const RunState* current,
                                                         const std::vector<ChaosFunction>& functions, bool retry_failed) {
    std::unordered_set<std::string> skip;
    if (current != nullptr) {
        add_ids_from_state(*current, skip, false, retry_failed);
        if (!retry_failed) {
            for (const auto& job : current->jobs) {
                if (job.released) {
                    continue;
                }
                if (job.status == JobStatus::Failed || job.status == JobStatus::Timeout) {
                    for (const auto& id : job.function_ids) {
                        skip.insert(id);
                    }
                }
            }
        }
    }
    std::error_code error;
    if (std::filesystem::is_directory(runs_root(checkout), error)) {
        for (const auto& entry : std::filesystem::directory_iterator(runs_root(checkout), error)) {
            auto loaded = load_run_state(checkout, path_to_utf8(entry.path().filename()));
            if (!loaded) {
                continue;
            }
            if (current != nullptr && loaded.value().tag == current->tag) {
                continue;
            }
            add_ids_from_state(loaded.value(), skip, false, retry_failed);
        }
    }
    const auto config = load_user_config(chaos_home() / "config.toml");
    nlohmann::json scan_cache = config.queue_branch_scan_files ? load_branch_scan_cache(checkout) : nlohmann::json::object();
    bool scan_cache_dirty = false;
    for (const auto& prefix : configured_branch_prefixes()) {
        const std::string clean = trim_copy(prefix);
        if (clean.empty()) {
            continue;
        }
        const auto branches = git(checkout, {"for-each-ref", "--format=%(refname:short)", "refs/heads/" + clean});
        if (!branches.ok()) {
            continue;
        }
        std::istringstream in(branches.out);
        std::string line;
        while (std::getline(in, line)) {
            line = trim_copy(line);
            if (line.empty()) {
                continue;
            }
            if (const auto parsed = parse_branch_leaf(line)) {
                insert_branch_skip_ids(*parsed, functions, skip);
                continue;
            }
            if (!config.queue_branch_scan_files) {
                continue;
            }
            const auto before = scan_cache.size();
            for (const auto& parsed : scan_branch_added_ids(checkout, line, scan_cache)) {
                insert_branch_skip_ids(parsed, functions, skip);
            }
            if (scan_cache.size() != before) {
                scan_cache_dirty = true;
            }
        }
    }
    if (scan_cache_dirty) {
        save_branch_scan_cache(checkout, scan_cache);
    }
    return skip;
}

Result<std::string> git_rev_parse(const std::filesystem::path& repo, std::string_view rev) {
    const auto ran = git(repo, {"rev-parse", std::string(rev)});
    if (!ran.ok()) {
        return Result<std::string>::failure("git rev-parse " + std::string(rev) + " failed in " + path_to_utf8(repo));
    }
    return trim_copy(ran.out);
}

std::vector<std::string> worktree_ignore_paths(const std::filesystem::path& checkout, const ProjectConfig& project) {
    std::vector<std::string> ignores = {".grok", ".lagoon-worktrees"};
    const auto resolved = ProjectConfig::resolve_for_prompt(project, &checkout);
    if (resolved.worktree_links) {
        ignores.insert(ignores.end(), resolved.worktree_links->begin(), resolved.worktree_links->end());
    } else {
        ignores.emplace_back("extracted");
        ignores.emplace_back("build");
    }
    for (const auto& copy : configured_worktree_copies(checkout)) {
        ignores.push_back(copy);
    }
    return ignores;
}

namespace {

std::string porcelain_path(std::string line) {
    line = trim_copy(std::move(line));
    if (line.size() < 4) {
        return line;
    }
    std::string path = trim_copy(line.substr(3));
    const auto arrow = path.find(" -> ");
    if (arrow != std::string::npos) {
        path = trim_copy(path.substr(arrow + 4));
    }
    if (path.size() >= 2 && path.front() == '"' && path.back() == '"') {
        path = path.substr(1, path.size() - 2);
    }
    for (char& ch : path) {
        if (ch == '\\') {
            ch = '/';
        }
    }
    while (!path.empty() && path.back() == '/') {
        path.pop_back();
    }
    return path;
}

bool path_is_ignored(std::string_view path, const std::vector<std::string>& ignore_paths) {
    for (auto ignore : ignore_paths) {
        ignore = trim_copy(ignore);
        for (char& ch : ignore) {
            if (ch == '\\') {
                ch = '/';
            }
        }
        while (!ignore.empty() && ignore.back() == '/') {
            ignore.pop_back();
        }
        if (ignore.empty()) {
            continue;
        }
        if (path == ignore || starts_with(std::string(path), ignore + "/")) {
            return true;
        }
    }
    return false;
}

}  // namespace

bool git_worktree_dirty(const std::filesystem::path& worktree, const std::vector<std::string>& ignore_paths) {
    const auto ran = git(worktree, {"status", "--porcelain"});
    if (!ran.ok()) {
        return true;
    }
    std::istringstream in(ran.out);
    std::string line;
    while (std::getline(in, line)) {
        if (trim_copy(line).empty()) {
            continue;
        }
        if (path_is_ignored(porcelain_path(line), ignore_paths)) {
            continue;
        }
        return true;
    }
    return false;
}

Result<std::vector<std::string>> git_new_commits(const std::filesystem::path& worktree, std::string_view start_sha) {
    std::vector<std::string> args = {"rev-list", "--reverse"};
    if (!start_sha.empty()) {
        args.push_back(std::string(start_sha) + "..HEAD");
    } else {
        args.push_back("HEAD");
    }
    const auto ran = git(worktree, args);
    if (!ran.ok()) {
        return Result<std::vector<std::string>>::failure("git rev-list failed in " + path_to_utf8(worktree));
    }
    std::vector<std::string> commits;
    std::istringstream in(ran.out);
    std::string line;
    while (std::getline(in, line)) {
        line = trim_copy(line);
        if (!line.empty()) {
            commits.push_back(line);
        }
    }
    return commits;
}

namespace {

Result<void> ensure_named_branch(const std::filesystem::path& repo, std::string_view branch, std::string_view commit) {
    const auto exists = git(repo, {"show-ref", "--verify", "--quiet", "refs/heads/" + std::string(branch)});
    if (exists.ok()) {
        const auto current = git_rev_parse(repo, std::string(branch));
        if (current && current.value() == commit) {
            return Result<void>::success();
        }
        const auto ancestor = git(repo, {"merge-base", "--is-ancestor", current ? current.value() : std::string(branch), std::string(commit)});
        if (!ancestor.ok()) {
            return Result<void>::failure("branch " + std::string(branch) + " exists and is not a fast-forward");
        }
    }
    const auto updated = git(repo, {"branch", "-f", std::string(branch), std::string(commit)});
    if (!updated.ok()) {
        const auto created = git(repo, {"branch", std::string(branch), std::string(commit)});
        if (!created.ok()) {
            return Result<void>::failure("cannot save branch " + std::string(branch));
        }
    }
    return Result<void>::success();
}

Result<std::filesystem::path> ensure_integrate_worktree(const std::filesystem::path& checkout, std::string_view tag, std::string_view branch) {
    const auto path = worktrees_root(checkout) / ("integrate-" + sanitize_worktree_slug(tag));
    std::error_code error;
    if (std::filesystem::is_directory(path, error)) {
        const auto current = git(path, {"rev-parse", "--abbrev-ref", "HEAD"});
        if (current.ok() && trim_copy(current.out) == branch) {
            return path;
        }
        const auto switched = git(path, {"checkout", std::string(branch)});
        if (!switched.ok()) {
            return Result<std::filesystem::path>::failure("cannot checkout integrate branch " + std::string(branch));
        }
        return path;
    }
    std::filesystem::create_directories(worktrees_root(checkout), error);
    const auto exists = git(checkout, {"show-ref", "--verify", "--quiet", "refs/heads/" + std::string(branch)});
    CommandOutput added;
    if (exists.ok()) {
        added = git(checkout, {"worktree", "add", path_to_utf8(path), std::string(branch)});
    } else {
        added = git(checkout, {"worktree", "add", "-b", std::string(branch), path_to_utf8(path)});
    }
    if (!added.ok()) {
        return Result<std::filesystem::path>::failure("cannot create integrate worktree for " + std::string(branch));
    }
    return path;
}

struct VerifyRun {
    bool ok = true;
    std::string command;
    std::string output;
    int status = 0;
};

std::string tail_lines(std::string_view text, std::size_t lines) {
    std::vector<std::string> rows;
    std::istringstream in{std::string(text)};
    std::string line;
    while (std::getline(in, line)) {
        rows.push_back(line);
    }
    const std::size_t start = rows.size() > lines ? rows.size() - lines : 0;
    std::string out;
    for (std::size_t index = start; index < rows.size(); ++index) {
        out += rows[index];
        out.push_back('\n');
    }
    return out;
}

void append_job_log(const QueueJob& job, std::string_view text) {
    if (job.log_path.empty() || text.empty()) {
        return;
    }
    const auto path = path_from_utf8(job.log_path);
    std::error_code error;
    if (path.has_parent_path()) {
        std::filesystem::create_directories(path.parent_path(), error);
    }
    std::string existing;
    if (auto current = read_text_file_retry(path)) {
        existing = current.value();
    }
    if (!existing.empty() && existing.back() != '\n') {
        existing.push_back('\n');
    }
    existing.append(text);
    if (!existing.empty() && existing.back() != '\n') {
        existing.push_back('\n');
    }
    (void)write_text_file_retry(path, existing);
}

ChaosFunction function_from_job(const QueueJob& job, const std::vector<ChaosFunction>& functions) {
    ChaosFunction function;
    function.id = job.function_ids.empty() ? job.function : job.function_ids.front();
    function.name = job.function;
    function.module = job.module;
    function.addr = job.addr;
    function.size = job.size;
    for (const auto& candidate : functions) {
        if (candidate.id == function.id || (candidate.addr == job.addr && (candidate.module == job.module || module_short_name(candidate.module) == module_short_name(job.module)))) {
            return candidate;
        }
    }
    return function;
}

VerifyRun verify_job(const std::filesystem::path& worktree, const ProjectConfig& project, const QueueJob& job,
                     const std::vector<ChaosFunction>& functions = {}) {
    VerifyRun result;
    if (!project.verify_command || trim_copy(*project.verify_command).empty()) {
        return result;
    }
    const ChaosFunction function = function_from_job(job, functions);
    const std::string slice = resolve_slice_source(&worktree, function);
    result.command = fill_verify_command(*project.verify_command, project, function, slice);
    CommandOutput ran;
    if (command_needs_shell(result.command)) {
        ran = run_shell_command(result.command, &worktree, false);
    } else {
        const auto argv = split_command_argv(result.command);
        if (argv.empty()) {
            result.ok = false;
            result.status = 1;
            result.output = "verify command is empty after substitution";
            return result;
        }
        std::vector<std::string> args(argv.begin() + 1, argv.end());
        auto program = path_from_utf8(argv.front());
        if (program.is_relative()) {
            const auto local = worktree / program;
            std::error_code error;
            if (std::filesystem::exists(local, error)) {
                program = local;
            }
        }
#ifdef _WIN32
        const std::string ext = ascii_lower(path_to_utf8(program.extension()));
        if (ext == ".cmd" || ext == ".bat") {
            // CreateProcess cannot run a batch file. cmd receives the already
            // substituted argv, so < and > are not redirection.
            std::string inner = "\"" + path_to_utf8(program) + "\"";
            for (const auto& arg : args) {
                inner += " \"" + arg + "\"";
            }
            ran = run_shell_command(inner, &worktree, false);
        } else {
            ran = run_command(program, args, &worktree, false);
        }
#else
        ran = run_command(program, args, &worktree, false);
#endif
    }
    result.status = ran.status;
    result.ok = ran.ok();
    result.output = ran.out;
    if (!ran.err.empty()) {
        if (!result.output.empty() && result.output.back() != '\n') {
            result.output.push_back('\n');
        }
        result.output += ran.err;
    }
    return result;
}

std::string verify_failure_text(std::string_view prefix, const VerifyRun& verified) {
    std::string error = std::string(prefix) + ": " + verified.command;
    const std::string tail = tail_lines(verified.output, 20);
    if (!tail.empty()) {
        error.push_back('\n');
        error += trim_end_copy(tail);
    }
    return error;
}

void log_verify_failure(const QueueJob& job, const VerifyRun& verified) {
    std::string text = "verify command: " + verified.command + "\n";
    text += "verify exit: " + std::to_string(verified.status) + "\n";
    const std::string tail = tail_lines(verified.output, 20);
    if (!tail.empty()) {
        text += tail;
    }
    append_job_log(job, text);
}

}  // namespace

Result<CollectResult> collect_job_result(const std::filesystem::path& checkout, QueueJob& job, const ProjectConfig& project, std::string_view run_tag,
                                         std::string_view integrate_branch, bool push) {
    CollectResult result;
    if (job.worktree.empty()) {
        result.status = JobStatus::Failed;
        result.error = "job has no worktree";
        return result;
    }
    const auto worktree = path_from_utf8(job.worktree);
    std::error_code error;
    if (!std::filesystem::is_directory(worktree, error)) {
        result.status = JobStatus::Failed;
        result.error = "worktree missing: " + job.worktree;
        return result;
    }
    const auto ignores = worktree_ignore_paths(checkout, project);
    result.dirty = git_worktree_dirty(worktree, ignores);
    auto commits = git_new_commits(worktree, job.start_sha);
    if (!commits) {
        result.status = JobStatus::Failed;
        result.error = commits.message();
        return result;
    }
    if (commits.value().empty()) {
        const std::string current = snapshot_worktree_baseline(worktree, ignores);
        const bool unchanged = !job.baseline.empty() && current == job.baseline;
        const std::uint64_t elapsed = job.started_at != 0 && job.ended_at >= job.started_at ? job.ended_at - job.started_at : 0;
        const bool quick_fail = job.exit_code != 0 && elapsed > 0 && elapsed <= queue_quick_fail_ms && unchanged;
        if (unchanged || quick_fail || !result.dirty) {
            result.status = JobStatus::Failed;
            result.error = unchanged || quick_fail ? "no new commits and no changes beyond the prepared slice" : "no new commits";
            return result;
        }
        result.status = JobStatus::NeedsMerge;
        result.error = "uncommitted changes and no new commits";
        return result;
    }
    auto head = git_rev_parse(worktree, "HEAD");
    if (!head) {
        result.status = JobStatus::Failed;
        result.error = head.message();
        return result;
    }
    job.commit = head.value();
    result.commit = head.value();
    if (job.branch.empty()) {
        job.branch = job_branch_name("run", job);
    }
    auto saved = ensure_named_branch(checkout, job.branch, job.commit);
    if (!saved) {
        result.status = JobStatus::NeedsMerge;
        result.branch = job.branch;
        result.error = saved.message();
        return result;
    }
    result.branch = job.branch;
    const auto verified = verify_job(worktree, project, job);
    if (!verified.ok) {
        log_verify_failure(job, verified);
        result.status = JobStatus::NeedsMerge;
        result.error = verify_failure_text("verify failed", verified);
        return result;
    }
    if (!integrate_branch.empty()) {
        const std::string integrate_tag = run_tag.empty() ? std::string("run") : std::string(run_tag);
        auto integrate = ensure_integrate_worktree(checkout, integrate_tag, integrate_branch);
        if (!integrate) {
            result.status = JobStatus::NeedsMerge;
            result.error = integrate.message();
            return result;
        }
        const auto before = git_rev_parse(integrate.value(), "HEAD");
        bool pick_ok = true;
        for (const auto& commit : commits.value()) {
            const auto picked = git(integrate.value(), {"cherry-pick", "--allow-empty", commit});
            if (!picked.ok()) {
                pick_ok = false;
                break;
            }
        }
        if (!pick_ok) {
            (void)git(integrate.value(), {"cherry-pick", "--abort"});
            if (before) {
                (void)git(integrate.value(), {"reset", "--hard", before.value()});
            }
            result.status = JobStatus::NeedsMerge;
            result.error = "cherry-pick conflict onto " + std::string(integrate_branch);
            return result;
        }
        const auto integrate_verified = verify_job(integrate.value(), project, job);
        if (!integrate_verified.ok) {
            log_verify_failure(job, integrate_verified);
            if (before) {
                (void)git(integrate.value(), {"reset", "--hard", before.value()});
            }
            result.status = JobStatus::NeedsMerge;
            result.error = verify_failure_text("verify failed on integrate branch", integrate_verified);
            return result;
        }
    }
    if (push) {
        const auto pushed = git(checkout, {"push", "origin", job.branch});
        if (!pushed.ok()) {
            result.status = JobStatus::NeedsMerge;
            result.error = "push failed for " + job.branch;
            return result;
        }
        if (!integrate_branch.empty()) {
            const auto pushed_integrate = git(checkout, {"push", "origin", std::string(integrate_branch)});
            if (!pushed_integrate.ok()) {
                result.status = JobStatus::NeedsMerge;
                result.error = "push failed for " + std::string(integrate_branch);
                return result;
            }
        }
    }
    result.status = result.dirty ? JobStatus::NeedsMerge : JobStatus::Matched;
    if (result.dirty) {
        result.error = "matched commits saved, but worktree still has uncommitted changes";
    }
    return result;
}

Result<void> request_stop(const std::filesystem::path& checkout, std::string_view tag, bool now) {
    const auto dir = run_dir(checkout, tag);
    std::error_code error;
    std::filesystem::create_directories(dir, error);
    return write_text_file_retry(run_stop_path(checkout, tag), now ? "now\n" : "graceful\n");
}

std::optional<std::string> read_stop_request(const std::filesystem::path& checkout, std::string_view tag) {
    auto text = read_text_file_retry(run_stop_path(checkout, tag));
    if (!text) {
        return std::nullopt;
    }
    return trim_copy(text.value());
}

void clear_stop_request(const std::filesystem::path& checkout, std::string_view tag) {
    std::error_code error;
    std::filesystem::remove(run_stop_path(checkout, tag), error);
}

Result<CleanReport> clean_finished_worktrees(const std::filesystem::path& checkout, bool dry_run) {
    CleanReport report;
    std::unordered_set<std::string> live;
    std::error_code error;
    if (std::filesystem::is_directory(runs_root(checkout), error)) {
        for (const auto& entry : std::filesystem::directory_iterator(runs_root(checkout), error)) {
            auto loaded = load_run_state(checkout, path_to_utf8(entry.path().filename()));
            if (!loaded) {
                continue;
            }
            for (const auto& job : loaded.value().jobs) {
                if (job.status == JobStatus::Running || job.status == JobStatus::Queued || job.status == JobStatus::NeedsMerge) {
                    if (!job.worktree.empty()) {
                        live.insert(job.worktree);
                    }
                }
                if ((job.status == JobStatus::Matched || job.status == JobStatus::NeedsMerge) && job.worktree.empty() == false) {
                    const auto worktree = path_from_utf8(job.worktree);
                    if (std::filesystem::is_directory(worktree, error) && !commits_are_saved(checkout, worktree)) {
                        live.insert(job.worktree);
                    }
                }
            }
        }
    }
    if (!std::filesystem::is_directory(worktrees_root(checkout), error)) {
        return report;
    }
    ProjectConfig project;
    if (const auto local = ProjectConfig::load_from_local_repo(checkout)) {
        project = *local;
    }
    const auto ignores = worktree_ignore_paths(checkout, project);
    for (const auto& entry : std::filesystem::directory_iterator(worktrees_root(checkout), error)) {
        if (!entry.is_directory()) {
            continue;
        }
        const auto name = path_to_utf8(entry.path().filename());
        if (name == "runs" || starts_with(name, "integrate-")) {
            continue;
        }
        const std::string shown = path_to_utf8(entry.path());
        if (live.find(shown) != live.end()) {
            report.kept.push_back(shown + " (in use)");
            continue;
        }
        if (git_worktree_dirty(entry.path(), ignores)) {
            report.kept.push_back(shown + " (dirty)");
            continue;
        }
        if (!commits_are_saved(checkout, entry.path())) {
            report.kept.push_back(shown + " (unsaved commits)");
            continue;
        }
        if (dry_run) {
            report.removed.push_back(shown);
            continue;
        }
        bool removed = false;
        for (int attempt = 0; attempt < 8; ++attempt) {
            const auto ran = git(checkout, {"worktree", "remove", "--force", shown});
            if (ran.ok()) {
                removed = true;
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(50 * (attempt + 1)));
        }
        if (removed) {
            report.removed.push_back(shown);
        } else {
            report.kept.push_back(shown + " (remove failed)");
        }
    }
    (void)git(checkout, {"worktree", "prune"});
    return report;
}

std::string log_tail(const std::filesystem::path& path, std::size_t lines) {
    auto text = read_text_file_retry(path);
    if (!text || text.value().empty() || lines == 0) {
        return {};
    }
    std::vector<std::string> rows;
    std::istringstream in(text.value());
    std::string line;
    while (std::getline(in, line)) {
        rows.push_back(line);
    }
    const std::size_t start = rows.size() > lines ? rows.size() - lines : 0;
    std::string out;
    for (std::size_t index = start; index < rows.size(); ++index) {
        out += rows[index];
        out.push_back('\n');
    }
    return out;
}

Result<ReleaseReport> release_held_jobs(const std::filesystem::path& checkout, std::string_view tag, std::string_view status,
                                        const std::vector<std::string>& ids) {
    auto loaded = load_run_state(checkout, tag);
    if (!loaded) {
        return Result<ReleaseReport>::failure(loaded.message());
    }
    RunState state = std::move(loaded.value());
    if (state.supervisor_pid != 0 && process_is_running(state.supervisor_pid)) {
        return Result<ReleaseReport>::failure("run " + state.tag + " is still active; stop it before releasing held functions");
    }
    const std::string want = status.empty() ? "needs_merge" : ascii_lower(trim_copy(status));
    const auto parsed = parse_job_status(want);
    if (!parsed && want != "all") {
        return Result<ReleaseReport>::failure("unknown --status: " + std::string(status));
    }
    std::unordered_set<std::string> wanted(ids.begin(), ids.end());
    ReleaseReport report;
    for (auto& job : state.jobs) {
        const bool id_match = wanted.empty() || wanted.find(job.id) != wanted.end() ||
                              std::any_of(job.function_ids.begin(), job.function_ids.end(), [&](const std::string& id) { return wanted.find(id) != wanted.end(); });
        const bool status_match = want == "all" || (parsed && job.status == *parsed);
        if (!id_match || (!wanted.empty() && !ids.empty() && !status.empty() && !status_match) || (wanted.empty() && !status_match)) {
            report.kept.push_back(job.id);
            continue;
        }
        if (job.status == JobStatus::Running || job.status == JobStatus::Queued) {
            report.kept.push_back(job.id);
            continue;
        }
        job.released = true;
        if (job.status == JobStatus::NeedsMerge) {
            job.status = JobStatus::Failed;
        }
        if (job.error.empty()) {
            job.error = "released";
        }
        report.released.push_back(job.id);
    }
    auto saved = save_run_state(state);
    if (!saved) {
        return Result<ReleaseReport>::failure(saved.message());
    }
    return report;
}

Result<std::filesystem::path> verify_worktree_for_job(const std::filesystem::path& checkout, std::string_view tag, const QueueJob& job) {
    std::error_code error;
    if (!job.worktree.empty()) {
        const auto worktree = path_from_utf8(job.worktree);
        if (std::filesystem::is_directory(worktree, error)) {
            if (job.commit.empty()) {
                return worktree;
            }
            auto head = git_rev_parse(worktree, "HEAD");
            if (head && head.value() == job.commit) {
                return worktree;
            }
        }
    }
    if (job.commit.empty() && job.branch.empty()) {
        return Result<std::filesystem::path>::failure("job " + job.id + " has no worktree or commit");
    }
    const auto path = worktrees_root(checkout) / ("verify-" + sanitize_worktree_slug(std::string(tag)) + "-" + sanitize_worktree_slug(job.id));
    const std::string rev = !job.commit.empty() ? job.commit : job.branch;
    if (std::filesystem::is_directory(path, error)) {
        auto head = git_rev_parse(path, "HEAD");
        if (!head || head.value() != rev) {
            const auto switched = git(path, {"checkout", "--detach", rev});
            if (!switched.ok()) {
                return Result<std::filesystem::path>::failure("cannot check out " + job.id + " for verify");
            }
        }
        return path;
    }
    std::filesystem::create_directories(worktrees_root(checkout), error);
    const auto added = git(checkout, {"worktree", "add", "--detach", path_to_utf8(path), rev});
    if (!added.ok()) {
        return Result<std::filesystem::path>::failure("cannot open worktree for " + job.id);
    }
    return path;
}

Result<VerifyReport> reverify_needs_merge_jobs(const std::filesystem::path& checkout, std::string_view tag, const ProjectConfig& project,
                                               const std::vector<ChaosFunction>& functions) {
    auto loaded = load_run_state(checkout, tag);
    if (!loaded) {
        return Result<VerifyReport>::failure(loaded.message());
    }
    RunState state = std::move(loaded.value());
    if (state.supervisor_pid != 0 && process_is_running(state.supervisor_pid)) {
        return Result<VerifyReport>::failure("run " + state.tag + " is still active; stop it before re-verifying");
    }
    if (!project.verify_command || trim_copy(*project.verify_command).empty()) {
        return Result<VerifyReport>::failure("verifyCommand is not set");
    }
    VerifyReport report;
    for (auto& job : state.jobs) {
        if (job.status != JobStatus::NeedsMerge || job.commit.empty()) {
            report.skipped.push_back(job.id);
            continue;
        }
        auto worktree = verify_worktree_for_job(checkout, tag, job);
        if (!worktree) {
            job.error = worktree.message();
            report.failed.push_back(job.id);
            continue;
        }
        const auto verified = verify_job(worktree.value(), project, job, functions);
        if (!verified.ok) {
            log_verify_failure(job, verified);
            job.error = verify_failure_text("verify failed", verified);
            report.failed.push_back(job.id);
            continue;
        }
        job.status = JobStatus::Matched;
        job.error.clear();
        job.released = false;
        append_job_log(job, "verify passed: " + verified.command);
        report.matched.push_back(job.id);
    }
    auto saved = save_run_state(state);
    if (!saved) {
        return Result<VerifyReport>::failure(saved.message());
    }
    return report;
}

std::optional<QueueJob*> find_job(RunState& state, std::string_view id) {
    for (auto& job : state.jobs) {
        if (job.id == id) {
            return &job;
        }
    }
    return std::nullopt;
}

std::optional<const QueueJob*> find_job(const RunState& state, std::string_view id) {
    for (const auto& job : state.jobs) {
        if (job.id == id) {
            return &job;
        }
    }
    return std::nullopt;
}

}  // namespace chaos
