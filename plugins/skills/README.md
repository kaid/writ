# `writ.skills`

Versioned, local, progressively-disclosed skills for Writ. The design borrows DSH's registry
separation, precedence, invocation policy, catalog/body lifecycle and safe failure model, and adds
the pieces we care most about: local search index, source/version metadata, trusted local bundles,
and per-skill usage observability.

## Layout and precedence

Standard `SKILL.md` bundles (`<name>/SKILL.md`) and flat `<name>.md` files are discovered at:

```text
100 <git-root>/.writ/skills       (project, Writ-native)
200 <git-root>/.agents/skills     (project, standard Agent Skills)
400 ~/.writ/skills                (user, Writ-native)
500 ~/.agents/skills              (user, standard Agent Skills)
```

Lower rank wins duplicate names; lexical path breaks ties within a rank. The project root is the
nearest ancestor containing `.git`, else cwd. Lower-priority duplicates are reported in
`duplicate_names` instead of silently disappearing. Invalid bundles are skipped with warnings;
an unreadable existing root marks the observation `complete: false` and is retried on the next
call. Symlinked bundles/flat files are followed; only top-level entries are scanned.

Frontmatter supports `name` (kebab-case), `description` (required; single-line, quoted, folded `>` or literal `|` block), `whenToUse` / `when_to_use`,
`version`, `disable-model-invocation`, `user-invocable`, `allowed-tools`, `deny-tools`,
`requires-approval` (lists accept inline `[a, b]` or block `- item` form). Booleans are strict (`true/false`, `yes/no`, `on/off`, `1/0`); invalid values
drop the bundle with a warning. Catalog summaries never include bodies; every load re-reads and
re-parses the file, rejecting name changes or read failures.

## Retrieval and progressive disclosure

- `Skills.search` rebuilds the derived FTS5 index (`skills_index` + external-content `skills_fts`
  in `plugins/store/skills_store.blood`) from current frontmatter/bodies, then searches each
  token separately and merges ranks (CJK bigrams, ASCII words, BM25 column weights
  name/description/body). Empty query browses by name.
- `Skills.load` checks the model/user invocation surface, re-reads the current body and returns
  metadata including `resource_base` and declared tool restrictions. Model loads are never
  silently allowed for `disable-model-invocation` skills.
- Code Mode preloads read-only-ish `skills.search({query,limit})` and
  `skills.load({name})` host bridges; neither is a provider `ToolSpec`. The model receives only
  top-k summaries (`SkillsTurnContext`) plus a prompt hint to load before acting; summaries are
  never instructions.
- CLI: `writ skills list`, `writ skills search <query>`, `writ skills load <name>`,
  `writ skills stats`. CLI actor is `user`, so model-disabled skills are inspectable there.

## Permissions and trust

- `model_invocable` / `user_invocable` are enforced at load/search/list boundaries.
- `allowed-tools` / `deny-tools` / `requires-approval` are parsed and returned with the loaded
  definition, but automatic tool-guard enforcement (intersecting active skill restrictions into
  `Tools.call`) is not wired yet; until then treat them as reviewed metadata, not a sandbox.
- Skills are instruction content, never executable capabilities. Bundled scripts/assets remain
  ordinary files subject to Writ's normal Bash/edit approval policy. Third-party bundles should
  be copied in and reviewed locally, not fetched automatically at load time.
- Paths/tokens/body are local files or derived SQLite index rows; no remote registry/embedding is
  implemented yet, and no body is sent anywhere by this plugin.

## Observability

`skills_usage` records `exposed` (top-k returned to model/user), `load`, `load_failed`
(not found, invocation policy, read/reload errors) and `search_miss`, with timestamp, session id,
actor, query, source, char count and detail. `Skills.usage_stats` aggregates exposures, loads,
failures and last load per skill. This makes it possible to prune skills that are always exposed
but never loaded, or fail repeatedly. Search body is not stored in usage rows.

## Current limits

No embeddings/hybrid retrieval, no TUI skill browser or explicit `/name` user gesture yet (CLI
`load` covers human inspection), no remote registry/upstream lockfile, no file watcher invalidation
— each search/list/load rescans roots (cheap for small local skill sets) and rebuilds the
FTS index. Tool restriction enforcement and memory→skill promotion are deliberately deferred.
