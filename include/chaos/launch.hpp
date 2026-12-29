#pragma once

#include "chaos/result.hpp"
#include "chaos/schema.hpp"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace chaos {

enum class AgentKind { Grok, Codex, Claude, Cursor, OpenCode, Antigravity };

inline constexpr AgentKind agent_kinds[] = {AgentKind::Grok,     AgentKind::Codex,      AgentKind::Claude,
                                            AgentKind::Cursor,   AgentKind::OpenCode,   AgentKind::Antigravity};
inline constexpr std::size_t agent_kind_count = sizeof(agent_kinds) / sizeof(agent_kinds[0]);

[[nodiscard]] std::optional<AgentKind> parse_agent_kind(std::string_view text);
[[nodiscard]] const char* agent_id(AgentKind kind);
[[nodiscard]] const char* agent_label(AgentKind kind);
[[nodiscard]] const char* agent_short_bin(AgentKind kind);
[[nodiscard]] std::size_t agent_index(AgentKind kind);

enum class GrokLaunchMode { Interactive, Run };

[[nodiscard]] std::optional<GrokLaunchMode> parse_grok_launch_mode(std::string_view text);
[[nodiscard]] const char* grok_launch_mode_str(GrokLaunchMode mode);

enum class TerminalHost { Auto, MacTerminal, ITerm, Linux, Windows };

[[nodiscard]] std::optional<TerminalHost> parse_terminal_host(std::string_view text);

struct LaunchReport {
    AgentKind agent = AgentKind::Grok;
    GrokLaunchMode grok_mode = GrokLaunchMode::Interactive;
    std::filesystem::path prompt_path;
    std::optional<std::filesystem::path> repo_cwd;
    std::string terminal;
    std::filesystem::path bin;
    std::uint64_t pid = 0;
    std::filesystem::path log_path;
    std::string baseline;
    bool headless = false;
};

struct AgentInvoke {
    std::filesystem::path bin;
    std::vector<std::string> args;
    std::optional<std::filesystem::path> cwd;
    std::optional<std::string> opencode_config;
};

struct HeadlessProcess {
    std::uint64_t pid = 0;
};

[[nodiscard]] Result<std::filesystem::path> find_agent_bin(AgentKind agent, const std::string* override_path);
[[nodiscard]] Result<std::filesystem::path> find_grok_bin(const std::string* override_path);
[[nodiscard]] Result<std::filesystem::path> write_prompt_file(std::string_view prompt);
[[nodiscard]] Result<std::filesystem::path> write_prompt_file_tagged(std::string_view prompt, const std::string* tag);
[[nodiscard]] std::string bootstrap_message(const std::filesystem::path& prompt_path);
[[nodiscard]] std::string with_repo_preamble(std::string_view prompt, const std::filesystem::path* repo);
[[nodiscard]] std::string with_repo_preamble_ex(std::string_view prompt, const std::filesystem::path* repo, const std::filesystem::path* primary);
[[nodiscard]] bool agent_isolate_worktrees_enabled();
[[nodiscard]] bool disable_mcp_enabled();
[[nodiscard]] std::string sanitize_worktree_slug(std::string_view tag);
inline constexpr const char* agent_worktree_dir = ".lagoon-worktrees";
[[nodiscard]] Result<std::filesystem::path> prepare_agent_worktree(const std::filesystem::path& primary, const std::string* tag);
[[nodiscard]] Result<std::filesystem::path> prepare_agent_worktree(const std::filesystem::path& primary, const std::string* tag,
                                                                   const std::vector<std::string>* worktree_links);
[[nodiscard]] Result<void> apply_worktree_copies(const std::filesystem::path& primary, const std::filesystem::path& worktree,
                                                 const std::vector<std::string>& copies);
[[nodiscard]] std::string snapshot_worktree_baseline(const std::filesystem::path& worktree, const std::vector<std::string>& ignore_paths);
[[nodiscard]] std::vector<std::string> configured_worktree_copies(const std::filesystem::path& primary);
[[nodiscard]] Result<void> write_grok_no_mcp_config(const std::filesystem::path& worktree, const std::filesystem::path& primary);
[[nodiscard]] Result<std::filesystem::path> write_opencode_no_mcp_config();
[[nodiscard]] std::optional<std::filesystem::path> resolve_repo_cwd(const std::string* profile_local_repo, const std::string* config_default_repo,
                                                                    const std::string* load_input, const std::filesystem::path* source_path);
[[nodiscard]] std::optional<std::filesystem::path> cwd_from_load_input(const std::string* load_input, const std::filesystem::path* source_path);
[[nodiscard]] std::string applescript_string(std::string_view text);
[[nodiscard]] AgentInvoke agent_invoke(AgentKind agent, const std::filesystem::path& bin, const std::filesystem::path& prompt_path,
                                       const std::filesystem::path* cwd, const std::vector<std::string>& extra_args, GrokLaunchMode grok_mode,
                                       const std::filesystem::path* opencode_config = nullptr);
[[nodiscard]] std::string agent_shell_command(AgentKind agent, const std::filesystem::path& bin, const std::filesystem::path& prompt_path,
                                              const std::filesystem::path* cwd, const std::vector<std::string>& extra_args, GrokLaunchMode grok_mode,
                                              const std::filesystem::path* opencode_config = nullptr);
[[nodiscard]] std::string agent_powershell_script(AgentKind agent, const std::filesystem::path& bin, const std::filesystem::path& prompt_path,
                                                  const std::filesystem::path* cwd, const std::vector<std::string>& extra_args, GrokLaunchMode grok_mode,
                                                  const std::filesystem::path* opencode_config = nullptr);
[[nodiscard]] std::string grok_shell_command(const std::filesystem::path& bin, GrokLaunchMode mode, const std::filesystem::path& prompt_path,
                                             const std::filesystem::path* cwd, const std::vector<std::string>& extra_args);
[[nodiscard]] Result<std::string> spawn_in_new_terminal(TerminalHost host, std::string_view shell_cmd);
[[nodiscard]] Result<std::string> spawn_in_new_terminal_tagged(TerminalHost host, std::string_view shell_cmd, const std::string* handoff_tag);
[[nodiscard]] Result<std::filesystem::path> write_run_script(std::string_view shell_cmd);
[[nodiscard]] Result<std::filesystem::path> write_run_script_tagged(std::string_view shell_cmd, const std::string* tag);
[[nodiscard]] Result<std::filesystem::path> write_windows_run_script_tagged(std::string_view ps_script, const std::string* tag);
[[nodiscard]] Result<LaunchReport> launch_agent(AgentKind agent, std::string_view prompt, const std::string* bin_override,
                                                std::optional<std::filesystem::path> repo_cwd, const std::vector<std::string>& extra_args, TerminalHost terminal,
                                                GrokLaunchMode grok_mode);
[[nodiscard]] Result<LaunchReport> launch_agent_tagged(AgentKind agent, std::string_view prompt, const std::string* bin_override,
                                                       std::optional<std::filesystem::path> repo_cwd, const std::vector<std::string>& extra_args,
                                                       TerminalHost terminal, GrokLaunchMode grok_mode, const std::string* handoff_tag);

struct LaunchOptions {
    AgentKind agent = AgentKind::Grok;
    std::string prompt;
    const std::string* bin_override = nullptr;
    std::optional<std::filesystem::path> repo_cwd;
    std::vector<std::string> extra_args;
    TerminalHost terminal = TerminalHost::Auto;
    GrokLaunchMode grok_mode = GrokLaunchMode::Interactive;
    const std::string* handoff_tag = nullptr;
    std::optional<ProjectConfig> project;
    std::optional<ChaosFunction> function;
    std::optional<bool> disable_mcp;
    std::function<std::string(const std::filesystem::path& effective_cwd)> render_prompt;
    bool dry_run = false;
    bool headless = false;
    std::filesystem::path log_path;
    std::optional<std::filesystem::path> existing_worktree;
};

[[nodiscard]] Result<HeadlessProcess> spawn_headless_process(const AgentInvoke& invoke, const std::filesystem::path& log_path);
[[nodiscard]] bool process_is_running(std::uint64_t pid);
[[nodiscard]] std::optional<int> reap_child_process(std::uint64_t pid);
void kill_process_tree(std::uint64_t pid);
[[nodiscard]] std::uint64_t current_process_id();

[[nodiscard]] Result<LaunchReport> launch_agent_with_options(const LaunchOptions& options);

}  // namespace chaos
