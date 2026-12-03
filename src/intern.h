#ifndef OLEAN_GRAPH_INTERN_H
#define OLEAN_GRAPH_INTERN_H

#include "common.h"

#define SYM_ID_NONE UINT32_MAX

/* Interned string table assigning dense uint32_t IDs (0 .. count-1). */
typedef struct StrIntern {
    Arena *arena;
    char **strings;
    uint32_t *lens;
    uint64_t *hashes;
    uint32_t count;
    uint32_t cap;

    uint32_t *buckets; /* SYM_ID_NONE = empty */
    uint32_t bucket_cap;
} StrIntern;

void intern_init(StrIntern *it, Arena *arena, uint32_t init_cap);
void intern_free(StrIntern *it);
uint32_t intern_get_or_add(StrIntern *it, const char *s, size_t len);
uint32_t intern_find(const StrIntern *it, const char *s, size_t len);

/* Per-module cache: Lean object pointer -> interned SymId. */
typedef struct PtrSymEntry {
    uint64_t key;
    uint32_t val;
    uint8_t used;
} PtrSymEntry;

typedef struct PtrSymCache {
    PtrSymEntry *entries;
    uint32_t cap;
    uint32_t count;
    uint32_t *touched;
    uint32_t touched_len;
    uint32_t touched_cap;
} PtrSymCache;

void ptr_sym_cache_init(PtrSymCache *c, uint32_t init_cap);
void ptr_sym_cache_free(PtrSymCache *c);
void ptr_sym_cache_clear(PtrSymCache *c);
bool ptr_sym_cache_get(const PtrSymCache *c, uint64_t key, uint32_t *out_val);
void ptr_sym_cache_put(PtrSymCache *c, uint64_t key, uint32_t val);

/* Reusable DAG visited-mode map: Expr pointer -> 8-bit mode mask. */
typedef struct PtrVisitEntry {
    uint64_t key;
    uint8_t mask;
    uint8_t used;
} PtrVisitEntry;

typedef struct PtrVisitMap {
    PtrVisitEntry *entries;
    uint32_t cap;
    uint32_t count;
    uint32_t *touched;
    uint32_t touched_len;
    uint32_t touched_cap;
} PtrVisitMap;

void ptr_visit_init(PtrVisitMap *m, uint32_t init_cap);
void ptr_visit_free(PtrVisitMap *m);
void ptr_visit_clear(PtrVisitMap *m);
/* Returns true if bit was newly set (not previously visited in this mode). */
bool ptr_visit_mark(PtrVisitMap *m, uint64_t key, uint8_t bit);

/* Dense O(1) edge-role accumulator indexed by interned SymId. */
typedef struct EdgeAcc {
    uint32_t *flags;
    uint32_t flags_cap;
    uint32_t *touched;
    uint32_t touched_len;
    uint32_t touched_cap;
} EdgeAcc;

void edge_acc_init(EdgeAcc *acc, uint32_t init_cap);
void edge_acc_free(EdgeAcc *acc);
void edge_acc_add(EdgeAcc *acc, uint32_t sym_id, uint32_t flag_bits);
void edge_acc_clear(EdgeAcc *acc);

#endif
