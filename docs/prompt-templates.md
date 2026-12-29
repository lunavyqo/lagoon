# Prompt templates

`lagoon` ships **built-in** prompts plus optional user TOML templates. You can
pick them in the TUI and set a default.

| Built-in id | When to use |
|-------------|-------------|
| **`lagoon`** | **Default built-in** — clean, project-agnostic matching prompt |

Custom user templates are never auto-switched.

## Where files live

Override the root with `LAGOON_HOME` (useful in tests). Otherwise:

```text
~/.config/lagoon/                 # or $XDG_CONFIG_HOME/lagoon
  config.toml                    # default_template = "lagoon"
  templates/
    short.toml                   # seeded example on first run
    my-style.toml                # your templates (id = file stem)
```

```bash
lagoon templates dir
lagoon templates list
lagoon templates default short    # set default
lagoon templates default          # print default
```

## TUI

On the **Prompt** page (`3`):

| Key | Action |
|-----|--------|
| `t` / `Shift+t` | Next / previous template (saves as default) |
| `n` | **New** template: creates an editable copy of the built-in layout |
| `e` | **Edit** current user template in `$EDITOR` / nano (not the built-in) |
| `c` | Copy rendered prompt |
| `g` | Launch the **default** coding agent in a new terminal (lagoon stays open) |
| `Shift+g` | **Agent picker**: Grok / Codex / Claude / Cursor / OpenCode / Antigravity · enter launch · **`d`** set default |
| `d` | Toggle **near-miss drafts** (atlas detail `draft`) |
| `h` | Toggle **decompiler drafts** (`--decompiler-dir`, `hexrays_out/`, `ghidra_out/`, or decompiler detail `draft`) |

**Compiler / verify are not hard-coded in the CLI.** They come from the atlas
`project` block, with `local_repo`’s `tools/lagoon.config.json` overlaying
non-empty fields when present. Update that JSON (or regenerate the atlas) when
the decomp changes its matching pin.

**Fresh matching (no existing C):** turn **drafts off** (`d`) and optionally decompiler
off (`h`), so the prompt is disasm + verify only.

CLI:

```bash
lagoon prompt --id '…'                   # drafts + decompiler scaffolds on by default
lagoon prompt --id '…' --no-drafts       # ignore stored near-miss drafts
lagoon prompt --id '…' --no-decompiler   # ignore decompiler scaffolds
lagoon prompt --id '…' --decompiler-dir PATH
# One-off notes at the end (no new template; this process only — not saved):
lagoon prompt --id '…' --append "Prefer -O2; keep signature intact."
lagoon prompt --id '…' -A "…"            # short form; alias --quick-addition
```

### Quick addition (no new template, nothing saved)

Appends a `QUICK ADDITION` block after the stock/user prompt.

| Where | How |
|---|---|
| **TUI (primary)** | Prompt page · press **`a`** · type note · **enter**. Empty + enter clears. **Session RAM only** — never written to config/disk. Gone when you quit. Title shows `add:on` / `add:off`. |
| **CLI** | `lagoon prompt --append "…"` / `-A` / `--quick-addition` for that one command. |

Prefer this over inventing a full custom template for a short sticky note.

Title shows the template name; `★` means it is the saved default.

### Launch coding agents (`g` / `Shift+g`)

Supported CLIs (interactive TUI in a **separate terminal**):

| Agent | Binary | Notes |
|---|---|---|
| **Grok Build** (default) | `grok` | `--fullscreen` + bootstrap; opt-in headless via `grok_mode` |
| **Codex** | `codex` | `codex -C <repo> "<bootstrap>"` |
| **Claude Code** | `claude` | `claude --add-dir <repo> "<bootstrap>"` |
| **Cursor CLI** | `cursor-agent` | `cd <repo> && cursor-agent --approve-mcps --trust "<bootstrap>"` (IDA MCP via `~/.cursor/mcp.json`, not Grok’s config) |
| **OpenCode** | `opencode` | `cd <repo> && opencode --auto --prompt "<bootstrap>"` (IDA MCP via `~/.config/opencode/opencode.json`) |
| **Antigravity** | `agy` | `agy --add-dir <repo> --prompt-interactive "<bootstrap>"` |

Run lagoon from the checkout so tools edit that tree. `LAGOON_LOCAL_REPO` overrides it.

Resolution order for the agent cwd:

1. `LAGOON_LOCAL_REPO`
2. The checkout that holds the local atlas (`data/` and `docs/` count as inside the checkout)
3. `grok_default_repo` in `config.toml`

Optional keys in `~/.config/lagoon/config.toml`:

```toml
default_agent = "grok"            # grok | codex | claude | cursor | opencode | antigravity
grok_bin = "grok"
codex_bin = "codex"
claude_bin = "claude"
cursor_bin = "cursor-agent"
opencode_bin = "opencode"
antigravity_bin = "agy"
grok_mode = "interactive"         # Grok only: interactive | run (headless)
grok_extra_args = []
codex_extra_args = []
claude_extra_args = []
cursor_extra_args = []
opencode_extra_args = []
antigravity_extra_args = []
grok_default_repo = "~/src/my-decomp"
grok_terminal = "auto"            # auto | terminal | iterm | linux | windows
worktree_copies = []              # local files copied into each agent worktree
queue_branch_prefixes = ["lagoon"] # branch prefixes scanned for already-matched functions
queue_branch_scan_files = false   # if a prefixed branch has no address, read added slice files
```

- Full match text is written to `~/.config/lagoon/last-agent-prompt.md` (and
  legacy `last-grok-prompt.md`). Agents get a short bootstrap pointing at that
  file so argv stays small.
- **One function per chat.** **`b`** queues the selected function as its own
  batch. **`g`** opens one agent window per non-empty batch. Multi-batch
  launches write `last-agent-prompt-batchN.md` and
  `last-agent-run-batchN.command` so concurrent windows do not overwrite each
  other; the untagged paths still point at the last handoff.
- Launcher script: `~/.config/lagoon/last-agent-run.command` (macOS `open`).
- Prompt is always copied to the clipboard as a fallback (active batch).
- In the picker, **`d`** saves `default_agent` for next **`g`**.

### New template flow

1. Press **`n`** on Prompt.
2. Edit the id (default `my-template`; letters, digits, `-`, `_` only).
3. **Enter** writes `~/.config/lagoon/templates/<id>.toml` as an editable copy of the
   built-in Lagoon layout, then opens it in your editor.
4. Save and quit the editor. Chaos reloads the list and selects your new id.

Editor resolution: **`$VISUAL`**, then **`$EDITOR`**, then **`nano`**.

Examples:

```bash
export EDITOR=vim
export VISUAL='code -w'   # VS Code, wait until closed
```

## CLI

```bash
lagoon prompt --id 'arm9:0x02000000' --repo https://github.com/you/decomp
lagoon prompt --id '…' --template short
lagoon launch --id 'arm9:0x02000000' --agent grok --mode run
lagoon launch --id 'arm9:0x02000000' --id 'arm9:0x02000100' --dry-run --json
lagoon launch --id 'arm9:0x02000000' --dry-run --json

# Create + open in editor (same scaffold as TUI n)
lagoon templates new my-style
lagoon templates new my-style --name "My style"
lagoon templates new my-style --no-edit   # only write the file

# Edit an existing user template (default id if omitted)
lagoon templates edit my-style
lagoon templates edit
```

## User template format (TOML)

```toml
name = "Short"
description = "Optional blurb for templates list"

header = """
Match {n} {project_name} function(s).
Compiler: {compiler}
"""

# Required. Emitted for the selected function.
function = """
======================================================================
FUNCTION: {name}   module: {module}   addr: 0x{addrHex}   size: {size}
{section_verify}
{section_sibling}
{section_draft}
{section_disasm}
"""

footer = """
{section_claims}
Rules: {rules}
"""
```

Rendered as `header`, then each `function`, then `footer`, joined with blank lines
(`\n\n`). Empty `header` / `footer` are skipped.

### Placeholders — header / footer

| Token | Meaning |
|-------|---------|
| `{n}` | Batch size (or 1) |
| `{project_name}` | `project.name` |
| `{github}` | Project GitHub URL |
| `{github_target}` | ` to {github}` or empty |
| `{compiler}` `{setup}` `{rules}` `{read_first}` `{cpp_note}` `{near_miss_note}` | From atlas `project` block |
| `{claims_api}` | Claims API base if any |
| `{section_claims}` | Live claims API block (when `claimsApi` is set) |

### Placeholders — function body

| Token | Meaning |
|-------|---------|
| `{name}` `{module}` `{id}` | Function identity |
| `{addr}` `{addrHex}` `{size}` `{sizeHex}` | Address / size |
| `{verify}` | Filled `project.verifyCommand`, including `<slice.c>` / `{slice}` |
| `{section_verify}` | `VERIFY:` block or empty |
| `{sibling}` `{sim}` `{section_sibling}` | Scaffold sibling |
| `{floor}` `{section_floor}` `{div}` `{cat}` `{author}` | Metadata |
| `{draft}` `{draft_div}` `{section_draft}` | Near-miss draft (fenced) |
| `{disasm}` `{section_disasm}` | Annotated disassembly (truncated) |
| `{pool}` | Pool lines joined |

The built-in `lagoon` id is **not** a TOML file; it always uses the compiled
web-parity builder.
