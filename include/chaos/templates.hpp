#pragma once

#include "chaos/prompt.hpp"
#include "chaos/result.hpp"

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace chaos {

inline constexpr const char* builtin_template_id = "lagoon";
inline constexpr const char* builtin_template_name = "Lagoon";

struct UserConfig {
    std::string default_template = builtin_template_id;
    std::optional<std::string> default_agent;
    std::optional<std::string> grok_bin;
    std::optional<std::string> codex_bin;
    std::optional<std::string> claude_bin;
    std::optional<std::string> antigravity_bin;
    std::optional<std::string> cursor_bin;
    std::optional<std::string> grok_mode;
    std::vector<std::string> grok_extra_args;
    std::vector<std::string> codex_extra_args;
    std::vector<std::string> claude_extra_args;
    std::vector<std::string> antigravity_extra_args;
    std::vector<std::string> cursor_extra_args;
    std::optional<std::string> opencode_bin;
    std::vector<std::string> opencode_extra_args;
    std::optional<std::string> grok_default_repo;
    bool agent_isolate_worktrees = true;
    bool disable_mcp = false;
    std::optional<std::string> grok_terminal;
    std::vector<std::string> worktree_copies;
    std::vector<std::string> queue_branch_prefixes;
    bool queue_branch_scan_files = false;
};

struct UserTemplateFile {
    std::string name;
    std::string description;
    std::string header;
    std::string function;
    std::string footer;
};

struct TemplateEntry {
    std::string id;
    std::string name;
    std::string description;
    bool builtin = false;
    std::optional<UserTemplateFile> user;
    std::optional<std::filesystem::path> path;
};

struct TemplateStore {
    UserConfig config;
    std::filesystem::path config_path;
    std::filesystem::path templates_dir;
    std::vector<TemplateEntry> entries;

    [[nodiscard]] static TemplateStore load();
    [[nodiscard]] std::string default_id() const;
    [[nodiscard]] const TemplateEntry* get(std::string_view id) const;
    [[nodiscard]] std::optional<std::size_t> index_of(std::string_view id) const;
    [[nodiscard]] std::string cycle_id(std::string_view current, int delta) const;
    [[nodiscard]] Result<void> set_default(std::string_view id);
    [[nodiscard]] Result<void> set_default_agent(std::string_view agent_id);
    void reload();
    [[nodiscard]] const std::filesystem::path* path_for(std::string_view id) const;
    [[nodiscard]] Result<std::filesystem::path> editable_path(std::string_view id) const;
    [[nodiscard]] Result<std::filesystem::path> create_from_builtin(std::string_view id, const std::string* display_name) const;
    [[nodiscard]] Result<std::string> render(std::string_view id, const ProjectConfig& project, const FunctionPrompt& function,
                                             const PromptOptions& options) const;
};

[[nodiscard]] bool is_builtin_template_id(std::string_view id);
[[nodiscard]] UserConfig load_user_config(const std::filesystem::path& path);
[[nodiscard]] Result<void> save_user_config(const std::filesystem::path& path, const UserConfig& config);
[[nodiscard]] std::string preferred_editor();
[[nodiscard]] Result<void> open_in_editor(const std::filesystem::path& path);
[[nodiscard]] Result<std::string> sanitize_template_id(std::string_view raw);
[[nodiscard]] std::string lagoon_scaffold_toml(std::string_view display_name);
[[nodiscard]] std::string render_user_template(const UserTemplateFile& file, const ProjectConfig& project, const FunctionPrompt& function,
                                               const PromptOptions& options);

}  // namespace chaos
