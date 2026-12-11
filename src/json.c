#include "json.h"

#define JSON_BUF_SIZE 65536u

typedef struct JsonWriter {
    FILE *fp;
    bool pretty;
    bool failed;
    char buf[JSON_BUF_SIZE];
    size_t len;
} JsonWriter;

static void jw_flush(JsonWriter *jw) {
    if (jw->len == 0 || jw->failed) {
        return;
    }
    if (fwrite(jw->buf, 1, jw->len, jw->fp) != jw->len) {
        jw->failed = true;
    }
    jw->len = 0;
}

static inline void jw_put_byte(JsonWriter *jw, char c) {
    if (jw->len == JSON_BUF_SIZE) {
        jw_flush(jw);
    }
    jw->buf[jw->len++] = c;
}

static void jw_put_mem(JsonWriter *jw, const char *s, size_t n) {
    if (jw->failed || n == 0) {
        return;
    }
    if (n >= JSON_BUF_SIZE) {
        jw_flush(jw);
        if (!jw->failed && fwrite(s, 1, n, jw->fp) != n) {
            jw->failed = true;
        }
        return;
    }
    if (jw->len + n > JSON_BUF_SIZE) {
        jw_flush(jw);
    }
    memcpy(jw->buf + jw->len, s, n);
    jw->len += n;
}

static inline void jw_put_raw(JsonWriter *jw, const char *s) {
    jw_put_mem(jw, s, strlen(s));
}

static void jw_put_u64(JsonWriter *jw, uint64_t v) {
    char tmp[32];
    int n = snprintf(tmp, sizeof(tmp), "%" PRIu64, v);
    if (n > 0) {
        jw_put_mem(jw, tmp, (size_t)n);
    }
}

static void jw_put_hex64(JsonWriter *jw, uint64_t v) {
    char tmp[32];
    int n = snprintf(tmp, sizeof(tmp), "\"0x%" PRIx64 "\"", v);
    if (n > 0) {
        jw_put_mem(jw, tmp, (size_t)n);
    }
}

static void jw_put_bool(JsonWriter *jw, bool v) {
    jw_put_raw(jw, v ? "true" : "false");
}

static void jw_put_str_n(JsonWriter *jw, const char *s, size_t len) {
    static const char hex[] = "0123456789abcdef";
    size_t i = 0;
    size_t run_start = 0;

    jw_put_byte(jw, '"');
    while (i < len) {
        unsigned char c = (unsigned char)s[i];
        if (c == '"' || c == '\\' || c < 0x20u) {
            if (i > run_start) {
                jw_put_mem(jw, s + run_start, i - run_start);
            }
            switch (c) {
                case '"':  jw_put_mem(jw, "\\\"", 2); break;
                case '\\': jw_put_mem(jw, "\\\\", 2); break;
                case '\b': jw_put_mem(jw, "\\b", 2); break;
                case '\f': jw_put_mem(jw, "\\f", 2); break;
                case '\n': jw_put_mem(jw, "\\n", 2); break;
                case '\r': jw_put_mem(jw, "\\r", 2); break;
                case '\t': jw_put_mem(jw, "\\t", 2); break;
                default: {
                    char esc[6];
                    esc[0] = '\\';
                    esc[1] = 'u';
                    esc[2] = '0';
                    esc[3] = '0';
                    esc[4] = hex[(c >> 4) & 0xFu];
                    esc[5] = hex[c & 0xFu];
                    jw_put_mem(jw, esc, 6);
                    break;
                }
            }
            run_start = i + 1u;
        }
        i++;
    }
    if (len > run_start) {
        jw_put_mem(jw, s + run_start, len - run_start);
    }
    jw_put_byte(jw, '"');
}

static inline void jw_put_str(JsonWriter *jw, const char *s) {
    jw_put_str_n(jw, s, strlen(s));
}

static inline void jw_put_sym(JsonWriter *jw, const Graph *g, uint32_t sym_id) {
    jw_put_str_n(jw, g->intern.strings[sym_id], g->intern.lens[sym_id]);
}

static void jw_nl(JsonWriter *jw, int indent) {
    static const char spaces[] = "                ";
    if (!jw->pretty) {
        return;
    }
    jw_put_byte(jw, '\n');
    while (indent > 0) {
        int chunk = indent > 16 ? 16 : indent;
        jw_put_mem(jw, spaces, (size_t)chunk);
        indent -= chunk;
    }
}

static void jw_key(JsonWriter *jw, const char *k, int indent, bool first) {
    if (!first) {
        jw_put_byte(jw, ',');
    }
    jw_nl(jw, indent);
    jw_put_str(jw, k);
    jw_put_raw(jw, jw->pretty ? ": " : ":");
}

static void jw_sym_array(JsonWriter *jw, const Graph *g, const uint32_t *syms, uint32_t count) {
    uint32_t i;
    jw_put_byte(jw, '[');
    for (i = 0; i < count; i++) {
        if (i > 0) {
            jw_put_raw(jw, jw->pretty ? ", " : ",");
        }
        jw_put_sym(jw, g, syms[i]);
    }
    jw_put_byte(jw, ']');
}

static void jw_filtered_edges(JsonWriter *jw, const Graph *g, const SymbolRecord *s, uint32_t mask) {
    uint32_t i;
    bool first = true;
    jw_put_byte(jw, '[');
    for (i = 0; i < s->edge_count; i++) {
        if (mask == 0 || (s->edges[i].flags & mask) != 0) {
            if (!first) {
                jw_put_raw(jw, jw->pretty ? ", " : ",");
            }
            jw_put_sym(jw, g, s->edges[i].target_sym);
            first = false;
        }
    }
    jw_put_byte(jw, ']');
}

static void jw_edge_relations(JsonWriter *jw, uint32_t flags) {
    static const struct {
        uint32_t bit;
        const char *name;
    } rels[] = {
        { EDGE_TYPE_REF,       "type_ref" },
        { EDGE_TYPE_CALL,      "type_call" },
        { EDGE_TYPE_PROJ,      "type_proj" },
        { EDGE_VALUE_REF,      "value_ref" },
        { EDGE_VALUE_TYPE_REF, "value_type_ref" },
        { EDGE_VALUE_TERM_REF, "value_term_ref" },
        { EDGE_VALUE_CALL,     "value_call" },
        { EDGE_VALUE_PROJ,     "value_proj" },
        { EDGE_REC_RULE_REF,   "rec_rule_ref" },
        { EDGE_REC_RULE_CALL,  "rec_rule_call" },
        { EDGE_REC_RULE_PROJ,  "rec_rule_proj" },
        { EDGE_REC_RULE_CTOR,  "rec_rule_ctor" },
        { EDGE_INDUCT_CTOR,    "induct_ctor" },
        { EDGE_CTOR_INDUCT,    "ctor_induct" },
        { EDGE_REC_INDUCT,     "rec_induct" },
        { EDGE_MUTUAL,         "mutual" }
    };
    size_t i;
    bool first = true;
    jw_put_byte(jw, '[');
    for (i = 0; i < sizeof(rels) / sizeof(rels[0]); i++) {
        if (flags & rels[i].bit) {
            if (!first) {
                jw_put_raw(jw, jw->pretty ? ", " : ",");
            }
            jw_put_str(jw, rels[i].name);
            first = false;
        }
    }
    jw_put_byte(jw, ']');
}

static void write_summary(JsonWriter *jw, const GraphSummary *s) {
    jw_put_byte(jw, '{');
    jw_key(jw, "modules", 4, true);
    jw_put_u64(jw, s->module_count);
    jw_key(jw, "symbols", 4, false);
    jw_put_u64(jw, s->symbol_count);
    jw_key(jw, "external_symbols", 4, false);
    jw_put_u64(jw, s->external_symbol_count);
    jw_key(jw, "module_dependency_edges", 4, false);
    jw_put_u64(jw, s->module_dependency_edges);
    jw_key(jw, "symbol_graph_edges", 4, false);
    jw_put_u64(jw, s->symbol_graph_edges);
    jw_key(jw, "call_graph_edges", 4, false);
    jw_put_u64(jw, s->call_graph_edges);
    jw_key(jw, "dependency_graph_edges", 4, false);
    jw_put_u64(jw, s->dependency_graph_edges);
    jw_nl(jw, 2);
    jw_put_byte(jw, '}');
}

static void write_import_obj(JsonWriter *jw, const Graph *g, const ImportRecord *imp,
                             bool include_from, uint32_t from_mod_sym) {
    bool first = true;
    jw_put_byte(jw, '{');
    if (include_from) {
        jw_put_str(jw, "from");
        jw_put_raw(jw, jw->pretty ? ": " : ":");
        jw_put_sym(jw, g, from_mod_sym);
        jw_put_raw(jw, jw->pretty ? ", " : ",");
        jw_put_str(jw, "to");
        first = false;
    } else {
        jw_put_str(jw, "module");
        first = false;
    }
    (void)first;
    jw_put_raw(jw, jw->pretty ? ": " : ":");
    jw_put_sym(jw, g, imp->module_sym);
    jw_put_raw(jw, jw->pretty ? ", \"import_all\": " : ",\"import_all\":");
    jw_put_bool(jw, imp->import_all);
    jw_put_raw(jw, jw->pretty ? ", \"is_exported\": " : ",\"is_exported\":");
    jw_put_bool(jw, imp->is_exported);
    jw_put_raw(jw, jw->pretty ? ", \"is_meta\": " : ",\"is_meta\":");
    jw_put_bool(jw, imp->is_meta);
    if (imp->legacy_import) {
        jw_put_raw(jw, jw->pretty ? ", \"runtime_only\": " : ",\"runtime_only\":");
        jw_put_bool(jw, imp->runtime_only);
    }
    jw_put_byte(jw, '}');
}

static void write_modules(JsonWriter *jw, const Graph *g, const JsonOptions *opts) {
    uint32_t i;
    uint32_t j;
    jw_put_byte(jw, '[');
    for (i = 0; i < g->module_count; i++) {
        const ModuleRecord *m = &g->modules[i];
        if (i > 0) jw_put_byte(jw, ',');
        jw_nl(jw, 4);
        jw_put_byte(jw, '{');
        jw_key(jw, "name", 6, true);
        jw_put_sym(jw, g, m->name_sym);
        jw_key(jw, "path", 6, false);
        jw_put_str(jw, m->path);
        jw_key(jw, "parts", 6, false);
        jw_put_byte(jw, '[');
        for (j = 0; j < m->part_count; j++) {
            if (j > 0) jw_put_raw(jw, jw->pretty ? ", " : ",");
            jw_put_str(jw, m->parts[j]);
        }
        jw_put_byte(jw, ']');

        jw_key(jw, "header", 6, false);
        jw_put_byte(jw, '{');
        jw_put_str(jw, "format_version");
        jw_put_raw(jw, jw->pretty ? ": " : ":");
        jw_put_u64(jw, m->header.format_version);
        jw_put_raw(jw, jw->pretty ? ", \"flags\": " : ",\"flags\":");
        jw_put_u64(jw, m->header.flags);
        jw_put_raw(jw, jw->pretty ? ", \"lean_version\": " : ",\"lean_version\":");
        jw_put_str(jw, m->header.lean_version);
        jw_put_raw(jw, jw->pretty ? ", \"githash\": " : ",\"githash\":");
        jw_put_str(jw, m->header.githash);
        jw_put_raw(jw, jw->pretty ? ", \"base_addr\": " : ",\"base_addr\":");
        jw_put_hex64(jw, m->header.base_addr);
        jw_put_byte(jw, '}');

        jw_key(jw, "is_module", 6, false);
        jw_put_bool(jw, m->is_module);

        jw_key(jw, "imports", 6, false);
        jw_put_byte(jw, '[');
        for (j = 0; j < m->import_count; j++) {
            if (j > 0) jw_put_byte(jw, ',');
            jw_nl(jw, 8);
            write_import_obj(jw, g, &m->imports[j], false, 0);
        }
        if (m->import_count > 0) jw_nl(jw, 6);
        jw_put_byte(jw, ']');

        jw_key(jw, "symbol_count", 6, false);
        jw_put_u64(jw, m->symbol_count);

        if (opts->include_extra_consts) {
            jw_key(jw, "extra_const_names", 6, false);
            jw_sym_array(jw, g, m->extra_consts, m->extra_const_count);
        }

        jw_nl(jw, 4);
        jw_put_byte(jw, '}');
    }
    if (g->module_count > 0) jw_nl(jw, 2);
    jw_put_byte(jw, ']');
}

static void write_symbols(JsonWriter *jw, const Graph *g) {
    uint32_t i;
    uint32_t j;
    jw_put_byte(jw, '[');
    for (i = 0; i < g->symbol_count; i++) {
        const SymbolRecord *s = &g->symbols[i];
        if (i > 0) jw_put_byte(jw, ',');
        jw_nl(jw, 4);
        jw_put_byte(jw, '{');

        jw_key(jw, "name", 6, true);
        jw_put_sym(jw, g, s->name_sym);
        jw_key(jw, "module", 6, false);
        jw_put_sym(jw, g, s->module_sym);
        jw_key(jw, "kind", 6, false);
        jw_put_str(jw, const_kind_str(s->kind));
        jw_key(jw, "visibility", 6, false);
        jw_put_str(jw, visibility_str(s->visibility));
        jw_key(jw, "exposed", 6, false);
        jw_put_bool(jw, s->exposed);
        jw_key(jw, "level_params", 6, false);
        jw_sym_array(jw, g, s->level_params, s->level_param_count);

        switch (s->kind) {
            case CONST_AXIOM:
                jw_key(jw, "is_unsafe", 6, false);
                jw_put_bool(jw, s->is_unsafe);
                break;

            case CONST_DEFINITION:
                jw_key(jw, "safety", 6, false);
                jw_put_str(jw, def_safety_str(s->safety));
                jw_key(jw, "reducibility", 6, false);
                jw_put_str(jw, reducibility_str(s->reducibility));
                if (s->reducibility == REDUC_REGULAR) {
                    jw_key(jw, "reducibility_height", 6, false);
                    jw_put_u64(jw, s->reducibility_height);
                }
                jw_key(jw, "all", 6, false);
                jw_sym_array(jw, g, s->all_syms, s->all_count);
                break;

            case CONST_THEOREM:
                jw_key(jw, "all", 6, false);
                jw_sym_array(jw, g, s->all_syms, s->all_count);
                break;

            case CONST_OPAQUE:
                jw_key(jw, "is_unsafe", 6, false);
                jw_put_bool(jw, s->is_unsafe);
                jw_key(jw, "all", 6, false);
                jw_sym_array(jw, g, s->all_syms, s->all_count);
                break;

            case CONST_QUOT:
                jw_key(jw, "quot_kind", 6, false);
                jw_put_str(jw, quot_kind_str(s->quot_kind));
                break;

            case CONST_INDUCTIVE:
                jw_key(jw, "num_params", 6, false);
                jw_put_u64(jw, s->num_params);
                jw_key(jw, "num_indices", 6, false);
                jw_put_u64(jw, s->num_indices);
                jw_key(jw, "num_nested", 6, false);
                jw_put_u64(jw, s->num_nested);
                jw_key(jw, "is_rec", 6, false);
                jw_put_bool(jw, s->is_rec);
                jw_key(jw, "is_unsafe", 6, false);
                jw_put_bool(jw, s->is_unsafe);
                jw_key(jw, "is_reflexive", 6, false);
                jw_put_bool(jw, s->is_reflexive);
                jw_key(jw, "all", 6, false);
                jw_sym_array(jw, g, s->all_syms, s->all_count);
                jw_key(jw, "ctors", 6, false);
                jw_sym_array(jw, g, s->ctor_syms, s->ctor_count);
                break;

            case CONST_CONSTRUCTOR:
                jw_key(jw, "induct", 6, false);
                jw_put_sym(jw, g, s->induct_sym);
                jw_key(jw, "cidx", 6, false);
                jw_put_u64(jw, s->cidx);
                jw_key(jw, "num_params", 6, false);
                jw_put_u64(jw, s->num_params);
                jw_key(jw, "num_fields", 6, false);
                jw_put_u64(jw, s->num_fields);
                jw_key(jw, "is_unsafe", 6, false);
                jw_put_bool(jw, s->is_unsafe);
                break;

            case CONST_RECURSOR:
                jw_key(jw, "all", 6, false);
                jw_sym_array(jw, g, s->all_syms, s->all_count);
                jw_key(jw, "num_params", 6, false);
                jw_put_u64(jw, s->num_params);
                jw_key(jw, "num_indices", 6, false);
                jw_put_u64(jw, s->num_indices);
                jw_key(jw, "num_motives", 6, false);
                jw_put_u64(jw, s->num_motives);
                jw_key(jw, "num_minors", 6, false);
                jw_put_u64(jw, s->num_minors);
                jw_key(jw, "k", 6, false);
                jw_put_bool(jw, s->rec_k);
                jw_key(jw, "is_unsafe", 6, false);
                jw_put_bool(jw, s->is_unsafe);
                jw_key(jw, "rules", 6, false);
                jw_put_byte(jw, '[');
                for (j = 0; j < s->rule_count; j++) {
                    if (j > 0) jw_put_raw(jw, jw->pretty ? ", " : ",");
                    jw_put_raw(jw, jw->pretty ? "{\"ctor\": " : "{\"ctor\":");
                    jw_put_sym(jw, g, s->rules[j].ctor_sym);
                    jw_put_raw(jw, jw->pretty ? ", \"nfields\": " : ",\"nfields\":");
                    if (s->rules[j].nfields_big) {
                        jw_put_str(jw, s->rules[j].nfields_big);
                    } else {
                        jw_put_u64(jw, s->rules[j].nfields);
                    }
                    jw_put_byte(jw, '}');
                }
                jw_put_byte(jw, ']');
                break;
        }

        jw_key(jw, "type_refs", 6, false);
        jw_filtered_edges(jw, g, s, EDGE_TYPE_REF);
        jw_key(jw, "value_refs", 6, false);
        jw_filtered_edges(jw, g, s, EDGE_VALUE_REF);
        jw_key(jw, "calls", 6, false);
        jw_filtered_edges(jw, g, s, EDGE_DIRECT_CALL_MASK);
        jw_key(jw, "term_refs", 6, false);
        jw_filtered_edges(jw, g, s, EDGE_VALUE_TERM_REF);
        jw_key(jw, "projs", 6, false);
        jw_filtered_edges(jw, g, s, EDGE_PROJ_MASK);
        jw_key(jw, "dependencies", 6, false);
        jw_filtered_edges(jw, g, s, 0);

        jw_nl(jw, 4);
        jw_put_byte(jw, '}');
    }
    if (g->symbol_count > 0) jw_nl(jw, 2);
    jw_put_byte(jw, ']');
}

static void write_symbol_graph(JsonWriter *jw, const Graph *g) {
    uint32_t i;
    uint32_t j;
    bool first = true;

    jw_put_byte(jw, '{');
    jw_key(jw, "edges", 4, true);
    jw_put_byte(jw, '[');
    for (i = 0; i < g->symbol_count; i++) {
        const SymbolRecord *s = &g->symbols[i];
        for (j = 0; j < s->edge_count; j++) {
            if (!first) jw_put_byte(jw, ',');
            first = false;
            jw_nl(jw, 6);
            jw_put_raw(jw, jw->pretty ? "{\"from\": " : "{\"from\":");
            jw_put_sym(jw, g, s->name_sym);
            jw_put_raw(jw, jw->pretty ? ", \"to\": " : ",\"to\":");
            jw_put_sym(jw, g, s->edges[j].target_sym);
            jw_put_raw(jw, jw->pretty ? ", \"relations\": " : ",\"relations\":");
            jw_edge_relations(jw, s->edges[j].flags);
            jw_put_byte(jw, '}');
        }
    }
    if (!first) jw_nl(jw, 4);
    jw_put_byte(jw, ']');
    jw_nl(jw, 2);
    jw_put_byte(jw, '}');
}

static void write_call_graph(JsonWriter *jw, const Graph *g) {
    uint32_t i;
    uint32_t j;
    bool first = true;

    jw_put_byte(jw, '{');
    jw_key(jw, "edges", 4, true);
    jw_put_byte(jw, '[');
    for (i = 0; i < g->symbol_count; i++) {
        const SymbolRecord *s = &g->symbols[i];
        for (j = 0; j < s->edge_count; j++) {
            uint32_t fl = s->edges[j].flags;
            bool is_direct;
            bool has_term_ref;
            bool has_val_ctx;
            bool has_rec_ctx;
            bool cfirst;

            if ((fl & EDGE_CALL_MASK) == 0) {
                continue;
            }
            is_direct = (fl & EDGE_DIRECT_CALL_MASK) != 0;
            has_term_ref = (fl & EDGE_VALUE_TERM_REF) != 0;
            has_val_ctx = (fl & (EDGE_VALUE_CALL | EDGE_VALUE_TERM_REF)) != 0;
            has_rec_ctx = (fl & EDGE_REC_RULE_CALL) != 0;

            if (!first) jw_put_byte(jw, ',');
            first = false;
            jw_nl(jw, 6);
            jw_put_raw(jw, jw->pretty ? "{\"caller\": " : "{\"caller\":");
            jw_put_sym(jw, g, s->name_sym);
            jw_put_raw(jw, jw->pretty ? ", \"callee\": " : ",\"callee\":");
            jw_put_sym(jw, g, s->edges[j].target_sym);
            jw_put_raw(jw, jw->pretty ? ", \"direct\": " : ",\"direct\":");
            jw_put_bool(jw, is_direct);

            jw_put_raw(jw, jw->pretty ? ", \"call_kinds\": [" : ",\"call_kinds\":[");
            cfirst = true;
            if (is_direct) {
                jw_put_str(jw, "direct_call");
                cfirst = false;
            }
            if (has_term_ref) {
                if (!cfirst) jw_put_raw(jw, jw->pretty ? ", " : ",");
                jw_put_str(jw, "term_ref");
            }
            jw_put_byte(jw, ']');

            jw_put_raw(jw, jw->pretty ? ", \"contexts\": [" : ",\"contexts\":[");
            cfirst = true;
            if (has_val_ctx) {
                jw_put_str(jw, "value");
                cfirst = false;
            }
            if (has_rec_ctx) {
                if (!cfirst) jw_put_raw(jw, jw->pretty ? ", " : ",");
                jw_put_str(jw, "rec_rule");
            }
            jw_put_raw(jw, "]}");
        }
    }
    if (!first) jw_nl(jw, 4);
    jw_put_byte(jw, ']');
    jw_nl(jw, 2);
    jw_put_byte(jw, '}');
}

static void write_dependency_graph(JsonWriter *jw, const Graph *g) {
    uint32_t i;
    uint32_t j;
    bool first;

    jw_put_byte(jw, '{');

    jw_key(jw, "modules", 4, true);
    jw_put_byte(jw, '[');
    first = true;
    for (i = 0; i < g->module_count; i++) {
        const ModuleRecord *m = &g->modules[i];
        for (j = 0; j < m->import_count; j++) {
            if (!first) jw_put_byte(jw, ',');
            first = false;
            jw_nl(jw, 6);
            write_import_obj(jw, g, &m->imports[j], true, m->name_sym);
        }
    }
    if (!first) jw_nl(jw, 4);
    jw_put_byte(jw, ']');

    jw_key(jw, "symbols", 4, false);
    jw_put_byte(jw, '[');
    first = true;
    for (i = 0; i < g->symbol_count; i++) {
        const SymbolRecord *s = &g->symbols[i];
        for (j = 0; j < s->edge_count; j++) {
            uint32_t fl = s->edges[j].flags;
            if (!first) jw_put_byte(jw, ',');
            first = false;
            jw_nl(jw, 6);
            jw_put_raw(jw, jw->pretty ? "{\"from\": " : "{\"from\":");
            jw_put_sym(jw, g, s->name_sym);
            jw_put_raw(jw, jw->pretty ? ", \"to\": " : ",\"to\":");
            jw_put_sym(jw, g, s->edges[j].target_sym);
            jw_put_raw(jw, jw->pretty ? ", \"in_type\": " : ",\"in_type\":");
            jw_put_bool(jw, (fl & (EDGE_TYPE_REF | EDGE_TYPE_PROJ)) != 0);
            jw_put_raw(jw, jw->pretty ? ", \"in_value\": " : ",\"in_value\":");
            jw_put_bool(jw, (fl & (EDGE_VALUE_REF | EDGE_VALUE_PROJ)) != 0);
            jw_put_raw(jw, jw->pretty ? ", \"in_rec_rule\": " : ",\"in_rec_rule\":");
            jw_put_bool(jw, (fl & (EDGE_REC_RULE_REF | EDGE_REC_RULE_PROJ | EDGE_REC_RULE_CTOR)) != 0);
            jw_put_raw(jw, jw->pretty ? ", \"is_proj\": " : ",\"is_proj\":");
            jw_put_bool(jw, (fl & EDGE_PROJ_MASK) != 0);
            jw_put_raw(jw, jw->pretty ? ", \"is_structural\": " : ",\"is_structural\":");
            jw_put_bool(jw, (fl & EDGE_STRUCTURAL_MASK) != 0);
            jw_put_byte(jw, '}');
        }
    }
    if (!first) jw_nl(jw, 4);
    jw_put_byte(jw, ']');

    jw_nl(jw, 2);
    jw_put_byte(jw, '}');
}

bool graph_write_json(const Graph *g, FILE *out, const JsonOptions *opts,
                      char *err, size_t err_cap) {
    JsonOptions def_opts;
    JsonWriter jw;

    if (!opts) {
        def_opts.pretty = false;
        def_opts.include_extra_consts = true;
        def_opts.stats_only = false;
        opts = &def_opts;
    }

    memset(&jw, 0, sizeof(jw));
    jw.fp = out;
    jw.pretty = opts->pretty;

    jw_put_byte(&jw, '{');
    jw_key(&jw, "schema_version", 2, true);
    jw_put_u64(&jw, OLEAN_GRAPH_SCHEMA_VERSION);
    jw_key(&jw, "generator", 2, false);
    jw_put_str(&jw, "lean4-olean-graph");
    jw_key(&jw, "version", 2, false);
    jw_put_str(&jw, OLEAN_GRAPH_VERSION);
    jw_key(&jw, "summary", 2, false);
    write_summary(&jw, &g->summary);

    if (!opts || !opts->stats_only) {
        jw_key(&jw, "modules", 2, false);
        write_modules(&jw, g, opts);

        jw_key(&jw, "symbols", 2, false);
        write_symbols(&jw, g);

        jw_key(&jw, "external_symbols", 2, false);
        jw_sym_array(&jw, g, g->external_syms, g->external_count);

        jw_key(&jw, "symbol_graph", 2, false);
        write_symbol_graph(&jw, g);

        jw_key(&jw, "call_graph", 2, false);
        write_call_graph(&jw, g);

        jw_key(&jw, "dependency_graph", 2, false);
        write_dependency_graph(&jw, g);
    }

    jw_nl(&jw, 0);
    jw_put_byte(&jw, '}');
    jw_put_byte(&jw, '\n');
    jw_flush(&jw);

    if (jw.failed || ferror(out)) {
        if (err && err_cap > 0) {
            snprintf(err, err_cap, "I/O error writing JSON output: %s", strerror(errno));
        }
        return false;
    }
    return true;
}

static void jw_put_tsv_text(JsonWriter *jw, const char *s, size_t len, bool escape_comma) {
    size_t i = 0;
    size_t run_start = 0;
    while (i < len) {
        unsigned char c = (unsigned char)s[i];
        if (c < 0x20u || (escape_comma && c == ',')) {
            if (i > run_start) {
                jw_put_mem(jw, s + run_start, i - run_start);
            }
            jw_put_byte(jw, ' ');
            run_start = i + 1u;
        }
        i++;
    }
    if (len > run_start) {
        jw_put_mem(jw, s + run_start, len - run_start);
    }
}

static inline void jw_put_tsv_sym(JsonWriter *jw, const Graph *g, uint32_t sym_id, bool escape_comma) {
    jw_put_tsv_text(jw, g->intern.strings[sym_id], g->intern.lens[sym_id], escape_comma);
}

bool graph_write_symbols_tsv(const Graph *g, FILE *out, const TsvOptions *opts,
                             char *err, size_t err_cap) {
    JsonWriter jw;
    bool internal_only = opts ? opts->internal_refs_only : false;
    uint32_t i;
    uint32_t j;

    memset(&jw, 0, sizeof(jw));
    jw.fp = out;

    for (i = 0; i < g->module_count; i++) {
        const ModuleRecord *m = &g->modules[i];
        jw_put_mem(&jw, "M\t", 2);
        jw_put_tsv_sym(&jw, g, m->name_sym, false);
        jw_put_byte(&jw, '\n');
    }

    for (i = 0; i < g->symbol_count; i++) {
        const SymbolRecord *s = &g->symbols[i];
        bool first_ref = true;
        jw_put_mem(&jw, "S\t", 2);
        jw_put_tsv_sym(&jw, g, s->module_sym, false);
        jw_put_byte(&jw, '\t');
        jw_put_raw(&jw, visibility_str(s->visibility));
        jw_put_byte(&jw, '\t');
        jw_put_raw(&jw, const_kind_str(s->kind));
        jw_put_byte(&jw, '\t');
        jw_put_tsv_sym(&jw, g, s->name_sym, false);
        jw_put_byte(&jw, '\t');
        for (j = 0; j < s->edge_count; j++) {
            uint32_t target = s->edges[j].target_sym;
            if (j > 0 && target == s->edges[j - 1u].target_sym) {
                continue;
            }
            if (internal_only) {
                if (target >= g->sym_state_cap || (g->sym_state[target] & 1u) == 0u) {
                    continue;
                }
            }
            if (!first_ref) {
                jw_put_byte(&jw, ',');
            }
            jw_put_tsv_sym(&jw, g, target, true);
            first_ref = false;
        }
        jw_put_byte(&jw, '\n');
    }

    jw_flush(&jw);

    if (jw.failed || ferror(out)) {
        if (err && err_cap > 0) {
            snprintf(err, err_cap, "I/O error writing TSV output: %s", strerror(errno));
        }
        return false;
    }
    return true;
}
