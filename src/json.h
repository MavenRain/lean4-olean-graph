#ifndef OLEAN_GRAPH_JSON_H
#define OLEAN_GRAPH_JSON_H

#include "common.h"
#include "graph.h"

typedef struct JsonOptions {
    bool pretty;
    bool include_extra_consts;
    bool stats_only;
} JsonOptions;

typedef struct TsvOptions {
    bool internal_refs_only;
} TsvOptions;

bool graph_write_json(const Graph *g, FILE *out, const JsonOptions *opts,
                      char *err, size_t err_cap);

bool graph_write_symbols_tsv(const Graph *g, FILE *out, const TsvOptions *opts,
                             char *err, size_t err_cap);

#endif
