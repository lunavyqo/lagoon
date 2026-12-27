#include "chaos/prompt.hpp"

#include "chaos/util.hpp"

namespace chaos {
namespace {

std::string sim_text(const std::optional<double>& sim) { return sim ? format_f64(*sim) : "undefined"; }

constexpr std::size_t max_disasm_lines = 90;

std::string draft_policy_block(const PromptOptions& options) {
    std::vector<std::string> lines = {
        "======================================================================",
        "DRAFT POLICY",
        "======================================================================",
        options.include_near_miss_draft ? "Near-miss drafts:  ALLOWED (included below when available)"
                                        : "Near-miss drafts:  OFF (not included; do not use stored near-miss drafts)",
        options.include_decompiler_draft
            ? "Decompiler drafts: ALLOWED (approximate C only — use for structure/types/callees, then rewrite to match)"
            : "Decompiler drafts: OFF (not included; do not use decompiler C scaffolds)",
    };
    return join_strings(lines, "\n");
}

}  // namespace

std::string prompt_header(const ProjectConfig& project, std::size_t count, const PromptOptions& options) {
    const std::string name = project.name.empty() ? "decomp" : project.name;
    std::vector<std::string> lines;
    if (count == 1) {
        lines.push_back("Match one " + name + " function to the retail binary, byte-for-byte.");
    } else {
        lines.push_back("Match " + std::to_string(count) + " " + name + " functions to the retail binary, byte-for-byte.");
    }
    if (project.setup) {
        lines.emplace_back();
        std::string setup = *project.setup;
        const auto pos = setup.find("{github}");
        if (pos != std::string::npos) {
            setup.replace(pos, 8, project.github);
        }
        lines.push_back("SETUP (once): " + setup);
    }
    if (project.compiler) {
        lines.emplace_back();
        lines.push_back("COMPILER: " + *project.compiler);
    }
    if (project.cpp_note) {
        lines.push_back(*project.cpp_note);
    }
    if (project.read_first) {
        lines.emplace_back();
        lines.push_back("READ FIRST: " + *project.read_first);
    }
    lines.emplace_back();
    lines.push_back(draft_policy_block(options));
    return join_strings(lines, "\n");
}

std::string prompt_section(const ProjectConfig& project, const ChaosFunction& function, const FunctionDetail* detail, const PromptOptions& options) {
    std::vector<std::string> lines;
    lines.push_back(std::string(70, '='));
    lines.push_back("FUNCTION: " + function.name + "   module: " + function.module + "   addr: 0x" + format_hex(function.addr) + "   size: " +
                    format_u64(function.size) + " bytes");
    if (project.verify_command) {
        lines.emplace_back("VERIFY every attempt:");
        lines.push_back("  " + fill_template(*project.verify_command, project, function));
    }
    if (function.sibling) {
        lines.push_back("CLOSEST MATCHED SIBLING (opcode similarity " + sim_text(function.sim) + "): src/" + *function.sibling +
                        ".c[pp] - use it as your scaffold.");
    }
    if (function.floor) {
        lines.push_back("NOTE: previously parked as \"" + *function.floor + "\".");
    }
    if (const auto near = resolve_near_miss_draft(function, detail, options)) {
        lines.emplace_back();
        const std::string div = near->draft_div ? format_u64(*near->draft_div) : "undefined";
        lines.push_back("NEAR-MISS DRAFT (" + div + " instruction(s) from matching) — start from this and verify to MATCH:");
        lines.emplace_back("```c");
        lines.push_back(trim_end_copy(near->text));
        lines.emplace_back("```");
    }
    const auto context = resolve_function_context(project, function, options);
    const bool context_has_decomp =
        context && (context->find("Hex-Rays") != std::string::npos || context->find("DECOMPILER DRAFT") != std::string::npos);
    if (!context_has_decomp) {
        if (const auto decomp = resolve_decompiler_draft(project, function, detail, options)) {
            lines.emplace_back();
            lines.push_back("DECOMPILER DRAFT (approximate C — NOT byte-matching). Use for structure/types/callees, then rewrite until verify reports MATCH:");
            lines.emplace_back("```c");
            lines.push_back(trim_end_copy(*decomp));
            lines.emplace_back("```");
        }
    }
    if (context) {
        lines.emplace_back();
        lines.push_back(*context);
    }
    if (detail && detail->disasm && !detail->disasm->empty()) {
        const auto& disasm = *detail->disasm;
        const bool truncated = disasm.size() > max_disasm_lines;
        std::vector<std::string> body;
        if (truncated) {
            body.insert(body.end(), disasm.begin(), disasm.begin() + static_cast<std::ptrdiff_t>(max_disasm_lines));
            body.push_back("... (" + std::to_string(disasm.size() - max_disasm_lines) + " more lines omitted to keep this prompt pasteable)");
        } else {
            body = disasm;
        }
        lines.emplace_back();
        if (truncated) {
            lines.push_back("TARGET DISASSEMBLY (first " + std::to_string(max_disasm_lines) + " of " + std::to_string(disasm.size()) +
                            " lines, annotated):");
        } else {
            lines.emplace_back("TARGET DISASSEMBLY (annotated, callees resolved):");
        }
        lines.emplace_back("```");
        lines.insert(lines.end(), body.begin(), body.end());
        if (detail->pool && !detail->pool->empty()) {
            lines.emplace_back();
            lines.emplace_back("pool slots:");
            std::size_t shown = 0;
            for (const auto& slot : *detail->pool) {
                if (shown >= 40) {
                    break;
                }
                lines.push_back("  " + slot);
                ++shown;
            }
        }
        lines.emplace_back("```");
    }
    return join_strings(lines, "\n");
}

std::vector<std::string> claims_block(const ProjectConfig& project, std::size_t count, const ClaimsSession* session) {
    if (!project.claims_api || trim_copy(*project.claims_api).empty()) {
        return {};
    }
    const char* each = count > 1 ? "EACH function above" : "the function above";
    const std::string handle = session && !session->handle.empty() ? session->handle : "YOUR_HANDLE";
    std::string api = trim_copy(*project.claims_api);
    while (!api.empty() && api.back() == '/') {
        api.pop_back();
    }
    std::vector<std::string> lines = {
        "======================================================================",
        "REQUIRED — CLAIMS (do this BEFORE writing code)",
        "======================================================================",
        "Coordinate locks via the live claims API (" + api + ").",
        "  1. Check active locks via GET " + api + " (or let try-lock detect conflicts). Skip any range locked by someone else; locks under \"" +
            handle + "\" are yours.",
        "  2. Claim " + std::string(each) + " under handle \"" + handle + "\" (exact GitHub login, no suffixes) before editing.",
        "  3. Renew active locks while working (TTL is finite).",
        "  4. On byte-identical MATCH: keep the lock intact (do not release).",
        "  5. On exit without MATCH: release every API lock you took.",
    };
    if (session != nullptr) {
        lines.emplace_back();
        lines.push_back("CLAIMS API KEY (send as X-Api-Key on every write): " + session->token);
        lines.push_back(std::string("For ") + each + ": POST " + api +
                        "/try-lock with JSON {\"module\": \"<module>\", \"start\": \"0x<addr>\", \"end\": \"0x<addr+size>\", \"handle\": \"" + handle +
                        "\", \"note\": \"optional\"}.");
        lines.push_back("Save claim.id; renew: POST " + api + "/{id}/renew {\"handle\":\"" + handle + "\"} · release: POST " + api +
                        "/{id}/release same body.");
        lines.push_back("Conflict → skip that function. 401 → key expired; continue without locking and tell the operator to re-sign-in. Full contract: GET " +
                        api + "/instructions.");
    } else {
        lines.emplace_back();
        lines.push_back("No session key is embedded in this prompt — use `lagoon claims` if LAGOON_CLAIMS_API_KEY is configured.");
    }
    return lines;
}

std::string prompt_footer(const ProjectConfig& project, std::size_t count, const PromptOptions& options) {
    std::vector<std::string> lines;
    if (project.rules) {
        lines.push_back("Rules: " + *project.rules);
    }
    const auto claims = claims_block(project, count, options.claims_session ? &*options.claims_session : nullptr);
    if (!claims.empty()) {
        if (!lines.empty()) {
            lines.emplace_back();
        }
        lines.insert(lines.end(), claims.begin(), claims.end());
    }
    if (!lines.empty()) {
        lines.emplace_back();
    }
    const char* multi = count > 1 ? " for each function, one at a time (verify before moving on)" : "";
    lines.push_back(std::string("Matched means byte-identical - iterate until the verify command reports a MATCH") + multi + ".");
    lines.push_back("Pull the latest changes, review, and work from there. Assume all local files are stale until you have pulled and reviewed.");
    if (options.include_near_miss_draft && project.near_miss_note) {
        lines.emplace_back();
        lines.push_back(*project.near_miss_note);
    }
    return join_strings(lines, "\n");
}

}  // namespace chaos
