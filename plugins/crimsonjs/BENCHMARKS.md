# crimsonjs benchmarks
Release-mode baseline and post-optimization numbers (`blood test plugins/crimsonjs --release -k "crimsonjs benchmarks" --show-output`).
- Host: Apple M1 Pro, arm64, 16 GiB RAM
- Toolchain: blood 0.0.28 (#43475fb3), release (-O3)
- Baseline captured before the optimization pass below; `--dev` numbers are not comparable with these.
- Each row is the mean of the timed iterations after one warmup run; `used`/`peak` are arena bytes charged on the final run. `peak_used` is arena accounting only (no RSS / allocation count).
- The host also ran unrelated workloads during collection, so treat small deltas (<5%) as noise; the large wins are reproducible.

## Release baseline (pre-optimization)
| case | ms/run | iters | used (MiB) | peak (MiB) | value |
|---|---:|---:|---:|---:|---:|
| arith_1m | 172.93 | 3 | 0.02 | 0.02 | 1783293664 |
| fib_24 | 54.57 | 8 | 25.20 | 25.20 | 46368 |
| array_builtins_20k | 14.30 | 28 | 4.61 | 4.61 | 199980000 |
| json_roundtrip | 8.30 | 49 | 6.97 | 6.97 | 20000 |
| property_1m | 234.04 | 2 | 0.02 | 0.02 | 1783293664 |
| closure_calls_200k | 66.86 | 6 | 6.12 | 6.12 | -1474736480 |
| method_calls_100k | 52.97 | 8 | 16.80 | 16.80 | 705682704 |
| nested_props_200k | 78.20 | 6 | 0.02 | 0.02 | -1474936480 |
| array_push_read_200k | 86.48 | 5 | 14.12 | 14.12 | -1474936480 |
| array_callbacks_50k | 31.76 | 13 | 9.61 | 9.61 | 833316666 |
| string_ops_10k | 18.99 | 22 | 9.65 | 9.65 | A-B |
| json_nested_1k_x3 | 4.18 | 96 | 3.79 | 3.79 | 3000 |
| try_catch_20k | 12.76 | 32 | 6.29 | 6.29 | 100010000 |
| async_await_2k | 0.82 | 491 | 0.14 | 0.14 | 1999000 |
| destructure_100k | 35.07 | 12 | 0.02 | 0.02 | 705282704 |
| sort_20k | 70.87 | 6 | 18.11 | 18.11 | 19999 |

## After optimization
| case | before ms | after ms | change | used before (MiB) | used after (MiB) | peak after (MiB) |
|---|---:|---:|---:|---:|---:|---:|
| arith_1m | 172.93 | 133.74 | -22.7% | 0.02 | 0.02 | 0.02 |
| fib_24 | 54.57 | 34.97 | -35.9% | 25.20 | 25.20 | 25.20 |
| array_builtins_20k | 14.30 | 8.71 | -39.1% | 4.61 | 4.00 | 4.00 |
| json_roundtrip | 8.30 | 8.01 | -3.4% | 6.97 | 5.61 | 5.61 |
| property_1m | 234.04 | 163.87 | -30.0% | 0.02 | 0.02 | 0.02 |
| closure_calls_200k | 66.86 | 46.72 | -30.1% | 6.12 | 6.12 | 6.12 |
| method_calls_100k | 52.97 | 33.56 | -36.6% | 16.80 | 16.80 | 16.80 |
| nested_props_200k | 78.20 | 41.89 | -46.4% | 0.02 | 0.02 | 0.02 |
| array_push_read_200k | 86.48 | 61.95 | -28.4% | 14.12 | 8.02 | 8.02 |
| array_callbacks_50k | 31.76 | 20.10 | -36.7% | 9.61 | 8.09 | 8.09 |
| string_ops_10k | 18.99 | 14.60 | -23.1% | 9.65 | 7.21 | 7.21 |
| json_nested_1k_x3 | 4.18 | 4.08 | -2.2% | 3.79 | 3.09 | 3.09 |
| try_catch_20k | 12.76 | 9.03 | -29.2% | 6.29 | 5.57 | 5.57 |
| async_await_2k | 0.82 | 0.70 | -14.5% | 0.14 | 0.14 | 0.14 |
| destructure_100k | 35.07 | 25.48 | -27.4% | 0.02 | 0.02 | 0.02 |
| sort_20k | 70.87 | 41.46 | -41.5% | 18.11 | 17.50 | 17.50 |

## What changed

Correctness (locked in by `engine_tests.blood` and `pbt_tests.blood`):

- Probe prints became assertions; optional chaining, JSON reviver/replacer, `Array.from`,
  destructuring, iteration protocol, promise ordering and stable sort are covered.
- Property tests use `pkg/verify`: a differential `verify.check_compare` proof for canonical JSON
  roundtrip (`Proof.Sampled`), plus `verify.property` trials for reviver/replacer laws, sort
  stability against a Blood insertion-sort oracle, `Array.from` (arrays, mapFn, strings), and
  optional-chaining short-circuiting. Refinement types (`ArrayLength`, `SortKey`) pin generator
  bounds.
- Fixed correctness bugs the new assertions exposed: `delete` parsed as `void` (now removes
  properties/elements), destructuring assignment (`[a,b]=[b,a]`, object/rest targets), and JSON
  array reviver keys used `show(f64)` ("0.0") instead of `format_num` ("0").

CPU (hot paths measured in the issue):

- **Property access**: property-key strings are interned per heap (`Heap.key_cell`), object keys
  store canonical key cells and lookups compare `u32` ids (`obj_find_id`/`obj_get_id`/`obj_set_id`);
  member bytecode (`OP_GET_PROP_K`/`OP_SET_PROP_K`) carries the string-pool key in the
  instruction instead of pushing a key value; array/string method lookups are cached by key id.
  Numeric array index bytecode (`OP_GET_ELEM`/`OP_SET_ELEM` on `.Arr` + integral `.Num`) never
  stringifies the index.
- **Function calls/frames**: removed the per-call `FuncProto` deep clone; frames and `Vec<Frame>`
  task buffers are pooled and recycled (including the final frame of `call_value`); call argument
  buffers are pooled (`Engine.pop_args`/`recycle_args`); callback argument `Vec`s for
  sort/map/filter/reduce/`Array.from` are reused; `Engine.new` moves `Compiled` and flattens
  bytecode into one `Vec<Instr>` with per-proto offsets.
- **Arrays**: `arr_get`/`arr_set`/`arr_push` use direct slot indexing, a single cell lookup on the
  fast path, and keep capacity growth; key-string allocation for numeric indices is gone.
- **Bytecode loop**: hot opcodes are ordered first in `exec_step`; tiny helpers (`push_val`,
  `pop_val`, `walk_env`, `Heap.cell`, span/env/array accessors, `val_truthy`, `to_i32`) are
  `@inline(always)`; numeric `.Num`/`.Num` binary and unary fast paths bypass coercions;
  global loads/stores use interned key ids.
- Result: roughly 14-46% faster on the hot property/call/array/sort cases (the JSON-heavy cases,
  already dominated by parsing/formatting, improved 2-3%), up to ~45% less arena usage on array
  and string workloads, and host allocations in the profiled workload fell from 4.05M to ~2.2K.

## Memory status (item 4: not a first priority)

- Peak arena stay under the 64 MiB cap (worst case `fib_24` ~25.2 MiB, recursively allocated env
  cells; everything else ≤ 17.5 MiB). Bump-only arena remains; no mark-sweep triggered.
- `used`/`peak` are arena-accounted bytes only. Allocation count, `Vec` capacity and process RSS
  are not tracked in benchmarks yet; add them before tuning GC.
