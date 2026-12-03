#ifndef OLEAN_GRAPH_OLEAN_H
#define OLEAN_GRAPH_OLEAN_H

#include "common.h"
#include "graph.h"
#include "intern.h"

#define OLEAN_V2_HEADER_SIZE 88u
#define OLEAN_V2_PREFIX_SIZE 96u /* 88 header + 8 root_ptr */

#define LEAN_MAX_CTOR_TAG 243u
#define LEAN_TAG_ARRAY    246u
#define LEAN_TAG_STRING   249u
#define LEAN_TAG_MPZ      250u

typedef enum OleanLevel {
    OLEAN_LEVEL_EXPORTED = 0,
    OLEAN_LEVEL_SERVER   = 1,
    OLEAN_LEVEL_PRIVATE  = 2
} OleanLevel;

typedef struct OleanRegion {
    uint8_t *data;
    size_t size;
    bool owned;
    OleanHeaderInfo header;
    uint64_t root_ptr;
    char *path;
} OleanRegion;

typedef struct RegionSet {
    OleanRegion parts[3];
    uint32_t part_count;
} RegionSet;

typedef struct ExprWorkItem {
    uint64_t ptr;
    uint8_t mode;
} ExprWorkItem;

typedef struct NamePart {
    uint8_t tag; /* 1 = str, 2 = num */
    uint64_t val_ptr;
} NamePart;

typedef struct OleanWalker {
    Graph *graph;
    OleanLevel level;

    /* Reusable scratch buffers and caches across modules/symbols. */
    ByteBuf str_buf;
    ByteBuf tmp_buf;
    PtrSymCache name_cache;
    PtrVisitMap expr_visit;
    EdgeAcc edge_acc;

    ExprWorkItem *work_stack;
    size_t work_cap;

    NamePart *name_stack;
    size_t name_stack_cap;

    /* Per-module exported visibility map indexed by SymId. */
    uint8_t *exp_kind; /* 0 = not exported, else (ConstKind + 1) */
    uint32_t exp_kind_cap;
    uint32_t *exp_touched;
    uint32_t exp_touched_len;
    uint32_t exp_touched_cap;

    /* Error message buffer for last failure. */
    char err[512];
} OleanWalker;

void walker_init(OleanWalker *w, Graph *g, OleanLevel level);
void walker_free(OleanWalker *w);

/* Parse a single raw .olean v2 buffer into an OleanRegion (does not copy buf). */
bool olean_parse_header(const uint8_t *buf, size_t size, OleanHeaderInfo *out_hdr,
                        uint64_t *out_root_ptr, char *err, size_t err_cap);

/* Load .olean plus optional .server / .private parts up to w->level. */
bool olean_load_module_files(const char *olean_path, OleanLevel level, RegionSet *out_rs,
                             char *err, size_t err_cap);
void olean_free_regions(RegionSet *rs);

/* Walk an already-loaded RegionSet and append module + symbols to w->graph. */
bool olean_walk_regions(OleanWalker *w, const RegionSet *rs, const char *mod_name,
                        const char *display_path, ModuleRecord **out_mod);

/* Convenience: load file(s) and walk into w->graph. */
bool olean_walk_file(OleanWalker *w, const char *olean_path, const char *mod_name,
                     ModuleRecord **out_mod);

#endif
