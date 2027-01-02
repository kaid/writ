# `writ.recall`

Pure-Blood cross-session and pre-compaction history recall. The append-only session JSONL logs
remain canonical; the FTS5 tables in `writ.store` are a rebuildable index.

## Architecture

- `core/recall.blood` owns the read-only `Recall` service and narrow `RecallStore` storage seam.
- `plugins/recall` (library package `writ.recall`, like `writ.store`) owns tokenization, query
  construction, incremental source sync, BM25/tier ranking, per-session result diversity and
  context windows. `LocalRecall` never touches SQL or MCP directly.
- `plugins/store/recall_store.blood` (`SqliteRecallStore`) stores external-content FTS5 indexes
  (`recall_sources`, `recall_docs`, `recall_fts`) in `WRIT_STORE_DB` / `~/.writ/writ.db`, with
  explicit schema creation and update triggers. Replace operations run in a transaction and use
  monotonic `AUTOINCREMENT` doc ids for stable internal FTS rowids.
- Consumers:
  - **Code Mode (internal, model-facing)**: preloaded read-only `recall` namespace, direct core
    service calls, no provider `ToolSpec` and no stdio MCP hop.
  - **`writ recall` CLI**: JSON query output (`writ recall --sync` explicitly rebuilds pending
    changed sources). Useful for debugging and orchestration scripts.
  - **Session picker (`-r`, `/sessions`, `/resume`)**: each query edit updates local metadata
    matches immediately and queues a full-text search on the worker; current generation/query
    results then show one row per matching session with its best message snippet as detail.
    Rapid edits coalesce to at most one in-flight full-text job plus one latest follow-up job.
  - **`writ mcp` / `writ mcp serve`**: optional stdio MCP adapter for external clients, exposing
    `search_sessions` and `read_session_context` backed by the same `Recall` service. To attach it
    to another Writ instance as an MCP server (its tools then appear only inside that instance's
    Code Mode under `mcp__writ_history__...`), add to `mcp.json`:

    ```json
    {"servers":[{"name":"writ_history","command":"/absolute/path/to/writ","args":["mcp","serve"]}]}
    ```

## Blood `mcut` and `lexf` ports

- `mcut.blood` reads upstream `.mcut` format v1 directly (80-byte header, type LUT and FusedTrie
  sections, SwissTable probing, char-id/BMP/non-BMP maps, Bloom checks, dictionary weights and
  type 4-gram context), with a scalar PLC scorer, `Precise` and `Search` modes, compound and
  CamelCase search subwords. `mcut_tests.blood` verifies exact token outputs against a tiny
  `.mcut` built by Rust `mcut` itself; the implementation was also checked against the real
  `mcut_zh_sm` model across mixed Chinese/English golden cases.
- `lexf.blood` implements canonical surface normalization (case, fullwidth/width and Unicode
  digits, punctuation/dash folding), OpenCC traditional-to-simplified lookup, diacritic and
  ligature folds, numeric comma/decimal forms and English Porter2 + common lemma forms. Expansion
  is deduplicated and bounded (default 6 forms). `Mode` equivalents map to phrase/canonical
  streams vs expanded broad recall streams.
- `bsqlite`'s FTS5 supports `unicode61`/`porter` and `bm25`, not runtime custom tokenizer
  registration. Documents are therefore pre-tokenized: `exact_tokens` has one canonical token
  per `Precise` token (preserving phrase positions), while `broad_tokens` holds normalized forms,
  model search subwords and overlapping CJK bigrams for recall-only matching. The query parser
  drops conversational stopwords and ranks informative identifiers/multi-character concepts.

  **Important `bsqlite` constraint:** its FTS5 `MATCH` parser supports quoted terms/phrases and
  space/implicit `AND`, and deliberately rejects `OR`, `NOT` and parentheses. Candidate generation
  therefore runs one strict multi-term query, then up to **5 separate single-concept FTS queries**
  (unioned and deduplicated in the engine), with a query-bigram fallback only when no candidates
  were found. Each concept query uses a phrase for short terms or CJK-bigram `AND` for long terms.
  Final ranking is driven by **distinct concept coverage across the candidate text**, then exact
  query substring bonus, user/assistant role boost and a small BM25 term. Pass 1 selects at most
  **one best chunk per session** so top-k covers distinct sessions; pass 2 fills unused slots.

### Model installation and fallback

Without a model file, recall works immediately using the built-in fallback tokenizer (CJK
unigrams in exact streams, CJK bigrams in broad streams, alphanumeric/identifier runs plus
English normalization). `RecallResult.tokenizer` reports `mcut` or `fallback-cjk`.

To use full compatible `mcut` segmentation:

```sh
scripts/install-mcut-model.sh sm   # compact zh model (~1.4 MB model file); default
scripts/install-mcut-model.sh lg   # larger zh model (~4.4 MB model file)
```

The script downloads the upstream crate, verifies a pinned SHA-256 and installs to
`~/.writ/models/`, where `LocalRecall` auto-discovers it on startup. Use `WRIT_MCUT_MODEL=/path/to/model.mcut`
to override. Models load once per process into a reusable runtime protected by a mutex; model
files and third-party provenance are documented in `NOTICE.md`.

The upstream Rust model header checksum uses `ihash`, which is not yet ported. Structural magic,
version, section lengths, sentinel groups, sorted non-BMP keys, char-id bounds and child-id bounds
are all validated in Blood. For downloaded models the install script's SHA-256 check provides
cryptographic integrity. Port ihash32 and re-enable header checksum comparison before accepting
unverified third-party `.mcut` files.

### Scope of this port

Implemented: format v1 structural parsing, FusedTrie lookup, scalar PLC `Precise`/`Search`, basic
mixed-script run routing, compound/CamelCase subwords, core `lexf` normalization/folding/stemming.
Not yet ported: streaming 64-char block state machine parity for pathological >64-char pure-Han
runs (the full-run scalar scorer handles them in one pass), user `.mdict` FST overlays, Full mode,
Thai TCC locks, SIMD kernels, and the full multi-language (DE/FR/RU/AR/etc.) stemming catalogs.
The Blood index also chunks by whole message (user/assistant capped at 16 KiB, tool at 8 KiB for
indexing) rather than fixed token windows.

## What gets indexed and freshness

Only `EVENT_MESSAGE` entries with non-empty text are indexed (user, assistant and tool; system
prompts and reasoning are omitted). Queries exclude tool messages **by default**
(`include_tools: false`); pass `include_tools: true` (or CLI `--tools`) to opt in. This filter is
another FTS `MATCH` constraint on a trailing marker token (`zzkeep`), so role filtering composes
inside the FTS query alongside the content query. Every indexed doc also carries an FNV-hashed
`cwd` marker token for composable project-scope filtering.
`EVENT_INBOX` and job/meta records, plus `source == "job"` machine completion notices, are skipped
so background envelopes and prompts are not double-counted or mislabeled as human prompts. Crucially, original `EVENT_MESSAGE` entries are indexed **regardless of
later compaction/shadow markers**: recall can recover details that are no longer in the active
projected context. Each hit returns `path` + event `seq` provenance, and `context` fetches nearby
indexed messages under a character budget.

`search` incrementally syncs a bounded batch (default 16 newest-changed sources) before querying
and reports `indexed_sessions` / `pending_sessions`. Sync compares file size and mtime with
`recall_sources`, removes deleted sources, and leaves JSONL files untouched. For large initial
histories, run `writ recall --sync` once or allow subsequent queries to continue filling the index.

## Project scope (`scope: "project"`)

`SessionConfig` now carries `cwd` (the effective launch cwd, including `run --cwd`), and
`FileSession` persists it in the derived SQLite `sessions.cwd` column. That column is added with
an explicit `PRAGMA table_info(sessions)` + `ALTER TABLE` migration on legacy databases, and an
empty incoming cwd never overwrites a known one. Reopening a known session preserves its saved
project cwd rather than adopting a different shell cwd; legacy sessions get their first observed
cwd recorded by `FileSession` on resume/append (startup lookup itself stays read-only so opening a large session does not re-decode or rewrite metadata synchronously).

Code Mode passes the host `cwd` into `CodeModeConfig.cwd`, so
`recall.search({ query, scope: "project" })` automatically scopes to the current workspace. CLI
equivalents are `writ recall --project "<query>"` or `--cwd <dir>`. Exact project-cwd hits receive
a large rank bonus; legacy sessions whose cwd is not yet recorded (`zzcwdunknown`) are included as
a lower-ranked fallback so older histories do not suddenly disappear. `scope: "current"` continues
to mean the single current session, whereas `scope: "project"` spans sessions from the same cwd.

## Local recall evaluation

`scripts/recall_eval.py` evaluates a private JSON question file without adding session-specific
data to the repo (`plugins/recall/eval.example.json` documents the format). It reports session-level
`recall@k`, MRR, optional exact-seq recall, per-process wall latency (mean/p50/p95) and miss snippets:

```sh
scripts/recall_eval.py --binary ./writ --eval ~/.writ/recall-eval.json --k 5
```

For this repository's local history, a 24-query paraphrase set derived from real past prompts is
kept privately at `~/.writ/recall-eval.json` (outside git). On this corpus (17 sessions, ~15.5 MiB
JSONL, `mcut_zh.mcut`):

- Initial "all query tokens must match one chunk via AND" strategy: **recall@5 33.3%, MRR 0.3125**.
- Keyword-term union + concept-coverage scoring + one-chunk-per-session first pass: **recall@5 100%
  (24/24), MRR 0.9167**, fresh-process CLI latency in the measured run mean ~450 ms (p50 ~407 ms, p95 ~424 ms, including
  process/model startup on every query). Warm Code Mode calls avoid repeated process/model startup.

This is a small, developer-curated regression set—not a claim of universal accuracy—but it caught
three real issues immediately: unsupported FTS `OR`, whole-question AND over-constraint, and
multi-chunk sessions crowding other sessions out of top-k.

## Privacy and safety

- All exposed recall operations are read-only and never call `SessionControl.resume`; they cannot
  silently switch the active conversation.
- Code Mode's preloaded bridge is disabled by `WRIT_RECALL=0`. When `WRIT_CODEMODE_ALLOW` is set to a
  non-empty allowlist, `recall` must be included in that allowlist for preloaded recall to work.
- Cross-session text can contain sensitive content from other projects. Prefer `session_id`,
  `scope`, `exclude_current` and `limit`, and keep result/context character budgets bounded.
