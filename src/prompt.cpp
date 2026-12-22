#include "chaos/prompt.hpp"

#include "chaos/util.hpp"

#include <algorithm>

namespace chaos {
namespace {

std::string head_text(std::string_view text) {
    const std::size_t count = std::min<std::size_t>(text.size(), 400);
    return std::string(text.substr(0, count));
}

}  // namespace

std::string prompt_header(const ProjectConfig& project, std::size_t count, const PromptOptions& options);
std::string prompt_section(const ProjectConfig& project, const ChaosFunction& function, const FunctionDetail* detail, const PromptOptions& options);
std::string prompt_footer(const ProjectConfig& project, std::size_t count, const PromptOptions& options);

std::string append_quick_addition(std::string body, const PromptOptions& options) {
    if (!options.quick_addition) {
        return body;
    }
    const std::string addition = trim_copy(*options.quick_addition);
    if (addition.empty()) {
        return body;
    }
    if (body.empty() || body.back() != '\n') {
        body.push_back('\n');
    }
    body += "\n======================================================================\nQUICK ADDITION\n======================================================================\n";
    body += addition;
    if (addition.empty() || addition.back() != '\n') {
        body.push_back('\n');
    }
    return body;
}

bool is_decompiler_scaffold_text(std::string_view text) {
    const std::string head = head_text(text);
    return head.find("GHIDRA SCAFFOLD") != std::string::npos ||
           (head.find("Ghidra") != std::string::npos && head.find("decompiler") != std::string::npos) ||
           head.find("/* The decompiler") != std::string::npos || head.find("HEXRAYS SCAFFOLD") != std::string::npos ||
           head.find("HEX-RAYS SCAFFOLD") != std::string::npos || head.find("Hex-Rays") != std::string::npos ||
           head.find("hexrays") != std::string::npos;
}

std::optional<std::string> load_decomp_dump_file(const std::filesystem::path& dir, std::uint64_t addr) {
    std::error_code error;
    if (!std::filesystem::is_directory(dir, error)) {
        return std::nullopt;
    }
    const std::filesystem::path candidates[] = {
        dir / ("0x" + format_hex_pad(addr, 8) + ".c"),
        dir / ("0x" + format_hex(addr) + ".c"),
        dir / (format_hex_pad(addr, 8) + ".c"),
    };
    for (const auto& path : candidates) {
        auto text = read_text_file(path);
        if (!text.ok()) {
            continue;
        }
        const std::string trimmed = trim_copy(text.value());
        if (!trimmed.empty()) {
            return trimmed;
        }
    }
    return std::nullopt;
}

std::optional<std::string> resolve_decompiler_draft(const ChaosFunction& function, const FunctionDetail* detail, const PromptOptions& options) {
    if (!options.include_decompiler_draft) {
        return std::nullopt;
    }
    if (options.decompiler_dir) {
        if (const auto text = load_decomp_dump_file(*options.decompiler_dir, function.addr)) {
            return text;
        }
    }
    if (options.local_repo) {
        for (const char* folder : {"hexrays_out", "ghidra_out"}) {
            if (const auto text = load_decomp_dump_file(*options.local_repo / folder, function.addr)) {
                return text;
            }
        }
    }
    if (detail && detail->draft && is_decompiler_scaffold_text(*detail->draft)) {
        const std::string trimmed = trim_copy(*detail->draft);
        if (!trimmed.empty()) {
            return trimmed;
        }
    }
    return std::nullopt;
}

std::optional<NearMissDraft> resolve_near_miss_draft(const ChaosFunction& function, const FunctionDetail* detail, const PromptOptions& options) {
    if (!options.include_near_miss_draft) {
        return std::nullopt;
    }
    if (detail && detail->draft && !is_decompiler_scaffold_text(*detail->draft)) {
        const std::string trimmed = trim_copy(*detail->draft);
        if (!trimmed.empty()) {
            NearMissDraft draft;
            draft.text = trimmed;
            draft.draft_div = detail->draft_div ? detail->draft_div : function.div;
            return draft;
        }
    }
    return std::nullopt;
}

std::string build_builtin_prompt(const ProjectConfig& project_in, const std::vector<FunctionPrompt>& functions, const PromptOptions& options) {
    const ProjectConfig project =
        ProjectConfig::resolve_for_prompt(project_in, options.local_repo ? &*options.local_repo : nullptr);
    const std::size_t count = functions.empty() ? 1 : functions.size();
    std::vector<std::string> parts;
    parts.push_back(prompt_header(project, count, options));
    for (const auto& item : functions) {
        parts.push_back(prompt_section(project, item.function, item.detail ? &*item.detail : nullptr, options));
    }
    parts.push_back(prompt_footer(project, count, options));
    return append_quick_addition(join_strings(parts, "\n\n"), options);
}

std::string build_prompt(const ProjectConfig& project, const std::vector<FunctionPrompt>& functions, const PromptOptions& options) {
    return build_builtin_prompt(project, functions, options);
}

}  // namespace chaos
