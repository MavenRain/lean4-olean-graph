#!/usr/bin/env -S tcc -run
/*
 * lean4-olean-graph: TinyCC unity entrypoint.
 *
 * Run directly without a separate build step:
 *   tcc -run olean-graph.c [OPTIONS] <file.olean | dir>...
 *
 * Or compile to a standalone native binary in milliseconds:
 *   tcc -Wall -o olean-graph olean-graph.c
 */
#include "src/arena.c"
#include "src/intern.c"
#include "src/graph.c"
#include "src/olean.c"
#include "src/json.c"
#include "src/main.c"
