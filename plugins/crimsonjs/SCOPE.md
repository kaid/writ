# crimsonjs — scope and memory layout (working draft)

`crimsonjs` is the Blood-native JavaScript subset engine behind `writ.codemode`, replacing the
previous vendored quickjs-ng build. `plugins/codemode/codemode.blood` parses, compiles and drives
it directly through the public `crimsonjs` package API.

Status: v0.1 implemented in `plugins/crimsonjs` (arena heap, lexer, parser, bytecode compiler,
stack VM, Promises/microtasks, host requests and builtins). The subset is intentionally smaller
than full ECMAScript; Tier B/C items in this document remain future work. Regression and
property tests live in `engine_tests.blood` and `pbt_tests.blood`; release baseline and
post-optimization numbers are recorded in `BENCHMARKS.md`.

## 1. Language subset

Tier A = v0.1 must-have. Tier B = after v0.1. Tier C = deliberately not supported.

### Async and iteration (the part this project exists for)

| Feature | Tier | Notes |
|---|---|---|
| `async` function / `async` arrow / `await` | A | suspend by saving the heap-allocated frame |
| microtask (job) queue | A | `then` callbacks and await resumptions share one FIFO queue |
| Promise constructor, `then/catch/finally`, `resolve/reject`, `Promise.resolve/reject` | A | thenable assimilation kept; thenable-tightening proposals ignored |
| `Promise.all / race / allSettled / any / try / withResolvers` | A | one combinator template; `any` needs `AggregateError` |
| top-level `await` | A | in writ this is already the prelude's `await (async () => { ... })()` wrapper; standalone treat script top level as async context |
| `for of` / `Symbol.iterator` | A | sync iteration protocol first; `for await` builds on it |
| `for await...of` / `Symbol.asyncIterator` | A | accept async iterables and sync iterables of Promises |
| sync generators (`function*`, `yield`, `yield*`) | B | falls out of the same resumable-frame machinery |
| `async function*` | B | v0.1 supports `for await` over async iterables, not user async generators yet |
| `Array.fromAsync()` | B | ~30 lines once `for await` settles |
| `await using` / `Symbol.asyncDispose` | C | explicit resource management; no need in tool scripts |
| Async/Iterator helpers (`.map/.filter/.take/.toAsync` ...) | C | proposal-stage; wrap with `for await` |
| `Promise.allKeyed` (Await Dictionary) | C | proposal-stage; `Promise.all` covers it |
| `import()` / AsyncContext / Cancellation API | C | no modules, no trace context, cancellation is timeout/interrupt |
| `Atomics.waitAsync`, `SharedArrayBuffer`, `Atomics` | C | single-threaded sandbox, permanently out |
| `WeakRef`, `FinalizationRegistry` | C | no GC in v0.1; also out of scope by design |

### Non-async syntax the codemode prelude already needs

The prelude in `plugins/codemode/codemode.blood` is itself JavaScript that crimsonjs must run:

- `let`/`const`, arrow functions, `async` arrows, rest/spread params (`...args`, `args.map`),
  parameter destructuring `(_, name) =>`, `??`, `&&`, ternary, `typeof`.
- `new Proxy({}, { get })` for `tools` — implement a minimal Proxy with a `get` trap only and no
  invariant checks (tens of lines), or move `tools` construction into the host. Prefer the minimal
  Proxy.
- `new Error` + `throw` + `try/catch/finally`, custom properties on Error (`e.__writ_exit`),
  `e.stack` optional (may be omitted).
- `JSON.parse` / `JSON.stringify`, `String()`, `Array.prototype.map/join/push`, `.length`,
  string concatenation.
- Object literals with identifier keys, computed member access `a[expr]`, calls, property writes.

Classes, `Map`/`Set`, `Symbol` (beyond the well-known iterator symbols), getters/setters, and
template literals are Tier B unless a prelude rewrite pulls one in early.

## 2. Memory: one arena per eval, mark-sweep-upgradeable

### 2.1 Why arena fits

`run_script` (`codemode.blood:503`) does `start` → `step/resolve` loop → `free`, once per tool
call. Only the final result string crosses the boundary (`result_copy` into a Blood buffer); host
requests and replies are JSON text. Persistence lives in Blood (`store`), not in the JS heap.
Caps are already fixed: `mem_limit = 64 MiB` (`codemode.blood:606`), timeout 60 s default
(300 s max).

So the heap is self-contained with a single lifetime. Arena gives: no write barriers, no weak
tables, no finalizers, cycles are free, and a one-integer memory cap. `std.mem.Arena` itself
cannot be used (compile-time `provide` scope, heap outlives many extern calls); crimsonjs owns a
plain `Heap` struct. The heap is pooled across calls: reset clears lengths and keeps capacities.

### 2.2 Layout discipline (the rules that keep mark-sweep possible)

R1. **Handles only, never references.** `Value` carries `HeapId(u32)` into `cells`; `cells` is
    `Vec<Cell>` and `bytes` is `Vec<u8>`. No Blood view/borrow into either is held across an
    allocation or an opcode boundary. Accessors copy out what is needed (a small `Cell` is
    copied/borrowed briefly), which is also what Blood's borrow checker requires.

R2. **Every blob has exactly one owning cell.** A blob is `{ off: u32, len: u32 }` in a cell;
    nothing else stores blob offsets. Sharing a value means sharing its `HeapId`. Interned
    strings/atoms live as cells owned by the intern table (a root), and property keys store that
    cell id, never a blob offset. This rule is what lets blob compaction rewrite exactly one
    field per live blob.

R3. **Growth = allocate new blob, copy, update owner.** Old blob is left as garbage for the
    arena. No in-place `Vec` realloc of blob storage; offsets stay valid because `bytes` realloc
    only moves the underlying buffer and offsets are relative.

R4. **All slots are typed by their cell's variant.** `Cell` decides how a blob is traced:
    `Str(Blob)` = leaf bytes (UTF-8, never traced); `Arr { elems: Blob, len }` = `len` Values of
    fixed stride, traced; `Obj { props: Blob, ... }` = `(key: HeapId, val: Value)` pairs, traced;
    `Env { slots: Blob }`, `Promise { reactions: Blob }` = Values, traced. Align blob starts to 8
    bytes; slot stride is a fixed constant (16 B).

R5. **Roots are enumerated in one place.** A single `Roots` struct lists: interpreter value stack,
    active frames, promise job queue, global object, intern table, pending host request. Mark
    starts from `Roots` and nowhere else.

R6. **No raw pointers anywhere in the object model.** Blobs are offsets, refs are indices, and
    nothing in the interpreter holds a `cell`/`blob` location across a call.

### 2.3 v0.1: bump only

- `alloc_cell`: push to `cells`; `alloc_blob(n)`: align, extend `bytes` by `n`, return offset.
- `used_bytes` counter; exceeding `mem_limit` fails with `Oom`, surfaced as
  `Script failed / Script error: out of memory` (matching the previous engine's error shape).
- No free list, no mark bits, no sweep. `free` = reset (keep capacity) then drop/pool.
- Add `verify_heap()` invariant checker (tests + debug): handles in range and not `Free`; blob
  ranges inside `bytes`; ranges pairwise disjoint; every live cell's blob has one owner; slot
  blob length is a multiple of stride.

### 2.4 Upgrading to mark-sweep later (v0.2 sketch)

Trigger: allocation sees `used_bytes > high_water` (e.g. 3/4 of `mem_limit`) → collect → if still
over cap, OOM. Stop-the-world, single-threaded, so **no write barrier** is needed; the safe point
is the top of the opcode loop, where R1 guarantees no live borrows.

1. Add `marks: Vec<u32>` parallel to `cells` and an `epoch: u32`; marking stamps
   `marks[id] = epoch` (no clear pass).
2. Mark: iterative worklist `Vec<u32>`, seeded from `Roots`. Per cell, follow the variant's
   traced blobs (R4), decoding `Value`s by stride. Atoms/interned strings stay roots; collect
   them later as weak entries if ever needed.
3. Sweep cells: linear scan; unmarked → `Cell::Free`, push id onto `free_cells`. Later
   `alloc_cell` pops `free_cells` before bumping.
4. Compact blobs: because of R2, a single pass over live cells copies each reachable blob down
   to a write cursor and rewrites that owner's `Blob { off, len }`; then truncate `bytes`. Blobs
   owned by dead or `Free` cells are simply not copied.
5. Reset `verify_heap()` expectations and add a test that runs forced-GC every alloc and
   compares results against bump-only.

### 2.5 Escape hatch without GC

If real scripts hit the cap before mark-sweep lands, the first lever is measurement (log bytes
used, cells used, allocations at OOM), not a bigger cap. Pool reuse removes per-call churn but
does not reclaim within an eval; bump-only cost is linear in total allocations of a single
script, which is the known trade-off.

## 3. Open questions

- `Cell` variant list and exact sizes (target ≤ 32 B per cell).
- Whether short strings (≤ 7 bytes) are inline in `Value` or always cells.
- Whether `Map`/`Set` land in Tier A if prelude/tool scripts turn out to need them.
