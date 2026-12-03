#ifndef OLEAN_GRAPH_GRAPH_H
#define OLEAN_GRAPH_GRAPH_H

#include "common.h"
#include "intern.h"

/* Edge role bitflags for (from_symbol -> to_symbol). */
#define EDGE_TYPE_REF        (1u << 0)
#define EDGE_TYPE_CALL       (1u << 1)
#define EDGE_TYPE_PROJ       (1u << 2)

#define EDGE_VALUE_REF       (1u << 3)
#define EDGE_VALUE_TYPE_REF  (1u << 4)
#define EDGE_VALUE_TERM_REF  (1u << 5)
#define EDGE_VALUE_CALL      (1u << 6)
#define EDGE_VALUE_PROJ      (1u << 7)

#define EDGE_REC_RULE_REF    (1u << 8)
#define EDGE_REC_RULE_CALL   (1u << 9)
#define EDGE_REC_RULE_PROJ   (1u << 10)
#define EDGE_REC_RULE_CTOR   (1u << 11)

#define EDGE_INDUCT_CTOR     (1u << 12)
#define EDGE_CTOR_INDUCT     (1u << 13)
#define EDGE_REC_INDUCT      (1u << 14)
#define EDGE_MUTUAL          (1u << 15)

#define EDGE_CALL_MASK       (EDGE_VALUE_CALL | EDGE_VALUE_TERM_REF | EDGE_REC_RULE_CALL)
#define EDGE_DIRECT_CALL_MASK (EDGE_VALUE_CALL | EDGE_REC_RULE_CALL)
#define EDGE_PROJ_MASK       (EDGE_TYPE_PROJ | EDGE_VALUE_PROJ | EDGE_REC_RULE_PROJ)
#define EDGE_STRUCTURAL_MASK (EDGE_INDUCT_CTOR | EDGE_CTOR_INDUCT | EDGE_REC_INDUCT | EDGE_REC_RULE_CTOR | EDGE_MUTUAL)

typedef enum ConstKind {
    CONST_AXIOM = 0,
    CONST_DEFINITION = 1,
    CONST_THEOREM = 2,
    CONST_OPAQUE = 3,
    CONST_QUOT = 4,
    CONST_INDUCTIVE = 5,
    CONST_CONSTRUCTOR = 6,
    CONST_RECURSOR = 7
} ConstKind;

typedef enum DefSafety {
    SAFETY_UNSAFE = 0,
    SAFETY_SAFE = 1,
    SAFETY_PARTIAL = 2
} DefSafety;

typedef enum ReducibilityKind {
    REDUC_OPAQUE = 0,
    REDUC_ABBREV = 1,
    REDUC_REGULAR = 2
} ReducibilityKind;

typedef enum QuotKind {
    QUOT_TYPE = 0,
    QUOT_CTOR = 1,
    QUOT_LIFT = 2,
    QUOT_IND = 3
} QuotKind;

typedef enum SymVisibility {
    VIS_EXPORTED = 0,
    VIS_PRIVATE = 1
} SymVisibility;

typedef struct OleanHeaderInfo {
    uint8_t format_version;
    uint8_t flags;
    char lean_version[34];
    char githash[41];
    uint64_t base_addr;
} OleanHeaderInfo;

typedef struct ImportRecord {
    uint32_t module_sym;
    bool import_all;
    bool is_exported;
    bool is_meta;
    bool runtime_only;
    bool legacy_import;
} ImportRecord;

typedef struct ModuleRecord {
    uint32_t name_sym;
    char *path;
    char *parts[3];
    uint32_t part_count;
    OleanHeaderInfo header;
    bool is_module;
    ImportRecord *imports;
    uint32_t import_count;
    uint32_t symbol_count;
    uint32_t *extra_consts;
    uint32_t extra_const_count;
} ModuleRecord;

typedef struct SymEdge {
    uint32_t target_sym;
    uint32_t flags;
} SymEdge;

typedef struct RecRuleRecord {
    uint32_t ctor_sym;
    uint64_t nfields;
    char *nfields_big; /* non-NULL only if nfields did not fit in uint64_t */
} RecRuleRecord;

typedef struct SymbolRecord {
    uint32_t name_sym;
    uint32_t module_sym;
    ConstKind kind;
    SymVisibility visibility;
    bool exposed;

    uint32_t *level_params;
    uint32_t level_param_count;

    /* Kind-specific metadata */
    bool is_unsafe;
    DefSafety safety;
    ReducibilityKind reducibility;
    uint32_t reducibility_height;
    QuotKind quot_kind;

    uint32_t *all_syms;
    uint32_t all_count;

    uint32_t *ctor_syms;
    uint32_t ctor_count;

    uint32_t induct_sym; /* constructor's parent inductive */
    uint64_t cidx;
    uint64_t num_params;
    uint64_t num_indices;
    uint64_t num_fields;
    uint64_t num_nested;
    uint64_t num_motives;
    uint64_t num_minors;
    bool is_rec;
    bool is_reflexive;
    bool rec_k;

    RecRuleRecord *rules;
    uint32_t rule_count;

    /* Sorted exact outgoing edges */
    SymEdge *edges;
    uint32_t edge_count;
} SymbolRecord;

typedef struct GraphSummary {
    uint64_t module_count;
    uint64_t symbol_count;
    uint64_t external_symbol_count;
    uint64_t module_dependency_edges;
    uint64_t symbol_graph_edges;
    uint64_t call_graph_edges;
    uint64_t dependency_graph_edges;
} GraphSummary;

typedef struct Graph {
    Arena arena;
    StrIntern intern;

    ModuleRecord *modules;
    uint32_t module_count;
    uint32_t module_cap;

    SymbolRecord *symbols;
    uint32_t symbol_count;
    uint32_t symbol_cap;

    uint32_t *external_syms;
    uint32_t external_count;

    /* Per-interned-symbol bitflags: bit 0 = defined, bit 1 = referenced */
    uint8_t *sym_state;
    uint32_t sym_state_cap;

    GraphSummary summary;
} Graph;

void graph_init(Graph *g);
void graph_free(Graph *g);

uint32_t graph_intern(Graph *g, const char *s, size_t len);
uint32_t graph_intern_cstr(Graph *g, const char *s);
const char *graph_sym_str(const Graph *g, uint32_t sym_id);

void graph_mark_defined(Graph *g, uint32_t sym_id);
void graph_mark_referenced(Graph *g, uint32_t sym_id);

ModuleRecord *graph_add_module(Graph *g);
SymbolRecord *graph_add_symbol(Graph *g);

void graph_finalize(Graph *g);

const char *const_kind_str(ConstKind k);
const char *def_safety_str(DefSafety s);
const char *reducibility_str(ReducibilityKind r);
const char *quot_kind_str(QuotKind q);
const char *visibility_str(SymVisibility v);

#endif
