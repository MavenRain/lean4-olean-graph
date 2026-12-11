# lean4-olean-graph

A standalone Lean 4 `.olean` binary walker written in TinyCC (`tcc`) that outputs the full, exact **symbol graph**, **call graph**, and **module/symbol dependency graph** as deterministic JSON, with zero Lean runtime or third-party C library dependencies.

## Features

- **Pure TinyCC (`tcc`) implementation**: Compiles cleanly with `tcc -Wall -Werror` in milliseconds, or runs directly without a build step via `tcc -run olean-graph.c` (and `./olean-graph.c` shebang execution). Zero external libraries beyond standard C99/POSIX libc.
- **Full Lean 4 `.olean` v2 binary support**:
  - Reads `.olean` v2 headers (`format_version`, `flags`, `lean_version`, `githash`, `base_addr`) and validates bounds, pointer arithmetic, and region non-overlap.
  - Automatically loads chained module-system compacted regions (`.olean` + `.olean.server` + `.olean.private`) so cross-region pointers resolve cleanly, private declarations and non-exposed definition/theorem bodies are walked in full, and every symbol is tagged with exact `visibility` (`exported` vs `private`) and `exposed` status.
  - Supports legacy single-file `.olean` modules (`isModule = false`) as well as `--level exported|server|private`.
  - Decodes all 8 `ConstantInfo` kinds (`axiom`, `definition`, `theorem`, `opaque`, `quot`, `inductive`, `constructor`, `recursor`), all 12 `Expr` constructors, `RecursorRule` right-hand sides, arbitrary-precision GMP `LeanMPZ` integers, and exact Lean 4 `Name.toString` Unicode/guillemet (`«...»`) escaping.
- **Exact O(|DAG|) expression walking**:
  - Lean 4 `.olean` expressions are heavily shared DAGs. The walker uses an iterative heap worklist (immune to call-stack overflow on deep proof terms) and a 4-mode visited bitmask (`in_type_pos` x `in_app_head`) per `Expr` pointer, guaranteeing linear O(|DAG|) time while preserving exact call-head vs type-annotation vs term-reference classification even when a single `Expr.const` node is shared across multiple roles.
- **Deterministic RFC 8259 JSON**:
  - Modules, imports, symbols, edges, and external symbols are sorted lexicographically so identical inputs always yield byte-for-byte identical JSON regardless of filesystem traversal order.

## Quick Start

### Run directly with TinyCC (no build step)

```sh
tcc -run olean-graph.c --pretty path/to/Module.olean
```

Or directly via the executable unity entrypoint:

```sh
./olean-graph.c --pretty path/to/Module.olean
```

### Build a native binary with TinyCC

```sh
make
./olean-graph --pretty path/to/Module.olean
```

Or invoke `tcc` directly:

```sh
tcc -Wall -Werror -o olean-graph olean-graph.c
```

## CLI Usage

```text
Usage:
  olean-graph [OPTIONS] <file.olean | dir>...
  olean-graph [OPTIONS] -L <dir> -m <ModuleName>...

Options:
  -o, --output <path>       Write output to file (default: stdout)
  -L, --lib <dir>           Add Lean library search path (repeatable; also reads LEAN_PATH)
  -r, --follow-imports      Recursively follow transitive imports via -L / LEAN_PATH
      --strict-imports      Fail if an imported module cannot be found under -r
  -m, --module <name>       Resolve module via -L / LEAN_PATH, or name a single .olean input
      --root <dir>          Root directory used to derive module names from file paths
      --level <tier>        Module-system tier: private (default), server, or exported
      --pretty              Pretty-print JSON with 2-space indentation
      --compact             Emit compact single-line JSON (default)
      --no-extra-consts     Omit extra_const_names arrays from module records
      --stats-only          Emit only header fields and graph summary counts
      --symbols-tsv         Emit compact deterministic TSV (M and S rows) instead of JSON
      --internal-refs-only  With --symbols-tsv, emit only refs defined in the walked closure
  -V, --version             Print version and exit
  -h, --help                Print this help and exit
```

### Examples

Walk a single `.olean` file (automatically chaining `.olean.server` and `.olean.private` if present):

```sh
./olean-graph --pretty tests/fixtures/GraphFixture/Base.olean
```

Walk an entire Lake build output directory:

```sh
./olean-graph --root .lake/build/lib/lean .lake/build/lib/lean -o graph.json
```

Resolve a root module and walk its entire transitive import closure:

```sh
./olean-graph -r -L .lake/build/lib/lean -L "$(lean --print-prefix)/lib/lean" -m MyProject.Main -o graph.json
```

Inspect only the exported public API tier of a module-system file:

```sh
./olean-graph --level exported --pretty tests/fixtures/GraphFixture/Base.olean
```

Emit the compact closure TSV projection (modules + symbols + in-closure dependency refs):

```sh
./olean-graph --symbols-tsv --internal-refs-only -r -L .lake/build/lib/lean -m MyProject.Main -o closure.tsv
```

Each line is either:
- `M<TAB><module_name>` (sorted walked modules)
- `S<TAB><module_name><TAB><visibility><TAB><kind><TAB><symbol_name><TAB><comma_separated_refs>` (sorted symbols with deduplicated outgoing dependency refs)

## JSON Schema

Top-level object:

```json
{
  "schema_version": 1,
  "generator": "lean4-olean-graph",
  "version": "0.1.0",
  "summary": {
    "modules": 3,
    "symbols": 118,
    "external_symbols": 47,
    "module_dependency_edges": 8,
    "symbol_graph_edges": 745,
    "call_graph_edges": 351,
    "dependency_graph_edges": 745
  },
  "modules": [ ... ],
  "symbols": [ ... ],
  "external_symbols": [ ... ],
  "symbol_graph": { "edges": [ ... ] },
  "call_graph": { "edges": [ ... ] },
  "dependency_graph": {
    "modules": [ ... ],
    "symbols": [ ... ]
  }
}
```

### Section Details

- **`modules`**: One entry per walked module with `name`, `path`, loaded `parts`, binary `header` (`format_version`, `flags`, `lean_version`, `githash`, `base_addr`), `is_module`, exact `imports` (`module`, `import_all`, `is_exported`, `is_meta`), `symbol_count`, and `extra_const_names`.
- **`symbols`**: One entry per kernel `ConstantInfo` with `name`, `module`, `kind`, `visibility`, `exposed`, `level_params`, kind-specific metadata (`is_unsafe`, `safety`, `reducibility`, `reducibility_height`, `quot_kind`, `num_params`, `num_indices`, `num_nested`, `is_rec`, `is_reflexive`, `all`, `ctors`, `induct`, `cidx`, `num_fields`, `num_motives`, `num_minors`, `k`, `rules`), plus per-symbol sorted adjacency lists:
  - `type_refs`: exact set of `Expr.const` names in `ConstantVal.type` (matches Lean 4's `Expr.getUsedConstants`).
  - `value_refs`: exact set of `Expr.const` names in `value` (matches Lean 4's `Expr.getUsedConstants`).
  - `calls`: constants applied in `Expr.app` head position (peeling `Expr.mdata`) in term/value or recursor-rule positions.
  - `term_refs`: constants referenced in non-head term positions of `value` (0-arity constant evaluation, higher-order function values, typeclass instances), excluding pure binder/forall/let type annotations.
  - `projs`: structure type names referenced by `Expr.proj`.
  - `dependencies`: union of all outgoing edges from this symbol.
- **`external_symbols`**: Sorted list of symbol names referenced by edges but not defined in the walked `.olean` set.
- **`symbol_graph.edges`**: Complete typed edges `{ "from", "to", "relations": [...] }` carrying fine-grained relation labels:
  - `type_ref`, `type_call`, `type_proj`
  - `value_ref`, `value_type_ref`, `value_term_ref`, `value_call`, `value_proj`
  - `rec_rule_ref`, `rec_rule_call`, `rec_rule_proj`, `rec_rule_ctor`
  - `induct_ctor`, `ctor_induct`, `rec_induct`, `mutual`
- **`call_graph.edges`**: Directed call edges `{ "caller", "callee", "direct", "call_kinds": ["direct_call" | "term_ref"], "contexts": ["value" | "rec_rule"] }`, excluding pure type annotations.
- **`dependency_graph`**:
  - `modules`: Directed module import edges `{ "from", "to", "import_all", "is_exported", "is_meta" }`.
  - `symbols`: Directed symbol dependency edges `{ "from", "to", "in_type", "in_value", "in_rec_rule", "is_proj", "is_structural" }`.

## Architecture

```text
olean-graph.c          Single-file TinyCC unity entrypoint (tcc -run / shebang)
src/
  common.h, arena.c    Bump slab allocator, growable ByteBuf, LE readers, hashes
  intern.h, intern.c   String interner (SymId), per-module Name ptr cache, O(|DAG|) visit map, O(1) edge accumulator
  graph.h,  graph.c    Module/symbol/edge data model and deterministic sorting
  olean.h,  olean.c    .olean v2 header parser, chained CompactedRegion resolver, MPZ + Name.toString + iterative Expr DAG walker
  json.h,   json.c     64 KiB buffered RFC 8259 JSON emitter
  main.c               CLI parser, recursive directory walker, -r transitive import resolver
tests/
  test_olean_graph.c   TinyCC unit + integration test suite with synthetic .olean builder and strict RFC 8259 JSON validator
  fixtures/            Real Lean 4 compiled .olean/.olean.server/.olean.private fixtures and Lean oracle script
```

## Testing & Verification

Run the TinyCC test suite (both `tcc -run` and compiled binary modes):

```sh
make test
```

### Ground-Truth Verification Against Lean 4

`olean-graph` was verified directly against Lean 4 itself:

1. **Lean 4 kernel oracle (`tests/fixtures/verify_oracle.lean`)**: Compared every symbol's `name`, `kind`, `level_params`, `type_refs`, `value_refs`, and module `imports` against Lean 4.33.1's own `readModuleDataParts` and `Expr.getUsedConstants` across `GraphFixture.{Base,Main,Legacy}`, `LeanIR`, `Init.Prelude`, and `Init.Data.Nat.Basic`: **2,927 / 2,927 symbols matched with 0 mismatches**.
2. **Full Lean 4.33.1 toolchain corpus**: Walked all **2,485 modules** (7,451 `.olean` / `.olean.server` / `.olean.private` files) in Lean 4.33.1 (`Init`, `Std`, `Lean`, `Lake`): **217,421 symbols**, **3,809,529 symbol edges**, **2,919,604 call edges**, and **0 external/unresolved symbols** (~12s user CPU time under TinyCC on Apple Silicon).
3. **Lean 4.31.0 compatibility**: Walked all **598 modules** of Lean 4.31.0 `Init`: **65,325 symbols**, **1,285,904 symbol edges**, and **0 external symbols**.

## License

MIT. See [LICENSE](LICENSE).
