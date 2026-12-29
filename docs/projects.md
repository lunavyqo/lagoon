# Where the atlas lives

By default, `lagoon` looks up the published `lagoon-db.json` (and `details/*.json`) on the repository rather than reading a local `lagoon-db.json` from disk.

It locates the local checkout from, in order:

1. `LAGOON_LOCAL_REPO` (when set to an existing directory)
2. Walking upward from the current working directory for `tools/lagoon.config.json`, `lagoon.config.json`, or `.git`
3. Walking upward from the `lagoon` executable (for checkouts that keep `tools/bin/lagoon`)

From that checkout it resolves the remote atlas target in order:

1. `dataUrl` in `tools/lagoon.config.json` or `lagoon.config.json` (unless `--branch` is set)
2. `github` in `tools/lagoon.config.json` or `lagoon.config.json`
3. Git remote `origin` (then `upstream`), supporting both HTTPS and SSH (`git@github.com:owner/repo.git`)

For a GitHub repository, `lagoon` probes the standard published locations (`--branch` if given, `lagoon-data`, `main`, `master`, and GitHub Pages). For private GitHub repositories, `raw.githubusercontent.com` requests automatically authenticate with `GITHUB_TOKEN`, `GH_TOKEN`, or `gh auth token` when an unauthenticated request fails.

The resolved checkout directory is still the directory agents launch in.

```bash
cd /path/to/your-decomp
lagoon
lagoon stats
```

If fetching the remote atlas fails, `lagoon` exits with an error instead of falling back to a potentially stale local file. Pass `--input` or `--repo` to override:

```bash
lagoon --input path/to/lagoon-db.json
lagoon --input https://example.com/lagoon-db.json
lagoon --repo https://github.com/you/your-decomp
```

`LAGOON_LOCAL_REPO` overrides the checkout when the current directory is not the tree you want agents to edit. `grok_default_repo` in `~/.config/lagoon/config.toml` is the fallback when neither is set.

## Isolated agent worktrees

When you press **`g`**, lagoon does not point every window at the checkout itself. By default it runs:

```text
git -C <checkout> worktree add --detach <checkout>/.lagoon-worktrees/lagoon-agent-<tag>-<pid>-<ms>
```

and puts that path in the prompt as **LOCAL DECOMP REPOSITORY**. Each agent window gets its own directory so concurrent sessions cannot `git checkout` each other off a branch. `extracted/` and `build/` are symlinked from the primary clone when present. Lagoon appends `.lagoon-worktrees/` to the primary's **`.git/info/exclude`** (local only, not committed).

| Control | Effect |
|---|---|
| `agent_isolate_worktrees = true` in `config.toml` (default) | isolate on |
| `agent_isolate_worktrees = false` | agents share the checkout |
| env `LAGOON_AGENT_ISOLATE_WORKTREES=0` | disable for this process |
| env `LAGOON_AGENT_ISOLATE_WORKTREES=1` | force on |

```bash
git -C ~/path/to/decomp worktree list
git -C ~/path/to/decomp worktree prune
lagoon clean
```

`worktreeCopies` in `tools/lagoon.config.json` (or `worktree_copies` in
`~/.config/lagoon/config.toml`) copies listed local files into each worktree.
Tracked paths are marked `skip-worktree`; untracked paths are added to the
worktree exclude file. Use this for a local untracked `AGENTS.md`.

`lagoon run` stores wave state under `.lagoon-worktrees/runs/<tag>/`. See
[`queue.md`](queue.md).

## Local config overlays atlas project metadata

When the checkout has `tools/lagoon.config.json` (or `lagoon.config.json` at the repo root), non-empty fields from that file win over the atlas `project` block when building prompts (compiler line, verify command, setup, rules, claims URLs).
