#include "olean.h"

#define MODE_TYPE_POS 1u
#define MODE_APP_HEAD 2u

typedef enum ExprZone {
    ZONE_TYPE = 0,
    ZONE_VALUE = 1,
    ZONE_REC_RULE = 2
} ExprZone;

typedef struct ResolvedObj {
    const OleanRegion *reg;
    const uint8_t *ptr;
    size_t off;
    uint16_t cs_sz;
    uint8_t other;
    uint8_t tag;
} ResolvedObj;

static void set_err(char *err, size_t err_cap, const char *msg) {
    if (err && err_cap > 0) {
        snprintf(err, err_cap, "%s", msg);
    }
}

void walker_init(OleanWalker *w, Graph *g, OleanLevel level) {
    memset(w, 0, sizeof(*w));
    w->graph = g;
    w->level = level;
    buf_init(&w->str_buf);
    buf_init(&w->tmp_buf);
    ptr_sym_cache_init(&w->name_cache, 2048);
    ptr_visit_init(&w->expr_visit, 2048);
    edge_acc_init(&w->edge_acc, 4096);
    w->work_cap = 1024;
    w->work_stack = (ExprWorkItem *)xmalloc(sizeof(ExprWorkItem) * w->work_cap);
    w->name_stack_cap = 64;
    w->name_stack = (NamePart *)xmalloc(sizeof(NamePart) * w->name_stack_cap);
}

void walker_free(OleanWalker *w) {
    buf_free(&w->str_buf);
    buf_free(&w->tmp_buf);
    ptr_sym_cache_free(&w->name_cache);
    ptr_visit_free(&w->expr_visit);
    edge_acc_free(&w->edge_acc);
    free(w->work_stack);
    free(w->name_stack);
    free(w->exp_kind);
    free(w->exp_touched);
    memset(w, 0, sizeof(*w));
}

static void walker_exp_set(OleanWalker *w, uint32_t sym_id, uint8_t val) {
    if (sym_id >= w->exp_kind_cap) {
        uint32_t ncap = w->exp_kind_cap ? w->exp_kind_cap : 1024;
        while (ncap <= sym_id) {
            ncap *= 2;
        }
        w->exp_kind = (uint8_t *)xrealloc(w->exp_kind, ncap);
        memset(w->exp_kind + w->exp_kind_cap, 0, ncap - w->exp_kind_cap);
        w->exp_kind_cap = ncap;
    }
    if (w->exp_kind[sym_id] == 0) {
        if (w->exp_touched_len == w->exp_touched_cap) {
            uint32_t ncap = w->exp_touched_cap ? w->exp_touched_cap * 2 : 256;
            w->exp_touched = (uint32_t *)xrealloc(w->exp_touched, sizeof(uint32_t) * ncap);
            w->exp_touched_cap = ncap;
        }
        w->exp_touched[w->exp_touched_len++] = sym_id;
    }
    w->exp_kind[sym_id] = val;
}

static void walker_exp_clear(OleanWalker *w) {
    uint32_t i;
    for (i = 0; i < w->exp_touched_len; i++) {
        w->exp_kind[w->exp_touched[i]] = 0;
    }
    w->exp_touched_len = 0;
}

bool olean_parse_header(const uint8_t *buf, size_t size, OleanHeaderInfo *out_hdr,
                        uint64_t *out_root_ptr, char *err, size_t err_cap) {
    size_t vlen = 0;

    if (size < OLEAN_V2_PREFIX_SIZE) {
        snprintf(err, err_cap, "file too small (%zu bytes, need at least %u)",
                 size, OLEAN_V2_PREFIX_SIZE);
        return false;
    }
    if (memcmp(buf, "olean", 5) != 0) {
        set_err(err, err_cap, "invalid magic bytes (expected 'olean')");
        return false;
    }
    if (buf[5] != 2) {
        snprintf(err, err_cap, "unsupported olean format version %u (expected version 2)",
                 (unsigned)buf[5]);
        return false;
    }

    memset(out_hdr, 0, sizeof(*out_hdr));
    out_hdr->format_version = buf[5];
    out_hdr->flags = buf[6];

    while (vlen < 33 && buf[7 + vlen] != 0) {
        vlen++;
    }
    memcpy(out_hdr->lean_version, buf + 7, vlen);
    out_hdr->lean_version[vlen] = '\0';

    memcpy(out_hdr->githash, buf + 40, 40);
    out_hdr->githash[40] = '\0';

    out_hdr->base_addr = rd_u64_le(buf + 80);
    if ((uint64_t)size > UINT64_MAX - out_hdr->base_addr) {
        set_err(err, err_cap, "region base_addr + size overflows uint64");
        return false;
    }
    *out_root_ptr = rd_u64_le(buf + 88);
    return true;
}

static bool read_whole_file(const char *path, uint8_t **out_buf, size_t *out_size,
                            char *err, size_t err_cap) {
    struct stat st;
    FILE *fp;
    uint8_t *buf;
    size_t sz;
    size_t nread;

    if (stat(path, &st) != 0) {
        snprintf(err, err_cap, "cannot stat '%s': %s", path, strerror(errno));
        return false;
    }
    if (!S_ISREG(st.st_mode)) {
        snprintf(err, err_cap, "'%s' is not a regular file", path);
        return false;
    }
    if (st.st_size < 0) {
        snprintf(err, err_cap, "invalid file size for '%s'", path);
        return false;
    }
    sz = (size_t)st.st_size;
    fp = fopen(path, "rb");
    if (!fp) {
        snprintf(err, err_cap, "cannot open '%s': %s", path, strerror(errno));
        return false;
    }
    buf = (uint8_t *)xmalloc(sz ? sz : 1);
    nread = (sz > 0) ? fread(buf, 1, sz, fp) : 0;
    fclose(fp);
    if (nread != sz) {
        free(buf);
        snprintf(err, err_cap, "short read on '%s' (%zu of %zu bytes)", path, nread, sz);
        return false;
    }
    *out_buf = buf;
    *out_size = sz;
    return true;
}

static bool file_exists_regular(const char *path) {
    struct stat st;
    return stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

static bool regions_validate_no_overlap(const RegionSet *rs, char *err, size_t err_cap) {
    uint32_t i;
    uint32_t j;
    for (i = 0; i < rs->part_count; i++) {
        uint64_t a0 = rs->parts[i].header.base_addr;
        uint64_t a1 = a0 + (uint64_t)rs->parts[i].size;
        for (j = i + 1; j < rs->part_count; j++) {
            uint64_t b0 = rs->parts[j].header.base_addr;
            uint64_t b1 = b0 + (uint64_t)rs->parts[j].size;
            if (a0 < b1 && b0 < a1) {
                set_err(err, err_cap, "overlapping base_addr ranges across olean parts");
                return false;
            }
        }
    }
    return true;
}

static bool load_one_region(const char *path, OleanRegion *out_r, char *err, size_t err_cap) {
    uint8_t *buf = NULL;
    size_t sz = 0;

    if (!read_whole_file(path, &buf, &sz, err, err_cap)) {
        return false;
    }
    if (!olean_parse_header(buf, sz, &out_r->header, &out_r->root_ptr, err, err_cap)) {
        free(buf);
        return false;
    }
    out_r->data = buf;
    out_r->size = sz;
    out_r->owned = true;
    out_r->path = (char *)xmalloc(strlen(path) + 1);
    strcpy(out_r->path, path);
    return true;
}

bool olean_load_module_files(const char *olean_path, OleanLevel level, RegionSet *out_rs,
                             char *err, size_t err_cap) {
    size_t plen = strlen(olean_path);
    char *sidecar = (char *)xmalloc(plen + 16);

    memset(out_rs, 0, sizeof(*out_rs));

    if (!load_one_region(olean_path, &out_rs->parts[0], err, err_cap)) {
        free(sidecar);
        return false;
    }
    out_rs->part_count = 1;

    if (level >= OLEAN_LEVEL_SERVER) {
        memcpy(sidecar, olean_path, plen);
        strcpy(sidecar + plen, ".server");
        if (file_exists_regular(sidecar)) {
            if (!load_one_region(sidecar, &out_rs->parts[out_rs->part_count], err, err_cap)) {
                free(sidecar);
                olean_free_regions(out_rs);
                return false;
            }
            out_rs->part_count++;
        }
    }

    if (level >= OLEAN_LEVEL_PRIVATE) {
        memcpy(sidecar, olean_path, plen);
        strcpy(sidecar + plen, ".private");
        if (file_exists_regular(sidecar)) {
            if (!load_one_region(sidecar, &out_rs->parts[out_rs->part_count], err, err_cap)) {
                free(sidecar);
                olean_free_regions(out_rs);
                return false;
            }
            out_rs->part_count++;
        }
    }

    free(sidecar);

    if (!regions_validate_no_overlap(out_rs, err, err_cap)) {
        olean_free_regions(out_rs);
        return false;
    }
    return true;
}

void olean_free_regions(RegionSet *rs) {
    uint32_t i;
    for (i = 0; i < rs->part_count; i++) {
        if (rs->parts[i].owned) {
            free(rs->parts[i].data);
        }
        free(rs->parts[i].path);
    }
    memset(rs, 0, sizeof(*rs));
}

/* Resolve a raw virtual address into (region, byte pointer) ensuring nbytes fit. */
static bool region_resolve_raw(const RegionSet *rs, uint64_t addr, size_t nbytes,
                               const OleanRegion **out_reg, const uint8_t **out_ptr,
                               size_t *out_off, char *err, size_t err_cap) {
    uint32_t i;
    for (i = 0; i < rs->part_count; i++) {
        const OleanRegion *r = &rs->parts[i];
        if (addr >= r->header.base_addr) {
            uint64_t delta = addr - r->header.base_addr;
            if (delta >= OLEAN_V2_PREFIX_SIZE && delta < (uint64_t)r->size) {
                size_t off = (size_t)delta;
                if (nbytes <= r->size - off) {
                    if (out_reg) *out_reg = r;
                    if (out_ptr) *out_ptr = r->data + off;
                    if (out_off) *out_off = off;
                    return true;
                }
            }
        }
    }
    snprintf(err, err_cap, "pointer 0x%" PRIx64 " out of bounds for loaded olean regions", addr);
    return false;
}

static bool resolve_obj(const RegionSet *rs, uint64_t addr, ResolvedObj *out,
                        char *err, size_t err_cap) {
    if (addr & 1u) {
        set_err(err, err_cap, "expected boxed Lean object, found tagged scalar");
        return false;
    }
    if (!region_resolve_raw(rs, addr, 8, &out->reg, &out->ptr, &out->off, err, err_cap)) {
        return false;
    }
    out->cs_sz = rd_u16_le(out->ptr + 4);
    out->other = out->ptr[6];
    out->tag = out->ptr[7];
    return true;
}

static bool resolve_ctor(const RegionSet *rs, uint64_t addr, ResolvedObj *out,
                         char *err, size_t err_cap) {
    size_t min_sz;
    if (!resolve_obj(rs, addr, out, err, err_cap)) {
        return false;
    }
    if (out->tag > LEAN_MAX_CTOR_TAG) {
        snprintf(err, err_cap, "expected constructor tag <= %u, got %u",
                 LEAN_MAX_CTOR_TAG, (unsigned)out->tag);
        return false;
    }
    min_sz = 8u + 8u * (size_t)out->other;
    if ((size_t)out->cs_sz < min_sz || (size_t)out->cs_sz > out->reg->size - out->off) {
        snprintf(err, err_cap, "constructor size %u out of bounds (min %zu, avail %zu)",
                 (unsigned)out->cs_sz, min_sz, out->reg->size - out->off);
        return false;
    }
    return true;
}

static inline uint64_t ctor_obj(const ResolvedObj *c, uint8_t idx) {
    return rd_u64_le(c->ptr + 8u + 8u * (size_t)idx);
}

static inline const uint8_t *ctor_scalars(const ResolvedObj *c, size_t *out_len) {
    size_t off = 8u + 8u * (size_t)c->other;
    if (out_len) {
        *out_len = (size_t)c->cs_sz - off;
    }
    return c->ptr + off;
}

static bool resolve_array(const RegionSet *rs, uint64_t addr, const uint8_t **out_data,
                          uint64_t *out_len, char *err, size_t err_cap) {
    ResolvedObj obj;
    uint64_t sz;
    size_t avail;

    if (!resolve_obj(rs, addr, &obj, err, err_cap)) {
        return false;
    }
    if (obj.tag != LEAN_TAG_ARRAY) {
        snprintf(err, err_cap, "expected LeanArray (tag %u), got tag %u",
                 LEAN_TAG_ARRAY, (unsigned)obj.tag);
        return false;
    }
    if (obj.reg->size - obj.off < 24u) {
        set_err(err, err_cap, "truncated LeanArray header");
        return false;
    }
    sz = rd_u64_le(obj.ptr + 8);
    avail = obj.reg->size - obj.off - 24u;
    if (sz > (uint64_t)(avail / 8u) || sz > (uint64_t)UINT32_MAX) {
        snprintf(err, err_cap, "LeanArray length %" PRIu64 " exceeds region bounds", sz);
        return false;
    }
    *out_data = obj.ptr + 24u;
    *out_len = sz;
    return true;
}

static bool resolve_string(const RegionSet *rs, uint64_t addr, const char **out_s,
                           size_t *out_len, char *err, size_t err_cap) {
    ResolvedObj obj;
    uint64_t sz;
    size_t avail;

    if (!resolve_obj(rs, addr, &obj, err, err_cap)) {
        return false;
    }
    if (obj.tag != LEAN_TAG_STRING) {
        snprintf(err, err_cap, "expected LeanString (tag %u), got tag %u",
                 LEAN_TAG_STRING, (unsigned)obj.tag);
        return false;
    }
    if (obj.reg->size - obj.off < 32u) {
        set_err(err, err_cap, "truncated LeanString header");
        return false;
    }
    sz = rd_u64_le(obj.ptr + 8);
    avail = obj.reg->size - obj.off - 32u;
    if (sz == 0 || sz > (uint64_t)avail) {
        snprintf(err, err_cap, "LeanString size %" PRIu64 " out of bounds", sz);
        return false;
    }
    *out_s = (const char *)(obj.ptr + 32u);
    *out_len = (size_t)(sz - 1u); /* LeanString m_size includes NUL terminator */
    return true;
}

/* Format arbitrary-precision non-negative GMP LeanMPZ into ByteBuf in base 10. */
static bool decode_mpz_to_buf(const RegionSet *rs, uint64_t addr, ByteBuf *dst,
                              uint64_t *out_u64, bool *out_fits_u64,
                              char *err, size_t err_cap) {
    ResolvedObj obj;
    int32_t mp_size;
    uint64_t mp_d;
    uint32_t nlimbs;
    const uint8_t *limbs_ptr = NULL;
    uint32_t *words = NULL;
    uint32_t nwords;
    uint32_t *chunks = NULL;
    uint32_t nchunks = 0;
    uint32_t chunks_cap = 0;
    uint32_t i;

    if (!resolve_obj(rs, addr, &obj, err, err_cap)) {
        return false;
    }
    if (obj.tag != LEAN_TAG_MPZ) {
        snprintf(err, err_cap, "expected LeanMPZ (tag %u), got tag %u",
                 LEAN_TAG_MPZ, (unsigned)obj.tag);
        return false;
    }
    if (!(obj.reg->header.flags & 1u)) {
        set_err(err, err_cap, "non-GMP LeanMPZ encoding is not supported");
        return false;
    }
    if (obj.reg->size - obj.off < 24u) {
        set_err(err, err_cap, "truncated LeanMPZ header");
        return false;
    }

    mp_size = rd_i32_le(obj.ptr + 12);
    mp_d = rd_u64_le(obj.ptr + 16);
    if (mp_size == 0) {
        if (dst) buf_push_byte(dst, '0');
        if (out_u64) *out_u64 = 0;
        if (out_fits_u64) *out_fits_u64 = true;
        return true;
    }
    if (mp_size < 0) {
        if (dst) buf_push_byte(dst, '-');
        nlimbs = (uint32_t)(-(int64_t)mp_size);
    } else {
        nlimbs = (uint32_t)mp_size;
    }

    if (nlimbs > (UINT32_MAX / 8u)) {
        set_err(err, err_cap, "LeanMPZ limb count overflow");
        return false;
    }
    if (!region_resolve_raw(rs, mp_d, (size_t)nlimbs * 8u, NULL, &limbs_ptr, NULL, err, err_cap)) {
        return false;
    }

    if (nlimbs == 1) {
        uint64_t v = rd_u64_le(limbs_ptr);
        if (dst) buf_push_u64(dst, v);
        if (out_u64) *out_u64 = v;
        if (out_fits_u64) *out_fits_u64 = (mp_size > 0);
        return true;
    }

    if (out_fits_u64) *out_fits_u64 = false;
    if (out_u64) *out_u64 = 0;
    if (!dst) {
        return true;
    }

    /* Convert little-endian 64-bit limbs into base 10^9 chunks via repeated division. */
    nwords = nlimbs * 2u;
    words = (uint32_t *)xmalloc(sizeof(uint32_t) * nwords);
    for (i = 0; i < nlimbs; i++) {
        uint64_t limb = rd_u64_le(limbs_ptr + (size_t)i * 8u);
        words[2u * i] = (uint32_t)(limb & UINT32_MAX);
        words[2u * i + 1u] = (uint32_t)(limb >> 32);
    }
    while (nwords > 0 && words[nwords - 1u] == 0) {
        nwords--;
    }

    chunks_cap = nlimbs * 3u + 4u;
    chunks = (uint32_t *)xmalloc(sizeof(uint32_t) * chunks_cap);
    while (nwords > 0) {
        uint64_t rem = 0;
        for (i = nwords; i > 0; i--) {
            uint64_t cur = (rem << 32) | (uint64_t)words[i - 1u];
            words[i - 1u] = (uint32_t)(cur / UINT64_C(1000000000));
            rem = cur % UINT64_C(1000000000);
        }
        if (nchunks == chunks_cap) {
            chunks_cap *= 2u;
            chunks = (uint32_t *)xrealloc(chunks, sizeof(uint32_t) * chunks_cap);
        }
        chunks[nchunks++] = (uint32_t)rem;
        while (nwords > 0 && words[nwords - 1u] == 0) {
            nwords--;
        }
    }

    if (nchunks == 0) {
        buf_push_byte(dst, '0');
    } else {
        char part[16];
        int n = snprintf(part, sizeof(part), "%" PRIu32, chunks[nchunks - 1u]);
        if (n > 0) buf_push_mem(dst, part, (size_t)n);
        for (i = nchunks - 1u; i > 0; i--) {
            n = snprintf(part, sizeof(part), "%09" PRIu32, chunks[i - 1u]);
            if (n > 0) buf_push_mem(dst, part, (size_t)n);
        }
    }

    free(words);
    free(chunks);
    return true;
}

static bool decode_nat_u64(const RegionSet *rs, uint64_t addr, uint64_t *out_val,
                           char **out_big_str, Arena *arena, char *err, size_t err_cap) {
    if (out_big_str) *out_big_str = NULL;
    if (addr & 1u) {
        *out_val = addr >> 1;
        return true;
    }
    {
        ByteBuf tmp;
        bool fits = false;
        buf_init(&tmp);
        if (!decode_mpz_to_buf(rs, addr, out_big_str ? &tmp : NULL, out_val, &fits, err, err_cap)) {
            buf_free(&tmp);
            return false;
        }
        if (!fits && out_big_str && arena) {
            *out_big_str = arena_strndup(arena, tmp.data ? tmp.data : "0", tmp.len);
        }
        buf_free(&tmp);
        return true;
    }
}

/* Exact Lean 4 Name.toString identifier character classification (Init/Meta/Defs.lean). */
static bool lean_is_letter_like(uint32_t c) {
    return (0x03b1u <= c && c <= 0x03c9u && c != 0x03bbu) ||
           (0x0391u <= c && c <= 0x03a9u && c != 0x03a0u && c != 0x03a3u) ||
           (0x03cau <= c && c <= 0x03fbu) ||
           (0x1f00u <= c && c <= 0x1ffeu) ||
           (0x2100u <= c && c <= 0x214fu) ||
           (0x1d49cu <= c && c <= 0x1d59fu) ||
           (0x00c0u <= c && c <= 0x00ffu && c != 0x00d7u && c != 0x00f7u) ||
           (0x0100u <= c && c <= 0x017fu);
}

static bool lean_is_subscript_alnum(uint32_t c) {
    return (0x2080u <= c && c <= 0x2089u) ||
           (0x2090u <= c && c <= 0x209cu) ||
           (0x1d62u <= c && c <= 0x1d6au) ||
           c == 0x2c7cu;
}

static bool lean_is_alpha_ascii(uint8_t c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

static bool lean_is_id_first_ascii(uint8_t c) {
    return lean_is_alpha_ascii(c) || c == '_';
}

static bool lean_is_id_rest_ascii(uint8_t c) {
    return lean_is_alpha_ascii(c) || (c >= '0' && c <= '9') ||
           c == '_' || c == '\'' || c == '!' || c == '?';
}

static bool lean_is_id_first(uint32_t c) {
    return (c < 128u && lean_is_id_first_ascii((uint8_t)c)) || lean_is_letter_like(c);
}

static bool lean_is_id_rest(uint32_t c) {
    return (c < 128u && lean_is_id_rest_ascii((uint8_t)c)) ||
           lean_is_letter_like(c) || lean_is_subscript_alnum(c);
}

/* Decode next UTF-8 codepoint; returns bytes consumed (0 on end, 1 on invalid byte). */
static size_t decode_utf8_cp(const uint8_t *s, size_t len, uint32_t *out_cp) {
    uint8_t b0;
    if (len == 0) return 0;
    b0 = s[0];
    if (b0 < 0x80u) {
        *out_cp = b0;
        return 1;
    }
    if ((b0 & 0xE0u) == 0xC0u && len >= 2 && (s[1] & 0xC0u) == 0x80u) {
        *out_cp = ((uint32_t)(b0 & 0x1Fu) << 6) | (uint32_t)(s[1] & 0x3Fu);
        return 2;
    }
    if ((b0 & 0xF0u) == 0xE0u && len >= 3 &&
        (s[1] & 0xC0u) == 0x80u && (s[2] & 0xC0u) == 0x80u) {
        *out_cp = ((uint32_t)(b0 & 0x0Fu) << 12) |
                  ((uint32_t)(s[1] & 0x3Fu) << 6) |
                  (uint32_t)(s[2] & 0x3Fu);
        return 3;
    }
    if ((b0 & 0xF8u) == 0xF0u && len >= 4 &&
        (s[1] & 0xC0u) == 0x80u && (s[2] & 0xC0u) == 0x80u && (s[3] & 0xC0u) == 0x80u) {
        *out_cp = ((uint32_t)(b0 & 0x07u) << 18) |
                  ((uint32_t)(s[1] & 0x3Fu) << 12) |
                  ((uint32_t)(s[2] & 0x3Fu) << 6) |
                  (uint32_t)(s[3] & 0x3Fu);
        return 4;
    }
    *out_cp = 0xFFFDu;
    return 1;
}

static bool name_part_needs_no_escape(const char *s, size_t len) {
    const uint8_t *u = (const uint8_t *)s;
    size_t i = 0;
    uint32_t cp = 0;
    size_t step;

    if (len == 0) {
        return false;
    }
    /* Fast ASCII check */
    if (u[0] < 128u && lean_is_id_first_ascii(u[0])) {
        bool all_ascii_ok = true;
        for (i = 1; i < len; i++) {
            if (u[i] >= 128u || !lean_is_id_rest_ascii(u[i])) {
                all_ascii_ok = false;
                break;
            }
        }
        if (all_ascii_ok) {
            return true;
        }
    }
    /* Full Unicode check */
    step = decode_utf8_cp(u, len, &cp);
    if (step == 0 || !lean_is_id_first(cp)) {
        return false;
    }
    i = step;
    while (i < len) {
        step = decode_utf8_cp(u + i, len - i, &cp);
        if (step == 0 || !lean_is_id_rest(cp)) {
            return false;
        }
        i += step;
    }
    return true;
}

static bool str_contains_bytes(const char *s, size_t len, const char *needle, size_t nlen) {
    size_t i;
    if (nlen == 0 || nlen > len) return false;
    for (i = 0; i + nlen <= len; i++) {
        if (memcmp(s + i, needle, nlen) == 0) {
            return true;
        }
    }
    return false;
}

static bool decode_name_sym(OleanWalker *w, const RegionSet *rs, uint64_t name_ptr,
                            uint32_t *out_sym) {
    uint32_t cached;
    size_t count = 0;
    uint64_t cur = name_ptr;
    bool escape_whole = true;
    size_t i;

    if (ptr_sym_cache_get(&w->name_cache, name_ptr, &cached)) {
        *out_sym = cached;
        return true;
    }

    /* Collect components iteratively (leaf -> root) with cycle cap. */
    for (;;) {
        if (cur & 1u) {
            if ((cur >> 1) != 0) {
                snprintf(w->err, sizeof(w->err),
                         "unexpected scalar %" PRIu64 " in Lean.Name", cur >> 1);
                return false;
            }
            break; /* Name.anonymous */
        }
        {
            ResolvedObj obj;
            if (!resolve_ctor(rs, cur, &obj, w->err, sizeof(w->err))) {
                return false;
            }
            if (obj.tag == 0) {
                break; /* boxed Name.anonymous */
            }
            if (obj.tag != 1 && obj.tag != 2) {
                snprintf(w->err, sizeof(w->err), "invalid Lean.Name tag %u", (unsigned)obj.tag);
                return false;
            }
            if (obj.other < 2) {
                set_err(w->err, sizeof(w->err), "Lean.Name ctor has fewer than 2 fields");
                return false;
            }
            if (count >= 65536u) {
                set_err(w->err, sizeof(w->err), "Lean.Name nesting depth limit exceeded");
                return false;
            }
            if (count == w->name_stack_cap) {
                w->name_stack_cap *= 2u;
                w->name_stack = (NamePart *)xrealloc(w->name_stack,
                                                     sizeof(NamePart) * w->name_stack_cap);
            }
            w->name_stack[count].tag = obj.tag;
            w->name_stack[count].val_ptr = ctor_obj(&obj, 1);
            count++;
            cur = ctor_obj(&obj, 0);
        }
    }

    buf_clear(&w->str_buf);
    if (count == 0) {
        buf_push_str(&w->str_buf, "[anonymous]");
    } else {
        /* Determine escape_whole per Init/Data/ToString/Name.lean. */
        /* 1. Walk trailing num components to check isInaccessibleUserName and hasMacroScopes. */
        size_t idx = 0;
        while (idx < count && w->name_stack[idx].tag == 2) {
            idx++;
        }
        if (idx < count && w->name_stack[idx].tag == 1) {
            const char *s = NULL;
            size_t slen = 0;
            if (!resolve_string(rs, w->name_stack[idx].val_ptr, &s, &slen,
                                w->err, sizeof(w->err))) {
                return false;
            }
            /* U+2020 dagger = 0xE2 0x80 0xA0 */
            if ((slen == 13 && memcmp(s, "_inaccessible", 13) == 0) ||
                (slen == 4 && memcmp(s, "_hyg", 4) == 0) ||
                str_contains_bytes(s, slen, "\xe2\x80\xa0", 3)) {
                escape_whole = false;
            }
        }
        /* 2. Check maybePseudoSyntax (single "_" or root starting with '#' or '?'). */
        if (escape_whole && w->name_stack[count - 1u].tag == 1) {
            const char *rs_str = NULL;
            size_t rlen = 0;
            if (!resolve_string(rs, w->name_stack[count - 1u].val_ptr, &rs_str, &rlen,
                                w->err, sizeof(w->err))) {
                return false;
            }
            if ((count == 1 && rlen == 1 && rs_str[0] == '_') ||
                (rlen >= 1 && (rs_str[0] == '#' || rs_str[0] == '?'))) {
                escape_whole = false;
            }
        }

        /* Emit root-to-leaf components separated by '.'. */
        for (i = count; i > 0; i--) {
            NamePart part = w->name_stack[i - 1u];
            if (i < count) {
                buf_push_byte(&w->str_buf, '.');
            }
            if (part.tag == 1) {
                const char *s = NULL;
                size_t slen = 0;
                if (!resolve_string(rs, part.val_ptr, &s, &slen, w->err, sizeof(w->err))) {
                    return false;
                }
                if (escape_whole && !name_part_needs_no_escape(s, slen) &&
                    !str_contains_bytes(s, slen, "\xc2\xbb", 2)) {
                    buf_push_mem(&w->str_buf, "\xc2\xab", 2);
                    buf_push_mem(&w->str_buf, s, slen);
                    buf_push_mem(&w->str_buf, "\xc2\xbb", 2);
                } else {
                    buf_push_mem(&w->str_buf, s, slen);
                }
            } else {
                if (part.val_ptr & 1u) {
                    buf_push_u64(&w->str_buf, part.val_ptr >> 1);
                } else {
                    if (!decode_mpz_to_buf(rs, part.val_ptr, &w->str_buf, NULL, NULL,
                                           w->err, sizeof(w->err))) {
                        return false;
                    }
                }
            }
        }
    }

    cached = graph_intern(w->graph, w->str_buf.data ? w->str_buf.data : "", w->str_buf.len);
    ptr_sym_cache_put(&w->name_cache, name_ptr, cached);
    *out_sym = cached;
    return true;
}

static bool decode_name_list(OleanWalker *w, const RegionSet *rs, uint64_t list_ptr,
                             uint32_t **out_arr, uint32_t *out_len) {
    uint32_t *tmp = NULL;
    uint32_t len = 0;
    uint32_t cap = 0;
    uint64_t cur = list_ptr;
    uint32_t guard = 0;

    for (;;) {
        if (cur & 1u) {
            if ((cur >> 1) != 0) {
                free(tmp);
                set_err(w->err, sizeof(w->err), "unexpected non-zero scalar in List Name");
                return false;
            }
            break;
        }
        {
            ResolvedObj cell;
            uint32_t sym;
            if (!resolve_ctor(rs, cur, &cell, w->err, sizeof(w->err))) {
                free(tmp);
                return false;
            }
            if (cell.tag == 0) {
                break;
            }
            if (cell.tag != 1 || cell.other < 2) {
                free(tmp);
                set_err(w->err, sizeof(w->err), "invalid List.cons cell");
                return false;
            }
            if (!decode_name_sym(w, rs, ctor_obj(&cell, 0), &sym)) {
                free(tmp);
                return false;
            }
            if (len == cap) {
                cap = cap ? cap * 2u : 8u;
                tmp = (uint32_t *)xrealloc(tmp, sizeof(uint32_t) * cap);
            }
            tmp[len++] = sym;
            cur = ctor_obj(&cell, 1);
            if (++guard > 1000000u) {
                free(tmp);
                set_err(w->err, sizeof(w->err), "List Name cycle/length limit exceeded");
                return false;
            }
        }
    }

    *out_len = len;
    if (len > 0) {
        uint32_t *dst = (uint32_t *)arena_alloc(&w->graph->arena,
                                                sizeof(uint32_t) * len, sizeof(uint32_t));
        memcpy(dst, tmp, sizeof(uint32_t) * len);
        *out_arr = dst;
    } else {
        *out_arr = NULL;
    }
    free(tmp);
    return true;
}

static inline void work_push(OleanWalker *w, size_t *sp, uint64_t ptr, uint8_t mode) {
    if (*sp == w->work_cap) {
        w->work_cap *= 2u;
        w->work_stack = (ExprWorkItem *)xrealloc(w->work_stack,
                                                 sizeof(ExprWorkItem) * w->work_cap);
    }
    w->work_stack[*sp].ptr = ptr;
    w->work_stack[*sp].mode = mode;
    (*sp)++;
}

/* Iterative DAG walk of a Lean.Expr recording exact role-classified symbol edges. */
static bool walk_expr(OleanWalker *w, const RegionSet *rs, uint64_t root_ptr, ExprZone zone) {
    size_t sp = 0;
    uint8_t init_mode = (zone == ZONE_TYPE) ? MODE_TYPE_POS : 0u;

    ptr_visit_clear(&w->expr_visit);
    work_push(w, &sp, root_ptr, init_mode);

    while (sp > 0) {
        ExprWorkItem it = w->work_stack[--sp];
        uint64_t ptr = it.ptr;
        uint8_t mode = it.mode;
        ResolvedObj obj;

        if (ptr & 1u) {
            continue;
        }
        if (!ptr_visit_mark(&w->expr_visit, ptr, (uint8_t)(1u << mode))) {
            continue;
        }
        if (!resolve_ctor(rs, ptr, &obj, w->err, sizeof(w->err))) {
            return false;
        }

        switch (obj.tag) {
            case 0: /* bvar */
            case 1: /* fvar */
            case 2: /* mvar */
            case 3: /* sort */
            case 9: /* lit */
                break;

            case 4: { /* const (declName : Name) (us : List Level) */
                uint32_t target_sym;
                uint32_t flags = 0;
                if (obj.other < 2) {
                    set_err(w->err, sizeof(w->err), "Expr.const has < 2 object fields");
                    return false;
                }
                if (!decode_name_sym(w, rs, ctor_obj(&obj, 0), &target_sym)) {
                    return false;
                }
                if (zone == ZONE_TYPE) {
                    flags = EDGE_TYPE_REF;
                    if (mode & MODE_APP_HEAD) {
                        flags |= EDGE_TYPE_CALL;
                    }
                } else if (zone == ZONE_VALUE) {
                    flags = EDGE_VALUE_REF;
                    if (mode & MODE_TYPE_POS) {
                        flags |= EDGE_VALUE_TYPE_REF;
                    } else if (mode & MODE_APP_HEAD) {
                        flags |= EDGE_VALUE_CALL;
                    } else {
                        flags |= EDGE_VALUE_TERM_REF;
                    }
                } else {
                    flags = EDGE_REC_RULE_REF;
                    if (!(mode & MODE_TYPE_POS) && (mode & MODE_APP_HEAD)) {
                        flags |= EDGE_REC_RULE_CALL;
                    }
                }
                edge_acc_add(&w->edge_acc, target_sym, flags);
                break;
            }

            case 5: /* app (fn : Expr) (arg : Expr) */
                if (obj.other < 2) {
                    set_err(w->err, sizeof(w->err), "Expr.app has < 2 object fields");
                    return false;
                }
                work_push(w, &sp, ctor_obj(&obj, 1), (uint8_t)(mode & MODE_TYPE_POS));
                work_push(w, &sp, ctor_obj(&obj, 0),
                          (uint8_t)((mode & MODE_TYPE_POS) | MODE_APP_HEAD));
                break;

            case 6: /* lam (binderName) (binderType) (body) (binderInfo) */
                if (obj.other < 3) {
                    set_err(w->err, sizeof(w->err), "Expr.lam has < 3 object fields");
                    return false;
                }
                work_push(w, &sp, ctor_obj(&obj, 2), (uint8_t)(mode & MODE_TYPE_POS));
                work_push(w, &sp, ctor_obj(&obj, 1), MODE_TYPE_POS);
                break;

            case 7: /* forallE (binderName) (binderType) (body) (binderInfo) */
                if (obj.other < 3) {
                    set_err(w->err, sizeof(w->err), "Expr.forallE has < 3 object fields");
                    return false;
                }
                work_push(w, &sp, ctor_obj(&obj, 2), MODE_TYPE_POS);
                work_push(w, &sp, ctor_obj(&obj, 1), MODE_TYPE_POS);
                break;

            case 8: /* letE (declName) (type) (value) (body) (nondep) */
                if (obj.other < 4) {
                    set_err(w->err, sizeof(w->err), "Expr.letE has < 4 object fields");
                    return false;
                }
                work_push(w, &sp, ctor_obj(&obj, 3), (uint8_t)(mode & MODE_TYPE_POS));
                work_push(w, &sp, ctor_obj(&obj, 2), (uint8_t)(mode & MODE_TYPE_POS));
                work_push(w, &sp, ctor_obj(&obj, 1), MODE_TYPE_POS);
                break;

            case 10: /* mdata (data) (expr) */
                if (obj.other < 2) {
                    set_err(w->err, sizeof(w->err), "Expr.mdata has < 2 object fields");
                    return false;
                }
                work_push(w, &sp, ctor_obj(&obj, 1), mode);
                break;

            case 11: { /* proj (typeName : Name) (idx : Nat) (struct : Expr) */
                uint32_t proj_sym;
                uint32_t pflag;
                if (obj.other < 3) {
                    set_err(w->err, sizeof(w->err), "Expr.proj has < 3 object fields");
                    return false;
                }
                if (!decode_name_sym(w, rs, ctor_obj(&obj, 0), &proj_sym)) {
                    return false;
                }
                pflag = (zone == ZONE_TYPE) ? EDGE_TYPE_PROJ :
                        (zone == ZONE_VALUE) ? EDGE_VALUE_PROJ : EDGE_REC_RULE_PROJ;
                edge_acc_add(&w->edge_acc, proj_sym, pflag);
                work_push(w, &sp, ctor_obj(&obj, 2), (uint8_t)(mode & MODE_TYPE_POS));
                break;
            }

            default:
                snprintf(w->err, sizeof(w->err), "unexpected Expr tag %u", (unsigned)obj.tag);
                return false;
        }
    }
    return true;
}

static bool walk_recursor_rules(OleanWalker *w, const RegionSet *rs, uint64_t rules_ptr,
                                RecRuleRecord **out_rules, uint32_t *out_count) {
    RecRuleRecord *tmp = NULL;
    uint32_t count = 0;
    uint32_t cap = 0;
    uint64_t cur = rules_ptr;
    uint32_t guard = 0;

    for (;;) {
        if (cur & 1u) {
            if ((cur >> 1) != 0) {
                free(tmp);
                set_err(w->err, sizeof(w->err), "unexpected scalar in RecursorRule list");
                return false;
            }
            break;
        }
        {
            ResolvedObj cell;
            ResolvedObj rule;
            uint32_t ctor_sym;
            uint64_t nfields = 0;
            char *nfields_big = NULL;

            if (!resolve_ctor(rs, cur, &cell, w->err, sizeof(w->err))) {
                free(tmp);
                return false;
            }
            if (cell.tag == 0) {
                break;
            }
            if (cell.tag != 1 || cell.other < 2) {
                free(tmp);
                set_err(w->err, sizeof(w->err), "invalid List.cons cell in recursor rules");
                return false;
            }
            if (!resolve_ctor(rs, ctor_obj(&cell, 0), &rule, w->err, sizeof(w->err))) {
                free(tmp);
                return false;
            }
            if (rule.other < 3) {
                free(tmp);
                set_err(w->err, sizeof(w->err), "RecursorRule has < 3 object fields");
                return false;
            }
            if (!decode_name_sym(w, rs, ctor_obj(&rule, 0), &ctor_sym)) {
                free(tmp);
                return false;
            }
            if (!decode_nat_u64(rs, ctor_obj(&rule, 1), &nfields, &nfields_big,
                                &w->graph->arena, w->err, sizeof(w->err))) {
                free(tmp);
                return false;
            }
            edge_acc_add(&w->edge_acc, ctor_sym, EDGE_REC_RULE_CTOR);
            if (!walk_expr(w, rs, ctor_obj(&rule, 2), ZONE_REC_RULE)) {
                free(tmp);
                return false;
            }

            if (count == cap) {
                cap = cap ? cap * 2u : 4u;
                tmp = (RecRuleRecord *)xrealloc(tmp, sizeof(RecRuleRecord) * cap);
            }
            tmp[count].ctor_sym = ctor_sym;
            tmp[count].nfields = nfields;
            tmp[count].nfields_big = nfields_big;
            count++;

            cur = ctor_obj(&cell, 1);
            if (++guard > 1000000u) {
                free(tmp);
                set_err(w->err, sizeof(w->err), "RecursorRule list length limit exceeded");
                return false;
            }
        }
    }

    *out_count = count;
    if (count > 0) {
        RecRuleRecord *dst = (RecRuleRecord *)arena_alloc(&w->graph->arena,
                                                          sizeof(RecRuleRecord) * count,
                                                          sizeof(void *));
        memcpy(dst, tmp, sizeof(RecRuleRecord) * count);
        *out_rules = dst;
    } else {
        *out_rules = NULL;
    }
    free(tmp);
    return true;
}

static bool walk_constant_info(OleanWalker *w, const RegionSet *rs, uint64_t ci_ptr,
                               uint32_t module_sym, bool has_exported_map,
                               bool force_exported_vis) {
    ResolvedObj ci;
    ResolvedObj val;
    ResolvedObj cval;
    const uint8_t *vsb;
    size_t vsb_len = 0;
    uint32_t name_sym;
    SymbolRecord *sym;
    uint32_t i;

    if (!resolve_ctor(rs, ci_ptr, &ci, w->err, sizeof(w->err))) {
        return false;
    }
    if (ci.tag > CONST_RECURSOR || ci.other < 1) {
        snprintf(w->err, sizeof(w->err), "invalid ConstantInfo tag=%u nobjs=%u",
                 (unsigned)ci.tag, (unsigned)ci.other);
        return false;
    }
    if (!resolve_ctor(rs, ctor_obj(&ci, 0), &val, w->err, sizeof(w->err))) {
        return false;
    }
    if (val.other < 1) {
        set_err(w->err, sizeof(w->err), "ConstantInfo inner val has 0 object fields");
        return false;
    }
    if (!resolve_ctor(rs, ctor_obj(&val, 0), &cval, w->err, sizeof(w->err))) {
        return false;
    }
    if (cval.other < 3) {
        set_err(w->err, sizeof(w->err), "ConstantVal has < 3 object fields");
        return false;
    }
    if (!decode_name_sym(w, rs, ctor_obj(&cval, 0), &name_sym)) {
        return false;
    }

    sym = graph_add_symbol(w->graph);
    sym->name_sym = name_sym;
    sym->module_sym = module_sym;
    sym->kind = (ConstKind)ci.tag;
    graph_mark_defined(w->graph, name_sym);

    if (force_exported_vis || !has_exported_map) {
        sym->visibility = VIS_EXPORTED;
        sym->exposed = true;
    } else {
        uint8_t exp = (name_sym < w->exp_kind_cap) ? w->exp_kind[name_sym] : 0u;
        if (exp == 0u) {
            sym->visibility = VIS_PRIVATE;
            sym->exposed = false;
        } else {
            sym->visibility = VIS_EXPORTED;
            sym->exposed = ((uint8_t)(exp - 1u) == ci.tag);
        }
    }

    if (!decode_name_list(w, rs, ctor_obj(&cval, 1), &sym->level_params, &sym->level_param_count)) {
        return false;
    }

    edge_acc_clear(&w->edge_acc);

    /* Walk ConstantVal.type for all 8 constant kinds. */
    if (!walk_expr(w, rs, ctor_obj(&cval, 2), ZONE_TYPE)) {
        return false;
    }

    vsb = ctor_scalars(&val, &vsb_len);

    switch (sym->kind) {
        case CONST_AXIOM:
            sym->is_unsafe = (vsb_len >= 1) ? (vsb[0] != 0) : false;
            break;

        case CONST_DEFINITION: {
            uint64_t hints_ptr;
            if (val.other < 4) {
                set_err(w->err, sizeof(w->err), "DefinitionVal has < 4 object fields");
                return false;
            }
            sym->safety = (vsb_len >= 1 && vsb[0] <= 2) ? (DefSafety)vsb[0] : SAFETY_SAFE;
            sym->is_unsafe = (sym->safety == SAFETY_UNSAFE);

            hints_ptr = ctor_obj(&val, 2);
            if (hints_ptr & 1u) {
                uint64_t htag = hints_ptr >> 1;
                sym->reducibility = (htag == 1) ? REDUC_ABBREV : REDUC_OPAQUE;
                sym->reducibility_height = 0;
            } else {
                ResolvedObj hobj;
                size_t hsb_len = 0;
                const uint8_t *hsb;
                if (!resolve_ctor(rs, hints_ptr, &hobj, w->err, sizeof(w->err))) {
                    return false;
                }
                hsb = ctor_scalars(&hobj, &hsb_len);
                if (hobj.tag == 2 && hsb_len >= 4) {
                    sym->reducibility = REDUC_REGULAR;
                    sym->reducibility_height = rd_u32_le(hsb);
                } else {
                    sym->reducibility = (hobj.tag == 1) ? REDUC_ABBREV : REDUC_OPAQUE;
                    sym->reducibility_height = 0;
                }
            }

            if (!decode_name_list(w, rs, ctor_obj(&val, 3), &sym->all_syms, &sym->all_count)) {
                return false;
            }
            for (i = 0; i < sym->all_count; i++) {
                if (sym->all_syms[i] != name_sym) {
                    edge_acc_add(&w->edge_acc, sym->all_syms[i], EDGE_MUTUAL);
                }
            }
            if (!walk_expr(w, rs, ctor_obj(&val, 1), ZONE_VALUE)) {
                return false;
            }
            break;
        }

        case CONST_THEOREM:
            if (val.other < 3) {
                set_err(w->err, sizeof(w->err), "TheoremVal has < 3 object fields");
                return false;
            }
            if (!decode_name_list(w, rs, ctor_obj(&val, 2), &sym->all_syms, &sym->all_count)) {
                return false;
            }
            for (i = 0; i < sym->all_count; i++) {
                if (sym->all_syms[i] != name_sym) {
                    edge_acc_add(&w->edge_acc, sym->all_syms[i], EDGE_MUTUAL);
                }
            }
            if (!walk_expr(w, rs, ctor_obj(&val, 1), ZONE_VALUE)) {
                return false;
            }
            break;

        case CONST_OPAQUE:
            if (val.other < 3) {
                set_err(w->err, sizeof(w->err), "OpaqueVal has < 3 object fields");
                return false;
            }
            sym->is_unsafe = (vsb_len >= 1) ? (vsb[0] != 0) : false;
            if (!decode_name_list(w, rs, ctor_obj(&val, 2), &sym->all_syms, &sym->all_count)) {
                return false;
            }
            for (i = 0; i < sym->all_count; i++) {
                if (sym->all_syms[i] != name_sym) {
                    edge_acc_add(&w->edge_acc, sym->all_syms[i], EDGE_MUTUAL);
                }
            }
            if (!walk_expr(w, rs, ctor_obj(&val, 1), ZONE_VALUE)) {
                return false;
            }
            break;

        case CONST_QUOT:
            sym->quot_kind = (vsb_len >= 1 && vsb[0] <= 3) ? (QuotKind)vsb[0] : QUOT_TYPE;
            break;

        case CONST_INDUCTIVE:
            if (val.other < 6) {
                set_err(w->err, sizeof(w->err), "InductiveVal has < 6 object fields");
                return false;
            }
            if (!decode_nat_u64(rs, ctor_obj(&val, 1), &sym->num_params, NULL, NULL,
                                w->err, sizeof(w->err)) ||
                !decode_nat_u64(rs, ctor_obj(&val, 2), &sym->num_indices, NULL, NULL,
                                w->err, sizeof(w->err)) ||
                !decode_name_list(w, rs, ctor_obj(&val, 3), &sym->all_syms, &sym->all_count) ||
                !decode_name_list(w, rs, ctor_obj(&val, 4), &sym->ctor_syms, &sym->ctor_count) ||
                !decode_nat_u64(rs, ctor_obj(&val, 5), &sym->num_nested, NULL, NULL,
                                w->err, sizeof(w->err))) {
                return false;
            }
            sym->is_rec = (vsb_len >= 1) ? (vsb[0] != 0) : false;
            sym->is_unsafe = (vsb_len >= 2) ? (vsb[1] != 0) : false;
            sym->is_reflexive = (vsb_len >= 3) ? (vsb[2] != 0) : false;

            for (i = 0; i < sym->ctor_count; i++) {
                edge_acc_add(&w->edge_acc, sym->ctor_syms[i], EDGE_INDUCT_CTOR);
            }
            for (i = 0; i < sym->all_count; i++) {
                if (sym->all_syms[i] != name_sym) {
                    edge_acc_add(&w->edge_acc, sym->all_syms[i], EDGE_MUTUAL);
                }
            }
            break;

        case CONST_CONSTRUCTOR:
            if (val.other < 5) {
                set_err(w->err, sizeof(w->err), "ConstructorVal has < 5 object fields");
                return false;
            }
            if (!decode_name_sym(w, rs, ctor_obj(&val, 1), &sym->induct_sym) ||
                !decode_nat_u64(rs, ctor_obj(&val, 2), &sym->cidx, NULL, NULL,
                                w->err, sizeof(w->err)) ||
                !decode_nat_u64(rs, ctor_obj(&val, 3), &sym->num_params, NULL, NULL,
                                w->err, sizeof(w->err)) ||
                !decode_nat_u64(rs, ctor_obj(&val, 4), &sym->num_fields, NULL, NULL,
                                w->err, sizeof(w->err))) {
                return false;
            }
            sym->is_unsafe = (vsb_len >= 1) ? (vsb[0] != 0) : false;
            edge_acc_add(&w->edge_acc, sym->induct_sym, EDGE_CTOR_INDUCT);
            break;

        case CONST_RECURSOR:
            if (val.other < 7) {
                set_err(w->err, sizeof(w->err), "RecursorVal has < 7 object fields");
                return false;
            }
            if (!decode_name_list(w, rs, ctor_obj(&val, 1), &sym->all_syms, &sym->all_count) ||
                !decode_nat_u64(rs, ctor_obj(&val, 2), &sym->num_params, NULL, NULL,
                                w->err, sizeof(w->err)) ||
                !decode_nat_u64(rs, ctor_obj(&val, 3), &sym->num_indices, NULL, NULL,
                                w->err, sizeof(w->err)) ||
                !decode_nat_u64(rs, ctor_obj(&val, 4), &sym->num_motives, NULL, NULL,
                                w->err, sizeof(w->err)) ||
                !decode_nat_u64(rs, ctor_obj(&val, 5), &sym->num_minors, NULL, NULL,
                                w->err, sizeof(w->err)) ||
                !walk_recursor_rules(w, rs, ctor_obj(&val, 6), &sym->rules, &sym->rule_count)) {
                return false;
            }
            sym->rec_k = (vsb_len >= 1) ? (vsb[0] != 0) : false;
            sym->is_unsafe = (vsb_len >= 2) ? (vsb[1] != 0) : false;
            for (i = 0; i < sym->all_count; i++) {
                edge_acc_add(&w->edge_acc, sym->all_syms[i], EDGE_REC_INDUCT);
            }
            break;
    }

    /* Persist accumulated outgoing edges into arena. */
    sym->edge_count = w->edge_acc.touched_len;
    if (sym->edge_count > 0) {
        sym->edges = (SymEdge *)arena_alloc(&w->graph->arena,
                                            sizeof(SymEdge) * sym->edge_count,
                                            sizeof(uint32_t));
        for (i = 0; i < sym->edge_count; i++) {
            uint32_t tid = w->edge_acc.touched[i];
            sym->edges[i].target_sym = tid;
            sym->edges[i].flags = w->edge_acc.flags[tid];
            graph_mark_referenced(w->graph, tid);
        }
    }
    edge_acc_clear(&w->edge_acc);
    return true;
}

bool olean_walk_regions(OleanWalker *w, const RegionSet *rs, const char *mod_name,
                        const char *display_path, ModuleRecord **out_mod) {
    ResolvedObj md;
    const uint8_t *md_sb;
    size_t md_sb_len = 0;
    bool has_mod_sys_layout;
    const uint8_t *imp_arr = NULL;
    uint64_t imp_len = 0;
    const uint8_t *consts_arr = NULL;
    uint64_t consts_len = 0;
    const uint8_t *extra_arr = NULL;
    uint64_t extra_len = 0;
    uint32_t target_idx;
    ModuleRecord *mod;
    uint32_t mod_sym;
    bool has_exported_map = false;
    uint64_t i;

    w->err[0] = '\0';
    if (rs->part_count == 0) {
        set_err(w->err, sizeof(w->err), "empty RegionSet");
        return false;
    }

    ptr_sym_cache_clear(&w->name_cache);
    walker_exp_clear(w);

    /* If multi-part module, index exported part (parts[0]) constant kinds first. */
    if (rs->part_count > 1) {
        ResolvedObj exp_md;
        const uint8_t *exp_cnames = NULL;
        uint64_t exp_cnames_len = 0;
        const uint8_t *exp_consts = NULL;
        uint64_t exp_consts_len = 0;

        if (!resolve_ctor(rs, rs->parts[0].root_ptr, &exp_md, w->err, sizeof(w->err))) {
            return false;
        }
        if (exp_md.tag != 0 || exp_md.other < 5) {
            set_err(w->err, sizeof(w->err), "invalid exported ModuleData root constructor");
            return false;
        }
        if (!resolve_array(rs, ctor_obj(&exp_md, 1), &exp_cnames, &exp_cnames_len,
                           w->err, sizeof(w->err)) ||
            !resolve_array(rs, ctor_obj(&exp_md, 2), &exp_consts, &exp_consts_len,
                           w->err, sizeof(w->err))) {
            return false;
        }
        if (exp_cnames_len != exp_consts_len) {
            set_err(w->err, sizeof(w->err), "exported ModuleData constNames/constants mismatch");
            return false;
        }
        for (i = 0; i < exp_consts_len; i++) {
            uint32_t csym;
            ResolvedObj ci;
            if (!decode_name_sym(w, rs, rd_u64_le(exp_cnames + i * 8u), &csym)) {
                return false;
            }
            if (!resolve_ctor(rs, rd_u64_le(exp_consts + i * 8u), &ci, w->err, sizeof(w->err))) {
                return false;
            }
            if (ci.tag > CONST_RECURSOR) {
                set_err(w->err, sizeof(w->err), "invalid exported ConstantInfo tag");
                return false;
            }
            walker_exp_set(w, csym, (uint8_t)(ci.tag + 1u));
        }
        has_exported_map = true;
    }

    target_idx = rs->part_count - 1u;
    if (!resolve_ctor(rs, rs->parts[target_idx].root_ptr, &md, w->err, sizeof(w->err))) {
        return false;
    }
    if (md.tag != 0 || md.other < 5) {
        snprintf(w->err, sizeof(w->err), "invalid ModuleData root (tag=%u, nobjs=%u)",
                 (unsigned)md.tag, (unsigned)md.other);
        return false;
    }
    md_sb = ctor_scalars(&md, &md_sb_len);
    has_mod_sys_layout = (md_sb_len >= 1);

    if (!resolve_array(rs, ctor_obj(&md, 0), &imp_arr, &imp_len, w->err, sizeof(w->err)) ||
        !resolve_array(rs, ctor_obj(&md, 2), &consts_arr, &consts_len, w->err, sizeof(w->err)) ||
        !resolve_array(rs, ctor_obj(&md, 3), &extra_arr, &extra_len, w->err, sizeof(w->err))) {
        return false;
    }

    mod_sym = graph_intern_cstr(w->graph, mod_name);
    mod = graph_add_module(w->graph);
    mod->name_sym = mod_sym;
    mod->path = arena_strdup(&w->graph->arena, display_path ? display_path : mod_name);
    mod->header = rs->parts[0].header;
    mod->is_module = has_mod_sys_layout ? (md_sb[0] != 0) : false;
    mod->part_count = rs->part_count;
    for (i = 0; i < rs->part_count; i++) {
        const char *pp = rs->parts[i].path ? rs->parts[i].path : display_path;
        mod->parts[i] = arena_strdup(&w->graph->arena, pp ? pp : mod_name);
    }

    /* Decode imports. */
    mod->import_count = (uint32_t)imp_len;
    if (imp_len > 0) {
        mod->imports = (ImportRecord *)arena_alloc(&w->graph->arena,
                                                   sizeof(ImportRecord) * (size_t)imp_len,
                                                   sizeof(uint32_t));
        for (i = 0; i < imp_len; i++) {
            ResolvedObj imp;
            const uint8_t *isb;
            size_t isb_len = 0;
            uint32_t isym;
            ImportRecord *rec = &mod->imports[i];

            if (!resolve_ctor(rs, rd_u64_le(imp_arr + i * 8u), &imp, w->err, sizeof(w->err))) {
                return false;
            }
            if (imp.other < 1) {
                set_err(w->err, sizeof(w->err), "Import ctor has 0 object fields");
                return false;
            }
            if (!decode_name_sym(w, rs, ctor_obj(&imp, 0), &isym)) {
                return false;
            }
            isb = ctor_scalars(&imp, &isb_len);
            memset(rec, 0, sizeof(*rec));
            rec->module_sym = isym;
            if (has_mod_sys_layout && isb_len >= 3) {
                rec->import_all = (isb[0] != 0);
                rec->is_exported = (isb[1] != 0);
                rec->is_meta = (isb[2] != 0);
                rec->runtime_only = false;
                rec->legacy_import = false;
            } else {
                rec->import_all = false;
                rec->is_exported = true;
                rec->is_meta = false;
                rec->runtime_only = (isb_len >= 1) ? (isb[0] != 0) : false;
                rec->legacy_import = true;
            }
        }
    }

    /* Decode extraConstNames. */
    mod->extra_const_count = (uint32_t)extra_len;
    if (extra_len > 0) {
        mod->extra_consts = (uint32_t *)arena_alloc(&w->graph->arena,
                                                    sizeof(uint32_t) * (size_t)extra_len,
                                                    sizeof(uint32_t));
        for (i = 0; i < extra_len; i++) {
            if (!decode_name_sym(w, rs, rd_u64_le(extra_arr + i * 8u), &mod->extra_consts[i])) {
                return false;
            }
        }
    }

    /* Walk all ConstantInfo entries in target tier. */
    mod->symbol_count = (uint32_t)consts_len;
    for (i = 0; i < consts_len; i++) {
        if (!walk_constant_info(w, rs, rd_u64_le(consts_arr + i * 8u), mod_sym,
                                has_exported_map, false)) {
            return false;
        }
    }

    /* Belt-and-suspenders: if an exported constant did not appear in target part, include it. */
    if (has_exported_map && w->exp_touched_len > 0) {
        ResolvedObj exp_md;
        const uint8_t *exp_cnames = NULL;
        uint64_t exp_cnames_len = 0;
        const uint8_t *exp_consts = NULL;
        uint64_t exp_consts_len = 0;

        if (resolve_ctor(rs, rs->parts[0].root_ptr, &exp_md, w->err, sizeof(w->err)) &&
            resolve_array(rs, ctor_obj(&exp_md, 1), &exp_cnames, &exp_cnames_len,
                          w->err, sizeof(w->err)) &&
            resolve_array(rs, ctor_obj(&exp_md, 2), &exp_consts, &exp_consts_len,
                          w->err, sizeof(w->err))) {
            for (i = 0; i < exp_consts_len; i++) {
                uint32_t csym;
                if (!decode_name_sym(w, rs, rd_u64_le(exp_cnames + i * 8u), &csym)) {
                    return false;
                }
                if ((w->graph->sym_state[csym] & 1u) == 0u) {
                    if (!walk_constant_info(w, rs, rd_u64_le(exp_consts + i * 8u), mod_sym,
                                            false, true)) {
                        return false;
                    }
                    mod->symbol_count++;
                }
            }
        }
    }

    if (out_mod) {
        *out_mod = mod;
    }
    return true;
}

bool olean_walk_file(OleanWalker *w, const char *olean_path, const char *mod_name,
                     ModuleRecord **out_mod) {
    RegionSet rs;
    bool ok;

    if (!olean_load_module_files(olean_path, w->level, &rs, w->err, sizeof(w->err))) {
        return false;
    }
    ok = olean_walk_regions(w, &rs, mod_name, olean_path, out_mod);
    olean_free_regions(&rs);
    return ok;
}
