#include "chaos/launch.hpp"

#include "chaos/templates.hpp"
#include "chaos/util.hpp"

#include <nlohmann/json.hpp>
#include <toml++/toml.hpp>

#include <algorithm>
#include <chrono>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <unordered_set>

#ifndef _WIN32
#include <fcntl.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace chaos {
namespace {

std::string shell_path(const std::filesystem::path& path) {
    std::string text = path_to_utf8(path);
    for (char& ch : text) {
        if (ch == '\\') {
            ch = '/';
        }
    }
    return text;
}

std::string shell_single_quote(std::string_view text) {
    std::string out = "'";
    for (char ch : text) {
        if (ch == '\'') {
            out += "'\\''";
        } else {
            out.push_back(ch);
        }
    }
    out.push_back('\'');
    return out;
}

std::string powershell_single_quote(std::string_view text) {
    std::string out = "'";
    for (char ch : text) {
        if (ch == '\'') {
            out += "''";
        } else {
            out.push_back(ch);
        }
    }
    out.push_back('\'');
    return out;
}

bool arg_present(const std::vector<std::string>& args, std::string_view flag) {
    for (const auto& arg : args) {
        if (arg == flag) {
            return true;
        }
    }
    return false;
}

std::filesystem::path git_program() {
    if (const auto found = which_cmd("git")) {
        return *found;
    }
    return path_from_utf8("git");
}

bool is_git_work_tree(const std::filesystem::path& path) {
    const auto ran = run_command(git_program(), {"-C", path_to_utf8(path), "rev-parse", "--is-inside-work-tree"}, nullptr, false);
    return ran.ok() && trim_copy(ran.out) == "true";
}

std::optional<std::filesystem::path> git_path(const std::filesystem::path& primary, std::string_view spec) {
    const auto ran = run_command(git_program(), {"-C", path_to_utf8(primary), "rev-parse", "--git-path", std::string(spec)}, nullptr, false);
    if (!ran.ok()) {
        return std::nullopt;
    }
    const std::string raw = trim_copy(ran.out);
    if (raw.empty()) {
        return std::nullopt;
    }
    const auto path = path_from_utf8(raw);
    if (path.is_absolute()) {
        return path;
    }
    return primary / path;
}

Result<void> ensure_git_exclude_entry(const std::filesystem::path& primary, std::string_view entry, std::string_view comment) {
    const auto exclude = git_path(primary, "info/exclude");
    if (!exclude) {
        return Result<void>::success();
    }
    std::error_code error;
    if (exclude->has_parent_path()) {
        std::filesystem::create_directories(exclude->parent_path(), error);
    }
    std::string existing;
    if (auto text = read_text_file(*exclude)) {
        existing = text.value();
    }
    std::string bare(entry);
    while (!bare.empty() && bare.back() == '/') {
        bare.pop_back();
    }
    const std::string with_slash = bare + "/";
    const std::string rooted = "/" + with_slash;
    std::size_t start = 0;
    while (start <= existing.size()) {
        const auto end = existing.find('\n', start);
        auto line = trim_copy(existing.substr(start, end == std::string::npos ? std::string::npos : end - start));
        if (line == bare || line == with_slash || line == rooted) {
            return Result<void>::success();
        }
        if (end == std::string::npos) {
            break;
        }
        start = end + 1;
    }
    if (!existing.empty() && existing.back() != '\n') {
        existing.push_back('\n');
    }
    if (!comment.empty()) {
        existing += "# ";
        existing += comment;
        existing.push_back('\n');
    }
    existing += with_slash + "\n";
    return write_text_file(*exclude, existing);
}

Result<void> ensure_chaos_worktrees_excluded(const std::filesystem::path& primary) {
    return ensure_git_exclude_entry(primary, ".lagoon-worktrees/", "Lagoon isolated agent worktrees (local only)");
}

bool is_safe_relative_link(const std::filesystem::path& rel) {
    if (rel.empty() || rel.is_absolute()) {
        return false;
    }
    for (const auto& part : rel) {
        if (part == "..") {
            return false;
        }
    }
    return true;
}

void symlink_shared_path(const std::filesystem::path& primary, const std::filesystem::path& worktree, std::string_view rel_raw) {
    const std::string trimmed = trim_copy(rel_raw);
    if (trimmed.empty()) {
        return;
    }
    const auto rel = path_from_utf8(trimmed);
    if (!is_safe_relative_link(rel)) {
        return;
    }
    const auto src = primary / rel;
    const auto dst = worktree / rel;
    std::error_code error;
    if (!std::filesystem::exists(src, error) || std::filesystem::exists(dst, error)) {
        return;
    }
    if (dst.has_parent_path()) {
        std::filesystem::create_directories(dst.parent_path(), error);
        error.clear();
    }
    const bool is_dir = std::filesystem::is_directory(src, error);
    error.clear();
    if (is_dir) {
        std::filesystem::create_directory_symlink(src, dst, error);
#ifdef _WIN32
        if (error) {
            std::string dst_win = path_to_utf8(dst);
            std::string src_win = path_to_utf8(src);
            std::replace(dst_win.begin(), dst_win.end(), '/', '\\');
            std::replace(src_win.begin(), src_win.end(), '/', '\\');
            (void)run_shell_command("mklink /J \"" + dst_win + "\" \"" + src_win + "\"", nullptr, false);
        }
#else
        (void)error;
#endif
    } else {
        std::filesystem::create_symlink(src, dst, error);
        if (error) {
            error.clear();
            std::filesystem::create_hard_link(src, dst, error);
        }
    }
}

std::string toml_key_segment(std::string_view key) {
    bool bare = !key.empty();
    for (char ch : key) {
        const auto c = static_cast<unsigned char>(ch);
        if (!(std::isalnum(c) || ch == '_' || ch == '-')) {
            bare = false;
            break;
        }
    }
    if (bare) {
        return std::string(key);
    }
    std::string out = "\"";
    for (char ch : key) {
        if (ch == '\\' || ch == '"') {
            out.push_back('\\');
        }
        out.push_back(ch);
    }
    out.push_back('"');
    return out;
}

std::uint64_t process_id() {
#ifdef _WIN32
    return static_cast<std::uint64_t>(GetCurrentProcessId());
#else
    return static_cast<std::uint64_t>(getpid());
#endif
}

#ifdef _WIN32
std::wstring quote_windows_arg(const std::wstring& text) {
    const bool needs_quotes = text.empty() || text.find_first_of(L" \t\n\v\"") != std::wstring::npos;
    if (!needs_quotes) {
        return text;
    }
    std::wstring out = L"\"";
    std::size_t backslashes = 0;
    for (wchar_t ch : text) {
        if (ch == L'\\') {
            ++backslashes;
        } else if (ch == L'"') {
            out.append(backslashes * 2 + 1, L'\\');
            out.push_back(L'"');
            backslashes = 0;
        } else {
            out.append(backslashes, L'\\');
            backslashes = 0;
            out.push_back(ch);
        }
    }
    out.append(backslashes * 2, L'\\');
    out.push_back(L'"');
    return out;
}
#endif

Result<void> spawn_detached(const std::filesystem::path& program, const std::vector<std::string>& args, bool new_console = false, unsigned int wait_ms = 0) {
#ifdef _WIN32
    std::wstring command = quote_windows_arg(program.wstring());
    for (const auto& arg : args) {
        command += L" ";
        command += quote_windows_arg(path_from_utf8(arg).wstring());
    }
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    const DWORD flags = CREATE_NEW_PROCESS_GROUP | (new_console ? CREATE_NEW_CONSOLE : 0);
    if (!CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, flags, nullptr, nullptr, &startup, &process)) {
        return Result<void>::failure("failed to start process");
    }
    if (wait_ms > 0) {
        (void)WaitForSingleObject(process.hProcess, static_cast<DWORD>(wait_ms));
    }
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return Result<void>::success();
#else
    (void)new_console;
    (void)wait_ms;
    const pid_t pid = fork();
    if (pid < 0) {
        return Result<void>::failure("fork failed");
    }
    if (pid == 0) {
        setsid();
        const pid_t inner = fork();
        if (inner == 0) {
            std::vector<std::string> storage;
            storage.push_back(program.string());
            storage.insert(storage.end(), args.begin(), args.end());
            std::vector<char*> argv;
            for (auto& item : storage) {
                argv.push_back(item.data());
            }
            argv.push_back(nullptr);
            execvp(argv[0], argv.data());
            _exit(127);
        }
        _exit(inner < 0 ? 127 : 0);
    }
    int status = 0;
    waitpid(pid, &status, 0);
    return Result<void>::success();
#endif
}

void chmod_runnable(const std::filesystem::path& path) {
#ifndef _WIN32
    std::error_code error;
    std::filesystem::permissions(path,
                                 std::filesystem::perms::owner_read | std::filesystem::perms::owner_write | std::filesystem::perms::owner_exec |
                                     std::filesystem::perms::group_read | std::filesystem::perms::group_exec | std::filesystem::perms::others_read |
                                     std::filesystem::perms::others_exec,
                                 error);
#else
    (void)path;
#endif
}

TerminalHost detect_host() {
#ifdef _WIN32
    return TerminalHost::Windows;
#elif defined(__APPLE__)
    return TerminalHost::MacTerminal;
#else
    return TerminalHost::Linux;
#endif
}

const char* const* bin_candidates(AgentKind kind, std::size_t& count) {
    switch (kind) {
    case AgentKind::Grok: {
        static const char* names[] = {"grok", "agent"};
        count = 2;
        return names;
    }
    case AgentKind::Codex: {
        static const char* names[] = {"codex"};
        count = 1;
        return names;
    }
    case AgentKind::Claude: {
        static const char* names[] = {"claude"};
        count = 1;
        return names;
    }
    case AgentKind::Cursor: {
        static const char* names[] = {"cursor-agent"};
        count = 1;
        return names;
    }
    case AgentKind::OpenCode: {
        static const char* names[] = {"opencode"};
        count = 1;
        return names;
    }
    case AgentKind::Antigravity: {
        static const char* names[] = {"agy", "antigravity"};
        count = 2;
        return names;
    }
    }
    count = 0;
    return nullptr;
}

Result<std::string> spawn_linux_terminal(std::string_view shell_cmd) {
    std::vector<std::pair<std::string, std::vector<std::string>>> candidates;
    if (const auto terminal = env_var("TERMINAL"); terminal && !terminal->empty()) {
        candidates.push_back({*terminal, {"-e", "bash", "-lc", std::string(shell_cmd)}});
    }
    const char* names[] = {"ghostty", "kitty", "alacritty", "wezterm", "gnome-terminal", "konsole", "xfce4-terminal", "xterm"};
    for (const char* name : names) {
        std::vector<std::string> args;
        if (std::string_view(name) == "gnome-terminal" || std::string_view(name) == "xfce4-terminal") {
            args = {"--", "bash", "-lc", std::string(shell_cmd)};
        } else if (std::string_view(name) == "wezterm") {
            args = {"start", "--", "bash", "-lc", std::string(shell_cmd)};
        } else {
            args = {"-e", "bash", "-lc", std::string(shell_cmd)};
        }
        candidates.push_back({name, std::move(args)});
    }
    for (const auto& candidate : candidates) {
        std::filesystem::path program = path_from_utf8(candidate.first);
        if (!which_cmd(candidate.first) && !std::filesystem::is_regular_file(program)) {
            continue;
        }
        if (const auto found = which_cmd(candidate.first)) {
            program = *found;
        }
        if (spawn_detached(program, candidate.second)) {
            return candidate.first + " (new window)";
        }
    }
    return Result<std::string>::failure("no terminal emulator found — set $TERMINAL or grok_terminal in config.toml (or install gnome-terminal / kitty / …)");
}

std::filesystem::path windows_powershell_program() {
    if (const auto pwsh = which_cmd("pwsh")) {
        return *pwsh;
    }
    if (const auto ps = which_cmd("powershell")) {
        return *ps;
    }
    return path_from_utf8("powershell.exe");
}

Result<std::string> spawn_windows_ps1(const std::filesystem::path& script_path) {
    const auto ps = windows_powershell_program();
    const std::string script_arg = path_to_utf8(script_path);
    if (const auto wt = which_cmd("wt")) {
        auto spawned = spawn_detached(*wt, {"-w", "0", "new-tab", "--", path_to_utf8(ps), "-NoLogo", "-NoExit", "-ExecutionPolicy", "Bypass", "-File", script_arg},
                                      false, 1500);
        if (spawned) {
            return std::string("Windows Terminal (new tab)");
        }
    }
    auto spawned = spawn_detached(ps, {"-NoLogo", "-NoExit", "-ExecutionPolicy", "Bypass", "-File", script_arg}, true);
    if (!spawned) {
        return Result<std::string>::failure("failed to open PowerShell window for " + script_arg);
    }
    return std::string("PowerShell (new window)");
}

std::filesystem::path windows_bash_program() {
    if (const auto git = which_cmd("git")) {
        const auto root = git->parent_path().parent_path();
        std::error_code error;
        for (const auto& candidate : {root / "bin" / "bash.exe", root / "usr" / "bin" / "bash.exe"}) {
            if (std::filesystem::is_regular_file(candidate, error)) {
                return candidate;
            }
        }
    }
    return which_cmd("bash").value_or(path_from_utf8("bash.exe"));
}

Result<std::string> spawn_windows_cmd(std::string_view shell_cmd) {
    const auto bash = windows_bash_program();
    if (const auto wt = which_cmd("wt")) {
        auto spawned = spawn_detached(*wt, {"-w", "0", "new-tab", "--", path_to_utf8(bash), "-lc", std::string(shell_cmd)}, false, 1500);
        if (spawned) {
            return std::string("Windows Terminal (new tab)");
        }
    }
    auto spawned = spawn_detached(bash, {"-lc", std::string(shell_cmd)}, true);
    if (!spawned) {
        return Result<std::string>::failure("failed to open bash window");
    }
    return std::string("bash (new window)");
}

Result<std::string> spawn_macos_terminal(std::string_view shell_cmd, const std::string* handoff_tag) {
    auto script = write_run_script_tagged(shell_cmd, handoff_tag);
    if (!script) {
        return Result<std::string>::failure(script.message());
    }
    const std::string shown = shell_path(script.value());
    if (const auto open = which_cmd("open")) {
        const auto ran = run_command(*open, {path_to_utf8(script.value())}, nullptr, true);
        if (ran.ok()) {
            return "Terminal (`open` " + shown + ")";
        }
    }
    return Result<std::string>::failure("could not open Terminal to run the agent. Script left at: " + shown);
}

}  // namespace

std::optional<AgentKind> parse_agent_kind(std::string_view text) {
    const std::string lower = ascii_lower(trim_copy(text));
    if (lower == "grok" || lower == "grok-build" || lower == "xai") {
        return AgentKind::Grok;
    }
    if (lower == "codex" || lower == "openai-codex" || lower == "oai") {
        return AgentKind::Codex;
    }
    if (lower == "claude" || lower == "claude-code" || lower == "anthropic") {
        return AgentKind::Claude;
    }
    if (lower == "cursor" || lower == "cursor-agent" || lower == "cursor-cli") {
        return AgentKind::Cursor;
    }
    if (lower == "opencode" || lower == "open-code" || lower == "sst") {
        return AgentKind::OpenCode;
    }
    if (lower == "antigravity" || lower == "agy" || lower == "anti-gravity") {
        return AgentKind::Antigravity;
    }
    return std::nullopt;
}

const char* agent_id(AgentKind kind) {
    switch (kind) {
    case AgentKind::Grok:
        return "grok";
    case AgentKind::Codex:
        return "codex";
    case AgentKind::Claude:
        return "claude";
    case AgentKind::Cursor:
        return "cursor";
    case AgentKind::OpenCode:
        return "opencode";
    case AgentKind::Antigravity:
        return "antigravity";
    }
    return "grok";
}

const char* agent_label(AgentKind kind) {
    switch (kind) {
    case AgentKind::Grok:
        return "Grok Build";
    case AgentKind::Codex:
        return "Codex";
    case AgentKind::Claude:
        return "Claude Code";
    case AgentKind::Cursor:
        return "Cursor CLI";
    case AgentKind::OpenCode:
        return "OpenCode";
    case AgentKind::Antigravity:
        return "Antigravity";
    }
    return "Grok Build";
}

const char* agent_short_bin(AgentKind kind) {
    switch (kind) {
    case AgentKind::Grok:
        return "grok";
    case AgentKind::Codex:
        return "codex";
    case AgentKind::Claude:
        return "claude";
    case AgentKind::Cursor:
        return "cursor-agent";
    case AgentKind::OpenCode:
        return "opencode";
    case AgentKind::Antigravity:
        return "agy";
    }
    return "grok";
}

std::size_t agent_index(AgentKind kind) {
    for (std::size_t index = 0; index < agent_kind_count; ++index) {
        if (agent_kinds[index] == kind) {
            return index;
        }
    }
    return 0;
}

std::optional<GrokLaunchMode> parse_grok_launch_mode(std::string_view text) {
    const std::string lower = ascii_lower(trim_copy(text));
    if (lower == "run" || lower == "headless" || lower == "p" || lower == "single") {
        return GrokLaunchMode::Run;
    }
    if (lower == "interactive" || lower == "tui" || lower == "i") {
        return GrokLaunchMode::Interactive;
    }
    return std::nullopt;
}

const char* grok_launch_mode_str(GrokLaunchMode mode) { return mode == GrokLaunchMode::Run ? "run" : "interactive"; }

std::optional<TerminalHost> parse_terminal_host(std::string_view text) {
    const std::string lower = ascii_lower(trim_copy(text));
    if (lower.empty() || lower == "auto") {
        return TerminalHost::Auto;
    }
    if (lower == "terminal" || lower == "macos" || lower == "apple") {
        return TerminalHost::MacTerminal;
    }
    if (lower == "iterm" || lower == "iterm2") {
        return TerminalHost::ITerm;
    }
    if (lower == "linux" || lower == "xdg") {
        return TerminalHost::Linux;
    }
    if (lower == "windows" || lower == "cmd" || lower == "wt") {
        return TerminalHost::Windows;
    }
    return std::nullopt;
}

Result<std::filesystem::path> find_agent_bin(AgentKind agent, const std::string* override_path) {
    if (override_path != nullptr) {
        const std::string trimmed = trim_copy(*override_path);
        if (!trimmed.empty()) {
            const auto path = path_from_utf8(trimmed);
            std::error_code error;
            if (std::filesystem::is_regular_file(path, error) || which_cmd(trimmed)) {
                return path;
            }
            return Result<std::filesystem::path>::failure(std::string(agent_label(agent)) + " binary not found at " + trimmed);
        }
    }
    std::size_t count = 0;
    const char* const* names = bin_candidates(agent, count);
    for (std::size_t index = 0; index < count; ++index) {
        if (const auto found = which_cmd(names[index])) {
            return *found;
        }
    }
    if (const auto home = home_dir()) {
        std::vector<std::filesystem::path> known;
        switch (agent) {
        case AgentKind::Grok:
            known = {*home / ".grok" / "bin" / "grok", *home / ".local" / "bin" / "grok", *home / ".local" / "bin" / "agent"};
            break;
        case AgentKind::Codex:
            known = {*home / ".local" / "bin" / "codex", *home / ".npm-global" / "bin" / "codex"};
            break;
        case AgentKind::Claude:
            known = {*home / ".local" / "bin" / "claude", *home / ".npm-global" / "bin" / "claude"};
            break;
        case AgentKind::Cursor:
            known = {*home / ".local" / "bin" / "cursor-agent"};
            break;
        case AgentKind::OpenCode:
            known = {*home / ".opencode" / "bin" / "opencode", *home / ".local" / "bin" / "opencode"};
            break;
        case AgentKind::Antigravity:
            known = {*home / ".local" / "bin" / "agy", *home / ".local" / "bin" / "antigravity"};
            break;
        }
        std::error_code error;
        for (const auto& path : known) {
            if (std::filesystem::is_regular_file(path, error)) {
                return path;
            }
        }
    }
    return Result<std::filesystem::path>::failure(std::string(agent_label(agent)) + " (`" + agent_short_bin(agent) + "`) not found on PATH — install it or set `" +
                                                  agent_id(agent) + "_bin` in ~/.config/lagoon/config.toml");
}

Result<std::filesystem::path> find_grok_bin(const std::string* override_path) { return find_agent_bin(AgentKind::Grok, override_path); }

Result<std::filesystem::path> write_prompt_file(std::string_view prompt) { return write_prompt_file_tagged(prompt, nullptr); }

Result<std::filesystem::path> write_prompt_file_tagged(std::string_view prompt, const std::string* tag) {
    const auto home = chaos_home();
    std::string trimmed_tag;
    if (tag != nullptr) {
        trimmed_tag = trim_copy(*tag);
    }
    const auto path = trimmed_tag.empty() ? home / "last-agent-prompt.md" : home / ("last-agent-prompt-" + trimmed_tag + ".md");
    auto wrote = write_text_file(path, prompt);
    if (!wrote) {
        return Result<std::filesystem::path>::failure(wrote.message());
    }
    (void)write_text_file(home / "last-agent-prompt.md", prompt);
    (void)write_text_file(home / "last-grok-prompt.md", prompt);
    return path;
}

std::string bootstrap_message(const std::filesystem::path& prompt_path) {
    return "Read the full match task at " + shell_path(prompt_path) +
           " and execute it completely. Work only inside the LOCAL DECOMP REPOSITORY path stated at the top of that file. Do not ask me to paste the prompt.";
}

std::string with_repo_preamble(std::string_view prompt, const std::filesystem::path* repo) { return with_repo_preamble_ex(prompt, repo, nullptr); }

std::string with_repo_preamble_ex(std::string_view prompt, const std::filesystem::path* repo, const std::filesystem::path* primary) {
    if (repo == nullptr) {
        return "WARNING: No local decomp path.\n"
               "Run lagoon from your decomp checkout, or set LAGOON_LOCAL_REPO.\n"
               "\n"
               "======================================================================\n"
               "\n" +
               std::string(prompt);
    }
    std::error_code error;
    const auto absolute = std::filesystem::canonical(*repo, error);
    const auto shown = shell_path(error ? *repo : absolute);
    std::string isolation;
    if (primary != nullptr) {
        const auto primary_abs = std::filesystem::canonical(*primary, error);
        isolation = "This path is an **isolated git worktree** for this agent session (parallel agents each get their own dir so they do not share a branch).\n"
                    "PRIMARY CLONE (reference only — do NOT `git checkout` or commit here):\n" +
                    shell_path(error ? *primary : primary_abs) +
                    "\n"
                    "Create branches, commits, and run match/bank **only** inside the LOCAL path above. `extracted/` / `build/` may be symlinks into the primary.\n";
    }
    return "LOCAL DECOMP REPOSITORY (on this machine — work only inside this tree):\n" + shown +
           "\n"
           "Use this as the working directory for all tools (match, bank, …) and relative paths (src/, tools/, config/).\n" +
           isolation +
           "If this path is missing, recreate it with `git worktree add` from the primary clone — never switch the primary clone's branch for agent work.\n"
           "\n"
           "======================================================================\n"
           "\n" +
           std::string(prompt);
}

bool agent_isolate_worktrees_enabled() {
    if (const auto raw = product_env("AGENT_ISOLATE_WORKTREES")) {
        const std::string value = ascii_lower(trim_copy(*raw));
        return !(value == "0" || value == "false" || value == "no" || value == "off");
    }
    return load_user_config(chaos_home() / "config.toml").agent_isolate_worktrees;
}

bool disable_mcp_enabled() {
    if (const auto raw = product_env("DISABLE_MCP")) {
        const std::string value = ascii_lower(trim_copy(*raw));
        return !(value == "0" || value == "false" || value == "no" || value == "off");
    }
    return load_user_config(chaos_home() / "config.toml").disable_mcp;
}

Result<void> write_grok_no_mcp_config(const std::filesystem::path& worktree, const std::filesystem::path& primary) {
    std::vector<std::string> server_names;
    if (const auto home = home_dir()) {
        if (const auto text = read_text_file(*home / ".grok" / "config.toml"); text.ok()) {
            try {
                const auto table = toml::parse(text.value());
                if (const auto* servers = table["mcp_servers"].as_table()) {
                    for (const auto& [key, _] : *servers) {
                        server_names.emplace_back(key.str());
                    }
                }
            } catch (const std::exception&) {
            }
        }
    }
    if (const auto excluded = ensure_git_exclude_entry(primary, ".grok/", "Lagoon per-worktree Grok config (local only)"); !excluded) {
        return excluded;
    }
    std::ostringstream out;
    out << "# Generated by lagoon — disable unused global MCP servers for headless agent runs\n";
    for (const auto& name : server_names) {
        out << "\n[mcp_servers." << toml_key_segment(name) << "]\n";
        out << "enabled = false\n";
    }
    return write_text_file(worktree / ".grok" / "config.toml", out.str());
}

Result<std::filesystem::path> write_opencode_no_mcp_config() {
    nlohmann::json mcp = nlohmann::json::object();
    if (const auto home = home_dir()) {
        if (const auto text = read_text_file(*home / ".config" / "opencode" / "opencode.json"); text.ok()) {
            try {
                const auto parsed = nlohmann::json::parse(text.value());
                if (parsed.is_object() && parsed.contains("mcp") && parsed.at("mcp").is_object()) {
                    for (const auto& [key, _] : parsed.at("mcp").items()) {
                        mcp[key] = nlohmann::json{{"enabled", false}};
                    }
                }
            } catch (const std::exception&) {
            }
        }
    }
    nlohmann::json config = {
        {"$schema", "https://opencode.ai/config.json"},
        {"mcp", std::move(mcp)},
        {"compaction", {{"buffer", 40000}}},
    };
    const auto path = chaos_home() / "opencode-no-mcp.json";
    auto wrote = write_text_file(path, config.dump(2) + "\n");
    if (!wrote) {
        return Result<std::filesystem::path>::failure(wrote.message());
    }
    return path;
}

std::string sanitize_worktree_slug(std::string_view tag) {
    std::string slug;
    for (char raw : tag) {
        const auto ch = static_cast<unsigned char>(raw);
        if (std::isalnum(ch) || ch == '-' || ch == '_') {
            slug.push_back(static_cast<char>(ch));
        } else {
            slug.push_back('-');
        }
    }
    while (!slug.empty() && slug.front() == '-') {
        slug.erase(slug.begin());
    }
    while (!slug.empty() && slug.back() == '-') {
        slug.pop_back();
    }
    if (slug.empty()) {
        return "solo";
    }
    if (slug.size() > 48) {
        slug.resize(48);
    }
    return slug;
}

Result<std::filesystem::path> prepare_agent_worktree(const std::filesystem::path& primary_in, const std::string* tag) {
    return prepare_agent_worktree(primary_in, tag, nullptr);
}

Result<std::filesystem::path> prepare_agent_worktree(const std::filesystem::path& primary_in, const std::string* tag,
                                                     const std::vector<std::string>* worktree_links) {
    std::error_code error;
    const auto primary = std::filesystem::canonical(primary_in, error);
    if (error) {
        return Result<std::filesystem::path>::failure("primary local_repo not found: " + path_to_utf8(primary_in));
    }
    if (!is_git_work_tree(primary)) {
        return Result<std::filesystem::path>::failure("primary local_repo is not a git work tree: " + path_to_utf8(primary) +
                                                      " (run lagoon from the decomp clone, or set LAGOON_LOCAL_REPO)");
    }
    auto excluded = ensure_chaos_worktrees_excluded(primary);
    if (!excluded) {
        return Result<std::filesystem::path>::failure(excluded.message());
    }
    const auto root = primary / agent_worktree_dir;
    std::filesystem::create_directories(root, error);
    if (error) {
        return Result<std::filesystem::path>::failure("create " + path_to_utf8(root));
    }
    const std::string slug = sanitize_worktree_slug(tag != nullptr ? *tag : "solo");
    const auto worktree = root / ("lagoon-agent-" + slug + "-" + std::to_string(process_id()) + "-" + std::to_string(now_millis()));
    if (std::filesystem::exists(worktree, error)) {
        return Result<std::filesystem::path>::failure("worktree path already exists: " + path_to_utf8(worktree));
    }
    const auto ran = run_command(git_program(), {"-C", path_to_utf8(primary), "worktree", "add", "--detach", path_to_utf8(worktree)}, nullptr, false);
    if (!ran.ok()) {
        return Result<std::filesystem::path>::failure("git worktree add --detach " + path_to_utf8(worktree) + " from " + path_to_utf8(primary) + " failed");
    }
    std::vector<std::string> links;
    if (worktree_links != nullptr) {
        links = *worktree_links;
    } else if (const auto local = ProjectConfig::load_from_local_repo(primary); local && local->worktree_links) {
        links = *local->worktree_links;
    } else {
        links = {"extracted", "build"};
    }
    for (const auto& rel : links) {
        symlink_shared_path(primary, worktree, rel);
    }
    const auto copies = configured_worktree_copies(primary);
    if (!copies.empty()) {
        auto copied = apply_worktree_copies(primary, worktree, copies);
        if (!copied) {
            return Result<std::filesystem::path>::failure(copied.message());
        }
    }
    return worktree;
}

std::vector<std::string> configured_worktree_copies(const std::filesystem::path& primary) {
    std::vector<std::string> copies;
    std::unordered_set<std::string> seen;
    auto add = [&](const std::vector<std::string>& items) {
        for (const auto& item : items) {
            const std::string trimmed = trim_copy(item);
            if (trimmed.empty() || !seen.insert(trimmed).second) {
                continue;
            }
            copies.push_back(trimmed);
        }
    };
    if (const auto local = ProjectConfig::load_from_local_repo(primary); local && local->worktree_copies) {
        add(*local->worktree_copies);
    }
    add(load_user_config(chaos_home() / "config.toml").worktree_copies);
    return copies;
}

Result<void> apply_worktree_copies(const std::filesystem::path& primary, const std::filesystem::path& worktree,
                                   const std::vector<std::string>& copies) {
    for (const auto& rel_raw : copies) {
        const std::string trimmed = trim_copy(rel_raw);
        if (trimmed.empty()) {
            continue;
        }
        const auto rel = path_from_utf8(trimmed);
        if (!is_safe_relative_link(rel)) {
            return Result<void>::failure("unsafe worktree copy path: " + trimmed);
        }
        const auto src = primary / rel;
        const auto dst = worktree / rel;
        std::error_code error;
        if (!std::filesystem::exists(src, error)) {
            continue;
        }
        if (dst.has_parent_path()) {
            std::filesystem::create_directories(dst.parent_path(), error);
            if (error) {
                return Result<void>::failure("create " + path_to_utf8(dst.parent_path()));
            }
        }
        if (std::filesystem::is_directory(src, error)) {
            std::filesystem::copy(src, dst, std::filesystem::copy_options::recursive | std::filesystem::copy_options::overwrite_existing, error);
        } else {
            std::filesystem::copy_file(src, dst, std::filesystem::copy_options::overwrite_existing, error);
        }
        if (error) {
            return Result<void>::failure("copy " + trimmed + " into worktree: " + error.message());
        }
        const auto marked = run_command(git_program(), {"-C", path_to_utf8(worktree), "update-index", "--skip-worktree", "--", trimmed}, nullptr, true);
        if (!marked.ok()) {
            const auto exclude = git_path(worktree, "info/exclude");
            if (exclude) {
                std::string existing;
                if (auto text = read_text_file(*exclude)) {
                    existing = text.value();
                }
                if (existing.find(trimmed) == std::string::npos) {
                    if (!existing.empty() && existing.back() != '\n') {
                        existing.push_back('\n');
                    }
                    existing += trimmed + "\n";
                    (void)write_text_file(*exclude, existing);
                }
            }
        }
    }
    return Result<void>::success();
}

namespace {

std::string fnv1a_hex(std::string_view text) {
    std::uint64_t hash = 14695981039346656037ULL;
    for (char raw : text) {
        hash ^= static_cast<unsigned char>(raw);
        hash *= 1099511628211ULL;
    }
    std::ostringstream out;
    out << std::hex << hash;
    return out.str();
}

std::string hash_path(const std::filesystem::path& path) {
    std::error_code error;
    if (std::filesystem::is_symlink(path, error)) {
        const auto target = std::filesystem::read_symlink(path, error);
        return error ? "symlink" : "symlink:" + path_to_utf8(target);
    }
    if (std::filesystem::is_directory(path, error)) {
        std::string joined;
        for (const auto& entry : std::filesystem::recursive_directory_iterator(path, error)) {
            if (!entry.is_regular_file()) {
                continue;
            }
            joined += path_to_utf8(entry.path().lexically_relative(path));
            joined.push_back('\n');
            if (auto text = read_text_file(entry.path())) {
                joined += text.value();
            }
            joined.push_back('\n');
        }
        return "dir:" + fnv1a_hex(joined);
    }
    if (!std::filesystem::exists(path, error)) {
        return "missing";
    }
    auto text = read_text_file(path);
    if (!text) {
        return "unreadable";
    }
    return fnv1a_hex(text.value());
}

std::string porcelain_rel_path(std::string line) {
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

bool baseline_path_ignored(std::string_view path, const std::vector<std::string>& ignore_paths) {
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

std::string snapshot_worktree_baseline(const std::filesystem::path& worktree, const std::vector<std::string>& ignore_paths) {
    const auto ran = run_command(git_program(), {"-C", path_to_utf8(worktree), "status", "--porcelain", "-uall"}, nullptr, false);
    if (!ran.ok()) {
        return {};
    }
    std::vector<std::string> rows;
    std::istringstream in(ran.out);
    std::string line;
    while (std::getline(in, line)) {
        if (trim_copy(line).empty()) {
            continue;
        }
        const std::string rel = porcelain_rel_path(line);
        if (rel.empty() || baseline_path_ignored(rel, ignore_paths)) {
            continue;
        }
        rows.push_back(rel + "\t" + hash_path(worktree / path_from_utf8(rel)));
    }
    std::sort(rows.begin(), rows.end());
    std::string out;
    for (const auto& row : rows) {
        out += row;
        out.push_back('\n');
    }
    return out;
}

std::optional<std::filesystem::path> resolve_repo_cwd(const std::string* profile_local_repo, const std::string* config_default_repo, const std::string* load_input,
                                                      const std::filesystem::path* source_path) {
    for (const std::string* candidate : {profile_local_repo, config_default_repo}) {
        if (candidate == nullptr) {
            continue;
        }
        const std::string raw = trim_copy(*candidate);
        if (raw.empty()) {
            continue;
        }
        const auto expanded = expand_user_path(raw);
        std::error_code error;
        if (std::filesystem::is_directory(expanded, error)) {
            return expanded;
        }
    }
    return cwd_from_load_input(load_input, source_path);
}

std::optional<std::filesystem::path> cwd_from_load_input(const std::string* load_input, const std::filesystem::path* source_path) {
    if (source_path != nullptr) {
        std::error_code error;
        if (std::filesystem::is_directory(*source_path, error)) {
            return *source_path;
        }
        if (std::filesystem::is_regular_file(*source_path, error)) {
            return source_path->parent_path();
        }
    }
    if (load_input == nullptr) {
        return std::nullopt;
    }
    const std::string raw = trim_copy(*load_input);
    if (raw.empty() || raw.find("://") != std::string::npos || starts_with(raw, "git@")) {
        return std::nullopt;
    }
    const auto path = expand_user_path(raw);
    std::error_code error;
    if (std::filesystem::is_directory(path, error)) {
        return path;
    }
    if (std::filesystem::is_regular_file(path, error)) {
        return path.parent_path();
    }
    return std::nullopt;
}

std::string applescript_string(std::string_view text) {
    std::string out = "\"";
    for (char ch : text) {
        if (ch == '\\' || ch == '"') {
            out.push_back('\\');
            out.push_back(ch);
        } else {
            out.push_back(ch);
        }
    }
    out.push_back('"');
    return out;
}

namespace {

bool extra_has_prefix_token(const std::vector<std::string>& args, std::string_view token) {
    return !args.empty() && ascii_lower(args.front()) == ascii_lower(std::string(token));
}

bool extra_has_flag(const std::vector<std::string>& args, std::string_view flag) {
    for (const auto& arg : args) {
        if (arg == flag || starts_with(arg, std::string(flag) + "=")) {
            return true;
        }
    }
    return false;
}

}  // namespace

AgentInvoke agent_invoke(AgentKind agent, const std::filesystem::path& bin, const std::filesystem::path& prompt_path, const std::filesystem::path* cwd,
                         const std::vector<std::string>& extra_args, GrokLaunchMode grok_mode, const std::filesystem::path* opencode_config) {
    AgentInvoke invoke;
    invoke.bin = bin;
    if (cwd != nullptr) {
        invoke.cwd = *cwd;
    }
    if (opencode_config != nullptr) {
        invoke.opencode_config = path_to_utf8(*opencode_config);
    }
    const std::string boot = bootstrap_message(prompt_path);
    const bool headless = grok_mode == GrokLaunchMode::Run;
    if (agent == AgentKind::Grok) {
        if (cwd != nullptr) {
            invoke.args.emplace_back("--cwd");
            invoke.args.push_back(path_to_utf8(*cwd));
        }
        invoke.args.insert(invoke.args.end(), extra_args.begin(), extra_args.end());
        if (headless) {
            invoke.args.emplace_back("--prompt-file");
            invoke.args.push_back(path_to_utf8(prompt_path));
            invoke.args.emplace_back("--verbatim");
        } else {
            invoke.args.emplace_back("--fullscreen");
            invoke.args.emplace_back("--verbatim");
            invoke.args.push_back(boot);
        }
        return invoke;
    }
    if (agent == AgentKind::Codex) {
        if (headless && !extra_has_prefix_token(extra_args, "exec")) {
            invoke.args.emplace_back("exec");
        }
        if (cwd != nullptr) {
            invoke.args.emplace_back("-C");
            invoke.args.push_back(path_to_utf8(*cwd));
        }
        if (headless && !extra_has_flag(extra_args, "--sandbox")) {
            invoke.args.emplace_back("--sandbox");
            invoke.args.emplace_back("workspace-write");
        }
        invoke.args.insert(invoke.args.end(), extra_args.begin(), extra_args.end());
        invoke.args.push_back(boot);
        return invoke;
    }
    if (agent == AgentKind::Claude) {
        if (headless && !extra_has_flag(extra_args, "-p") && !extra_has_flag(extra_args, "--print")) {
            invoke.args.emplace_back("-p");
        }
        invoke.args.insert(invoke.args.end(), extra_args.begin(), extra_args.end());
        if (cwd != nullptr) {
            invoke.args.emplace_back("--add-dir");
            invoke.args.push_back(path_to_utf8(*cwd));
        }
        invoke.args.push_back(boot);
        return invoke;
    }
    if (agent == AgentKind::Cursor) {
        if (!arg_present(extra_args, "--approve-mcps")) {
            invoke.args.emplace_back("--approve-mcps");
        }
        if (!arg_present(extra_args, "--trust")) {
            invoke.args.emplace_back("--trust");
        }
        if (headless) {
            if (!extra_has_flag(extra_args, "-p") && !extra_has_flag(extra_args, "--print")) {
                invoke.args.emplace_back("-p");
            }
            if (!extra_has_flag(extra_args, "--force") && !extra_has_flag(extra_args, "--yolo")) {
                invoke.args.emplace_back("--force");
            }
        }
        invoke.args.insert(invoke.args.end(), extra_args.begin(), extra_args.end());
        invoke.args.push_back(boot);
        return invoke;
    }
    if (agent == AgentKind::OpenCode) {
        std::vector<std::string> extras = extra_args;
        if (headless) {
            invoke.args.emplace_back("run");
            if (extra_has_prefix_token(extras, "run")) {
                extras.erase(extras.begin());
            }
        }
        if (!arg_present(extra_args, "--auto")) {
            invoke.args.emplace_back("--auto");
        }
        invoke.args.insert(invoke.args.end(), extras.begin(), extras.end());
        if (headless) {
            invoke.args.push_back(boot);
        } else {
            invoke.args.emplace_back("--prompt");
            invoke.args.push_back(boot);
        }
        return invoke;
    }
    invoke.args.insert(invoke.args.end(), extra_args.begin(), extra_args.end());
    if (cwd != nullptr) {
        invoke.args.emplace_back("--add-dir");
        invoke.args.push_back(path_to_utf8(*cwd));
    }
    invoke.args.emplace_back(headless ? "--prompt" : "--prompt-interactive");
    invoke.args.push_back(boot);
    return invoke;
}

std::string agent_shell_command(AgentKind agent, const std::filesystem::path& bin, const std::filesystem::path& prompt_path, const std::filesystem::path* cwd,
                                const std::vector<std::string>& extra_args, GrokLaunchMode grok_mode, const std::filesystem::path* opencode_config) {
    std::vector<std::string> work;
    if (cwd != nullptr) {
        work.push_back("cd " + shell_single_quote(shell_path(*cwd)));
    }
    const std::string boot = bootstrap_message(prompt_path);
    std::string cmd = shell_single_quote(shell_path(bin));
    auto append_extra = [&]() {
        for (const auto& arg : extra_args) {
            cmd.push_back(' ');
            cmd += shell_single_quote(arg);
        }
    };
    if (agent == AgentKind::Grok) {
        if (cwd != nullptr) {
            cmd += " --cwd " + shell_single_quote(shell_path(*cwd));
        }
        append_extra();
        if (grok_mode == GrokLaunchMode::Run) {
            cmd += " --prompt-file " + shell_single_quote(shell_path(prompt_path)) + " --verbatim";
            work.push_back(cmd);
            return join_strings(work, " && ") + "; status=$?; echo; echo '[lagoon] agent exited '$status' — press return to close'; read _";
        }
        cmd += " --fullscreen --verbatim " + shell_single_quote(boot);
    } else if (agent == AgentKind::Codex) {
        if (cwd != nullptr) {
            cmd += " -C " + shell_single_quote(shell_path(*cwd));
        }
        append_extra();
        cmd.push_back(' ');
        cmd += shell_single_quote(boot);
    } else if (agent == AgentKind::Claude) {
        append_extra();
        if (cwd != nullptr) {
            cmd += " --add-dir " + shell_single_quote(shell_path(*cwd));
        }
        cmd.push_back(' ');
        cmd += shell_single_quote(boot);
    } else if (agent == AgentKind::Cursor) {
        if (!arg_present(extra_args, "--approve-mcps")) {
            cmd += " --approve-mcps";
        }
        if (!arg_present(extra_args, "--trust")) {
            cmd += " --trust";
        }
        append_extra();
        cmd.push_back(' ');
        cmd += shell_single_quote(boot);
    } else if (agent == AgentKind::OpenCode) {
        if (!arg_present(extra_args, "--auto")) {
            cmd += " --auto";
        }
        append_extra();
        cmd += " --prompt " + shell_single_quote(boot);
        if (opencode_config != nullptr) {
            cmd = "OPENCODE_CONFIG=" + shell_single_quote(shell_path(*opencode_config)) + " " + cmd;
        }
    } else {
        append_extra();
        if (cwd != nullptr) {
            cmd += " --add-dir " + shell_single_quote(shell_path(*cwd));
        }
        cmd += " --prompt-interactive " + shell_single_quote(boot);
    }
    work.push_back("exec " + cmd);
    return join_strings(work, " && ");
}

std::string agent_powershell_script(AgentKind agent, const std::filesystem::path& bin, const std::filesystem::path& prompt_path,
                                    const std::filesystem::path* cwd, const std::vector<std::string>& extra_args, GrokLaunchMode grok_mode,
                                    const std::filesystem::path* opencode_config) {
    std::vector<std::string> lines;
    lines.emplace_back("# Generated by lagoon — agent launch handoff");
    if (cwd != nullptr) {
        lines.push_back("Set-Location -LiteralPath " + powershell_single_quote(path_to_utf8(*cwd)));
    }
    if (agent == AgentKind::OpenCode && opencode_config != nullptr) {
        lines.push_back("$env:OPENCODE_CONFIG = " + powershell_single_quote(path_to_utf8(*opencode_config)));
    }
    const std::string boot = bootstrap_message(prompt_path);
    std::vector<std::string> args;
    auto append_extra = [&]() {
        for (const auto& arg : extra_args) {
            args.push_back(arg);
        }
    };
    if (agent == AgentKind::Grok) {
        if (cwd != nullptr) {
            args.emplace_back("--cwd");
            args.push_back(path_to_utf8(*cwd));
        }
        append_extra();
        if (grok_mode == GrokLaunchMode::Run) {
            args.emplace_back("--prompt-file");
            args.push_back(path_to_utf8(prompt_path));
            args.emplace_back("--verbatim");
        } else {
            args.emplace_back("--fullscreen");
            args.emplace_back("--verbatim");
            args.push_back(boot);
        }
    } else if (agent == AgentKind::Codex) {
        if (cwd != nullptr) {
            args.emplace_back("-C");
            args.push_back(path_to_utf8(*cwd));
        }
        append_extra();
        args.push_back(boot);
    } else if (agent == AgentKind::Claude) {
        append_extra();
        if (cwd != nullptr) {
            args.emplace_back("--add-dir");
            args.push_back(path_to_utf8(*cwd));
        }
        args.push_back(boot);
    } else if (agent == AgentKind::Cursor) {
        if (!arg_present(extra_args, "--approve-mcps")) {
            args.emplace_back("--approve-mcps");
        }
        if (!arg_present(extra_args, "--trust")) {
            args.emplace_back("--trust");
        }
        append_extra();
        args.push_back(boot);
    } else if (agent == AgentKind::OpenCode) {
        if (!arg_present(extra_args, "--auto")) {
            args.emplace_back("--auto");
        }
        append_extra();
        args.emplace_back("--prompt");
        args.push_back(boot);
    } else {
        append_extra();
        if (cwd != nullptr) {
            args.emplace_back("--add-dir");
            args.push_back(path_to_utf8(*cwd));
        }
        args.emplace_back("--prompt-interactive");
        args.push_back(boot);
    }
    std::string invoke = "& " + powershell_single_quote(path_to_utf8(bin));
    for (const auto& arg : args) {
        invoke.push_back(' ');
        invoke += powershell_single_quote(arg);
    }
    lines.push_back(std::move(invoke));
    if (agent == AgentKind::Grok && grok_mode == GrokLaunchMode::Run) {
        lines.emplace_back("$status = $LASTEXITCODE");
        lines.emplace_back("Write-Host \"\"");
        lines.emplace_back("Write-Host \"[lagoon] agent exited $status\"");
    }
    return join_strings(lines, "\n") + "\n";
}

std::string grok_shell_command(const std::filesystem::path& bin, GrokLaunchMode mode, const std::filesystem::path& prompt_path, const std::filesystem::path* cwd,
                               const std::vector<std::string>& extra_args) {
    return agent_shell_command(AgentKind::Grok, bin, prompt_path, cwd, extra_args, mode);
}

Result<std::filesystem::path> write_run_script(std::string_view shell_cmd) { return write_run_script_tagged(shell_cmd, nullptr); }

Result<std::filesystem::path> write_run_script_tagged(std::string_view shell_cmd, const std::string* tag) {
    const auto home = chaos_home();
    std::string trimmed;
    if (tag != nullptr) {
        trimmed = trim_copy(*tag);
    }
    const auto path = trimmed.empty() ? home / "last-agent-run.command" : home / ("last-agent-run-" + trimmed + ".command");
    const std::string body = "#!/bin/zsh\n# Generated by lagoon — agent launch handoff\n" + std::string(shell_cmd) + "\n";
    auto wrote = write_text_file(path, body);
    if (!wrote) {
        return Result<std::filesystem::path>::failure(wrote.message());
    }
    chmod_runnable(path);
    if (!trimmed.empty()) {
        const auto untagged = home / "last-agent-run.command";
        (void)write_text_file(untagged, body);
        chmod_runnable(untagged);
    }
    return path;
}

Result<std::filesystem::path> write_windows_run_script_tagged(std::string_view ps_script, const std::string* tag) {
    const auto home = chaos_home();
    std::string trimmed;
    if (tag != nullptr) {
        trimmed = trim_copy(*tag);
    }
    const auto path = trimmed.empty() ? home / "last-agent-run.ps1" : home / ("last-agent-run-" + trimmed + ".ps1");
    auto wrote = write_text_file(path, ps_script);
    if (!wrote) {
        return Result<std::filesystem::path>::failure(wrote.message());
    }
    if (!trimmed.empty()) {
        (void)write_text_file(home / "last-agent-run.ps1", ps_script);
    }
    return path;
}

Result<std::string> spawn_in_new_terminal(TerminalHost host, std::string_view shell_cmd) { return spawn_in_new_terminal_tagged(host, shell_cmd, nullptr); }

Result<std::string> spawn_in_new_terminal_tagged(TerminalHost host, std::string_view shell_cmd, const std::string* handoff_tag) {
    if (host == TerminalHost::Auto) {
        host = detect_host();
    }
    if (host == TerminalHost::MacTerminal || host == TerminalHost::ITerm) {
        return spawn_macos_terminal(shell_cmd, handoff_tag);
    }
    if (host == TerminalHost::Linux) {
        return spawn_linux_terminal(shell_cmd);
    }
    return spawn_windows_cmd(shell_cmd);
}

Result<LaunchReport> launch_agent(AgentKind agent, std::string_view prompt, const std::string* bin_override, std::optional<std::filesystem::path> repo_cwd,
                                  const std::vector<std::string>& extra_args, TerminalHost terminal, GrokLaunchMode grok_mode) {
    return launch_agent_tagged(agent, prompt, bin_override, std::move(repo_cwd), extra_args, terminal, grok_mode, nullptr);
}

Result<LaunchReport> launch_agent_tagged(AgentKind agent, std::string_view prompt, const std::string* bin_override, std::optional<std::filesystem::path> repo_cwd,
                                         const std::vector<std::string>& extra_args, TerminalHost terminal, GrokLaunchMode grok_mode, const std::string* handoff_tag) {
    LaunchOptions opts;
    opts.agent = agent;
    opts.prompt = std::string(prompt);
    opts.bin_override = bin_override;
    opts.repo_cwd = std::move(repo_cwd);
    opts.extra_args = extra_args;
    opts.terminal = terminal;
    opts.grok_mode = grok_mode;
    opts.handoff_tag = handoff_tag;
    return launch_agent_with_options(opts);
}

Result<LaunchReport> launch_agent_with_options(const LaunchOptions& options) {
    if (!options.render_prompt && trim_copy(options.prompt).empty()) {
        return Result<LaunchReport>::failure("prompt is empty");
    }
    std::filesystem::path agent_bin;
    if (!options.dry_run) {
        auto bin = find_agent_bin(options.agent, options.bin_override);
        if (!bin) {
            return Result<LaunchReport>::failure(bin.message());
        }
        agent_bin = bin.value();
    } else if (auto bin = find_agent_bin(options.agent, options.bin_override)) {
        agent_bin = bin.value();
    }
    const ProjectConfig resolved_project = ProjectConfig::resolve_for_prompt(
        options.project.value_or(ProjectConfig{}), options.repo_cwd ? &*options.repo_cwd : nullptr);

    std::optional<std::filesystem::path> effective = options.repo_cwd;
    const std::filesystem::path* preamble_primary = nullptr;
    std::filesystem::path primary_keep;
    bool isolated_worktree = false;
    if (options.existing_worktree) {
        effective = options.existing_worktree;
        if (options.repo_cwd) {
            primary_keep = *options.repo_cwd;
            preamble_primary = &primary_keep;
            isolated_worktree = true;
        }
    } else if (agent_isolate_worktrees_enabled() && options.repo_cwd) {
        const std::vector<std::string>* links = resolved_project.worktree_links ? &*resolved_project.worktree_links : nullptr;
        auto worktree = prepare_agent_worktree(*options.repo_cwd, options.handoff_tag, links);
        if (!worktree) {
            return Result<LaunchReport>::failure(worktree.message());
        }
        primary_keep = *options.repo_cwd;
        preamble_primary = &primary_keep;
        effective = worktree.value();
        isolated_worktree = true;
    } else if (effective) {
        const auto copies = configured_worktree_copies(*effective);
        if (!copies.empty()) {
            auto copied = apply_worktree_copies(*effective, *effective, copies);
            if (!copied) {
                return Result<LaunchReport>::failure(copied.message());
            }
        }
    }

    std::vector<std::string> prepare_notes;
    if (isolated_worktree && effective && resolved_project.prepare_command && !trim_copy(*resolved_project.prepare_command).empty() &&
        options.function) {
        const std::string tmpl = trim_copy(*resolved_project.prepare_command);
        const auto& fn = *options.function;
        const std::string cmd = fill_template(tmpl, resolved_project, fn);
        const auto ran = run_shell_command(cmd, &*effective, false);
        if (ran.ok()) {
            const std::string out = trim_copy(ran.out);
            if (!out.empty()) {
                prepare_notes.push_back(fn.name + ": " + out);
            }
        } else {
            const std::string detail = trim_copy(!ran.err.empty() ? ran.err : ran.out);
            prepare_notes.push_back(fn.name + " (prepare failed, exit " + std::to_string(ran.status) +
                                    (detail.empty() ? ")" : "): " + detail));
        }
    }

    std::string prompt_body = options.render_prompt && effective ? options.render_prompt(*effective) : options.prompt;
    if (trim_copy(prompt_body).empty()) {
        return Result<LaunchReport>::failure("prompt is empty");
    }
    if (!prepare_notes.empty()) {
        prompt_body = "WORKTREE PRE-SCAFFOLDING:\n" + join_strings(prepare_notes, "\n") + "\n\n" + prompt_body;
    }

    const bool suppress_mcp = options.disable_mcp ? *options.disable_mcp : disable_mcp_enabled();
    std::optional<std::filesystem::path> opencode_config;
    if (suppress_mcp) {
        if (options.agent == AgentKind::Grok && effective) {
            const auto& primary_for_exclude = preamble_primary != nullptr ? *preamble_primary : *effective;
            (void)write_grok_no_mcp_config(*effective, primary_for_exclude);
        } else if (options.agent == AgentKind::OpenCode) {
            if (auto cfg = write_opencode_no_mcp_config()) {
                opencode_config = std::move(cfg.value());
            }
        }
    }

    const std::string body = with_repo_preamble_ex(prompt_body, effective ? &*effective : nullptr, preamble_primary);
    auto prompt_path = write_prompt_file_tagged(body, options.handoff_tag);
    if (!prompt_path) {
        return Result<LaunchReport>::failure(prompt_path.message());
    }
    std::string baseline;
    if (effective) {
        std::vector<std::string> ignores = {".grok", ".lagoon-worktrees"};
        if (resolved_project.worktree_links) {
            ignores.insert(ignores.end(), resolved_project.worktree_links->begin(), resolved_project.worktree_links->end());
        } else {
            ignores.emplace_back("extracted");
            ignores.emplace_back("build");
        }
        for (const auto& copy : configured_worktree_copies(preamble_primary != nullptr ? *preamble_primary : *effective)) {
            ignores.push_back(copy);
        }
        baseline = snapshot_worktree_baseline(*effective, ignores);
    }
    std::string terminal = "dry-run";
    std::uint64_t pid = 0;
    std::filesystem::path log_path = options.log_path;
    if (!options.dry_run) {
        if (options.headless) {
            const GrokLaunchMode spawn_mode = GrokLaunchMode::Run;
            const auto invoke = agent_invoke(options.agent, agent_bin, prompt_path.value(), effective ? &*effective : nullptr, options.extra_args, spawn_mode,
                                             opencode_config ? &*opencode_config : nullptr);
            if (log_path.empty()) {
                log_path = chaos_home() / "last-agent-headless.log";
            }
            auto spawned = spawn_headless_process(invoke, log_path);
            if (!spawned) {
                return Result<LaunchReport>::failure(spawned.message());
            }
            pid = spawned.value().pid;
            terminal = "headless";
        } else {
            const TerminalHost resolved_host = options.terminal == TerminalHost::Auto ? detect_host() : options.terminal;
            Result<std::string> host = Result<std::string>::failure("failed to launch terminal");
            if (resolved_host == TerminalHost::Windows) {
                const std::string ps_script =
                    agent_powershell_script(options.agent, agent_bin, prompt_path.value(), effective ? &*effective : nullptr, options.extra_args,
                                            options.grok_mode, opencode_config ? &*opencode_config : nullptr);
                auto script = write_windows_run_script_tagged(ps_script, options.handoff_tag);
                if (!script) {
                    return Result<LaunchReport>::failure(script.message());
                }
                host = spawn_windows_ps1(script.value());
            } else {
                const std::string shell =
                    agent_shell_command(options.agent, agent_bin, prompt_path.value(), effective ? &*effective : nullptr, options.extra_args, options.grok_mode,
                                        opencode_config ? &*opencode_config : nullptr);
                host = spawn_in_new_terminal_tagged(resolved_host, shell, options.handoff_tag);
            }
            if (!host) {
                return Result<LaunchReport>::failure(host.message());
            }
            terminal = host.value();
        }
    }
    LaunchReport report;
    report.agent = options.agent;
    report.grok_mode = options.headless ? GrokLaunchMode::Run : options.grok_mode;
    report.prompt_path = prompt_path.value();
    report.repo_cwd = effective;
    report.terminal = terminal;
    report.bin = agent_bin;
    report.pid = pid;
    report.log_path = log_path;
    report.baseline = std::move(baseline);
    report.headless = options.headless;
    return report;
}

std::uint64_t current_process_id() { return process_id(); }

Result<HeadlessProcess> spawn_headless_process(const AgentInvoke& invoke, const std::filesystem::path& log_path) {
    if (log_path.has_parent_path()) {
        std::error_code error;
        std::filesystem::create_directories(log_path.parent_path(), error);
    }
#ifdef _WIN32
    SECURITY_ATTRIBUTES security{};
    security.nLength = sizeof(security);
    security.bInheritHandle = TRUE;
    const HANDLE log = CreateFileW(log_path.wstring().c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &security, CREATE_ALWAYS,
                                   FILE_ATTRIBUTE_NORMAL, nullptr);
    if (log == INVALID_HANDLE_VALUE) {
        return Result<HeadlessProcess>::failure("cannot open log " + path_to_utf8(log_path));
    }
    std::filesystem::path program = invoke.bin;
    const std::string ext = ascii_lower(path_to_utf8(invoke.bin.extension()));
    const bool batch = ext == ".cmd" || ext == ".bat";
    if (batch) {
        program = path_from_utf8("cmd.exe");
    }
    std::wstring command = quote_windows_arg(program.wstring());
    if (batch) {
        // /s strips the outer quotes so a .cmd path with spaces stays one argument.
        command += L" /d /s /c \"";
        command += quote_windows_arg(invoke.bin.wstring());
        for (const auto& arg : invoke.args) {
            command += L" ";
            command += quote_windows_arg(path_from_utf8(arg).wstring());
        }
        command += L"\"";
    } else {
        for (const auto& arg : invoke.args) {
            command += L" ";
            command += quote_windows_arg(path_from_utf8(arg).wstring());
        }
    }
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    startup.hStdOutput = log;
    startup.hStdError = log;
    PROCESS_INFORMATION process{};
    std::wstring directory = invoke.cwd ? invoke.cwd->wstring() : L"";
    std::wstring env_block;
    LPVOID env_ptr = nullptr;
    if (invoke.opencode_config) {
        std::wstring current;
        if (wchar_t* env = GetEnvironmentStringsW()) {
            for (wchar_t* cursor = env; *cursor != L'\0';) {
                const std::wstring entry = cursor;
                current.append(entry);
                current.push_back(L'\0');
                cursor += entry.size() + 1;
            }
            FreeEnvironmentStringsW(env);
        }
        const std::wstring key = L"OPENCODE_CONFIG=";
        env_block = current;
        env_block += key + path_from_utf8(*invoke.opencode_config).wstring();
        env_block.push_back(L'\0');
        env_block.push_back(L'\0');
        env_ptr = env_block.data();
    }
    const DWORD flags = CREATE_NEW_PROCESS_GROUP | CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT;
    const BOOL ok = CreateProcessW(nullptr, command.data(), nullptr, nullptr, TRUE, flags, env_ptr, invoke.cwd ? directory.c_str() : nullptr, &startup,
                                   &process);
    CloseHandle(log);
    if (!ok) {
        return Result<HeadlessProcess>::failure("failed to start headless agent");
    }
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    HeadlessProcess spawned;
    spawned.pid = static_cast<std::uint64_t>(process.dwProcessId);
    return spawned;
#else
    const pid_t pid = fork();
    if (pid < 0) {
        return Result<HeadlessProcess>::failure("fork failed");
    }
    if (pid == 0) {
        setsid();
        const int fd = open(log_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (fd >= 0) {
            dup2(fd, STDOUT_FILENO);
            dup2(fd, STDERR_FILENO);
            if (fd > STDERR_FILENO) {
                close(fd);
            }
        }
        const int devnull = open("/dev/null", O_RDONLY);
        if (devnull >= 0) {
            dup2(devnull, STDIN_FILENO);
            if (devnull > STDERR_FILENO) {
                close(devnull);
            }
        }
        if (invoke.cwd) {
            if (chdir(invoke.cwd->c_str()) != 0) {
                _exit(127);
            }
        }
        if (invoke.opencode_config) {
            setenv("OPENCODE_CONFIG", invoke.opencode_config->c_str(), 1);
        }
        std::vector<std::string> storage;
        storage.push_back(invoke.bin.string());
        storage.insert(storage.end(), invoke.args.begin(), invoke.args.end());
        std::vector<char*> argv;
        for (auto& item : storage) {
            argv.push_back(item.data());
        }
        argv.push_back(nullptr);
        execvp(argv[0], argv.data());
        _exit(127);
    }
    HeadlessProcess spawned;
    spawned.pid = static_cast<std::uint64_t>(pid);
    return spawned;
#endif
}

bool process_is_running(std::uint64_t pid) {
    if (pid == 0) {
        return false;
    }
#ifdef _WIN32
    const HANDLE handle = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, static_cast<DWORD>(pid));
    if (handle == nullptr) {
        return false;
    }
    DWORD code = 0;
    const BOOL ok = GetExitCodeProcess(handle, &code);
    CloseHandle(handle);
    return ok && code == STILL_ACTIVE;
#else
    if (kill(static_cast<pid_t>(pid), 0) != 0) {
        return false;
    }
    const auto stat_path = path_from_utf8("/proc/" + std::to_string(pid) + "/stat");
    if (auto text = read_text_file(stat_path)) {
        const auto rparen = text.value().rfind(')');
        if (rparen != std::string::npos && rparen + 2 < text.value().size() && text.value()[rparen + 2] == 'Z') {
            return false;
        }
    }
    return true;
#endif
}

std::optional<int> reap_child_process(std::uint64_t pid) {
    if (pid == 0) {
        return 1;
    }
#ifdef _WIN32
    const HANDLE handle = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, static_cast<DWORD>(pid));
    if (handle == nullptr) {
        return 1;
    }
    const DWORD wait = WaitForSingleObject(handle, 0);
    if (wait == WAIT_TIMEOUT) {
        CloseHandle(handle);
        return std::nullopt;
    }
    DWORD code = 1;
    GetExitCodeProcess(handle, &code);
    CloseHandle(handle);
    return static_cast<int>(code);
#else
    int status = 0;
    const pid_t waited = waitpid(static_cast<pid_t>(pid), &status, WNOHANG);
    if (waited == 0) {
        return std::nullopt;
    }
    if (waited < 0) {
        if (kill(static_cast<pid_t>(pid), 0) == 0) {
            return std::nullopt;
        }
        return 1;
    }
    if (WIFEXITED(status)) {
        return WEXITSTATUS(status);
    }
    return 1;
#endif
}

void kill_process_tree(std::uint64_t pid) {
    if (pid == 0) {
        return;
    }
#ifdef _WIN32
    const auto taskkill = which_cmd("taskkill").value_or(path_from_utf8("taskkill.exe"));
    (void)run_command(taskkill, {"/PID", std::to_string(pid), "/T", "/F"}, nullptr, true);
#else
    (void)kill(static_cast<pid_t>(-static_cast<pid_t>(pid)), SIGTERM);
    (void)kill(static_cast<pid_t>(pid), SIGTERM);
    for (int attempt = 0; attempt < 20; ++attempt) {
        if (!process_is_running(pid)) {
            return;
        }
        usleep(50000);
    }
    (void)kill(static_cast<pid_t>(-static_cast<pid_t>(pid)), SIGKILL);
    (void)kill(static_cast<pid_t>(pid), SIGKILL);
    (void)reap_child_process(pid);
#endif
}

}  // namespace chaos
