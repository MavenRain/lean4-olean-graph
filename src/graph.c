#include "graph.h"

static const Graph *g_sort_ctx = NULL;

static void graph_ensure_sym_state(Graph *g, uint32_t sym_id) {
    if (sym_id < g->sym_state_cap) {
        return;
    }
    uint32_t ncap = g->sym_state_cap ? g->sym_state_cap : 1024;
    while (ncap <= sym_id) {
        ncap *= 2;
    }
    g->sym_state = (uint8_t *)xrealloc(g->sym_state, ncap);
    memset(g->sym_state + g->sym_state_cap, 0, ncap - g->sym_state_cap);
    g->sym_state_cap = ncap;
}

void graph_init(Graph *g) {
    memset(g, 0, sizeof(*g));
    arena_init(&g->arena, 1024u * 1024u);
    intern_init(&g->intern, &g->arena, 4096);
    g->sym_state_cap = 4096;
    g->sym_state = (uint8_t *)xcalloc(g->sym_state_cap, 1);
}

void graph_free(Graph *g) {
    free(g->modules);
    free(g->symbols);
    free(g->external_syms);
    free(g->sym_state);
    intern_free(&g->intern);
    arena_free(&g->arena);
    memset(g, 0, sizeof(*g));
}

uint32_t graph_intern(Graph *g, const char *s, size_t len) {
    uint32_t id = intern_get_or_add(&g->intern, s, len);
    graph_ensure_sym_state(g, id);
    return id;
}

uint32_t graph_intern_cstr(Graph *g, const char *s) {
    return graph_intern(g, s, strlen(s));
}

const char *graph_sym_str(const Graph *g, uint32_t sym_id) {
    return g->intern.strings[sym_id];
}

void graph_mark_defined(Graph *g, uint32_t sym_id) {
    graph_ensure_sym_state(g, sym_id);
    g->sym_state[sym_id] |= 1u;
}

void graph_mark_referenced(Graph *g, uint32_t sym_id) {
    graph_ensure_sym_state(g, sym_id);
    g->sym_state[sym_id] |= 2u;
}

ModuleRecord *graph_add_module(Graph *g) {
    if (g->module_count == g->module_cap) {
        uint32_t ncap = g->module_cap ? g->module_cap * 2 : 32;
        g->modules = (ModuleRecord *)xrealloc(g->modules, sizeof(ModuleRecord) * ncap);
        g->module_cap = ncap;
    }
    ModuleRecord *m = &g->modules[g->module_count++];
    memset(m, 0, sizeof(*m));
    return m;
}

SymbolRecord *graph_add_symbol(Graph *g) {
    if (g->symbol_count == g->symbol_cap) {
        uint32_t ncap = g->symbol_cap ? g->symbol_cap * 2 : 256;
        g->symbols = (SymbolRecord *)xrealloc(g->symbols, sizeof(SymbolRecord) * ncap);
        g->symbol_cap = ncap;
    }
    SymbolRecord *s = &g->symbols[g->symbol_count++];
    memset(s, 0, sizeof(*s));
    s->induct_sym = SYM_ID_NONE;
    return s;
}

static int cmp_sym_id(const void *a, const void *b) {
    uint32_t ia = *(const uint32_t *)a;
    uint32_t ib = *(const uint32_t *)b;
    if (ia == ib) {
        return 0;
    }
    return strcmp(g_sort_ctx->intern.strings[ia], g_sort_ctx->intern.strings[ib]);
}

static int cmp_sym_edge(const void *a, const void *b) {
    const SymEdge *ea = (const SymEdge *)a;
    const SymEdge *eb = (const SymEdge *)b;
    if (ea->target_sym == eb->target_sym) {
        return 0;
    }
    return strcmp(g_sort_ctx->intern.strings[ea->target_sym],
                  g_sort_ctx->intern.strings[eb->target_sym]);
}

static int cmp_import(const void *a, const void *b) {
    const ImportRecord *ia = (const ImportRecord *)a;
    const ImportRecord *ib = (const ImportRecord *)b;
    int c = strcmp(g_sort_ctx->intern.strings[ia->module_sym],
                   g_sort_ctx->intern.strings[ib->module_sym]);
    if (c != 0) return c;
    if (ia->import_all != ib->import_all) return ia->import_all ? 1 : -1;
    if (ia->is_exported != ib->is_exported) return ia->is_exported ? 1 : -1;
    if (ia->is_meta != ib->is_meta) return ia->is_meta ? 1 : -1;
    if (ia->runtime_only != ib->runtime_only) return ia->runtime_only ? 1 : -1;
    return 0;
}

static int cmp_module(const void *a, const void *b) {
    const ModuleRecord *ma = (const ModuleRecord *)a;
    const ModuleRecord *mb = (const ModuleRecord *)b;
    int c = strcmp(g_sort_ctx->intern.strings[ma->name_sym],
                   g_sort_ctx->intern.strings[mb->name_sym]);
    if (c != 0) return c;
    return strcmp(ma->path, mb->path);
}

static int cmp_symbol(const void *a, const void *b) {
    const SymbolRecord *sa = (const SymbolRecord *)a;
    const SymbolRecord *sb = (const SymbolRecord *)b;
    int c = strcmp(g_sort_ctx->intern.strings[sa->name_sym],
                   g_sort_ctx->intern.strings[sb->name_sym]);
    if (c != 0) return c;
    return strcmp(g_sort_ctx->intern.strings[sa->module_sym],
                  g_sort_ctx->intern.strings[sb->module_sym]);
}

void graph_finalize(Graph *g) {
    uint32_t i;
    uint32_t j;
    uint64_t mod_edges = 0;
    uint64_t sym_edges = 0;
    uint64_t call_edges = 0;
    uint32_t ext_count = 0;

    g_sort_ctx = g;

    if (g->module_count > 1) {
        qsort(g->modules, g->module_count, sizeof(ModuleRecord), cmp_module);
    }

    for (i = 0; i < g->module_count; i++) {
        ModuleRecord *m = &g->modules[i];
        if (m->import_count > 1) {
            qsort(m->imports, m->import_count, sizeof(ImportRecord), cmp_import);
            /* Deduplicate exact identical import entries. */
            uint32_t w = 1;
            for (j = 1; j < m->import_count; j++) {
                if (cmp_import(&m->imports[w - 1], &m->imports[j]) != 0) {
                    m->imports[w++] = m->imports[j];
                }
            }
            m->import_count = w;
        }
        mod_edges += m->import_count;

        if (m->extra_const_count > 1) {
            qsort(m->extra_consts, m->extra_const_count, sizeof(uint32_t), cmp_sym_id);
            uint32_t w = 1;
            for (j = 1; j < m->extra_const_count; j++) {
                if (m->extra_consts[w - 1] != m->extra_consts[j]) {
                    m->extra_consts[w++] = m->extra_consts[j];
                }
            }
            m->extra_const_count = w;
        }
    }

    if (g->symbol_count > 1) {
        qsort(g->symbols, g->symbol_count, sizeof(SymbolRecord), cmp_symbol);
    }

    for (i = 0; i < g->symbol_count; i++) {
        SymbolRecord *s = &g->symbols[i];
        if (s->edge_count > 1) {
            qsort(s->edges, s->edge_count, sizeof(SymEdge), cmp_sym_edge);
        }
        sym_edges += s->edge_count;
        for (j = 0; j < s->edge_count; j++) {
            if (s->edges[j].flags & EDGE_CALL_MASK) {
                call_edges++;
            }
        }
    }

    /* Collect external symbols (referenced by an edge, not defined in any walked module). */
    for (i = 0; i < g->intern.count; i++) {
        if ((g->sym_state[i] & 3u) == 2u) {
            ext_count++;
        }
    }
    free(g->external_syms);
    g->external_syms = NULL;
    g->external_count = ext_count;
    if (ext_count > 0) {
        uint32_t w = 0;
        g->external_syms = (uint32_t *)xmalloc(sizeof(uint32_t) * ext_count);
        for (i = 0; i < g->intern.count; i++) {
            if ((g->sym_state[i] & 3u) == 2u) {
                g->external_syms[w++] = i;
            }
        }
        qsort(g->external_syms, g->external_count, sizeof(uint32_t), cmp_sym_id);
    }

    g->summary.module_count = g->module_count;
    g->summary.symbol_count = g->symbol_count;
    g->summary.external_symbol_count = g->external_count;
    g->summary.module_dependency_edges = mod_edges;
    g->summary.symbol_graph_edges = sym_edges;
    g->summary.call_graph_edges = call_edges;
    g->summary.dependency_graph_edges = sym_edges;
}

const char *const_kind_str(ConstKind k) {
    switch (k) {
        case CONST_AXIOM:       return "axiom";
        case CONST_DEFINITION:  return "definition";
        case CONST_THEOREM:     return "theorem";
        case CONST_OPAQUE:      return "opaque";
        case CONST_QUOT:        return "quot";
        case CONST_INDUCTIVE:   return "inductive";
        case CONST_CONSTRUCTOR: return "constructor";
        case CONST_RECURSOR:    return "recursor";
    }
    return "unknown";
}

const char *def_safety_str(DefSafety s) {
    switch (s) {
        case SAFETY_UNSAFE:  return "unsafe";
        case SAFETY_SAFE:    return "safe";
        case SAFETY_PARTIAL: return "partial";
    }
    return "unknown";
}

const char *reducibility_str(ReducibilityKind r) {
    switch (r) {
        case REDUC_OPAQUE:  return "opaque";
        case REDUC_ABBREV:  return "abbrev";
        case REDUC_REGULAR: return "regular";
    }
    return "unknown";
}

const char *quot_kind_str(QuotKind q) {
    switch (q) {
        case QUOT_TYPE: return "type";
        case QUOT_CTOR: return "ctor";
        case QUOT_LIFT: return "lift";
        case QUOT_IND:  return "ind";
    }
    return "unknown";
}

const char *visibility_str(SymVisibility v) {
    switch (v) {
        case VIS_EXPORTED: return "exported";
        case VIS_PRIVATE:  return "private";
    }
    return "unknown";
}
