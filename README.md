# Lagoon

A terminal progress atlas for matching-decompilation projects. Point it at any
project that publishes a Lagoon atlas (`lagoon-db.json`), then browse modules
and functions, rank what is worth matching next, build AI matching prompts, and
watch optional live claims.

Inspired by [tangosdev/chaos-viewer](https://github.com/tangosdev/chaos-viewer).
Schema-compatible with that project's `ADAPTING.md` data format.

## Status

**v0.1.0** — Binary name: `lagoon`. Atlases are `lagoon-db.json`.

## Install

### Prebuilt binaries (recommended)

Download the archive for your platform from
[GitHub Releases](https://github.com/lunavyqo/lagoon/releases):

| Platform | Archive |
|---|---|
| Linux x86_64 | `linux-x64` |
| Windows x86_64 | `windows-x64` |
| macOS Intel | `macos-x64` |
| macOS Apple Silicon | `macos-arm64` |

Unpack and put `lagoon` (or `lagoon.exe`) on your `PATH`.

### From source

## Features

- Load the published atlas from the current checkout's GitHub repository
  (via `tools/lagoon.config.json` / `lagoon.config.json` `dataUrl`/`github` or
  its `origin`/`upstream` git remote), or an explicit local path, raw JSON URL,
  or GitHub repo (`--input` / `--repo`)
- Overview: modules + functions on top, **detail pane** underneath; **`m`**
  filters all / unmatched only / matched only; **`s`** sorts modules (name,
  most unmatched, fewest unmatched, most functions, most bytes). Name is the
  default.
- Priority lists: nearly done, best scaffolded, biggest / smallest
- **Queue mode** (`lagoon run` / `lagoon queue`) keeps `--parallel N` coding
  agents matching unmatched functions, with headless logs, durable JSON state,
  resume after reboot, and `status` / `stop` / `jobs` / `logs` / `clean`
- Prompt builder with **one function per chat**. **`b`** queues the selected
  function as its own batch; **`,`**/**`.`** switch slots; **`+`** opens a new
  empty batch; **`Shift+b`** clears every batch. Clipboard copy uses the active
  slot. **`g`** / **`Shift+g`** launch **Grok / Codex / Claude / Cursor /
  OpenCode / Antigravity** — one terminal window per non-empty batch (set
  `local_repo` per project; default agent configurable). **Multiple templates**
  (built-in `lagoon` plus user TOML under `~/.config/lagoon/templates`), and
  optional near-miss / decompiler draft attachment (`d` / `h`)
- Optional **pluggable claims** coordination: any HTTP coordinator via
  `project.claimsApi` (sm64ds uses tangos.dev); TUI can
  **sign in / try-lock / renew / release** like the web viewer (`L` selected,
  `A` all batches / Claims page)

## Requirements

- CMake 3.25+, Ninja, and Clang with C++20 (`clang++`)
- On Windows, Clang from LLVM-MinGW (UCRT)
- On Linux and macOS, libcurl (development headers at build time)
- Network access for remote data / claims (optional for pure local files)

```bash
cmake --preset release
cmake --build --preset release
./build/release/lagoon --help
```

## Usage

```bash
# Interactive TUI. Resolves the published atlas from this checkout's GitHub repo.
lagoon
lagoon --branch lagoon-data
lagoon --input path/to/lagoon-db.json
lagoon --input https://example.com/lagoon-db.json
lagoon --repo https://github.com/you/your-decomp

# Non-interactive
lagoon generate --asm path/to/asm
lagoon stats --json
lagoon modules --json
lagoon list --status unmatched --module arm9 --limit 0 --json
lagoon show --id 'module:0x02000000' --json
lagoon prompt --id 'module:0x02000000'
lagoon prompt --id '…' --template short
lagoon launch --id 'module:0x02000000' --agent grok --mode run
lagoon launch --id 'module:0x02000000' --id 'module:0x02000100' --dry-run --json
lagoon launch --id 'module:0x02000000' --dry-run --json
lagoon launch --id 'module:0x02000000' --agent grok --mode run --headless
lagoon run --parallel 4 --agent opencode --mode run --priority smallest --modules ADV.BIN,BTLP.BIN --detach --json
lagoon status --json
lagoon stop
lagoon run --resume --json
lagoon release --tag wave1 --status needs_merge --json
lagoon verify --tag wave1 --json
lagoon run --retry-failed --json
lagoon agents
lagoon templates list
lagoon templates default short
```

Queue mode keeps N agents matching continuously. See [`docs/queue.md`](docs/queue.md)
for start / status / stop / resume, including the AI-agent driving commands.

Prompt templates: [`docs/prompt-templates.md`](docs/prompt-templates.md). In the
TUI Prompt page: **`t`** cycles (and saves the default), **`n`** creates a new
template, **`e`** edits the current user template (`$EDITOR`/`nano`), **`d`**
toggles near-miss drafts, and **`h`** toggles decompiler drafts.

### Claims (optional, pluggable)

The coordinator URL comes from the atlas (`project.claimsApi`), or `--api`:

```bash
# List active locks
lagoon claims list --repo https://github.com/you/your-decomp

# Write path (any coordinator that implements try-lock / renew / release)
export LAGOON_CLAIMS_API_KEY='…'          # or LAGOON_CLAIMS_SESSION / LAGOON_CLAIMS_KEY
export LAGOON_CLAIMS_HANDLE='your-name'
lagoon claims try-lock --module arm9 --start 0x2000000 --end 0x2000100 --note 'matching'
lagoon claims renew --id clm_…
lagoon claims release --id clm_…
lagoon claims instructions --repo …
```

In the TUI: **`r`** refreshes claims; prompts include the agent lock footer when
a session is set. See [`docs/claims-api.md`](docs/claims-api.md) for the generic
contract (so you can run **your own** coordinator or use someone else’s).

## Data format

See [`docs/schema.md`](docs/schema.md), [`docs/claims-api.md`](docs/claims-api.md),
and upstream
[ADAPTING.md](https://github.com/tangosdev/chaos-viewer/blob/master/ADAPTING.md).

**System maps:**
[`docs/architecture.md`](docs/architecture.md) (lagoon-focused) ·
[`docs/ecosystem.md`](docs/ecosystem.md) (full stack around a generic decomp
repo: tools by role, ledgers, agents, web viewer).

## Development

```bash
cmake --preset debug
cmake --build --preset debug
ctest --preset debug --output-on-failure
```

See [`CONTRIBUTING.md`](CONTRIBUTING.md).

## License

MIT. See [`LICENSE`](LICENSE). Compatible with and inspired by Chaos Viewer (MIT).

No ROMs or game assets are included. Progress data comes only from files or URLs
you supply.
