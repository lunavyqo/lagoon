# Queue mode — keep matching agents busy

`lagoon run` (alias `lagoon queue`) is the native replacement for an external
supervisor. It picks unmatched functions, launches coding agents, saves matched
commits on named branches, and exposes JSON status so a person or an AI agent
can drive the loop without the TUI.

Related: [`projects.md`](projects.md) (checkout + worktrees) ·
[`prompt-templates.md`](prompt-templates.md) (agent bins and extra args).

## Start a wave

Run from the decomp checkout, or set `LAGOON_LOCAL_REPO`. Default agent comes
from `~/.config/lagoon/config.toml`. Queue launches are **headless** by default:
stdout/stderr go to per-job log files, and Lagoon tracks the process.

```bash
# Four OpenCode agents, smallest unmatched functions first, selected modules.
lagoon run --parallel 4 --agent opencode --mode run --priority smallest \
  --modules ADV.BIN,BTLP.BIN,CASINO.BIN,DNG.BIN,S2D.BIN,NAME.BIN,END.EXE,MOVIE.EXE \
  --tag wave1 --detach --json

# Preview the jobs that would start. No agents are spawned.
lagoon run --parallel 4 --priority smallest --modules ADV.BIN,BTLP.BIN --dry-run --json
```

`--mode run` is the queue default. Headless invocations are:

| Agent | Headless command |
|---|---|
| Grok | `grok --cwd <worktree> --prompt-file <prompt> --verbatim` plus `grok_extra_args` |
| OpenCode | `opencode run --auto … <bootstrap>` plus `opencode_extra_args` |
| Cursor | `cursor-agent --approve-mcps --trust -p --force <bootstrap>` |
| Codex | `codex exec -C <worktree> --sandbox workspace-write <bootstrap>` |
| Claude | `claude -p --add-dir <worktree> <bootstrap>` |
| Antigravity | `agy --add-dir <worktree> --prompt <bootstrap>` |

Put model flags in the matching `*_extra_args` list, for example
`opencode_extra_args = ["-m", "opencode-go/hy4-flash#high"]` or
`grok_extra_args = ["-m", "grok-4.7", "--reasoning-effort", "xhigh"]`.
A leading `run` in `opencode_extra_args` is fine: headless launch always
invokes `opencode run` once, then the remaining extras.

`--tabs` keeps the old new-tab launch. Prefer headless for queue supervision:
tab launches are not pid-tracked. A tab job is collected when its worktree has
a clean new commit. Use `--timeout` or `lagoon stop --now` if a tab agent exits
without committing.

`--detach` returns after the supervisor is running and has either started a job
or finished an empty queue, so the next `lagoon status --json` can read the wave.

## What the loop skips

A function is eligible when it is unmatched in the atlas, not claims-locked,
and not already held by this run or a previous run. Held means queued, running,
matched, or `needs_merge`. Failed and timeout jobs are skipped for the rest of
the current run and become eligible again on a later fresh `lagoon run`.
Lagoon also skips ids recorded on local branches whose prefix is listed in
`queue_branch_prefixes` (default `lagoon`). Branch leaves may use the atlas
module (`MOVIE.EXE-0x80090A2C`), a short name (`movie-0x80090A2C`), or hex
without `0x` (`end-80093950`). Short names match atlas modules
case-insensitively. A branch whose leaf has no address, such as
`grok/job/g0337-dng` or `match/dng-step`, is ignored unless
`queue_branch_scan_files = true`. With that flag, Lagoon reads files the
branch added since the merge base (`src/<module>/<module>_<ADDR>.c` or
`src/exe/<module>/<module>_<ADDR>.c`) and skips those ids. Results are cached
by branch tip sha in `.lagoon-worktrees/branch-scan-cache.json`. The flag
defaults to false.

Filters: `--modules`, `--exclude-modules`, `--exclude-id` (repeatable),
`--priority smallest|biggest|nearly|scaffolded` (default `smallest`),
`--batch K` (K function ids in one prompt, default 1), `--max-jobs`,
`--timeout`, `--until` / `--run-for`.

## Status, logs, stop, resume

```bash
lagoon status --tag wave1 --json
lagoon jobs --tag wave1 --json
lagoon logs job-0001 --tag wave1
lagoon stop --tag wave1            # finish in-flight agents, start no new jobs
lagoon stop --tag wave1 --now      # kill running agents
lagoon run --resume --tag wave1    # continue after a reboot or hard shutdown
lagoon clean                       # prune finished worktrees
lagoon clean --dry-run --json
lagoon release --tag wave1 --status needs_merge --json
lagoon release --tag wave1 --id 'MOVIE.EXE:0x80090A2C' --json
lagoon verify --tag wave1 --json
lagoon run --retry-failed --tag wave2 --detach --json
```

`lagoon release` clears holds so those functions can be selected again. It does
not delete branches or worktrees. `--retry-failed` ignores `needs_merge` and
failed holds while selecting.

`lagoon verify --tag wave1` re-runs `verifyCommand` for `needs_merge` jobs that
already have a commit. A passing job becomes `matched`. A failing job stays
`needs_merge`, and the command plus the output tail are written to the job log
and status. Verify never deletes branches or worktrees. If the original
worktree is gone, Lagoon adds a detached verify worktree at the job commit and
leaves it in place.

State lives at `<checkout>/.lagoon-worktrees/runs/<tag>/state.json`. Each job
records id, function ids, agent, model, worktree, branch, pid, status
(`queued|running|matched|failed|timeout|needs_merge`), start/end times, and log
path. `--json` output is stable. Commands exit non-zero on failure.

If `--tag` is omitted, status/jobs/logs/stop use `~/.config/lagoon/last-run.json`.

## Result collection

When a job worktree has new commits, Lagoon creates
`lagoon/<tag>/<module>-0x<addr>` at that HEAD. Matched branches are never
deleted. Lagoon never force-pushes, and it pushes only when `--push` is set.
Worktree links (`extracted`, `build`, or `worktreeLinks`), copied local files,
and `.grok/` do not count as uncommitted match work.
Lagoon snapshots the prepared slice before the agent starts. An exit with no
new commit and no changes beyond that snapshot is `failed`, including a quick
nonzero crash. Extra uncommitted edits with no commit stay `needs_merge`.

If the first `--fail-fast` jobs (default 3) all fail within 60 seconds with the
same error, the run pauses and `lagoon status` prints the log tail.

`--integrate-branch NAME` cherry-picks those commits onto `NAME` in a dedicated
integrate worktree. If `verifyCommand` is set in `tools/lagoon.config.json` (or
the atlas `project` block), Lagoon fills the same placeholders the prompt uses,
including `<slice.c>` / `{slice}` for the job slice path relative to the
worktree, then runs the command in the job worktree and again after integrate.
The filled command is tokenized and spawned directly, so `<` and `>` are not
shell redirection. A shell is used only when the filled command still contains
an unquoted shell operator. A conflict or failed verify marks the job
`needs_merge`, keeps the branch, and records the exact command and output tail
in the job log and status.

`lagoon clean` removes finished worktrees only when they have no unsaved
commits and no uncommitted tracked or untracked files. `needs_merge` worktrees
stay until you resolve them.

## Worktree copies

Untracked local files can be copied into every agent worktree:

```json
{
  "worktreeLinks": ["extracted", "build"],
  "worktreeCopies": ["AGENTS.md"],
  "verifyCommand": "tools/bin/psd.exe exe unit <slice.c> --verify"
}
```

The same list can live in `config.toml` as `worktree_copies = ["AGENTS.md"]`.
Lagoon copies the files, then marks them `skip-worktree` when they are tracked.
If the path is untracked, it is added to the worktree exclude file instead.

## Driving Lagoon from an AI agent

Use `--json` and check the exit code. Start detached, poll status, stop or
resume as needed:

```bash
# 1. Start four OpenCode agents on the listed modules.
lagoon run --parallel 4 --agent opencode --mode run --priority smallest \
  --modules ADV.BIN,BTLP.BIN,CASINO.BIN,DNG.BIN,S2D.BIN,NAME.BIN,END.EXE,MOVIE.EXE \
  --tag wave1 --detach --json

# 2. Poll until status is finished or stopped.
lagoon status --tag wave1 --json

# 3. Pause after in-flight agents finish. Use --now to kill them.
lagoon stop --tag wave1 --json

# 4. After a reboot, continue the same tag.
lagoon run --resume --tag wave1 --detach --json
```

`status --json` includes running jobs, elapsed time, matched/failed counts,
matches per hour, recent matches with commit and branch, the queue head, and
errors. Summarize that object; do not scrape the human text.

A foreground `lagoon run` (no `--detach`) is also valid: it stays in the
current process until the queue drains, `--max-jobs` is reached, `--until`
expires, or `lagoon stop` is requested.
