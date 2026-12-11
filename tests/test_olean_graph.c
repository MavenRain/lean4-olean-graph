/*
 * Comprehensive TinyCC unit & integration test suite for lean4-olean-graph.
 *
 * Run directly with TinyCC:
 *   tcc -Wall -Werror -run tests/test_olean_graph.c
 *
 * Or compile and run:
 *   tcc -Wall -Werror -o test_olean_graph tests/test_olean_graph.c && ./test_olean_graph
 */

#include "../src/arena.c"
#include "../src/intern.c"
#include "../src/graph.c"
#include "../src/olean.c"
#include "../src/json.c"

static int g_tests_run = 0;
static int g_tests_passed = 0;

#define CHECK(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        exit(1); \
    } \
} while (0)

#define RUN_TEST(fn) do { \
    g_tests_run++; \
    fn(); \
    g_tests_passed++; \
    printf("  [PASS] %s\n", #fn); \
} while (0)

/* ---------------- Synthetic .olean v2 builder ---------------- */

typedef struct SynBuf {
    uint8_t *data;
    size_t len;
    size_t cap;
    uint64_t base_addr;
} SynBuf;

static void syn_init(SynBuf *sb, uint64_t base_addr, uint8_t flags) {
    sb->cap = 4096;
    sb->data = (uint8_t *)xcalloc(sb->cap, 1);
    sb->len = OLEAN_V2_PREFIX_SIZE;
    sb->base_addr = base_addr;

    memcpy(sb->data, "olean", 5);
    sb->data[5] = 2; /* version 2 */
    sb->data[6] = flags;
    memcpy(sb->data + 7, "4.33.1", 6);
    memset(sb->data + 40, 'a', 40);
    /* base_addr at 80..87 */
    {
        int i;
        for (i = 0; i < 8; i++) {
            sb->data[80 + i] = (uint8_t)((base_addr >> (8 * i)) & 0xFFu);
        }
    }
}

static void syn_free(SynBuf *sb) {
    free(sb->data);
    memset(sb, 0, sizeof(*sb));
}

static void syn_reserve(SynBuf *sb, size_t extra) {
    size_t need = sb->len + extra;
    if (need <= sb->cap) return;
    while (sb->cap < need) sb->cap *= 2u;
    sb->data = (uint8_t *)xrealloc(sb->data, sb->cap);
}

static void syn_wr_u16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static void syn_wr_u32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static void syn_wr_u64(uint8_t *p, uint64_t v) {
    int i;
    for (i = 0; i < 8; i++) {
        p[i] = (uint8_t)((v >> (8 * i)) & 0xFFu);
    }
}

static uint64_t syn_alloc(SynBuf *sb, size_t size, size_t *out_off) {
    size_t aligned = (size + 7u) & ~(size_t)7u;
    size_t off;
    syn_reserve(sb, aligned);
    off = sb->len;
    memset(sb->data + off, 0, aligned);
    sb->len += aligned;
    if (out_off) *out_off = off;
    return sb->base_addr + (uint64_t)off;
}

static void syn_set_root(SynBuf *sb, uint64_t root_ptr) {
    syn_wr_u64(sb->data + 88, root_ptr);
}

static uint64_t syn_scalar(uint64_t v) {
    return (v << 1) | 1u;
}

static uint64_t syn_string(SynBuf *sb, const char *s, size_t len) {
    size_t off;
    uint64_t ptr = syn_alloc(sb, 32u + len + 1u, &off);
    uint8_t *p = sb->data + off;
    syn_wr_u32(p + 0, 0);
    syn_wr_u16(p + 4, 1);
    p[6] = 0;
    p[7] = LEAN_TAG_STRING;
    syn_wr_u64(p + 8, (uint64_t)(len + 1u));
    syn_wr_u64(p + 16, (uint64_t)(len + 1u));
    syn_wr_u64(p + 24, (uint64_t)len);
    if (len > 0) memcpy(p + 32, s, len);
    p[32 + len] = '\0';
    return ptr;
}

static uint64_t syn_array(SynBuf *sb, const uint64_t *elems, size_t count) {
    size_t off;
    uint64_t ptr = syn_alloc(sb, 24u + 8u * count, &off);
    uint8_t *p = sb->data + off;
    size_t i;
    syn_wr_u32(p + 0, 0);
    syn_wr_u16(p + 4, 1);
    p[6] = 0;
    p[7] = LEAN_TAG_ARRAY;
    syn_wr_u64(p + 8, (uint64_t)count);
    syn_wr_u64(p + 16, (uint64_t)count);
    for (i = 0; i < count; i++) {
        syn_wr_u64(p + 24u + 8u * i, elems[i]);
    }
    return ptr;
}

static uint64_t syn_ctor(SynBuf *sb, uint8_t tag, const uint64_t *objs, uint8_t nobjs,
                         const uint8_t *scalars, size_t slen) {
    size_t raw_sz = 8u + 8u * (size_t)nobjs + slen;
    size_t cs_sz = (raw_sz + 7u) & ~(size_t)7u;
    size_t off;
    uint64_t ptr = syn_alloc(sb, cs_sz, &off);
    uint8_t *p = sb->data + off;
    uint8_t i;
    syn_wr_u32(p + 0, 0);
    syn_wr_u16(p + 4, (uint16_t)cs_sz);
    p[6] = nobjs;
    p[7] = tag;
    for (i = 0; i < nobjs; i++) {
        syn_wr_u64(p + 8u + 8u * (size_t)i, objs[i]);
    }
    if (slen > 0 && scalars) {
        memcpy(p + 8u + 8u * (size_t)nobjs, scalars, slen);
    }
    return ptr;
}

static uint64_t syn_mpz_u64_limbs(SynBuf *sb, const uint64_t *limbs, uint32_t nlimbs) {
    size_t off;
    uint64_t ptr = syn_alloc(sb, 24u + 8u * (size_t)nlimbs, &off);
    uint8_t *p = sb->data + off;
    uint32_t i;
    syn_wr_u32(p + 0, 0);
    syn_wr_u16(p + 4, (uint16_t)(24u + 8u * (size_t)nlimbs));
    p[6] = 0;
    p[7] = LEAN_TAG_MPZ;
    syn_wr_u32(p + 8, nlimbs);
    syn_wr_u32(p + 12, nlimbs);
    syn_wr_u64(p + 16, ptr + 24u);
    for (i = 0; i < nlimbs; i++) {
        syn_wr_u64(p + 24u + 8u * (size_t)i, limbs[i]);
    }
    return ptr;
}

static uint64_t syn_name_str(SynBuf *sb, uint64_t pre, const char *s) {
    uint64_t objs[2];
    uint8_t hash8[8] = {0};
    objs[0] = pre;
    objs[1] = syn_string(sb, s, strlen(s));
    return syn_ctor(sb, 1, objs, 2, hash8, 8);
}

static uint64_t syn_name_num(SynBuf *sb, uint64_t pre, uint64_t nat_ptr) {
    uint64_t objs[2];
    uint8_t hash8[8] = {0};
    objs[0] = pre;
    objs[1] = nat_ptr;
    return syn_ctor(sb, 2, objs, 2, hash8, 8);
}

static uint64_t syn_list_cons(SynBuf *sb, uint64_t hd, uint64_t tl) {
    uint64_t objs[2] = { hd, tl };
    return syn_ctor(sb, 1, objs, 2, NULL, 0);
}

static uint64_t syn_expr_sort(SynBuf *sb) {
    uint64_t objs[1] = { syn_scalar(0) };
    uint8_t data8[8] = {0};
    return syn_ctor(sb, 3, objs, 1, data8, 8);
}

static uint64_t syn_expr_bvar(SynBuf *sb, uint64_t idx) {
    uint64_t objs[1] = { syn_scalar(idx) };
    uint8_t data8[8] = {0};
    return syn_ctor(sb, 0, objs, 1, data8, 8);
}

static uint64_t syn_expr_const(SynBuf *sb, uint64_t name_ptr) {
    uint64_t objs[2] = { name_ptr, syn_scalar(0) };
    uint8_t data8[8] = {0};
    return syn_ctor(sb, 4, objs, 2, data8, 8);
}

static uint64_t syn_expr_app(SynBuf *sb, uint64_t fn, uint64_t arg) {
    uint64_t objs[2] = { fn, arg };
    uint8_t data8[8] = {0};
    return syn_ctor(sb, 5, objs, 2, data8, 8);
}

static uint64_t syn_expr_lam(SynBuf *sb, uint64_t bname, uint64_t btype, uint64_t body) {
    uint64_t objs[3] = { bname, btype, body };
    uint8_t sc[16] = {0};
    return syn_ctor(sb, 6, objs, 3, sc, 16);
}

static uint64_t syn_expr_forall(SynBuf *sb, uint64_t bname, uint64_t btype, uint64_t body) {
    uint64_t objs[3] = { bname, btype, body };
    uint8_t sc[16] = {0};
    return syn_ctor(sb, 7, objs, 3, sc, 16);
}

static uint64_t syn_expr_let(SynBuf *sb, uint64_t dname, uint64_t ty, uint64_t val, uint64_t body) {
    uint64_t objs[4] = { dname, ty, val, body };
    uint8_t sc[16] = {0};
    return syn_ctor(sb, 8, objs, 4, sc, 16);
}

static uint64_t syn_expr_mdata(SynBuf *sb, uint64_t expr) {
    uint64_t objs[2] = { syn_scalar(0), expr };
    uint8_t data8[8] = {0};
    return syn_ctor(sb, 10, objs, 2, data8, 8);
}

static uint64_t syn_expr_proj(SynBuf *sb, uint64_t sname, uint64_t idx, uint64_t st) {
    uint64_t objs[3] = { sname, syn_scalar(idx), st };
    uint8_t data8[8] = {0};
    return syn_ctor(sb, 11, objs, 3, data8, 8);
}

static uint64_t syn_cval(SynBuf *sb, uint64_t name_ptr, uint64_t lparams, uint64_t type_expr) {
    uint64_t objs[3] = { name_ptr, lparams, type_expr };
    return syn_ctor(sb, 0, objs, 3, NULL, 0);
}

static uint64_t syn_module_data(SynBuf *sb, bool is_mod, uint64_t imports_arr,
                                uint64_t cnames_arr, uint64_t consts_arr,
                                uint64_t extra_arr) {
    uint64_t objs[5];
    uint8_t sc[1];
    objs[0] = imports_arr;
    objs[1] = cnames_arr;
    objs[2] = consts_arr;
    objs[3] = extra_arr;
    objs[4] = syn_array(sb, NULL, 0);
    sc[0] = is_mod ? 1 : 0;
    return syn_ctor(sb, 0, objs, 5, sc, 1);
}

static RegionSet syn_to_regions(const SynBuf *sb0, const SynBuf *sb1) {
    RegionSet rs;
    char err[256];
    memset(&rs, 0, sizeof(rs));
    CHECK(olean_parse_header(sb0->data, sb0->len, &rs.parts[0].header,
                             &rs.parts[0].root_ptr, err, sizeof(err)));
    rs.parts[0].data = sb0->data;
    rs.parts[0].size = sb0->len;
    rs.parts[0].owned = false;
    rs.parts[0].path = (char *)"mem0.olean";
    rs.part_count = 1;
    if (sb1) {
        CHECK(olean_parse_header(sb1->data, sb1->len, &rs.parts[1].header,
                                 &rs.parts[1].root_ptr, err, sizeof(err)));
        rs.parts[1].data = sb1->data;
        rs.parts[1].size = sb1->len;
        rs.parts[1].owned = false;
        rs.parts[1].path = (char *)"mem0.olean.private";
        rs.part_count = 2;
    }
    return rs;
}

static const SymbolRecord *find_sym(const Graph *g, const char *name) {
    uint32_t i;
    for (i = 0; i < g->symbol_count; i++) {
        if (strcmp(graph_sym_str(g, g->symbols[i].name_sym), name) == 0) {
            return &g->symbols[i];
        }
    }
    return NULL;
}

static uint32_t find_edge_flags(const Graph *g, const SymbolRecord *s, const char *target) {
    uint32_t i;
    for (i = 0; i < s->edge_count; i++) {
        if (strcmp(graph_sym_str(g, s->edges[i].target_sym), target) == 0) {
            return s->edges[i].flags;
        }
    }
    return 0;
}

/* ---------------- Unit Tests ---------------- */

static void test_intern_and_maps(void) {
    Arena a;
    StrIntern it;
    PtrVisitMap vm;
    EdgeAcc acc;
    uint32_t i;
    char tmp[64];

    arena_init(&a, 4096);
    intern_init(&it, &a, 16);
    for (i = 0; i < 2000; i++) {
        int n = snprintf(tmp, sizeof(tmp), "Mod.Sym_%u", i);
        uint32_t id = intern_get_or_add(&it, tmp, (size_t)n);
        CHECK(id == i);
    }
    for (i = 0; i < 2000; i++) {
        int n = snprintf(tmp, sizeof(tmp), "Mod.Sym_%u", i);
        CHECK(intern_find(&it, tmp, (size_t)n) == i);
        CHECK(intern_get_or_add(&it, tmp, (size_t)n) == i);
    }
    CHECK(it.count == 2000);

    ptr_visit_init(&vm, 16);
    for (i = 0; i < 50; i++) {
        uint64_t k = UINT64_C(0x100000) + (uint64_t)i * 8u;
        CHECK(ptr_visit_mark(&vm, k, 1u) == true);
        CHECK(ptr_visit_mark(&vm, k, 1u) == false);
        CHECK(ptr_visit_mark(&vm, k, 2u) == true);
        CHECK(ptr_visit_mark(&vm, k, 2u) == false);
    }
    ptr_visit_clear(&vm);
    CHECK(vm.count == 0);
    CHECK(ptr_visit_mark(&vm, UINT64_C(0x100000), 1u) == true);

    edge_acc_init(&acc, 8);
    edge_acc_add(&acc, 100, EDGE_TYPE_REF);
    edge_acc_add(&acc, 100, EDGE_VALUE_CALL);
    edge_acc_add(&acc, 5, EDGE_VALUE_PROJ);
    CHECK(acc.touched_len == 2);
    CHECK(acc.flags[100] == (EDGE_TYPE_REF | EDGE_VALUE_CALL));
    CHECK(acc.flags[5] == EDGE_VALUE_PROJ);
    edge_acc_clear(&acc);
    CHECK(acc.touched_len == 0);
    CHECK(acc.flags[100] == 0);
    CHECK(acc.flags[5] == 0);

    edge_acc_free(&acc);
    ptr_visit_free(&vm);
    intern_free(&it);
    arena_free(&a);
}

static void test_header_validation_and_malformed_inputs(void) {
    uint8_t buf[128];
    OleanHeaderInfo hdr;
    uint64_t root = 0;
    char err[256];

    memset(buf, 0, sizeof(buf));
    /* Too small */
    CHECK(!olean_parse_header(buf, 40, &hdr, &root, err, sizeof(err)));
    /* Bad magic */
    CHECK(!olean_parse_header(buf, 128, &hdr, &root, err, sizeof(err)));
    /* Unsupported version 1 */
    memcpy(buf, "olean", 5);
    buf[5] = 1;
    CHECK(!olean_parse_header(buf, 128, &hdr, &root, err, sizeof(err)));
    /* Valid version 2 with overflowing base_addr */
    buf[5] = 2;
    syn_wr_u64(buf + 80, UINT64_MAX - 16u);
    CHECK(!olean_parse_header(buf, 128, &hdr, &root, err, sizeof(err)));
    /* Valid header */
    syn_wr_u64(buf + 80, UINT64_C(0x400000));
    syn_wr_u64(buf + 88, UINT64_C(0x400060));
    CHECK(olean_parse_header(buf, 128, &hdr, &root, err, sizeof(err)));
    CHECK(hdr.format_version == 2);
    CHECK(hdr.base_addr == UINT64_C(0x400000));
    CHECK(root == UINT64_C(0x400060));

    /* Out-of-bounds root_ptr inside header (< base + 96) */
    {
        SynBuf sb;
        Graph g;
        OleanWalker w;
        RegionSet rs;
        syn_init(&sb, UINT64_C(0x100000), 1);
        syn_set_root(&sb, UINT64_C(0x100010));
        rs = syn_to_regions(&sb, NULL);
        graph_init(&g);
        walker_init(&w, &g, OLEAN_LEVEL_PRIVATE);
        CHECK(!olean_walk_regions(&w, &rs, "Bad", "bad.olean", NULL));
        walker_free(&w);
        graph_free(&g);
        syn_free(&sb);
    }

    /* Cyclic Name rejection */
    {
        SynBuf sb;
        Graph g;
        OleanWalker w;
        RegionSet rs;
        uint64_t dummy_str;
        uint64_t cyc_name;
        uint64_t imp;
        uint64_t imps;
        uint64_t empty;
        uint64_t md;
        uint8_t sc3[3] = {0, 1, 0};

        syn_init(&sb, UINT64_C(0x200000), 1);
        dummy_str = syn_string(&sb, "x", 1);
        cyc_name = syn_name_str(&sb, syn_scalar(0), "a");
        /* Patch pre pointer to point to itself -> cycle! */
        syn_wr_u64(sb.data + (cyc_name - sb.base_addr) + 8u, cyc_name);
        (void)dummy_str;
        imp = syn_ctor(&sb, 0, &cyc_name, 1, sc3, 3);
        imps = syn_array(&sb, &imp, 1);
        empty = syn_array(&sb, NULL, 0);
        md = syn_module_data(&sb, true, imps, empty, empty, empty);
        syn_set_root(&sb, md);

        rs = syn_to_regions(&sb, NULL);
        graph_init(&g);
        walker_init(&w, &g, OLEAN_LEVEL_PRIVATE);
        CHECK(!olean_walk_regions(&w, &rs, "Cyc", "cyc.olean", NULL));
        walker_free(&w);
        graph_free(&g);
        syn_free(&sb);
    }
}

static void test_all_8_constant_kinds_and_dag_roles(void) {
    SynBuf sb;
    Graph g;
    OleanWalker w;
    RegionSet rs;
    uint64_t n_foo, n_bar, n_baz, n_struct, n_ax, n_def, n_thm, n_opaq;
    uint64_t n_quot, n_ind, n_ctor, n_rec, n_peer, n_u;
    uint64_t e_foo, e_bar, e_baz, e_sort;
    uint64_t val_expr, type_expr, rule_rhs;
    uint64_t cnames[8], consts[8];
    uint64_t md;
    const SymbolRecord *s;
    uint32_t fl;

    syn_init(&sb, UINT64_C(0x300000), 1);

    n_foo = syn_name_str(&sb, syn_scalar(0), "TargetFoo");
    n_bar = syn_name_str(&sb, syn_scalar(0), "TypeOnlyBar");
    n_baz = syn_name_str(&sb, syn_scalar(0), "RecTargetBaz");
    n_struct = syn_name_str(&sb, syn_scalar(0), "MyStruct");
    n_peer = syn_name_str(&sb, syn_scalar(0), "MutualPeer");
    n_u = syn_name_str(&sb, syn_scalar(0), "u");

    n_ax = syn_name_str(&sb, syn_scalar(0), "SynAx");
    n_def = syn_name_str(&sb, syn_scalar(0), "SynDef");
    n_thm = syn_name_str(&sb, syn_scalar(0), "SynThm");
    n_opaq = syn_name_str(&sb, syn_scalar(0), "SynOpaq");
    n_quot = syn_name_str(&sb, syn_scalar(0), "SynQuot");
    n_ind = syn_name_str(&sb, syn_scalar(0), "SynInd");
    n_ctor = syn_name_str(&sb, n_ind, "mk");
    n_rec = syn_name_str(&sb, n_ind, "rec");

    e_foo = syn_expr_const(&sb, n_foo);
    e_bar = syn_expr_const(&sb, n_bar);
    e_baz = syn_expr_const(&sb, n_baz);
    e_sort = syn_expr_sort(&sb);

    /* Shared e_foo used as: (1) lam binderType, (2) app arg, (3) mdata app head!
     * e_bar used ONLY in lam binderType and forallE!
     * proj MyStruct 0 (bvar 0) inside value! */
    {
        uint64_t app_head = syn_expr_app(&sb, syn_expr_mdata(&sb, e_foo), e_foo);
        uint64_t proj_e = syn_expr_proj(&sb, n_struct, 0, app_head);
        uint64_t let_e = syn_expr_let(&sb, n_u, syn_expr_forall(&sb, n_u, e_bar, e_foo), proj_e, syn_expr_bvar(&sb, 0));
        val_expr = syn_expr_lam(&sb, n_u, e_bar, let_e);
    }
    type_expr = syn_expr_app(&sb, e_bar, syn_expr_proj(&sb, n_struct, 1, syn_expr_bvar(&sb, 0)));
    rule_rhs = syn_expr_app(&sb, e_baz, syn_expr_bvar(&sb, 0));

    /* 0: axiom (isUnsafe = true) */
    {
        uint64_t cv = syn_cval(&sb, n_ax, syn_scalar(0), e_sort);
        uint8_t sc[1] = {1};
        uint64_t v = syn_ctor(&sb, 0, &cv, 1, sc, 1);
        consts[0] = syn_ctor(&sb, 0, &v, 1, NULL, 0);
        cnames[0] = n_ax;
    }
    /* 1: definition (safety = partial(2), hints = regular(9), all = [SynDef, MutualPeer]) */
    {
        uint64_t lps = syn_list_cons(&sb, n_u, syn_scalar(0));
        uint64_t cv = syn_cval(&sb, n_def, lps, type_expr);
        uint8_t hsc[4];
        uint64_t hints;
        uint64_t all = syn_list_cons(&sb, n_def, syn_list_cons(&sb, n_peer, syn_scalar(0)));
        uint64_t objs[4];
        uint8_t sc[1] = {2};
        uint64_t v;
        syn_wr_u32(hsc, 9);
        hints = syn_ctor(&sb, 2, NULL, 0, hsc, 4);
        objs[0] = cv; objs[1] = val_expr; objs[2] = hints; objs[3] = all;
        v = syn_ctor(&sb, 0, objs, 4, sc, 1);
        consts[1] = syn_ctor(&sb, 1, &v, 1, NULL, 0);
        cnames[1] = n_def;
    }
    /* 2: theorem */
    {
        uint64_t cv = syn_cval(&sb, n_thm, syn_scalar(0), e_bar);
        uint64_t all = syn_list_cons(&sb, n_thm, syn_scalar(0));
        uint64_t objs[3] = { cv, e_foo, all };
        uint64_t v = syn_ctor(&sb, 0, objs, 3, NULL, 0);
        consts[2] = syn_ctor(&sb, 2, &v, 1, NULL, 0);
        cnames[2] = n_thm;
    }
    /* 3: opaque (isUnsafe = false) */
    {
        uint64_t cv = syn_cval(&sb, n_opaq, syn_scalar(0), e_sort);
        uint64_t all = syn_list_cons(&sb, n_opaq, syn_scalar(0));
        uint64_t objs[3] = { cv, e_foo, all };
        uint8_t sc[1] = {0};
        uint64_t v = syn_ctor(&sb, 0, objs, 3, sc, 1);
        consts[3] = syn_ctor(&sb, 3, &v, 1, NULL, 0);
        cnames[3] = n_opaq;
    }
    /* 4: quot (QUOT_LIFT = 2) */
    {
        uint64_t cv = syn_cval(&sb, n_quot, syn_scalar(0), e_sort);
        uint8_t sc[1] = {2};
        uint64_t v = syn_ctor(&sb, 0, &cv, 1, sc, 1);
        consts[4] = syn_ctor(&sb, 4, &v, 1, NULL, 0);
        cnames[4] = n_quot;
    }
    /* 5: inductive (params=2, indices=1, nested=0, isRec=1, isUnsafe=0, isReflexive=1) */
    {
        uint64_t cv = syn_cval(&sb, n_ind, syn_scalar(0), e_sort);
        uint64_t all = syn_list_cons(&sb, n_ind, syn_scalar(0));
        uint64_t ctors = syn_list_cons(&sb, n_ctor, syn_scalar(0));
        uint64_t objs[6] = { cv, syn_scalar(2), syn_scalar(1), all, ctors, syn_scalar(0) };
        uint8_t sc[3] = {1, 0, 1};
        uint64_t v = syn_ctor(&sb, 0, objs, 6, sc, 3);
        consts[5] = syn_ctor(&sb, 5, &v, 1, NULL, 0);
        cnames[5] = n_ind;
    }
    /* 6: constructor */
    {
        uint64_t cv = syn_cval(&sb, n_ctor, syn_scalar(0), e_sort);
        uint64_t objs[5] = { cv, n_ind, syn_scalar(0), syn_scalar(2), syn_scalar(3) };
        uint8_t sc[1] = {0};
        uint64_t v = syn_ctor(&sb, 0, objs, 5, sc, 1);
        consts[6] = syn_ctor(&sb, 6, &v, 1, NULL, 0);
        cnames[6] = n_ctor;
    }
    /* 7: recursor (k = true, 1 rule calling RecTargetBaz) */
    {
        uint64_t cv = syn_cval(&sb, n_rec, syn_scalar(0), e_sort);
        uint64_t all = syn_list_cons(&sb, n_ind, syn_scalar(0));
        uint64_t robjs[3] = { n_ctor, syn_scalar(3), rule_rhs };
        uint64_t rule = syn_ctor(&sb, 0, robjs, 3, NULL, 0);
        uint64_t rules = syn_list_cons(&sb, rule, syn_scalar(0));
        uint64_t objs[7] = { cv, all, syn_scalar(2), syn_scalar(1), syn_scalar(1), syn_scalar(1), rules };
        uint8_t sc[2] = {1, 0};
        uint64_t v = syn_ctor(&sb, 0, objs, 7, sc, 2);
        consts[7] = syn_ctor(&sb, 7, &v, 1, NULL, 0);
        cnames[7] = n_rec;
    }

    md = syn_module_data(&sb, true, syn_array(&sb, NULL, 0),
                         syn_array(&sb, cnames, 8), syn_array(&sb, consts, 8),
                         syn_array(&sb, NULL, 0));
    syn_set_root(&sb, md);

    rs = syn_to_regions(&sb, NULL);
    graph_init(&g);
    walker_init(&w, &g, OLEAN_LEVEL_PRIVATE);
    CHECK(olean_walk_regions(&w, &rs, "SynMod", "syn.olean", NULL));
    graph_finalize(&g);

    CHECK(g.symbol_count == 8);

    s = find_sym(&g, "SynAx");
    CHECK(s && s->kind == CONST_AXIOM && s->is_unsafe == true);

    s = find_sym(&g, "SynDef");
    CHECK(s && s->kind == CONST_DEFINITION);
    CHECK(s->safety == SAFETY_PARTIAL);
    CHECK(s->reducibility == REDUC_REGULAR && s->reducibility_height == 9);
    CHECK(s->level_param_count == 1 && strcmp(graph_sym_str(&g, s->level_params[0]), "u") == 0);
    /* Shared DAG node e_foo MUST carry ALL FOUR value flags! */
    fl = find_edge_flags(&g, s, "TargetFoo");
    CHECK((fl & EDGE_VALUE_REF) != 0);
    CHECK((fl & EDGE_VALUE_TYPE_REF) != 0);
    CHECK((fl & EDGE_VALUE_TERM_REF) != 0);
    CHECK((fl & EDGE_VALUE_CALL) != 0);
    /* e_bar appears in type_expr (app head) and ONLY in type positions of value -> NOT a call_graph edge! */
    fl = find_edge_flags(&g, s, "TypeOnlyBar");
    CHECK((fl & (EDGE_TYPE_REF | EDGE_TYPE_CALL | EDGE_VALUE_REF | EDGE_VALUE_TYPE_REF)) ==
          (EDGE_TYPE_REF | EDGE_TYPE_CALL | EDGE_VALUE_REF | EDGE_VALUE_TYPE_REF));
    CHECK((fl & EDGE_CALL_MASK) == 0);
    /* MyStruct projected in both type and value */
    fl = find_edge_flags(&g, s, "MyStruct");
    CHECK((fl & (EDGE_TYPE_PROJ | EDGE_VALUE_PROJ)) == (EDGE_TYPE_PROJ | EDGE_VALUE_PROJ));
    /* MutualPeer linked via EDGE_MUTUAL, self SynDef NOT self-linked via mutual */
    CHECK((find_edge_flags(&g, s, "MutualPeer") & EDGE_MUTUAL) != 0);
    CHECK((find_edge_flags(&g, s, "SynDef") & EDGE_MUTUAL) == 0);

    s = find_sym(&g, "SynQuot");
    CHECK(s && s->kind == CONST_QUOT && s->quot_kind == QUOT_LIFT);

    s = find_sym(&g, "SynInd");
    CHECK(s && s->kind == CONST_INDUCTIVE && s->num_params == 2 && s->num_indices == 1 &&
          s->is_rec == true && s->is_reflexive == true);
    CHECK((find_edge_flags(&g, s, "SynInd.mk") & EDGE_INDUCT_CTOR) != 0);

    s = find_sym(&g, "SynInd.mk");
    CHECK(s && s->kind == CONST_CONSTRUCTOR && s->num_fields == 3);
    CHECK((find_edge_flags(&g, s, "SynInd") & EDGE_CTOR_INDUCT) != 0);

    s = find_sym(&g, "SynInd.rec");
    CHECK(s && s->kind == CONST_RECURSOR && s->rec_k == true && s->rule_count == 1);
    CHECK((find_edge_flags(&g, s, "SynInd") & EDGE_REC_INDUCT) != 0);
    CHECK((find_edge_flags(&g, s, "SynInd.mk") & EDGE_REC_RULE_CTOR) != 0);
    CHECK((find_edge_flags(&g, s, "RecTargetBaz") & (EDGE_REC_RULE_REF | EDGE_REC_RULE_CALL)) ==
          (EDGE_REC_RULE_REF | EDGE_REC_RULE_CALL));

    walker_free(&w);
    graph_free(&g);
    syn_free(&sb);
}

static void test_deep_expr_and_mpz_and_escaping(void) {
    SynBuf sb;
    Graph g;
    OleanWalker w;
    RegionSet rs;
    uint64_t limbs2[2] = { 42u, 1u }; /* 2^64 + 42 = 18446744073709551658 */
    uint64_t limbs3[3] = { 0u, 0u, 1u }; /* 2^128 = 340282366920938463463374607431768211456 */
    uint64_t n_mpz2, n_mpz3, n_weird, n_json_esc, n_deep;
    uint64_t cur_expr;
    uint64_t cnames[3], consts[3];
    uint64_t md;
    int i;
    const SymbolRecord *s;
    FILE *tmp;
    JsonOptions jopts = { true, true, false };
    char err[256];

    syn_init(&sb, UINT64_C(0x500000), 1);

    n_mpz2 = syn_name_num(&sb, syn_name_str(&sb, syn_scalar(0), "Big"),
                          syn_mpz_u64_limbs(&sb, limbs2, 2));
    n_mpz3 = syn_name_num(&sb, syn_name_str(&sb, syn_scalar(0), "Huge"),
                          syn_mpz_u64_limbs(&sb, limbs3, 3));
    n_weird = syn_name_str(&sb, syn_name_str(&sb, syn_scalar(0), "\xce\xb1\xce\xb2"), "has space");
    n_json_esc = syn_name_str(&sb, syn_scalar(0), "q\"\\ \n\x01");
    n_deep = syn_name_str(&sb, syn_scalar(0), "DeepChain");

    /* Build 20,000-deep Expr.app chain iteratively (would blow recursion stack if recursive). */
    cur_expr = syn_expr_const(&sb, n_mpz2);
    for (i = 0; i < 20000; i++) {
        cur_expr = syn_expr_app(&sb, cur_expr, syn_expr_bvar(&sb, 0));
    }
    cur_expr = syn_expr_app(&sb, cur_expr, syn_expr_const(&sb, n_mpz3));

    /* Constant 0: DeepChain referencing both MPZ names */
    {
        uint64_t cv = syn_cval(&sb, n_deep, syn_scalar(0), syn_expr_sort(&sb));
        uint64_t objs[3] = { cv, cur_expr, syn_scalar(0) };
        uint64_t v = syn_ctor(&sb, 0, objs, 3, NULL, 0);
        consts[0] = syn_ctor(&sb, 2, &v, 1, NULL, 0);
        cnames[0] = n_deep;
    }
    /* Constant 1: Unicode + guillemet escaped name */
    {
        uint64_t cv = syn_cval(&sb, n_weird, syn_scalar(0), syn_expr_sort(&sb));
        uint8_t sc[1] = {0};
        uint64_t v = syn_ctor(&sb, 0, &cv, 1, sc, 1);
        consts[1] = syn_ctor(&sb, 0, &v, 1, NULL, 0);
        cnames[1] = n_weird;
    }
    /* Constant 2: JSON control-char / quote / backslash name */
    {
        uint64_t cv = syn_cval(&sb, n_json_esc, syn_scalar(0), syn_expr_sort(&sb));
        uint8_t sc[1] = {0};
        uint64_t v = syn_ctor(&sb, 0, &cv, 1, sc, 1);
        consts[2] = syn_ctor(&sb, 0, &v, 1, NULL, 0);
        cnames[2] = n_json_esc;
    }

    md = syn_module_data(&sb, true, syn_array(&sb, NULL, 0),
                         syn_array(&sb, cnames, 3), syn_array(&sb, consts, 3),
                         syn_array(&sb, NULL, 0));
    syn_set_root(&sb, md);

    rs = syn_to_regions(&sb, NULL);
    graph_init(&g);
    walker_init(&w, &g, OLEAN_LEVEL_PRIVATE);
    CHECK(olean_walk_regions(&w, &rs, "MpzMod", "mpz.olean", NULL));
    graph_finalize(&g);

    s = find_sym(&g, "DeepChain");
    CHECK(s != NULL);
    CHECK((find_edge_flags(&g, s, "Big.18446744073709551658") & EDGE_VALUE_CALL) != 0);
    CHECK((find_edge_flags(&g, s, "Huge.340282366920938463463374607431768211456") & EDGE_VALUE_TERM_REF) != 0);
    CHECK(find_sym(&g, "\xce\xb1\xce\xb2.\xc2\xabhas space\xc2\xbb") != NULL);

    /* Verify JSON writer escapes quotes, backslashes, newlines, and control bytes. */
    tmp = tmpfile();
    CHECK(tmp != NULL);
    CHECK(graph_write_json(&g, tmp, &jopts, err, sizeof(err)));
    {
        long sz;
        char *jbuf;
        fseek(tmp, 0, SEEK_END);
        sz = ftell(tmp);
        CHECK(sz > 0);
        fseek(tmp, 0, SEEK_SET);
        jbuf = (char *)xmalloc((size_t)sz + 1u);
        CHECK(fread(jbuf, 1, (size_t)sz, tmp) == (size_t)sz);
        jbuf[sz] = '\0';
        CHECK(strstr(jbuf, "\\\"\\\\ \\n\\u0001") != NULL);
        free(jbuf);
    }
    fclose(tmp);

    walker_free(&w);
    graph_free(&g);
    syn_free(&sb);
}

static void test_chained_multi_part_regions(void) {
    SynBuf sb_exp;
    SynBuf sb_priv;
    Graph g;
    OleanWalker w;
    RegionSet rs;
    uint64_t n_exposed, n_hidden, n_private, n_helper;
    uint64_t e_sort, e_helper;
    uint64_t exp_cnames[2], exp_consts[2];
    uint64_t priv_cnames[3], priv_consts[3];
    uint64_t def_exposed;
    const SymbolRecord *s;

    syn_init(&sb_exp, UINT64_C(0x800000), 1);
    syn_init(&sb_priv, UINT64_C(0x810000), 1);

    n_exposed = syn_name_str(&sb_exp, syn_scalar(0), "ExposedFn");
    n_hidden = syn_name_str(&sb_exp, syn_scalar(0), "HiddenBodyFn");
    n_helper = syn_name_str(&sb_exp, syn_scalar(0), "HelperTarget");
    e_sort = syn_expr_sort(&sb_exp);
    e_helper = syn_expr_const(&sb_exp, n_helper);

    /* ExposedFn is a full definition in part 0 (shared by pointer into part 1!). */
    {
        uint64_t cv = syn_cval(&sb_exp, n_exposed, syn_scalar(0), e_sort);
        uint64_t objs[4] = { cv, e_helper, syn_scalar(1), syn_scalar(0) };
        uint8_t sc[1] = {1};
        uint64_t v = syn_ctor(&sb_exp, 0, objs, 4, sc, 1);
        def_exposed = syn_ctor(&sb_exp, 1, &v, 1, NULL, 0);
    }
    /* HiddenBodyFn is downgraded to an axiom stub in part 0. */
    {
        uint64_t cv = syn_cval(&sb_exp, n_hidden, syn_scalar(0), e_sort);
        uint8_t sc[1] = {0};
        uint64_t v = syn_ctor(&sb_exp, 0, &cv, 1, sc, 1);
        exp_consts[1] = syn_ctor(&sb_exp, 0, &v, 1, NULL, 0);
    }
    exp_cnames[0] = n_exposed;
    exp_consts[0] = def_exposed;
    exp_cnames[1] = n_hidden;
    syn_set_root(&sb_exp, syn_module_data(&sb_exp, true, syn_array(&sb_exp, NULL, 0),
                                          syn_array(&sb_exp, exp_cnames, 2),
                                          syn_array(&sb_exp, exp_consts, 2),
                                          syn_array(&sb_exp, NULL, 0)));

    /* Part 1 (.olean.private) references n_exposed / def_exposed / n_hidden across regions! */
    n_private = syn_name_str(&sb_priv, syn_scalar(0), "PrivateOnlyFn");
    priv_cnames[0] = n_exposed;
    priv_consts[0] = def_exposed; /* cross-region pointer into sb_exp! */
    {
        uint64_t cv = syn_cval(&sb_priv, n_hidden, syn_scalar(0), e_sort);
        uint64_t body = syn_expr_app(&sb_priv, syn_expr_const(&sb_priv, n_private), e_helper);
        uint64_t objs[4] = { cv, body, syn_scalar(0), syn_scalar(0) };
        uint8_t sc[1] = {1};
        uint64_t v = syn_ctor(&sb_priv, 0, objs, 4, sc, 1);
        priv_cnames[1] = n_hidden;
        priv_consts[1] = syn_ctor(&sb_priv, 1, &v, 1, NULL, 0);
    }
    {
        uint64_t cv = syn_cval(&sb_priv, n_private, syn_scalar(0), e_sort);
        uint64_t objs[4] = { cv, e_helper, syn_scalar(0), syn_scalar(0) };
        uint8_t sc[1] = {1};
        uint64_t v = syn_ctor(&sb_priv, 0, objs, 4, sc, 1);
        priv_cnames[2] = n_private;
        priv_consts[2] = syn_ctor(&sb_priv, 1, &v, 1, NULL, 0);
    }
    syn_set_root(&sb_priv, syn_module_data(&sb_priv, true, syn_array(&sb_priv, NULL, 0),
                                           syn_array(&sb_priv, priv_cnames, 3),
                                           syn_array(&sb_priv, priv_consts, 3),
                                           syn_array(&sb_priv, NULL, 0)));

    rs = syn_to_regions(&sb_exp, &sb_priv);
    graph_init(&g);
    walker_init(&w, &g, OLEAN_LEVEL_PRIVATE);
    CHECK(olean_walk_regions(&w, &rs, "ChainedMod", "chained.olean", NULL));
    graph_finalize(&g);

    CHECK(g.symbol_count == 3);

    s = find_sym(&g, "ExposedFn");
    CHECK(s && s->kind == CONST_DEFINITION && s->visibility == VIS_EXPORTED && s->exposed == true);

    s = find_sym(&g, "HiddenBodyFn");
    CHECK(s && s->kind == CONST_DEFINITION && s->visibility == VIS_EXPORTED && s->exposed == false);
    CHECK((find_edge_flags(&g, s, "PrivateOnlyFn") & EDGE_VALUE_CALL) != 0);
    CHECK((find_edge_flags(&g, s, "HelperTarget") & EDGE_VALUE_TERM_REF) != 0);

    s = find_sym(&g, "PrivateOnlyFn");
    CHECK(s && s->kind == CONST_DEFINITION && s->visibility == VIS_PRIVATE && s->exposed == false);

    walker_free(&w);
    graph_free(&g);
    syn_free(&sb_priv);
    syn_free(&sb_exp);
}

/* ---------------- Real Lean 4 Fixture Integration Tests ---------------- */

static void test_real_lean4_fixtures(void) {
    Graph g;
    OleanWalker w;
    const SymbolRecord *s;
    uint32_t fl;

    graph_init(&g);
    walker_init(&w, &g, OLEAN_LEVEL_PRIVATE);

    CHECK(olean_walk_file(&w, "tests/fixtures/GraphFixture/Base.olean", "GraphFixture.Base", NULL));
    CHECK(olean_walk_file(&w, "tests/fixtures/GraphFixture/Main.olean", "GraphFixture.Main", NULL));
    CHECK(olean_walk_file(&w, "tests/fixtures/GraphFixture/Legacy.olean", "GraphFixture.Legacy", NULL));
    graph_finalize(&g);

    CHECK(g.module_count == 3);
    CHECK(g.modules[0].is_module == true && g.modules[0].part_count == 3);
    CHECK(g.modules[1].is_module == false && g.modules[1].part_count == 1);
    CHECK(g.modules[2].is_module == true && g.modules[2].part_count == 3);

    /* Module system visibility + exposed classification */
    s = find_sym(&g, "exposedAdd");
    CHECK(s && s->kind == CONST_DEFINITION && s->visibility == VIS_EXPORTED && s->exposed == true);
    CHECK((find_edge_flags(&g, s, "Nat.add") & EDGE_VALUE_CALL) != 0);
    CHECK((find_edge_flags(&g, s, "Nat") & EDGE_CALL_MASK) == 0);

    s = find_sym(&g, "hiddenBody");
    CHECK(s && s->kind == CONST_DEFINITION && s->visibility == VIS_EXPORTED && s->exposed == false);
    CHECK((find_edge_flags(&g, s, "exposedAdd") & EDGE_VALUE_CALL) != 0);

    s = find_sym(&g, "_private.GraphFixture.Base.0.secretHelper");
    CHECK(s && s->kind == CONST_DEFINITION && s->visibility == VIS_PRIVATE && s->exposed == false);
    CHECK((find_edge_flags(&g, s, "Nat.mul") & EDGE_VALUE_CALL) != 0);

    s = find_sym(&g, "useSecret");
    CHECK(s && s->visibility == VIS_EXPORTED && s->exposed == false);
    CHECK((find_edge_flags(&g, s, "_private.GraphFixture.Base.0.secretHelper") & EDGE_VALUE_CALL) != 0);

    /* Inductives, reflexive inductive, mutual inductives, constructors, projections */
    s = find_sym(&g, "WideTree");
    CHECK(s && s->kind == CONST_INDUCTIVE && s->is_rec == true && s->is_reflexive == true);

    s = find_sym(&g, "Even");
    CHECK(s && s->kind == CONST_INDUCTIVE && s->num_indices == 1 && s->all_count == 2);
    CHECK((find_edge_flags(&g, s, "Odd") & EDGE_MUTUAL) != 0);
    CHECK((find_edge_flags(&g, s, "Even.zero") & EDGE_INDUCT_CTOR) != 0);

    s = find_sym(&g, "Pair.fst");
    CHECK(s && (find_edge_flags(&g, s, "Pair") & EDGE_VALUE_PROJ) != 0);

    /* Escaped weird name */
    s = find_sym(&g, "\xc2\xabweird name.with spaces\xc2\xbb");
    CHECK(s && (find_edge_flags(&g, s, "Pair.fst") & EDGE_VALUE_CALL) != 0);

    /* Higher-order call vs direct call vs 0-arity eval vs type-only binder */
    s = find_sym(&g, "higherOrderCall");
    CHECK(s != NULL);
    CHECK((find_edge_flags(&g, s, "List.map") & EDGE_VALUE_CALL) != 0);
    fl = find_edge_flags(&g, s, "Nat.succ");
    CHECK((fl & EDGE_VALUE_TERM_REF) != 0 && (fl & EDGE_VALUE_CALL) == 0);

    s = find_sym(&g, "zeroArityEval");
    CHECK(s != NULL);
    fl = find_edge_flags(&g, s, "opaqueConst");
    CHECK((fl & EDGE_VALUE_TERM_REF) != 0 && (fl & EDGE_VALUE_CALL) == 0);

    s = find_sym(&g, "letAndLambda");
    CHECK(s != NULL);
    CHECK((find_edge_flags(&g, s, "exposedAdd") & EDGE_VALUE_CALL) != 0);
    CHECK((find_edge_flags(&g, s, "hiddenBody") & EDGE_VALUE_CALL) != 0);
    CHECK((find_edge_flags(&g, s, "Nat") & EDGE_CALL_MASK) == 0);

    /* Theorem and non-module legacy .olean */
    s = find_sym(&g, "usesBaseThm");
    CHECK(s && s->kind == CONST_THEOREM && (find_edge_flags(&g, s, "add_zero_thm") & EDGE_VALUE_CALL) != 0);

    s = find_sym(&g, "legacyWrap");
    CHECK(s && (find_edge_flags(&g, s, "exposedAdd") & EDGE_VALUE_CALL) != 0);
    CHECK((find_edge_flags(&g, s, "baseAxiom") & EDGE_VALUE_CALL) != 0);

    s = find_sym(&g, "legacyQuot");
    CHECK(s && (find_edge_flags(&g, s, "Quot.mk") & EDGE_VALUE_CALL) != 0);

    walker_free(&w);
    graph_free(&g);
}

static void test_exported_level_vs_private_level(void) {
    Graph g_exp, g_priv;
    OleanWalker w_exp, w_priv;
    const SymbolRecord *s_exp, *s_priv;

    graph_init(&g_exp);
    walker_init(&w_exp, &g_exp, OLEAN_LEVEL_EXPORTED);
    CHECK(olean_walk_file(&w_exp, "tests/fixtures/GraphFixture/Base.olean", "GraphFixture.Base", NULL));
    graph_finalize(&g_exp);

    graph_init(&g_priv);
    walker_init(&w_priv, &g_priv, OLEAN_LEVEL_PRIVATE);
    CHECK(olean_walk_file(&w_priv, "tests/fixtures/GraphFixture/Base.olean", "GraphFixture.Base", NULL));
    graph_finalize(&g_priv);

    CHECK(g_exp.symbol_count < g_priv.symbol_count);
    CHECK(find_sym(&g_exp, "_private.GraphFixture.Base.0.secretHelper") == NULL);
    CHECK(find_sym(&g_priv, "_private.GraphFixture.Base.0.secretHelper") != NULL);

    /* hiddenBody is downgraded to axiom stub in exported tier, full def in private tier */
    s_exp = find_sym(&g_exp, "hiddenBody");
    s_priv = find_sym(&g_priv, "hiddenBody");
    CHECK(s_exp && s_exp->kind == CONST_AXIOM);
    CHECK(s_priv && s_priv->kind == CONST_DEFINITION);

    walker_free(&w_exp);
    graph_free(&g_exp);
    walker_free(&w_priv);
    graph_free(&g_priv);
}

/* Minimal strict RFC 8259 JSON validator in TinyCC C. */
typedef struct JsonValParser {
    const char *p;
    const char *end;
    int depth;
} JsonValParser;

static void jv_skip_ws(JsonValParser *vp) {
    while (vp->p < vp->end) {
        char c = *vp->p;
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') vp->p++;
        else break;
    }
}

static bool jv_parse_value(JsonValParser *vp);

static bool jv_parse_string(JsonValParser *vp) {
    if (vp->p >= vp->end || *vp->p != '"') return false;
    vp->p++;
    while (vp->p < vp->end) {
        unsigned char c = (unsigned char)*vp->p++;
        if (c == '"') return true;
        if (c < 0x20u) return false; /* unescaped control char illegal in RFC 8259 */
        if (c == '\\') {
            if (vp->p >= vp->end) return false;
            char e = *vp->p++;
            if (e == '"' || e == '\\' || e == '/' || e == 'b' ||
                e == 'f' || e == 'n' || e == 'r' || e == 't') {
                continue;
            }
            if (e == 'u') {
                int k;
                if (vp->end - vp->p < 4) return false;
                for (k = 0; k < 4; k++) {
                    if (!isxdigit((unsigned char)vp->p[k])) return false;
                }
                vp->p += 4;
                continue;
            }
            return false;
        }
    }
    return false;
}

static bool jv_parse_number(JsonValParser *vp) {
    if (vp->p < vp->end && *vp->p == '-') vp->p++;
    if (vp->p >= vp->end || !isdigit((unsigned char)*vp->p)) return false;
    if (*vp->p == '0') {
        vp->p++;
    } else {
        while (vp->p < vp->end && isdigit((unsigned char)*vp->p)) vp->p++;
    }
    if (vp->p < vp->end && *vp->p == '.') {
        vp->p++;
        if (vp->p >= vp->end || !isdigit((unsigned char)*vp->p)) return false;
        while (vp->p < vp->end && isdigit((unsigned char)*vp->p)) vp->p++;
    }
    if (vp->p < vp->end && (*vp->p == 'e' || *vp->p == 'E')) {
        vp->p++;
        if (vp->p < vp->end && (*vp->p == '+' || *vp->p == '-')) vp->p++;
        if (vp->p >= vp->end || !isdigit((unsigned char)*vp->p)) return false;
        while (vp->p < vp->end && isdigit((unsigned char)*vp->p)) vp->p++;
    }
    return true;
}

static bool jv_parse_array(JsonValParser *vp) {
    vp->p++; /* '[' */
    jv_skip_ws(vp);
    if (vp->p < vp->end && *vp->p == ']') {
        vp->p++;
        return true;
    }
    for (;;) {
        if (!jv_parse_value(vp)) return false;
        jv_skip_ws(vp);
        if (vp->p >= vp->end) return false;
        if (*vp->p == ']') {
            vp->p++;
            return true;
        }
        if (*vp->p != ',') return false;
        vp->p++;
    }
}

static bool jv_parse_object(JsonValParser *vp) {
    vp->p++; /* '{' */
    jv_skip_ws(vp);
    if (vp->p < vp->end && *vp->p == '}') {
        vp->p++;
        return true;
    }
    for (;;) {
        jv_skip_ws(vp);
        if (!jv_parse_string(vp)) return false;
        jv_skip_ws(vp);
        if (vp->p >= vp->end || *vp->p != ':') return false;
        vp->p++;
        if (!jv_parse_value(vp)) return false;
        jv_skip_ws(vp);
        if (vp->p >= vp->end) return false;
        if (*vp->p == '}') {
            vp->p++;
            return true;
        }
        if (*vp->p != ',') return false;
        vp->p++;
    }
}

static bool jv_parse_value(JsonValParser *vp) {
    bool ok;
    if (++vp->depth > 64) return false;
    jv_skip_ws(vp);
    if (vp->p >= vp->end) return false;
    switch (*vp->p) {
        case '{': ok = jv_parse_object(vp); break;
        case '[': ok = jv_parse_array(vp); break;
        case '"': ok = jv_parse_string(vp); break;
        case 't':
            ok = (vp->end - vp->p >= 4 && memcmp(vp->p, "true", 4) == 0);
            if (ok) vp->p += 4;
            break;
        case 'f':
            ok = (vp->end - vp->p >= 5 && memcmp(vp->p, "false", 5) == 0);
            if (ok) vp->p += 5;
            break;
        case 'n':
            ok = (vp->end - vp->p >= 4 && memcmp(vp->p, "null", 4) == 0);
            if (ok) vp->p += 4;
            break;
        default:
            ok = jv_parse_number(vp);
            break;
    }
    vp->depth--;
    return ok;
}

static bool validate_json_strict(const char *buf, size_t len) {
    JsonValParser vp;
    vp.p = buf;
    vp.end = buf + len;
    vp.depth = 0;
    if (!jv_parse_value(&vp)) return false;
    jv_skip_ws(&vp);
    return vp.p == vp.end;
}

static char *read_file_all(const char *path, size_t *out_len) {
    FILE *fp = fopen(path, "rb");
    long sz;
    char *buf;
    CHECK(fp != NULL);
    CHECK(fseek(fp, 0, SEEK_END) == 0);
    sz = ftell(fp);
    CHECK(sz >= 0);
    CHECK(fseek(fp, 0, SEEK_SET) == 0);
    buf = (char *)xmalloc((size_t)sz + 1u);
    CHECK(fread(buf, 1, (size_t)sz, fp) == (size_t)sz);
    buf[sz] = '\0';
    fclose(fp);
    *out_len = (size_t)sz;
    return buf;
}

static void test_json_validity_and_determinism(void) {
    Graph g;
    OleanWalker w;
    JsonOptions opts;
    char err[256];
    int mode;

    graph_init(&g);
    walker_init(&w, &g, OLEAN_LEVEL_PRIVATE);
    CHECK(olean_walk_file(&w, "tests/fixtures/GraphFixture/Base.olean", "GraphFixture.Base", NULL));
    CHECK(olean_walk_file(&w, "tests/fixtures/GraphFixture/Main.olean", "GraphFixture.Main", NULL));
    CHECK(olean_walk_file(&w, "tests/fixtures/GraphFixture/Legacy.olean", "GraphFixture.Legacy", NULL));
    graph_finalize(&g);

    for (mode = 0; mode < 2; mode++) {
        FILE *fp = tmpfile();
        long sz;
        char *buf;
        CHECK(fp != NULL);
        opts.pretty = (mode == 1);
        opts.include_extra_consts = true;
        opts.stats_only = false;
        CHECK(graph_write_json(&g, fp, &opts, err, sizeof(err)));
        fseek(fp, 0, SEEK_END);
        sz = ftell(fp);
        CHECK(sz > 1000);
        fseek(fp, 0, SEEK_SET);
        buf = (char *)xmalloc((size_t)sz + 1u);
        CHECK(fread(buf, 1, (size_t)sz, fp) == (size_t)sz);
        buf[sz] = '\0';
        CHECK(validate_json_strict(buf, (size_t)sz));
        CHECK(strstr(buf, "\"symbol_graph\"") != NULL);
        CHECK(strstr(buf, "\"call_graph\"") != NULL);
        CHECK(strstr(buf, "\"dependency_graph\"") != NULL);
        free(buf);
        fclose(fp);
    }

    walker_free(&w);
    graph_free(&g);
}

static void test_cli_end_to_end(void) {
    char *out1;
    char *out2;
    size_t len1 = 0;
    size_t len2 = 0;

    /* Run via tcc -run olean-graph.c following transitive imports from Main + Legacy -> Base */
    CHECK(system("tcc -run olean-graph.c -r -L tests/fixtures -m GraphFixture.Main -m GraphFixture.Legacy -o /tmp/og_test1.json") == 0);
    /* Walk the directory in different discovery order -> must produce byte-identical output! */
    CHECK(system("tcc -run olean-graph.c --root tests/fixtures tests/fixtures/GraphFixture -o /tmp/og_test2.json") == 0);

    out1 = read_file_all("/tmp/og_test1.json", &len1);
    out2 = read_file_all("/tmp/og_test2.json", &len2);
    CHECK(validate_json_strict(out1, len1));
    CHECK(validate_json_strict(out2, len2));
    CHECK(len1 == len2);
    CHECK(memcmp(out1, out2, len1) == 0);
    free(out1);
    free(out2);

    /* --strict-imports should fail when Init is not in -L */
    CHECK(system("tcc -run olean-graph.c -r --strict-imports -L tests/fixtures -m GraphFixture.Main >/dev/null 2>&1") != 0);
    /* Missing file should fail cleanly */
    CHECK(system("tcc -run olean-graph.c tests/fixtures/does_not_exist.olean >/dev/null 2>&1") != 0);

    remove("/tmp/og_test1.json");
    remove("/tmp/og_test2.json");
}

static void test_symbols_tsv_projection(void) {
    Graph g;
    OleanWalker w;
    TsvOptions topts;
    char err[256];
    FILE *fp_all;
    FILE *fp_int;
    long sz_all;
    long sz_int;
    char *buf_all;
    char *buf_int;
    char *cli1;
    char *cli2;
    size_t len1 = 0;
    size_t len2 = 0;
    const char *p;
    size_t m_lines = 0;
    size_t s_lines = 0;

    graph_init(&g);
    walker_init(&w, &g, OLEAN_LEVEL_PRIVATE);
    CHECK(olean_walk_file(&w, "tests/fixtures/GraphFixture/Base.olean", "GraphFixture.Base", NULL));
    CHECK(olean_walk_file(&w, "tests/fixtures/GraphFixture/Main.olean", "GraphFixture.Main", NULL));
    CHECK(olean_walk_file(&w, "tests/fixtures/GraphFixture/Legacy.olean", "GraphFixture.Legacy", NULL));
    graph_finalize(&g);

    /* Full refs mode */
    fp_all = tmpfile();
    CHECK(fp_all != NULL);
    topts.internal_refs_only = false;
    CHECK(graph_write_symbols_tsv(&g, fp_all, &topts, err, sizeof(err)));
    fseek(fp_all, 0, SEEK_END);
    sz_all = ftell(fp_all);
    CHECK(sz_all > 0);
    fseek(fp_all, 0, SEEK_SET);
    buf_all = (char *)xmalloc((size_t)sz_all + 1u);
    CHECK(fread(buf_all, 1, (size_t)sz_all, fp_all) == (size_t)sz_all);
    buf_all[sz_all] = '\0';
    fclose(fp_all);

    /* Validate every TSV line has exact expected column count (M: 2 cols, S: 6 cols) */
    p = buf_all;
    while (*p) {
        const char *nl = strchr(p, '\n');
        const char *q;
        size_t tabs = 0;
        CHECK(nl != NULL);
        for (q = p; q < nl; q++) {
            if (*q == '\t') tabs++;
        }
        if (p[0] == 'M' && p[1] == '\t') {
            CHECK(tabs == 1);
            m_lines++;
        } else if (p[0] == 'S' && p[1] == '\t') {
            CHECK(tabs == 5);
            s_lines++;
        } else {
            CHECK(0);
        }
        p = nl + 1;
    }
    CHECK(m_lines == g.module_count);
    CHECK(s_lines == g.symbol_count);
    CHECK(strstr(buf_all, "M\tGraphFixture.Base\n") != NULL);
    CHECK(strstr(buf_all, "M\tGraphFixture.Main\n") != NULL);
    CHECK(strstr(buf_all, "\texported\t") != NULL);
    CHECK(strstr(buf_all, "\tprivate\t") != NULL);

    /* Internal refs only mode must be strictly smaller (drops Nat/Init external refs) */
    fp_int = tmpfile();
    CHECK(fp_int != NULL);
    topts.internal_refs_only = true;
    CHECK(graph_write_symbols_tsv(&g, fp_int, &topts, err, sizeof(err)));
    fseek(fp_int, 0, SEEK_END);
    sz_int = ftell(fp_int);
    CHECK(sz_int > 0);
    CHECK(sz_int < sz_all);
    fseek(fp_int, 0, SEEK_SET);
    buf_int = (char *)xmalloc((size_t)sz_int + 1u);
    CHECK(fread(buf_int, 1, (size_t)sz_int, fp_int) == (size_t)sz_int);
    buf_int[sz_int] = '\0';
    fclose(fp_int);

    /* CLI determinism across different traversal orders */
    CHECK(system("tcc -run olean-graph.c --symbols-tsv --internal-refs-only -r -L tests/fixtures -m GraphFixture.Main -m GraphFixture.Legacy -o /tmp/og_tsv1.tsv") == 0);
    CHECK(system("tcc -run olean-graph.c --symbols-tsv --internal-refs-only --root tests/fixtures tests/fixtures/GraphFixture -o /tmp/og_tsv2.tsv") == 0);
    cli1 = read_file_all("/tmp/og_tsv1.tsv", &len1);
    cli2 = read_file_all("/tmp/og_tsv2.tsv", &len2);
    CHECK(len1 == len2);
    CHECK(memcmp(cli1, cli2, len1) == 0);
    CHECK(len1 == (size_t)sz_int);
    CHECK(memcmp(cli1, buf_int, len1) == 0);

    free(buf_all);
    free(buf_int);
    free(cli1);
    free(cli2);
    remove("/tmp/og_tsv1.tsv");
    remove("/tmp/og_tsv2.tsv");
    walker_free(&w);
    graph_free(&g);
}

int main(void) {
    printf("Running lean4-olean-graph TinyCC test suite...\n");
    RUN_TEST(test_intern_and_maps);
    RUN_TEST(test_header_validation_and_malformed_inputs);
    RUN_TEST(test_all_8_constant_kinds_and_dag_roles);
    RUN_TEST(test_deep_expr_and_mpz_and_escaping);
    RUN_TEST(test_chained_multi_part_regions);
    RUN_TEST(test_real_lean4_fixtures);
    RUN_TEST(test_exported_level_vs_private_level);
    RUN_TEST(test_json_validity_and_determinism);
    RUN_TEST(test_cli_end_to_end);
    RUN_TEST(test_symbols_tsv_projection);
    printf("All %d/%d tests passed.\n", g_tests_passed, g_tests_run);
    return 0;
}
