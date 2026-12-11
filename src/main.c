#include "common.h"
#include "graph.h"
#include "intern.h"
#include "json.h"
#include "olean.h"

typedef struct StrVec {
    char **items;
    size_t len;
    size_t cap;
} StrVec;

static void cli_sv_push(StrVec *v, const char *s) {
    char *copy;
    if (v->len == v->cap) {
        size_t ncap = v->cap ? v->cap * 2u : 16u;
        v->items = (char **)xrealloc(v->items, sizeof(char *) * ncap);
        v->cap = ncap;
    }
    copy = (char *)xmalloc(strlen(s) + 1u);
    strcpy(copy, s);
    v->items[v->len++] = copy;
}

static void cli_sv_free(StrVec *v) {
    size_t i;
    for (i = 0; i < v->len; i++) {
        free(v->items[i]);
    }
    free(v->items);
    v->items = NULL;
    v->len = 0;
    v->cap = 0;
}

static int cli_cmp_cstr(const void *a, const void *b) {
    const char *sa = *(const char *const *)a;
    const char *sb = *(const char *const *)b;
    return strcmp(sa, sb);
}

static bool cli_ends_with(const char *s, const char *suffix) {
    size_t slen = strlen(s);
    size_t suflen = strlen(suffix);
    return slen >= suflen && memcmp(s + slen - suflen, suffix, suflen) == 0;
}

static bool cli_is_dir(const char *path) {
    struct stat st;
    return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

static bool cli_is_file(const char *path) {
    struct stat st;
    return stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

static char *cli_strip_trailing_slashes(const char *p) {
    size_t len = strlen(p);
    char *out;
    while (len > 1 && p[len - 1] == '/') {
        len--;
    }
    out = (char *)xmalloc(len + 1u);
    memcpy(out, p, len);
    out[len] = '\0';
    return out;
}

static bool cli_collect_dir_oleans(const char *dir_path, StrVec *out_files,
                                   char *err, size_t err_cap) {
    DIR *d = opendir(dir_path);
    struct dirent *ent;
    StrVec subdirs;
    size_t dlen = strlen(dir_path);
    size_t i;

    if (!d) {
        snprintf(err, err_cap, "cannot open directory '%s': %s", dir_path, strerror(errno));
        return false;
    }

    memset(&subdirs, 0, sizeof(subdirs));

    while ((ent = readdir(d)) != NULL) {
        const char *name = ent->d_name;
        size_t nlen;
        char *full;

        if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) {
            continue;
        }
        nlen = strlen(name);
        full = (char *)xmalloc(dlen + 1u + nlen + 1u);
        if (dlen > 0 && dir_path[dlen - 1u] == '/') {
            memcpy(full, dir_path, dlen);
            memcpy(full + dlen, name, nlen + 1u);
        } else {
            memcpy(full, dir_path, dlen);
            full[dlen] = '/';
            memcpy(full + dlen + 1u, name, nlen + 1u);
        }

        if (cli_is_dir(full)) {
            cli_sv_push(&subdirs, full);
        } else if (cli_ends_with(name, ".olean") && cli_is_file(full)) {
            cli_sv_push(out_files, full);
        }
        free(full);
    }
    closedir(d);

    if (subdirs.len > 1) {
        qsort(subdirs.items, subdirs.len, sizeof(char *), cli_cmp_cstr);
    }
    for (i = 0; i < subdirs.len; i++) {
        if (!cli_collect_dir_oleans(subdirs.items[i], out_files, err, err_cap)) {
            cli_sv_free(&subdirs);
            return false;
        }
    }
    cli_sv_free(&subdirs);
    return true;
}

static bool cli_has_prefix_dir(const char *path, const char *dir, const char **out_rest) {
    size_t dlen = strlen(dir);
    while (dlen > 1 && dir[dlen - 1u] == '/') {
        dlen--;
    }
    if (dlen == 0) return false;
    if (strncmp(path, dir, dlen) == 0 && path[dlen] == '/') {
        *out_rest = path + dlen + 1u;
        return true;
    }
    return false;
}

static void cli_derive_module_name(const char *path, const char *explicit_root,
                                   const StrVec *lib_dirs, ByteBuf *out) {
    const char *rel = NULL;
    const char *end;
    size_t i;

    buf_clear(out);

    if (explicit_root && cli_has_prefix_dir(path, explicit_root, &rel)) {
        /* matched explicit root */
    } else {
        for (i = 0; i < lib_dirs->len; i++) {
            if (cli_has_prefix_dir(path, lib_dirs->items[i], &rel)) {
                break;
            }
        }
    }

    if (!rel) {
        const char *marker = strstr(path, "/lib/lean/");
        if (marker) {
            rel = marker + 10;
        } else if (strncmp(path, "./", 2) == 0) {
            rel = path + 2;
        } else if (path[0] == '/') {
            const char *slash = strrchr(path, '/');
            rel = slash ? (slash + 1) : path;
        } else {
            rel = path;
        }
    }

    end = rel + strlen(rel);
    if (cli_ends_with(rel, ".olean")) {
        end -= 6;
    }
    while (rel < end && *rel == '/') {
        rel++;
    }
    while (rel < end) {
        char c = *rel++;
        buf_push_byte(out, (c == '/' || c == '\\') ? '.' : c);
    }
    if (out->len == 0) {
        buf_push_str(out, "Main");
    }
}

static bool cli_resolve_module_path(const char *mod_name, const StrVec *lib_dirs,
                                    ByteBuf *out_path) {
    size_t i;
    size_t mlen = strlen(mod_name);

    for (i = 0; i < lib_dirs->len; i++) {
        const char *dir = lib_dirs->items[i];
        size_t dlen = strlen(dir);
        size_t k;

        buf_clear(out_path);
        buf_push_mem(out_path, dir, dlen);
        if (dlen > 0 && dir[dlen - 1u] != '/') {
            buf_push_byte(out_path, '/');
        }
        for (k = 0; k < mlen; k++) {
            buf_push_byte(out_path, (mod_name[k] == '.') ? '/' : mod_name[k]);
        }
        buf_push_str(out_path, ".olean");
        if (cli_is_file(out_path->data)) {
            return true;
        }
    }
    return false;
}

static void cli_add_env_lean_path(StrVec *lib_dirs) {
    const char *env = getenv("LEAN_PATH");
    const char *p;
    if (!env || !env[0]) {
        return;
    }
    p = env;
    while (*p) {
        const char *colon = strchr(p, ':');
        size_t len = colon ? (size_t)(colon - p) : strlen(p);
        if (len > 0) {
            char *entry = (char *)xmalloc(len + 1u);
            memcpy(entry, p, len);
            entry[len] = '\0';
            cli_sv_push(lib_dirs, entry);
            free(entry);
        }
        if (!colon) break;
        p = colon + 1;
    }
}

static void cli_print_usage(FILE *fp) {
    fprintf(fp,
            "lean4-olean-graph %s (TinyCC Lean 4 .olean walker)\n"
            "\n"
            "Usage:\n"
            "  olean-graph [OPTIONS] <file.olean | dir>...\n"
            "  olean-graph [OPTIONS] -L <dir> -m <ModuleName>...\n"
            "\n"
            "Options:\n"
            "  -o, --output <path>       Write output to file (default: stdout)\n"
            "  -L, --lib <dir>           Add Lean library search path (repeatable; also reads LEAN_PATH)\n"
            "  -r, --follow-imports      Recursively follow transitive imports via -L / LEAN_PATH\n"
            "      --strict-imports      Fail if an imported module cannot be found under -r\n"
            "  -m, --module <name>       Resolve module via -L / LEAN_PATH, or name a single .olean input\n"
            "      --root <dir>          Root directory used to derive module names from file paths\n"
            "      --level <tier>        Module-system tier: private (default), server, or exported\n"
            "      --pretty              Pretty-print JSON with 2-space indentation\n"
            "      --compact             Emit compact single-line JSON (default)\n"
            "      --no-extra-consts     Omit extra_const_names arrays from module records\n"
            "      --stats-only          Emit only header fields and graph summary counts\n"
            "      --symbols-tsv         Emit compact deterministic TSV (M and S rows) instead of JSON\n"
            "      --internal-refs-only  With --symbols-tsv, emit only refs defined in the walked closure\n"
            "  -V, --version             Print version and exit\n"
            "  -h, --help                Print this help and exit\n",
            OLEAN_GRAPH_VERSION);
}

typedef struct WorkTask {
    char *path;
    char *mod_name;
} WorkTask;

typedef struct TaskQueue {
    WorkTask *items;
    size_t head;
    size_t len;
    size_t cap;
} TaskQueue;

static void cli_q_push(TaskQueue *q, const char *path, const char *mod_name) {
    if (q->len == q->cap) {
        size_t ncap = q->cap ? q->cap * 2u : 32u;
        q->items = (WorkTask *)xrealloc(q->items, sizeof(WorkTask) * ncap);
        q->cap = ncap;
    }
    q->items[q->len].path = (char *)xmalloc(strlen(path) + 1u);
    strcpy(q->items[q->len].path, path);
    q->items[q->len].mod_name = (char *)xmalloc(strlen(mod_name) + 1u);
    strcpy(q->items[q->len].mod_name, mod_name);
    q->len++;
}

static void cli_q_free(TaskQueue *q) {
    size_t i;
    for (i = 0; i < q->len; i++) {
        free(q->items[i].path);
        free(q->items[i].mod_name);
    }
    free(q->items);
    memset(q, 0, sizeof(*q));
}

int main(int argc, char **argv) {
    const char *output_path = NULL;
    char *explicit_root = NULL;
    OleanLevel level = OLEAN_LEVEL_PRIVATE;
    JsonOptions jopts;
    TsvOptions topts;
    bool symbols_tsv = false;
    bool follow_imports = false;
    bool strict_imports = false;
    StrVec inputs;
    StrVec lib_dirs;
    StrVec module_args;
    TaskQueue queue;
    Arena seen_arena;
    StrIntern seen_mods;
    Graph graph;
    OleanWalker walker;
    ByteBuf path_buf;
    ByteBuf name_buf;
    char err[512];
    FILE *out_fp = stdout;
    int i;
    size_t k;
    int exit_code = 0;

    memset(&jopts, 0, sizeof(jopts));
    jopts.pretty = false;
    jopts.include_extra_consts = true;
    jopts.stats_only = false;
    memset(&topts, 0, sizeof(topts));
    topts.internal_refs_only = false;

    memset(&inputs, 0, sizeof(inputs));
    memset(&lib_dirs, 0, sizeof(lib_dirs));
    memset(&module_args, 0, sizeof(module_args));
    memset(&queue, 0, sizeof(queue));
    buf_init(&path_buf);
    buf_init(&name_buf);

    for (i = 1; i < argc; i++) {
        const char *arg = argv[i];
        if (strcmp(arg, "-h") == 0 || strcmp(arg, "--help") == 0) {
            cli_print_usage(stdout);
            goto cleanup_early;
        } else if (strcmp(arg, "-V") == 0 || strcmp(arg, "--version") == 0) {
            printf("lean4-olean-graph %s\n", OLEAN_GRAPH_VERSION);
            goto cleanup_early;
        } else if (strcmp(arg, "-o") == 0 || strcmp(arg, "--output") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "olean-graph: missing argument for %s\n", arg);
                exit_code = 1;
                goto cleanup_early;
            }
            output_path = argv[++i];
        } else if (strcmp(arg, "-L") == 0 || strcmp(arg, "--lib") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "olean-graph: missing argument for %s\n", arg);
                exit_code = 1;
                goto cleanup_early;
            }
            cli_sv_push(&lib_dirs, argv[++i]);
        } else if (strcmp(arg, "-m") == 0 || strcmp(arg, "--module") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "olean-graph: missing argument for %s\n", arg);
                exit_code = 1;
                goto cleanup_early;
            }
            cli_sv_push(&module_args, argv[++i]);
        } else if (strcmp(arg, "--root") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "olean-graph: missing argument for --root\n");
                exit_code = 1;
                goto cleanup_early;
            }
            free(explicit_root);
            explicit_root = cli_strip_trailing_slashes(argv[++i]);
        } else if (strcmp(arg, "--level") == 0) {
            const char *lv;
            if (i + 1 >= argc) {
                fprintf(stderr, "olean-graph: missing argument for --level\n");
                exit_code = 1;
                goto cleanup_early;
            }
            lv = argv[++i];
            if (strcmp(lv, "private") == 0) {
                level = OLEAN_LEVEL_PRIVATE;
            } else if (strcmp(lv, "server") == 0) {
                level = OLEAN_LEVEL_SERVER;
            } else if (strcmp(lv, "exported") == 0) {
                level = OLEAN_LEVEL_EXPORTED;
            } else {
                fprintf(stderr, "olean-graph: invalid --level '%s' (use private, server, or exported)\n", lv);
                exit_code = 1;
                goto cleanup_early;
            }
        } else if (strcmp(arg, "-r") == 0 || strcmp(arg, "--follow-imports") == 0) {
            follow_imports = true;
        } else if (strcmp(arg, "--strict-imports") == 0) {
            strict_imports = true;
        } else if (strcmp(arg, "--pretty") == 0) {
            jopts.pretty = true;
        } else if (strcmp(arg, "--compact") == 0) {
            jopts.pretty = false;
        } else if (strcmp(arg, "--no-extra-consts") == 0) {
            jopts.include_extra_consts = false;
        } else if (strcmp(arg, "--stats-only") == 0) {
            jopts.stats_only = true;
        } else if (strcmp(arg, "--symbols-tsv") == 0) {
            symbols_tsv = true;
        } else if (strcmp(arg, "--internal-refs-only") == 0) {
            topts.internal_refs_only = true;
        } else if (strcmp(arg, "--") == 0) {
            for (i = i + 1; i < argc; i++) {
                cli_sv_push(&inputs, argv[i]);
            }
            break;
        } else if (arg[0] == '-' && arg[1] != '\0') {
            fprintf(stderr, "olean-graph: unknown option '%s' (try --help)\n", arg);
            exit_code = 1;
            goto cleanup_early;
        } else {
            cli_sv_push(&inputs, arg);
        }
    }

    cli_add_env_lean_path(&lib_dirs);

    if (inputs.len == 0 && module_args.len == 0) {
        cli_print_usage(stderr);
        exit_code = 1;
        goto cleanup_early;
    }

    arena_init(&seen_arena, 65536u);
    intern_init(&seen_mods, &seen_arena, 256);
    graph_init(&graph);
    walker_init(&walker, &graph, level);

    /* Enqueue positional inputs (files or directories). */
    for (k = 0; k < inputs.len; k++) {
        const char *inp = inputs.items[k];
        if (cli_is_dir(inp)) {
            StrVec dir_files;
            size_t j;
            char *root_dir = explicit_root ? explicit_root : cli_strip_trailing_slashes(inp);
            memset(&dir_files, 0, sizeof(dir_files));
            if (!cli_collect_dir_oleans(inp, &dir_files, err, sizeof(err))) {
                fprintf(stderr, "olean-graph: %s\n", err);
                if (!explicit_root) free(root_dir);
                cli_sv_free(&dir_files);
                exit_code = 1;
                goto cleanup_all;
            }
            if (dir_files.len > 1) {
                qsort(dir_files.items, dir_files.len, sizeof(char *), cli_cmp_cstr);
            }
            for (j = 0; j < dir_files.len; j++) {
                cli_derive_module_name(dir_files.items[j], root_dir, &lib_dirs, &name_buf);
                if (intern_find(&seen_mods, name_buf.data, name_buf.len) == SYM_ID_NONE) {
                    intern_get_or_add(&seen_mods, name_buf.data, name_buf.len);
                    cli_q_push(&queue, dir_files.items[j], name_buf.data);
                }
            }
            if (!explicit_root) {
                /* Also register walked directory as a library root for -r. */
                cli_sv_push(&lib_dirs, root_dir);
                free(root_dir);
            }
            cli_sv_free(&dir_files);
        } else if (cli_is_file(inp)) {
            if (inputs.len == 1 && module_args.len == 1) {
                buf_clear(&name_buf);
                buf_push_str(&name_buf, module_args.items[0]);
            } else {
                cli_derive_module_name(inp, explicit_root, &lib_dirs, &name_buf);
            }
            if (intern_find(&seen_mods, name_buf.data, name_buf.len) == SYM_ID_NONE) {
                intern_get_or_add(&seen_mods, name_buf.data, name_buf.len);
                cli_q_push(&queue, inp, name_buf.data);
            }
        } else {
            fprintf(stderr, "olean-graph: input path not found: '%s'\n", inp);
            exit_code = 1;
            goto cleanup_all;
        }
    }

    /* Enqueue -m <ModuleName> entries (unless single -m acted as module name override). */
    if (!(inputs.len == 1 && module_args.len == 1 && cli_is_file(inputs.items[0]))) {
        for (k = 0; k < module_args.len; k++) {
            const char *mname = module_args.items[k];
            if (intern_find(&seen_mods, mname, strlen(mname)) != SYM_ID_NONE) {
                continue;
            }
            if (!cli_resolve_module_path(mname, &lib_dirs, &path_buf)) {
                fprintf(stderr, "olean-graph: cannot resolve module '%s' in -L / LEAN_PATH\n",
                        mname);
                exit_code = 1;
                goto cleanup_all;
            }
            intern_get_or_add(&seen_mods, mname, strlen(mname));
            cli_q_push(&queue, path_buf.data, mname);
        }
    }

    /* Process work queue (with optional transitive import expansion). */
    while (queue.head < queue.len) {
        WorkTask task = queue.items[queue.head++];
        ModuleRecord *mod = NULL;
        uint32_t j;

        if (!olean_walk_file(&walker, task.path, task.mod_name, &mod)) {
            fprintf(stderr, "olean-graph: failed to walk '%s': %s\n", task.path, walker.err);
            exit_code = 1;
            goto cleanup_all;
        }

        if (follow_imports && mod) {
            for (j = 0; j < mod->import_count; j++) {
                uint32_t imp_sym = mod->imports[j].module_sym;
                const char *imp_name = graph_sym_str(&graph, imp_sym);
                size_t imp_len = strlen(imp_name);

                if (intern_find(&seen_mods, imp_name, imp_len) != SYM_ID_NONE) {
                    continue;
                }
                if (cli_resolve_module_path(imp_name, &lib_dirs, &path_buf)) {
                    intern_get_or_add(&seen_mods, imp_name, imp_len);
                    cli_q_push(&queue, path_buf.data, imp_name);
                } else if (strict_imports) {
                    fprintf(stderr,
                            "olean-graph: unresolved import '%s' required by '%s'\n",
                            imp_name, task.mod_name);
                    exit_code = 1;
                    goto cleanup_all;
                }
            }
        }
    }

    graph_finalize(&graph);

    if (output_path) {
        out_fp = fopen(output_path, "wb");
        if (!out_fp) {
            fprintf(stderr, "olean-graph: cannot open output '%s': %s\n",
                    output_path, strerror(errno));
            exit_code = 1;
            goto cleanup_all;
        }
    }

    if (symbols_tsv) {
        if (!graph_write_symbols_tsv(&graph, out_fp, &topts, err, sizeof(err))) {
            fprintf(stderr, "olean-graph: %s\n", err);
            exit_code = 1;
        }
    } else if (!graph_write_json(&graph, out_fp, &jopts, err, sizeof(err))) {
        fprintf(stderr, "olean-graph: %s\n", err);
        exit_code = 1;
    }

    if (output_path && out_fp) {
        if (fclose(out_fp) != 0) {
            fprintf(stderr, "olean-graph: error closing '%s': %s\n",
                    output_path, strerror(errno));
            exit_code = 1;
        }
    }

cleanup_all:
    walker_free(&walker);
    graph_free(&graph);
    intern_free(&seen_mods);
    arena_free(&seen_arena);
    cli_q_free(&queue);

cleanup_early:
    free(explicit_root);
    buf_free(&path_buf);
    buf_free(&name_buf);
    cli_sv_free(&inputs);
    cli_sv_free(&lib_dirs);
    cli_sv_free(&module_args);
    return exit_code;
}
