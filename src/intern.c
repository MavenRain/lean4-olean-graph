#include "intern.h"

static uint32_t next_pow2_u32(uint32_t v) {
    uint32_t p = 16;
    while (p < v && p < (UINT32_C(1) << 31)) {
        p <<= 1;
    }
    return p;
}

static void intern_rehash(StrIntern *it, uint32_t new_bcap) {
    uint32_t *nb = (uint32_t *)xmalloc(sizeof(uint32_t) * new_bcap);
    uint32_t mask = new_bcap - 1;
    uint32_t i;

    for (i = 0; i < new_bcap; i++) {
        nb[i] = SYM_ID_NONE;
    }
    for (i = 0; i < it->count; i++) {
        uint32_t slot = (uint32_t)(it->hashes[i] & mask);
        while (nb[slot] != SYM_ID_NONE) {
            slot = (slot + 1) & mask;
        }
        nb[slot] = i;
    }
    free(it->buckets);
    it->buckets = nb;
    it->bucket_cap = new_bcap;
}

void intern_init(StrIntern *it, Arena *arena, uint32_t init_cap) {
    uint32_t cap = init_cap ? init_cap : 1024;
    uint32_t bcap = next_pow2_u32(cap * 2);
    uint32_t i;

    it->arena = arena;
    it->strings = (char **)xmalloc(sizeof(char *) * cap);
    it->lens = (uint32_t *)xmalloc(sizeof(uint32_t) * cap);
    it->hashes = (uint64_t *)xmalloc(sizeof(uint64_t) * cap);
    it->count = 0;
    it->cap = cap;

    it->buckets = (uint32_t *)xmalloc(sizeof(uint32_t) * bcap);
    it->bucket_cap = bcap;
    for (i = 0; i < bcap; i++) {
        it->buckets[i] = SYM_ID_NONE;
    }
}

void intern_free(StrIntern *it) {
    free(it->strings);
    free(it->lens);
    free(it->hashes);
    free(it->buckets);
    memset(it, 0, sizeof(*it));
}

uint32_t intern_find(const StrIntern *it, const char *s, size_t len) {
    uint64_t h = hash_bytes_fnv1a(s, len);
    uint32_t mask = it->bucket_cap - 1;
    uint32_t slot = (uint32_t)(h & mask);

    for (;;) {
        uint32_t id = it->buckets[slot];
        if (id == SYM_ID_NONE) {
            return SYM_ID_NONE;
        }
        if (it->hashes[id] == h && it->lens[id] == (uint32_t)len &&
            (len == 0 || memcmp(it->strings[id], s, len) == 0)) {
            return id;
        }
        slot = (slot + 1) & mask;
    }
}

uint32_t intern_get_or_add(StrIntern *it, const char *s, size_t len) {
    uint64_t h = hash_bytes_fnv1a(s, len);
    uint32_t mask;
    uint32_t slot;
    uint32_t id;

    if ((uint64_t)(it->count + 1) * 10 >= (uint64_t)it->bucket_cap * 6) {
        intern_rehash(it, it->bucket_cap * 2);
    }

    mask = it->bucket_cap - 1;
    slot = (uint32_t)(h & mask);
    for (;;) {
        id = it->buckets[slot];
        if (id == SYM_ID_NONE) {
            break;
        }
        if (it->hashes[id] == h && it->lens[id] == (uint32_t)len &&
            (len == 0 || memcmp(it->strings[id], s, len) == 0)) {
            return id;
        }
        slot = (slot + 1) & mask;
    }

    if (it->count == it->cap) {
        uint32_t ncap = it->cap * 2;
        it->strings = (char **)xrealloc(it->strings, sizeof(char *) * ncap);
        it->lens = (uint32_t *)xrealloc(it->lens, sizeof(uint32_t) * ncap);
        it->hashes = (uint64_t *)xrealloc(it->hashes, sizeof(uint64_t) * ncap);
        it->cap = ncap;
    }

    id = it->count++;
    it->strings[id] = arena_strndup(it->arena, s, len);
    it->lens[id] = (uint32_t)len;
    it->hashes[id] = h;
    it->buckets[slot] = id;
    return id;
}

/* PtrSymCache */
static void ptr_sym_cache_push_touched(PtrSymCache *c, uint32_t slot) {
    if (c->touched_len == c->touched_cap) {
        uint32_t ncap = c->touched_cap ? c->touched_cap * 2 : 256;
        c->touched = (uint32_t *)xrealloc(c->touched, sizeof(uint32_t) * ncap);
        c->touched_cap = ncap;
    }
    c->touched[c->touched_len++] = slot;
}

static void ptr_sym_cache_grow(PtrSymCache *c, uint32_t new_cap) {
    PtrSymEntry *ne = (PtrSymEntry *)xcalloc(new_cap, sizeof(PtrSymEntry));
    uint32_t mask = new_cap - 1;
    uint32_t i;

    c->touched_len = 0;
    for (i = 0; i < c->cap; i++) {
        if (c->entries[i].used) {
            uint32_t slot = (uint32_t)(hash_u64_mix(c->entries[i].key) & mask);
            while (ne[slot].used) {
                slot = (slot + 1) & mask;
            }
            ne[slot] = c->entries[i];
            ptr_sym_cache_push_touched(c, slot);
        }
    }
    free(c->entries);
    c->entries = ne;
    c->cap = new_cap;
}

void ptr_sym_cache_init(PtrSymCache *c, uint32_t init_cap) {
    uint32_t cap = next_pow2_u32(init_cap ? init_cap : 1024);
    c->entries = (PtrSymEntry *)xcalloc(cap, sizeof(PtrSymEntry));
    c->cap = cap;
    c->count = 0;
    c->touched = NULL;
    c->touched_len = 0;
    c->touched_cap = 0;
}

void ptr_sym_cache_free(PtrSymCache *c) {
    free(c->entries);
    free(c->touched);
    memset(c, 0, sizeof(*c));
}

void ptr_sym_cache_clear(PtrSymCache *c) {
    uint32_t i;
    for (i = 0; i < c->touched_len; i++) {
        c->entries[c->touched[i]].used = 0;
    }
    c->touched_len = 0;
    c->count = 0;
}

bool ptr_sym_cache_get(const PtrSymCache *c, uint64_t key, uint32_t *out_val) {
    uint32_t mask = c->cap - 1;
    uint32_t slot = (uint32_t)(hash_u64_mix(key) & mask);
    for (;;) {
        if (!c->entries[slot].used) {
            return false;
        }
        if (c->entries[slot].key == key) {
            *out_val = c->entries[slot].val;
            return true;
        }
        slot = (slot + 1) & mask;
    }
}

void ptr_sym_cache_put(PtrSymCache *c, uint64_t key, uint32_t val) {
    uint32_t mask;
    uint32_t slot;

    if ((uint64_t)(c->count + 1) * 10 >= (uint64_t)c->cap * 6) {
        ptr_sym_cache_grow(c, c->cap * 2);
    }

    mask = c->cap - 1;
    slot = (uint32_t)(hash_u64_mix(key) & mask);
    for (;;) {
        if (!c->entries[slot].used) {
            c->entries[slot].key = key;
            c->entries[slot].val = val;
            c->entries[slot].used = 1;
            c->count++;
            ptr_sym_cache_push_touched(c, slot);
            return;
        }
        if (c->entries[slot].key == key) {
            c->entries[slot].val = val;
            return;
        }
        slot = (slot + 1) & mask;
    }
}

/* PtrVisitMap */
static void ptr_visit_push_touched(PtrVisitMap *m, uint32_t slot) {
    if (m->touched_len == m->touched_cap) {
        uint32_t ncap = m->touched_cap ? m->touched_cap * 2 : 256;
        m->touched = (uint32_t *)xrealloc(m->touched, sizeof(uint32_t) * ncap);
        m->touched_cap = ncap;
    }
    m->touched[m->touched_len++] = slot;
}

static void ptr_visit_grow(PtrVisitMap *m, uint32_t new_cap) {
    PtrVisitEntry *ne = (PtrVisitEntry *)xcalloc(new_cap, sizeof(PtrVisitEntry));
    uint32_t mask = new_cap - 1;
    uint32_t i;

    m->touched_len = 0;
    for (i = 0; i < m->cap; i++) {
        if (m->entries[i].used) {
            uint32_t slot = (uint32_t)(hash_u64_mix(m->entries[i].key) & mask);
            while (ne[slot].used) {
                slot = (slot + 1) & mask;
            }
            ne[slot] = m->entries[i];
            ptr_visit_push_touched(m, slot);
        }
    }
    free(m->entries);
    m->entries = ne;
    m->cap = new_cap;
}

void ptr_visit_init(PtrVisitMap *m, uint32_t init_cap) {
    uint32_t cap = next_pow2_u32(init_cap ? init_cap : 1024);
    m->entries = (PtrVisitEntry *)xcalloc(cap, sizeof(PtrVisitEntry));
    m->cap = cap;
    m->count = 0;
    m->touched = NULL;
    m->touched_len = 0;
    m->touched_cap = 0;
}

void ptr_visit_free(PtrVisitMap *m) {
    free(m->entries);
    free(m->touched);
    memset(m, 0, sizeof(*m));
}

void ptr_visit_clear(PtrVisitMap *m) {
    uint32_t i;
    for (i = 0; i < m->touched_len; i++) {
        m->entries[m->touched[i]].used = 0;
    }
    m->touched_len = 0;
    m->count = 0;
}

bool ptr_visit_mark(PtrVisitMap *m, uint64_t key, uint8_t bit) {
    uint32_t mask;
    uint32_t slot;

    if ((uint64_t)(m->count + 1) * 10 >= (uint64_t)m->cap * 6) {
        ptr_visit_grow(m, m->cap * 2);
    }

    mask = m->cap - 1;
    slot = (uint32_t)(hash_u64_mix(key) & mask);
    for (;;) {
        if (!m->entries[slot].used) {
            m->entries[slot].key = key;
            m->entries[slot].mask = bit;
            m->entries[slot].used = 1;
            m->count++;
            ptr_visit_push_touched(m, slot);
            return true;
        }
        if (m->entries[slot].key == key) {
            if (m->entries[slot].mask & bit) {
                return false;
            }
            m->entries[slot].mask |= bit;
            return true;
        }
        slot = (slot + 1) & mask;
    }
}

/* EdgeAcc */
void edge_acc_init(EdgeAcc *acc, uint32_t init_cap) {
    uint32_t cap = init_cap ? init_cap : 1024;
    acc->flags = (uint32_t *)xcalloc(cap, sizeof(uint32_t));
    acc->flags_cap = cap;
    acc->touched = NULL;
    acc->touched_len = 0;
    acc->touched_cap = 0;
}

void edge_acc_free(EdgeAcc *acc) {
    free(acc->flags);
    free(acc->touched);
    memset(acc, 0, sizeof(*acc));
}

void edge_acc_add(EdgeAcc *acc, uint32_t sym_id, uint32_t flag_bits) {
    if (sym_id >= acc->flags_cap) {
        uint32_t ncap = acc->flags_cap ? acc->flags_cap : 1024;
        while (ncap <= sym_id) {
            ncap *= 2;
        }
        acc->flags = (uint32_t *)xrealloc(acc->flags, sizeof(uint32_t) * ncap);
        memset(acc->flags + acc->flags_cap, 0, sizeof(uint32_t) * (ncap - acc->flags_cap));
        acc->flags_cap = ncap;
    }
    if (acc->flags[sym_id] == 0) {
        if (acc->touched_len == acc->touched_cap) {
            uint32_t ncap = acc->touched_cap ? acc->touched_cap * 2 : 128;
            acc->touched = (uint32_t *)xrealloc(acc->touched, sizeof(uint32_t) * ncap);
            acc->touched_cap = ncap;
        }
        acc->touched[acc->touched_len++] = sym_id;
    }
    acc->flags[sym_id] |= flag_bits;
}

void edge_acc_clear(EdgeAcc *acc) {
    uint32_t i;
    for (i = 0; i < acc->touched_len; i++) {
        acc->flags[acc->touched[i]] = 0;
    }
    acc->touched_len = 0;
}
