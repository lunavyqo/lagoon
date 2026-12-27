#include "chaos/prompt.hpp"

#include "chaos/util.hpp"

#include <algorithm>
#include <unordered_map>

namespace chaos {
namespace {

std::unordered_map<std::string, std::string>& context_cache() {
    static std::unordered_map<std::string, std::string> cache;
    return cache;
}

bool is_safe_filename_stem(std::string_view name) {
    if (name.empty()) {
        return false;
    }
    return name.find('/') == std::string_view::npos && name.find('\\') == std::string_view::npos &&
           name.find("..") == std::string_view::npos;
}

std::vector<std::string> module_subdir_candidates(std::string_view module) {
    std::vector<std::string> out;
    auto push_unique = [&](std::string value) {
        if (!value.empty() && is_safe_filename_stem(value) &&
            std::find(out.begin(), out.end(), value) == out.end()) {
            out.push_back(std::move(value));
        }
    };
    const std::string raw = trim_copy(module);
    const std::string lower = ascii_lower(raw);
    push_unique(raw);
    push_unique(lower);
    const auto dot = lower.find('.');
    const std::string stem = dot == std::string::npos ? lower : lower.substr(0, dot);
    push_unique(stem);
    const auto sep = stem.find('_');
    if (sep != std::string::npos) {
        push_unique(stem.substr(0, sep));
    }
    return out;
}

std::optional<std::string> load_from_dir_for_function(const std::filesystem::path& dir, const ChaosFunction& function) {
    std::error_code error;
    if (!std::filesystem::is_directory(dir, error)) {
        return std::nullopt;
    }
    std::vector<std::filesystem::path> candidates;
    if (is_safe_filename_stem(function.name)) {
        candidates.push_back(dir / (function.name + ".c"));
    }
    const std::string hex8_lo = format_hex_pad(function.addr, 8);
    const std::string hex8_hi = format_hex_pad_upper(function.addr, 8);
    candidates.push_back(dir / ("0x" + hex8_lo + ".c"));
    candidates.push_back(dir / ("0x" + format_hex(function.addr) + ".c"));
    candidates.push_back(dir / (hex8_lo + ".c"));
    candidates.push_back(dir / ("func_" + hex8_hi + ".c"));
    candidates.push_back(dir / ("func_" + hex8_lo + ".c"));
    candidates.push_back(dir / ("sub_" + hex8_hi + ".c"));
    candidates.push_back(dir / ("sub_" + hex8_lo + ".c"));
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

std::optional<std::string> load_decomp_dump_for_function(const std::filesystem::path& dir, const ChaosFunction& function) {
    std::error_code error;
    if (!std::filesystem::is_directory(dir, error)) {
        return std::nullopt;
    }
    if (const auto direct = load_from_dir_for_function(dir, function)) {
        return direct;
    }
    for (const auto& sub : module_subdir_candidates(function.module)) {
        if (const auto nested = load_from_dir_for_function(dir / path_from_utf8(sub), function)) {
            return nested;
        }
    }
    return std::nullopt;
}

std::optional<std::string> resolve_decompiler_draft(const ProjectConfig& project, const ChaosFunction& function, const FunctionDetail* detail,
                                                    const PromptOptions& options) {
    if (!options.include_decompiler_draft) {
        return std::nullopt;
    }
    if (options.decompiler_dir) {
        if (const auto text = load_decomp_dump_for_function(*options.decompiler_dir, function)) {
            return text;
        }
    }
    if (project.decompiler_dir && !trim_copy(*project.decompiler_dir).empty()) {
        std::filesystem::path configured = path_from_utf8(trim_copy(*project.decompiler_dir));
        if (configured.is_relative() && options.local_repo) {
            configured = *options.local_repo / configured;
        }
        if (const auto text = load_decomp_dump_for_function(configured, function)) {
            return text;
        }
    }
    if (options.local_repo) {
        for (const char* folder : {"hexrays_out", "ghidra_out", "build/ida/decompiled"}) {
            if (const auto text = load_decomp_dump_for_function(*options.local_repo / path_from_utf8(folder), function)) {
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

std::optional<std::string> resolve_decompiler_draft(const ChaosFunction& function, const FunctionDetail* detail, const PromptOptions& options) {
    return resolve_decompiler_draft(ProjectConfig{}, function, detail, options);
}

void clear_context_cache() { context_cache().clear(); }

std::optional<std::string> resolve_function_context(const ProjectConfig& project, const ChaosFunction& function, const PromptOptions& options) {
    if (!options.run_context_command || !project.context_command) {
        return std::nullopt;
    }
    const std::string tmpl = trim_copy(*project.context_command);
    if (tmpl.empty()) {
        return std::nullopt;
    }
    const std::filesystem::path* cwd = options.context_cwd ? &*options.context_cwd : (options.local_repo ? &*options.local_repo : nullptr);
    const std::string expanded = fill_template(tmpl, project, function);
    const std::string key = (cwd != nullptr ? path_to_utf8(*cwd) : std::string{}) + "\n" + expanded;
    auto& cache = context_cache();
    if (const auto found = cache.find(key); found != cache.end()) {
        return found->second.empty() ? std::nullopt : std::optional<std::string>(found->second);
    }
    const auto ran = run_shell_command(expanded, cwd, false);
    const std::string output = ran.ok() ? trim_end_copy(ran.out) : std::string{};
    if (cache.size() >= 256) {
        cache.clear();
    }
    cache.emplace(key, output);
    if (output.empty()) {
        return std::nullopt;
    }
    return output;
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
