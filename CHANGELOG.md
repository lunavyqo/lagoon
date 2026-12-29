# Changelog

All notable changes to this project will be documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [Unreleased]

### Fixed

- **Queue verify placeholders and shell redirection** — `verifyCommand` now
  substitutes `<slice.c>` / `{slice}` and the other prompt placeholders before
  it runs. The filled command is spawned as argv, so `cmd.exe` does not treat
  `<slice.c>` as input redirection. A failed verify records the exact command
  and output tail in the job log and status. `lagoon verify --tag` re-runs
  verify for `needs_merge` jobs that have a commit and marks a passing job
  `matched` without deleting branches or worktrees.

### Added

- **`queue_branch_scan_files`** — optional, default false. When a prefixed
  branch name has no address, Lagoon can read slice files the branch added and
  cache the derived ids by tip sha.

### Fixed

- **Headless OpenCode `run` subcommand** — `opencode_extra_args` that already
  start with `run` no longer drop the subcommand. Headless launch always emits
  `opencode run` once, so `-m` is not passed to the top-level OpenCode command.
- **Prepared slices marked `needs_merge`** — a job that exits with no new commit
  and no changes beyond the post-slice snapshot is `failed`. Quick nonzero
  crashes no longer hold the function. `lagoon release` and `lagoon run
  --retry-failed` clear those holds without deleting branches or worktrees.
- **Queue branch skip names** — branch leaves may use short module names and
  hex without `0x`. Scanned prefixes come from `queue_branch_prefixes`.

### Added

- **Queue fail-fast pause** — if the first `--fail-fast` jobs (default 3) fail
  within 60 seconds with the same error, the run pauses and `lagoon status`
  includes the log tail.

### Added

- **Queue / batch matching loop** — `lagoon run` (alias `lagoon queue`) keeps
  `--parallel N` agents busy without the TUI or an external supervisor. It
  selects unmatched functions by `--priority` (default `smallest`), skips
  atlas-matched, claims-locked, in-flight, and unmerged `lagoon/<tag>/…`
  branches, and supports `--modules`, `--exclude-modules`, `--exclude-id`,
  `--batch`, `--max-jobs`, `--timeout`, `--until` / `--run-for`, `--dry-run`,
  and `--json`. Agents spawn headless with per-job logs; `--tabs` keeps the
  old new-tab launch. Durable state lives under
  `.lagoon-worktrees/runs/<tag>/state.json`. `lagoon status`, `jobs`, `logs`,
  `stop` / `stop --now`, `run --resume`, and `clean` drive and recover a wave.
  Matched commits are saved on `lagoon/<tag>/<module>-0x<addr>`. Optional
  `--integrate-branch` cherry-picks onto an integration branch and runs
  `verifyCommand` when present; conflicts or failed verify mark `needs_merge`
  and keep the branch. `--push` is opt-in; Lagoon never force-pushes.
  `worktreeCopies` / `worktree_copies` copy untracked local files into each
  worktree. `lagoon launch --headless` uses the same background spawn path.
  See [`docs/queue.md`](docs/queue.md).

### Fixed

- **AI `matchProvenance` parsing and summary formatting** — `matchProvenance`
  objects that carry `model`, `reasoning`, or `harness` without an explicit
  `kind` now parse as AI instead of dropping those fields as `human`, and
  `MatchProvenance::summary()` omits empty `model=` segments when only
  `harness` is recorded.
- **TUI `u` atlas refresh for remote URLs** — pressing `u` when loaded from a
  remote `lagoon-db.json` URL now re-fetches the resolved URL with cache-busting
  instead of passing the raw URL into GitHub repo discovery.
- **Windows agent launch (`'"start"' is not recognized`)** — stopped quoting
  every `CreateProcessW` argument unconditionally and stopped spawning Windows
  agents through `cmd /c "start" ... bash -lc`. `which_cmd` now recognizes
  Windows App Execution Aliases (such as `wt.exe`), and Windows agent launches
  now run a generated `last-agent-run[-tag].ps1` handoff script via
  `wt -w 0 new-tab` (or a new PowerShell console via `CREATE_NEW_CONSOLE`).
- **TUI multi-batch agent launch** — `g` / the agent picker now launch **every**
  non-empty batch slot in its own terminal tab with distinct `batchN` handoff
  files and worktrees (instead of only launching the active slot), copy the
  active/first prompt to the clipboard as a fallback, and accept number keys
  `1`–`6` in the agent picker.
- **TUI batch overflow and slot switching crash** — `batches.insert(..., {})`
  resolved to an empty `std::initializer_list`, inserting zero slots while still
  incrementing the active batch index past `batches.size()`. Overflowing past 16
  functions or opening/switching batch slots now inserts a real slot, keeps the
  active index in bounds, removes already-batched functions across slots without
  duplicating them, and refreshes the Prompt screen on slot switch.

### Added

- **Full matching CLI** — `lagoon launch` runs the same worktree, slice, prompt,
  and agent handoff path as TUI `g`, including `--dry-run`, `--mode run`, and
  `--json`. `list`, `show`, `modules`, `stats`, and `claims list` accept `--json`.
  `list` can filter by `--module`, `--query`, and `--status`, and `--limit 0`
  prints every row. `prompt` takes one `--id`. `launch` accepts repeated `--id`
  values and starts one chat per function.

- **Decompiled code in details** — `details/<module>.json` entries support
  optional `source` (string or line array), `srcPath`, and `srcLine` fields,
  displayed in the TUI Detail pane for matched functions.

- **`lagoon generate`** builds `lagoon-db.json` from `functions.txt` and `data.txt`.
  Each line is a hexadecimal address, size, and name. Functions stay the match
  list. Data symbols are recorded beside them and stay out of the match lists.
  Optional `--compiler` and `--setup` flags populate `project.compiler` and
  `project.setup`.

### Changed

- **One function per chat** — each batch slot holds a single function. TUI `g`
  still launches every non-empty batch at once, each in its own window. Prompts
  never combine multiple functions.

- **Default atlas lookup fetches from the repository** — running `lagoon`
  without `--input` or `--repo` now resolves the checkout (`LAGOON_LOCAL_REPO`,
  current directory, then executable directory) and fetches `lagoon-db.json` from
  the remote repository (`tools/lagoon.config.json` / `lagoon.config.json`
  `dataUrl`/`github`, or git `origin`/`upstream` over HTTPS or SSH) instead of
  reading a local `lagoon-db.json` file. Private GitHub repositories
  authenticate via `GITHUB_TOKEN`, `GH_TOKEN`, or `gh auth token` on
  `raw.githubusercontent.com`. Use `--input <path>` to load a local file
  explicitly.

- **Schema compatibility with `lagoon-web`** — `project.readFirst` and
  `project.rules` accept both strings and string arrays.
- **Release URL** — `README.md` points to `lunavyqo/lagoon/releases`.

- **The CLI is Lagoon** — binary `lagoon`, config `~/.config/lagoon`, env
  `LAGOON_*`. The atlas file is `lagoon-db.json` (branch `lagoon-data`).
  Local prompt config is `tools/lagoon.config.json`.

- **Atlas name** — discovery, errors, and docs use `lagoon-db.json`. Published
  `chaos-db.json` atlases, including sm64ds, are no longer probed.

- **C++20 rewrite** — `lagoon` is built with CMake, Ninja, and Clang. CLI, TUI,
  prompts, claims, and agent launch keep the same behavior. Windows HTTP uses
  WinHTTP; other platforms use libcurl.

### Removed

- **Legacy prompt boilerplate and SM64DS/NDS assumptions.** Stripped the old
  `idalib-mcp` (`idb_list`/`idb_open`/`force_recompile`) workflow, NDS `arm9`/
  `arm7`/overlay ELF wrapping (`overlays.yaml`, `write_arm_le_elf`), tool-silence
  gag rules, hardcoded SM64DS tool/doc references (`tools/abrow.py`,
  `sec 6e-6g`, `tools/permuter`/`mwccarm`, `nearmiss/db.jsonl`,
  `tools/claims.py`), the `MATCH_RESULT` / attempt-tree / `BEFORE YOU FINISH`
  prompt boilerplate (and its `y`/`w` provenance pickers), hardcoded two-track
  draft PR policy, Ghidra-specific flag/option naming (`--no-ghidra`,
  `--ghidra-dir`, `--hexrays-dir` replaced by `--no-decompiler` and
  `--decompiler-dir`), and legacy template aliases (`lagoon-experimental`,
  `chaos-experimental`, `chaos-viewer`).

- **`CLAIMS.md` support.** Removed `parse_claims_md`, raw GitHub `CLAIMS.md`
  fetching in `load_claims`, and all `CLAIMS.md` prompt instructions and docs.
  Live HTTP `project.claimsApi` coordination, the TUI Claims page, and
  `lagoon claims` CLI commands remain intact; prompts now omit the claims block
  when `project.claimsApi` is not configured.

- **Prompt model selector.** Removed the hardcoded `provenance_models` list,
  the TUI `m` model picker overlay, and `provenance_model` config prefill;
  agents report their own model slug in `MATCH_RESULT.matchProvenance`.

- **C++ migrate.** There is no Match / C++ migrate switch, no
  `lagoon-cpp-migrate` template, and no `lagoon list --priority cpp-phase1`.
  Overview and Priorities show the match lists. The match prompt stays
  `lagoon`.

- **Saved projects.** There is no projects hub, `p` key, `lagoon projects`, or
  `--project`. `tools/bin/lagoon` loads the atlas in the checkout that contains
  that binary (`data/lagoon-db.json`, then `lagoon-db.json`, then
  `docs/lagoon-db.json`, walking up from the executable and then the current
  directory). That checkout is the one agents use. `--input` and `--repo` still
  override the file. `LAGOON_LOCAL_REPO` still overrides the checkout.

- **Project conventions.** There is no `default` / `experimental` switch or `v`
  key. `lagoon-experimental` still selects the `lagoon` prompt.

- **Tools page.** The card catalog and `5` are gone. Pages are Overview,
  Priorities, Prompt, and Claims.

### Fixed

- **Pane titles show state.** Keys stay in the controls row and the `?` help.

- **The Detail title is `Detail`.**

- **List columns line up.** Each column is as wide as the longest value in that list, so a longer name, address, or size widens the column for every row.

- **The matched filter says `matched`.** The module title used `matches` for that
  filter.

- **Modules start in name order.**

- **Unmatched module sorts name the count.** `most unmatched` and `fewest
  unmatched` replace `worst` and `best`.

- **Module and function selection uses the arrow keys.** `h`/`j`/`k`/`l` no
  longer move those lists. The controls row and the `?` help show `←/→` and
  `↑/↓`.

- **The controls box no longer repeats the current page.** The header tabs already
  show Overview, Priorities, Prompt, and Claims. That row appears only for a
  search or an action message.

- **Tab moves between pages.** The key was dropped when the console delivered it
  as a control character, so Overview, Priorities, Prompt, and Claims did not
  change. Shift+Tab moves the other way. `1`–`4` still jump directly.

- **The TUI follows the window size.** Resizing redraws immediately. The
  screen clear and the window background use the same color, so the new area
  is not the terminal's default background.

- **The TUI uses the Rust layout again.** A loaded atlas shows a stats header,
  a module column beside the functions for that module, and a detail pane under
  both. Priorities, Prompt, and Claims use the same
  bordered header and footer. `c` copies a prompt only when the active batch
  has functions. Enter on Priorities returns to that function on Overview.

- **TUI on Windows refuses a non-console.** Piping `lagoon` or starting it
  with redirected stdin no longer spins. It exits with the same message as
  on Linux: the TUI needs an interactive terminal.

- **Empty project list names `lagoon`.** The hint no longer tells you to run
  `chaos projects add`.

- **Nested commands accept the atlas flags.** `lagoon claims list -i …` and
  `lagoon claims list --repo …` parse, matching the docs.

- **HTTP errors name the method.** A failed POST is reported as POST, not GET.

- **`list --limit` rejects a negative count.** `--limit -1` no longer prints an empty list and exits 0.

- **Unknown `--cpp-phase` is an error.** A typo no longer silently builds the phase1 prompt. Omitting the flag still means phase1.

- **A local atlas keeps the parser detail.** A broken `lagoon-db.json` reports the line and column instead of only `parse lagoon-db.json`.

- **`matched: 1` and `matched: 0` count as booleans.** A numeric 1 is no longer treated as unmatched.

- **Stock prompts say Lagoon writes the overlay ELF.** The Hex-Rays note uses the same wording.

- **A broken `projects.toml` is an error.** Listing it no longer looks like an empty project list, and the next save does not replace the file.

- **Windows `templates edit` can start a `.cmd` editor.** The editor and the file are separate arguments, and a failure includes the editor's own message.

- **Overlay IDA open is usable** — raw overlay `.bin` files have no header, so
  `idb_open` loaded them at `0x0` as the wrong ISA and Hex-Rays produced
  nothing. Chaos now writes `extracted/ida/ovNNN.elf` (ARM ELF at the ROM load
  address from `overlays.yaml`), points `idb_open` at that file, and prints
  `image_base` / `file_offset` plus a poisoned-`*.bin.i64` warning. arm9 is
  unchanged (`0x02004000`).

- **IDA MCP empty `idb_list` is not a skip** — stock prompts now say that
  an empty list is normal, then **require** `idb_open` on the module bin
  and `decompile(addr, database=<session id>)`. Agents were connecting MCP
  and stopping without opening the overlay.

- **Prompt title says `decompiler:on/off`** — **`h`** already covers Hex-Rays
  dumps, Ghidra dumps, and IDA MCP; the chrome no longer labels that toggle
  `Ghidra:`.

- **Claims handle is the GitHub login** — stock prompt forbids decorating Who
  as `lunavyqo (Grok)` / `(Claude)` / `/agent`. API + CLAIMS.md must use the
  exact session GitHub handle. `lock_is_mine` also treats `handle (Grok)` as
  yours so leftover decorated rows batch/release instead of looking like a
  stranger.

- **Priorities detail pane missing** — Priorities only showed the ranked list;
  the same Overview detail strip (disasm, drafts, attempt tree, batch footer)
  now sits under the list. j/k loads module details; pgup/pgdn / [ ] scroll.

### Added

- **OpenCode agent** — Prompt **`g`** / **`Shift+g`** can launch `opencode`
  (`--auto --prompt`). IDA MCP goes in `~/.config/opencode/opencode.json`
  (not Grok/Cursor config). Config: `default_agent = "opencode"`,
  `opencode_bin`, `opencode_extra_args`.

- **Cursor CLI agent** — Prompt **`g`** / **`Shift+g`** can launch
  `cursor-agent` (install: `curl https://cursor.com/install -fsSL | bash`).
  Config: `default_agent = "cursor"`, `cursor_bin`, `cursor_extra_args`.

- **Hex-Rays + IDA MCP** — decompiler toggle **`h`** covers live Hex-Rays MCP
  (agent `decompile` / `idb_open` when Grok has MCP) **and** dumped
  `hexrays_out/0x….c` (preferred over `ghidra_out`). Docs:
  [`docs/hexrays-mcp.md`](docs/hexrays-mcp.md).

- **C++ migrate work mode** — separate task from matching (**`Shift+w`** toggles
  Match ↔ C++ migrate). Overview + Priorities both show **layout-free** Phase 1
  candidates only (not mixed into the four Match priorities). Built-in template
  `chaos-cpp-migrate` (review runbook, idiomatic readable C++, byte-match).
  CLI: `chaos list --priority cpp-phase1` (alias of layout-free worklist).
  Docs: [`docs/cpp-migrate.md`](docs/cpp-migrate.md).

- **Isolated agent worktrees** — each **`g`** / mass-batcher launch creates a
  fresh `git worktree` under `$TMPDIR/chaos-agent-*` from `local_repo` so parallel
  agents do not share one checkout or stomp branches. Prompt preamble names the
  worktree as LOCAL DECOMP REPOSITORY and the primary clone as reference-only.
  Symlinks `extracted/` and `build/` from primary when present. Disable with
  `agent_isolate_worktrees = false` in `config.toml` or env
  `LAGOON_AGENT_ISOLATE_WORKTREES=0`.

- **Prompt model picker: Grok 4.6** — slug `grok-4.6` in the fixed MATCH_RESULT
  model list (Prompt **`m`**).

- **Prompt quick addition** — append free text to the end of a rendered prompt
  without a new template and **without saving anywhere**. **TUI:** Prompt **`a`**
  edits a session-only note (enter apply, empty clears; gone on quit). **CLI:**
  `chaos prompt --append` / `-A` / `--quick-addition` for that process only.

- **Detail pane: attempt try-tree** — when `local_repo` has
  `config/match_attempts.jsonl`, Overview detail shows the attempt tree for the
  selected function (status, div, model/harness, notes).
- **Cannot batch others' claims** — `b` refuses functions claims-locked by
  someone else; foreign locks are pruned from the mass batcher on claims refresh.
  Your own locks (handle match / `you/agent`) remain batchable.

- **Clear all batches** — **`Shift+b`** (and **`Ctrl+b`**) wipe **every**
  mass-batcher slot so all badges disappear. **`Shift+Delete`** clears only the
  active slot. (Ctrl+b alone was unreliable under tmux / some terminals.)

### Changed

- **Cursor launches with MCP approved** — `cursor-agent` gets `--approve-mcps
  --trust` so `~/.cursor/mcp.json` (IDA / Hex-Rays) loads. Cursor does not
  read Grok’s `~/.grok/config.toml`.

- **Agent worktrees stay in `local_repo/.chaos-worktrees/`** — isolated
  `g` / mass-batcher checkouts no longer spawn under `$TMPDIR`. The folder
  is listed in the decomp's `.git/info/exclude` so it does not show up in
  `git status`.

- **Stock prompt: Hex-Rays C, not IDA listing** — live decompiler means
  Hex-Rays `decompile()` (same job as Ghidra). IDA is only the host
  (`idb_open`). MCP `disasm` is not a substitute. First `decompile` is a
  guess; if C is mushy, types/bounds → `force_recompile` → decompile
  again. Hex-Rays is a helper, not the matcher — rewrite from disasm/
  sibling and verify; do not only massage decompiler C.

- **Stock prompt: draft PRs, two tracks** — every new PR must be a draft
  (`gh pr create --draft`). Reuse is **draft-only** and **per track**:
  `match:` for verified matches, `wip:` for near-miss C and try/attempt
  logs. Ready/non-draft PRs are sealed — do not add to them; open a new
  draft instead. Do not mix tracks.

- **Notes stay silent about IDA** — `MATCH_RESULT.note`, log_attempt notes,
  PR text, and claim notes must not name IDA / Hex-Rays / MCP / decompiler.
  `usedGhidraDraft` already records that source.

- **Prompt compiler / verify from local decomp config** — when `local_repo` is
  set, non-empty fields from `tools/lagoon.config.json` (or repo-root
  `lagoon.config.json`) overlay the atlas `project` block before prompts
  are built. Stale atlas pins (e.g. sm64ds still advertising `1.2/sp2p3` while
  docs/`match.py` use `2004/b56`) no longer win over a current checkout config.

- **Stock prompt: treat local files as stale** — agents must pull the latest
  changes, review, and work from that tree; assume all local files are stale
  until pulled and reviewed (claims “before matching” step 0, footer, and
  finish checklist).

- **Experimental tracking is now default** — stock `chaos-viewer` prompt includes
  MATCH_RESULT / attempt tree / `matchProvenance` (formerly only
  `chaos-experimental`). Matched functions expect complete provenance under
  both conventions. `experimental` in `projects.toml` and the
  `chaos-experimental` template id remain as **aliases** of default.

- **Default prompts: mandatory CLAIMS.md + permuter cleanup** — stock
  `chaos-viewer` (and shared template claims block) now hard-require reading /
  updating **CLAIMS.md**, claiming before edits, and **tree-killing permuter
  workers** on session end. After a **byte-identical MATCH**, do **not**
  unclaim/release that function — mark CLAIMS.md **done** (keep credit); only
  release abandoned work. Live API try-lock remains when a session key is
  present, but no longer replaces CLAIMS.md.

### Added

- **TUI claims write path** — claim / renew / release against
  `project.claimsApi` (sm64ds → tangos.dev), same contract as the web viewer.
  **`i`** sign-in (`gh auth token` exchange or paste Discord/session key),
  **`L`** claim selected, **`A`** claim **all** mass-batcher slots, **`y`** /
  **`x`** renew / release my claims, **`o`** sign out. Session + my-claim ids
  stored in `~/.config/chaos/claims-session.toml` (env still overrides).
  “My claims” lists **handle + function name** first; `clm_…` is only the API
  lock id for renew/release (not a display name).

- **Mass batcher** — multiple prompt batches (1, 2, 3, …). Switch with **`,`** /
  **`.`** (or **`<`** / **`>`**). **`+`** / **`=`** opens a new empty batch after
  the active slot (no-op if active is already empty). Each slot still max 16
  functions; adding past 16 also auto-opens the next batch. Badges show `[B3]`
  for a single batch or `[2:3]` when multi. **`g`** / agent picker launch
  **every non-empty batch** in its own agent window (preferred agent); handoff
  files use `last-agent-prompt-batchN.md` so windows do not clobber each other.
  **`c`** and the Prompt page still use the active slot; **Shift+b** clears the
  active slot only.

- **Priorities: Smallest functions** — new sub-list (cycle with `n`, or
  `chaos list --priority smallest`): unmatched, unclaimed, no floor, sorted by
  size ascending (whole-repo quick wins). Top 25, same filters as Biggest.

- **Local near-miss tip DB** — when `local_repo` points at a decomp with
  `nearmiss/db.jsonl` (sm64ds-shaped tip C + `div`), prompts include that tip even
  if published details lack a draft. CLI: `LAGOON_LOCAL_REPO` or decomp cwd; TUI:
  project `local_repo`. Toggle still **`d`** / `--no-drafts`.
- **Architecture + ecosystem maps** —
  [`docs/architecture.md`](docs/architecture.md) (chaos layers / knobs) and
  [`docs/ecosystem.md`](docs/ecosystem.md) (generic decomp stack: tool roles,
  ledgers, agents, web viewer, god graph).
- **Tools page (`5`)** — card grid of typical decomp instruments (purpose +
  what each changes). Filters by category (`n`); marks ★ when found under the
  project `local_repo`.
- **Prompt builder: Ghidra C draft** — when available, prompts can include a
  decompiler scaffold (`ghidra_out/0x….c` or a detail draft tagged GHIDRA
  SCAFFOLD). TUI Prompt page: **`h`** toggles; CLI: default on, `--no-ghidra` to
  disable, `--ghidra-dir` / `LAGOON_GHIDRA_DIR` to set the dump folder. Labeled as
  approximate — not a match.
- **Prompt builder: skip stored drafts** — force matching without existing
  near-miss / NONMATCHING C. TUI Prompt: **`d`** toggles; CLI: `--no-drafts`.
  (Ghidra remains controlled separately via **`h`** / `--no-ghidra`.)
- **MATCH_RESULT draft trackers** — required independent booleans
  `usedNearMissDraft` and `usedGhidraDraft` (pre-filled from what the prompt
  included). **Inherit** from `parentAttemptId`: if an ancestor used Ghidra
  (or a near-miss draft), descendants keep that flag true. `base.kind` may be
  `ghidra_scaffold` or `mixed`.
- **Prompt provenance pickers** — on the Prompt page, **`m`** opens a **model
  picker** (fixed list, agent-picker style); **`y`** / **`w`** cycle reasoning
  and harness. Selection is stored in `config.toml` and prefilled into
  `MATCH_RESULT.matchProvenance` (no retyping each try).

- **TUI header progress** now shows both function and byte match meters
  (`matched/total fn (%)` and `matched/total B (%)`), matching `chaos stats`.
  Load / update status lines include the same pair.

- **Experimental attempt logging** is an **attempt tree**, not a flat diary:
  `MATCH_RESULT` requires tree links (`parentAttemptId`, `base`) plus **stable
  identity**: `schemaVersion`, atlas `functionId`, unique `attemptId`
  (ULID/UUID — not `a1`). Do **not** log wall-clock times. Dead ends stay
  siblings; improved near-misses become the node you continue from.
  Documented in `docs/projects.md`; stock `chaos-experimental` prompt updated.

### Removed

- **Heatmap tab** (terminal squarify treemap). A full chaos-viewer-style map does
  not translate well to a TUI; Overview + Priorities remain the navigation
  surface. Pages are now **1** Overview · **2** Priorities · **3** Prompt ·
  **4** Claims · **5** Tools. The unused `treemap` module is gone.

### Fixed

- **Default prompt leaked experimental jargon** — shared draft-policy text told
  agents about `MATCH_RESULT` / `usedNearMissDraft` / `usedGhidraDraft` even on
  the stock `chaos-viewer` (sm64ds / default convention) template. Agent launch
  preamble also stopped hard-coding `log_attempt` (experimental). Those fields
  remain only on `chaos-experimental`.

- **Priorities batch/`b` ignored cursor** — j/k only moved the list highlight;
  `selected_id` stayed on the Overview pick, so every `b` toggled the same
  function. Cursor and selection now stay in sync (including on mode cycle /
  screen enter).

- **Experimental prompt logging rules** — status: `matched` only after verify,
  `near_miss` only when the tip improves, else `no_progress`. Agents **must**
  call `log_attempt` every try and `stamp_provenance` (or bank-how) on MATCH;
  bank is not a new try. Privacy wording no longer names removed timestamp
  fields (so prompts never suggest inventing them). Tools catalog adds
  `stamp_provenance.py` and clarifies bank/log roles.
- **TUI performance (major):** stop free-spinning at ~60 fps. The event loop
  now redraws only after input/resize/state changes, so idle CPU is near zero
  and key handling is not fighting continuous full-frame paints.
- Claims merge indexes ranges by module instead of O(functions × claims).
- Overview search: ASCII case-insensitive match without lowercasing every
  name/id string on each rebuild.
- **Module detail hitch:** first open of a module no longer freezes the UI for
  ~1–2s while `details/{module}.json` downloads/parses. Chunks load in the
  background (max 2 concurrent), the session prewarms all modules after load
  (selected + neighbors first), and `h`/`l` stay responsive with a loading
  detail pane until the chunk lands.
- HTTP: enable **gzip** on reqwest (atlases were downloaded uncompressed —
  ~2 MB instead of ~200 KB). Timeout back to a normal 60s, not 180s.
- Removed automatic prefetch of **every** module detail chunk (arm9 alone is
  multi‑MB; full prefetch was a network storm). Details load on demand again.
- Overview lag when switching modules / scrolling large lists: per-module
  function index, viewport-only drawing, coalesced **h/l**.
- Repo reopen freeze: GitHub atlas load no longer **downloads the multi‑MB
  `lagoon-db.json` twice** (discovery + second fetch). Normal loads skip
  cache-bust query params so CDNs can help. Saved projects cache the last
  raw `atlas_url` for a single-GET reopen.

## [0.1.0] — 2026-07-13

First public release of **chaos-viewer-cli** (`chaos` binary).

### Added

- Interactive TUI for Chaos Viewer `lagoon-db.json` atlases (path, URL, or GitHub
  discovery): Overview, Priorities, Prompt, Claims.
- **Multi-repo projects** (`~/.config/chaos/projects.toml`): hub (`p`), save /
  switch / delete, resume last project; CLI `chaos projects …`, `--project` /
  `LAGOON_PROJECT`. Per-project **conventions** (`default` | `experimental`) and
  **`local_repo`** (TUI **`r`** or `chaos projects local-repo`).
- Overview: match filter (`m`), module sort (`s`), detail pane with scroll,
  batch badges; priority lists (nearly / scaffolded / biggest).
- Prompt builder (batch max 16): copy (`c`), clear batch (`Shift+b`), templates
  (`t` / `n` / `e` / `Shift+t`) — built-in `chaos-viewer` +
  `chaos-experimental` + user TOML under `~/.config/chaos/templates/`.
- **Agent launch** (`g` default, `Shift+g` picker): **Grok Build**, **Codex**,
  **Claude Code**, **Antigravity** (`agy`) in a separate terminal; configurable
  `default_agent` and per-agent bins/args; prompt handoff via
  `last-agent-prompt.md` + `last-agent-run.command` (macOS `open`).
- Experimental tracking: `matchProvenance` (how), classic `author` (who);
  attempt logging + required `sessionScope` in the stock experimental prompt.
- Pluggable claims client/CLI (`project.claimsApi` or `--api`); `CLAIMS.md`
  merge; **`u`** re-fetch progress.
- Non-interactive: `stats`, `list`, `prompt`, `templates`, `claims`.
- **GitHub Release CI**: multi-platform binaries on tag `v*`
  (Linux x86_64, Windows x86_64, macOS Intel, Apple Silicon).

### Fixed

- Projects hub: list-first focus; Shift+s save; confirmed delete; no raw atlas
  URL sticky profiles.
- Overview performance and list/theme painting; claims markdown Unicode rows.
- Prompt builds from batch only (not stray Overview selection).

## Links

- [0.1.0]: https://github.com/lunavyqo/chaos-viewer-cli/releases/tag/v0.1.0
