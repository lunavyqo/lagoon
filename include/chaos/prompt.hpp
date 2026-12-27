#pragma once

#include "chaos/claims.hpp"
#include "chaos/schema.hpp"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace chaos {

inline constexpr std::size_t batch_max = 16;

struct NearMissDraft {
    std::string text;
    std::optional<std::uint64_t> draft_div;
};

struct PromptOptions {
    std::optional<ClaimsSession> claims_session;
    bool include_near_miss_draft = true;
    bool include_decompiler_draft = true;
    std::optional<std::filesystem::path> decompiler_dir;
    std::optional<std::filesystem::path> local_repo;
    std::optional<std::filesystem::path> context_cwd;
    bool run_context_command = true;
    std::optional<std::string> quick_addition;
};

struct FunctionPrompt {
    ChaosFunction function;
    std::optional<FunctionDetail> detail;
};

[[nodiscard]] std::string append_quick_addition(std::string body, const PromptOptions& options);
[[nodiscard]] bool is_decompiler_scaffold_text(std::string_view text);
[[nodiscard]] std::optional<std::string> load_decomp_dump_file(const std::filesystem::path& dir, std::uint64_t addr);
[[nodiscard]] std::optional<std::string> load_decomp_dump_for_function(const std::filesystem::path& dir, const ChaosFunction& function);
[[nodiscard]] std::optional<std::string> resolve_decompiler_draft(const ChaosFunction& function, const FunctionDetail* detail,
                                                                  const PromptOptions& options);
[[nodiscard]] std::optional<std::string> resolve_decompiler_draft(const ProjectConfig& project, const ChaosFunction& function,
                                                                  const FunctionDetail* detail, const PromptOptions& options);
[[nodiscard]] std::optional<std::string> resolve_function_context(const ProjectConfig& project, const ChaosFunction& function,
                                                                  const PromptOptions& options);
void clear_context_cache();
[[nodiscard]] std::optional<NearMissDraft> resolve_near_miss_draft(const ChaosFunction& function, const FunctionDetail* detail,
                                                                   const PromptOptions& options);
[[nodiscard]] std::string build_prompt(const ProjectConfig& project, const std::vector<FunctionPrompt>& functions, const PromptOptions& options);
[[nodiscard]] std::string build_builtin_prompt(const ProjectConfig& project, const std::vector<FunctionPrompt>& functions, const PromptOptions& options);
[[nodiscard]] std::vector<std::string> claims_block(const ProjectConfig& project, std::size_t count, const ClaimsSession* session);

}  // namespace chaos
