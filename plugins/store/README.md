# writ.store

SQLite-backed metadata and cache persistence for writ. This is a shared library package
(like `writ.openai`), not a frontend/tools plugin. The append-only JSONL session event log
remains the canonical conversation truth; `writ.store` owns derived, rebuildable metadata:

- `model_cache_meta` / `model_cache`: provider model catalog snapshots keyed by `(provider, model)`, including label, `context_window` and input modalities.
- `sessions`: derived session index (`id`, path, message count, token estimate, update time, workspace `cwd` added via additive migration; empty cwd updates preserve a known cwd).
- `session_prefs`: legacy/derived per-session provider/model/effort cache; the canonical
  selection changes are log-only `prefs` events in the session JSONL, and this table is only a
  fallback for logs written before those events existed.
- `recall_sources`, `recall_docs`, `recall_fts`: rebuildable cross-session FTS5 history index
  (`SqliteRecallStore` implements `writ.core.RecallStore`; document rows have AUTOINCREMENT ids
  and external-content FTS5 insert/delete triggers).

The default database path is `WRIT_STORE_DB` or `$HOME/.writ/writ.db`. Callers pass an explicit
path so tests can use an isolated temporary directory. `bsqlite` is a pure-Blood SQLite 3
implementation; no FFI is required.

## Multi-process access policy (`runtime.blood`)

Every store backend goes through the shared runtime helpers:

- writers open via `open_writer` with a 5 s `busy_timeout` and leave the database in persistent
  `WAL` mode, so concurrent writ processes serialize only on short write transactions instead of
  taking a rollback-journal exclusive lease;
- read paths use `open_reader` (`Database.open`, read-only) so `load_*` / `list_*` / search reads
  run concurrently with writers under WAL and never execute schema DDL;
- schema DDL runs on writer paths only, and additive column migrations inspect `PRAGMA
  table_info` before altering;
- hot write amplification is reduced at the session layer: log-only events (job/inbox/prune/
  prefs) do not re-upsert the session index, and selection changes are canonical session log
  events rather than SQLite writes.

## API

- `default_db_path()`
- `save_model_catalog(path, provider, fetched_at_ns, models) -> bool`
- `load_model_catalog(path, provider) -> Option<StoredCatalog>`
- `upsert_session(path, id, session_path, messages, tokens, updated_at_ns) -> bool`
- `list_sessions(path) -> Vec<StoredSession>`
- `remove_session(path, id) -> bool`
- `save_session_prefs(path, session_id, provider, model, effort) -> bool`
- `load_session_prefs(path, session_id) -> Option<StoredPrefs>`
- `save_job(path, StoredJob)`, `load_job(path, id) -> Option<StoredJob>`,
  `list_jobs(path, owner) -> Vec<StoredJob>`, `remove_job(path, id) -> bool`,
  `prune_jobs(path, now_ms, max_age_ms, max_count) -> u64`, `job_schema_version(path) -> u64`

Layers: `SqliteMetadataStore(path)` implements `writ.core.SessionMetadata` +
`writ.core.ModelCatalogCache`; `SqliteJobMetadata(path)` implements `writ.core.JobMetadataStore`
(the `jobs` table). Schema version 2 adds `jobs` and `schema_meta` (`schema_version` row);
additive `CREATE TABLE IF NOT EXISTS` statements bring an older database forward, and any
column-level change must add an explicit migration step there.

## Guidance for jobs and other metadata

`writ.store` provides the SQLite **backend layer** for derived, rebuildable metadata. It is not a
replacement for the append-only JSONL session log. `SqliteMetadataStore` implements
`writ.core.SessionMetadata` and `writ.core.ModelCatalogCache`; consumer code (`writ.session`,
`writ.openai`, frontends) calls those core services, never `bsqlite`/`writ.store` functions
directly. `writ.core.NoMetadataStore` is the inert layer for memory-only tests/compositions; when a
provider has no metadata layer it still uses its legacy JSON catalog cache as the fallback
backend, and session listing falls back to scanning JSONL. Preferences no longer use sidecar
`.state.json` files. Job code should follow the same seam pattern:

- **Live job registry stays in memory** (`core/jobs.blood` / its implementation layer). It is the
  authority while the process lives: pid, process status, output ring/cursor, cancellation,
  wait/read. Do not round-trip live process state through SQLite on every poll.
- **Canonical conversation stays in the session log.** Job lifecycle records live in
  `SessionStore.append_event(...)` as versioned `SessionEvent` payloads: `EVENT_JOB = "job"` with
  a defaulted `job: Option<JobEventRecord>` field (`job/registered` / `job/settled`, JSON fields
  defaulted so old logs decode unchanged; `project_log` ignores non-message kinds). They go
  through `SessionStore`, never by touching `.jsonl` directly. The model-facing completion notice
  is a separate `EVENT_MESSAGE` the loop injects; the `job/*` records cost no context tokens.
  The registry seam + record shape live in `core/jobs.blood`; `LocalJobs` appends the records on
  register/settlement (and the completion notice is built at settlement / taken by the loop).
- **Derived job metadata is optional persistence.** `writ.core.JobMetadataStore` is the narrow
  seam (`list(owner)` / `get` / `save` / `remove` / `prune`), with `NoJobMetadata` as the inert
  default and `SqliteJobMetadata(path)` backed by this package's `jobs` table (the `job_*`
  functions above). `plugins/background` depends on the seam only — never on `bsqlite` or
  `writ.store` — and writes a record on register/settlement, never on poll/read.
- **Do not persist large output blobs in metadata.** Keep output in the job log file
  (`~/.writ/jobs/<id>.log`) and keep runtime cursors/ring in the registry; persist at most the log
  path, final status/exit code and maybe a bounded tail/fingerprint.
- **Owner fencing:** records carry the owning session id (`SessionControl.current_id()`), and
  `list(owner)`/cleanup are scoped by that id. `list` must not assume a single global board once
  sessions can run concurrently. UI panels query the registry/metadata seam; they do not own
  lifecycle semantics.
- **Do not add JSON files for new mutable metadata.** New metadata such as job records belongs
  in the shared metadata store (`WRIT_STORE_DB` / `writ.store.default_db_path()`); the remaining
  legacy JSON cache is only the provider catalog fallback when no metadata layer is provided.
- **Schema evolution:** add explicit schema-version/migration handling when job tables are added
  (the store schema is currently created idempotently with `CREATE TABLE IF NOT EXISTS`); never
  assume an old database file already has new columns.
- **Keep session JSONL/log files untouched by storage work.** Cleaning session files or editing
  compaction events is separate from metadata storage; raw session events remain the audit/replay
  source even when SQLite indexes/caches are rebuilt.

For parallel work in this workspace, read the current `tui/main.blood`, `core/agent.blood` and
`plugins/session/session.blood` before editing: compaction/usage work already changed
`State.context_window`, `UiMsg.ModelChanged`/`ModelRestored` (optional `context_window`),
`core/agent.blood` overflow recovery, and added `plugins/store` to `workspace.blood` /
`package.lock`. Avoid whole-file rewrites and coordinate on `tui/main.blood`, `core/agent.blood`,
`plugins/session` and `workspace.blood`/`package.lock`; do not rebuild `./writ` concurrently.
