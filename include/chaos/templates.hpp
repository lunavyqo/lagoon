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
inline constexpr const char* builtin_template_name = "Lagoon (match + provenance)";

inline constexpr std::string_view provenance_reasoning_levels[] = {"max", "xhigh", "high", "medium", "low", "none"};
inline constexpr std::string_view provenance_harness_presets[] = {"grok-build", "cursor-agent", "claude-code", "codex",
                                                                  "opencode",   "antigravity",  "manual"};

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
    std::optional<std::string> grok_terminal;
    std::string provenance_reasoning = "high";
    std::string provenance_harness = "grok-build";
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
    [[nodiscard]] std::string provenance_reasoning() const;
    [[nodiscard]] std::string provenance_harness() const;
    [[nodiscard]] Result<std::string> cycle_provenance_reasoning(int delta);
    [[nodiscard]] Result<std::string> cycle_provenance_harness(int delta);
    void reload();
    [[nodiscard]] const std::filesystem::path* path_for(std::string_view id) const;
    [[nodiscard]] Result<std::filesystem::path> editable_path(std::string_view id) const;
    [[nodiscard]] Result<std::filesystem::path> create_from_builtin(std::string_view id, const std::string* display_name) const;
    [[nodiscard]] Result<std::string> render(std::string_view id, const ProjectConfig& project, const std::vector<FunctionPrompt>& functions,
                                             const PromptOptions& options) const;
};

[[nodiscard]] std::string_view canonical_template_id(std::string_view id);
[[nodiscard]] bool is_builtin_template_id(std::string_view id);
[[nodiscard]] UserConfig load_user_config(const std::filesystem::path& path);
[[nodiscard]] Result<void> save_user_config(const std::filesystem::path& path, const UserConfig& config);
[[nodiscard]] std::string preferred_editor();
[[nodiscard]] Result<void> open_in_editor(const std::filesystem::path& path);
[[nodiscard]] Result<std::string> sanitize_template_id(std::string_view raw);
[[nodiscard]] std::string chaos_viewer_scaffold_toml(std::string_view display_name);
[[nodiscard]] std::string render_user_template(const UserTemplateFile& file, const ProjectConfig& project,
                                               const std::vector<FunctionPrompt>& functions, const PromptOptions& options);

}  // namespace chaos
