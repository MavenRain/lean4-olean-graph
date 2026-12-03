#ifndef OLEAN_GRAPH_JSON_H
#define OLEAN_GRAPH_JSON_H

#include "common.h"
#include "graph.h"

typedef struct JsonOptions {
    bool pretty;
    bool include_extra_consts;
    bool stats_only;
} JsonOptions;

bool graph_write_json(const Graph *g, FILE *out, const JsonOptions *opts,
                      char *err, size_t err_cap);

#endif
