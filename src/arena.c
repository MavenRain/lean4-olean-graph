#include "common.h"

void *xmalloc(size_t n) {
    void *p = malloc(n ? n : 1);
    if (!p) {
        fprintf(stderr, "olean-graph: out of memory allocating %zu bytes\n", n);
        exit(2);
    }
    return p;
}

void *xcalloc(size_t nmemb, size_t size) {
    void *p = calloc(nmemb ? nmemb : 1, size ? size : 1);
    if (!p) {
        fprintf(stderr, "olean-graph: out of memory allocating %zu * %zu bytes\n", nmemb, size);
        exit(2);
    }
    return p;
}

void *xrealloc(void *ptr, size_t n) {
    void *p = realloc(ptr, n ? n : 1);
    if (!p) {
        fprintf(stderr, "olean-graph: out of memory reallocating %zu bytes\n", n);
        exit(2);
    }
    return p;
}

void arena_init(Arena *a, size_t slab_cap) {
    a->head = NULL;
    a->default_slab_cap = slab_cap ? slab_cap : (1024u * 1024u);
}

void arena_free(Arena *a) {
    ArenaSlab *s = a->head;
    while (s) {
        ArenaSlab *next = s->next;
        free(s);
        s = next;
    }
    a->head = NULL;
}

void *arena_alloc(Arena *a, size_t size, size_t align) {
    size_t mask;
    size_t aligned;
    ArenaSlab *s;

    if (align == 0) {
        align = 1;
    }
    mask = align - 1;

    if (a->head) {
        aligned = (a->head->used + mask) & ~mask;
        if (aligned <= a->head->cap && size <= a->head->cap - aligned) {
            void *p = a->head->data + aligned;
            a->head->used = aligned + size;
            return p;
        }
    }

    {
        size_t cap = a->default_slab_cap;
        if (size + align > cap) {
            cap = size + align;
        }
        s = (ArenaSlab *)xmalloc(sizeof(ArenaSlab) + cap);
        s->next = a->head;
        s->used = 0;
        s->cap = cap;
        a->head = s;
        aligned = (s->used + mask) & ~mask;
        s->used = aligned + size;
        return s->data + aligned;
    }
}

char *arena_strndup(Arena *a, const char *s, size_t len) {
    char *dst = (char *)arena_alloc(a, len + 1, 1);
    if (len > 0) {
        memcpy(dst, s, len);
    }
    dst[len] = '\0';
    return dst;
}

char *arena_strdup(Arena *a, const char *s) {
    return arena_strndup(a, s, strlen(s));
}

void buf_init(ByteBuf *b) {
    b->data = NULL;
    b->len = 0;
    b->cap = 0;
}

void buf_free(ByteBuf *b) {
    free(b->data);
    b->data = NULL;
    b->len = 0;
    b->cap = 0;
}

void buf_clear(ByteBuf *b) {
    b->len = 0;
    if (b->data) {
        b->data[0] = '\0';
    }
}

void buf_reserve(ByteBuf *b, size_t extra) {
    size_t need = b->len + extra + 1;
    if (need <= b->cap) {
        return;
    }
    size_t ncap = b->cap ? b->cap * 2 : 256;
    while (ncap < need) {
        ncap *= 2;
    }
    b->data = (char *)xrealloc(b->data, ncap);
    b->cap = ncap;
}

void buf_push_byte(ByteBuf *b, char c) {
    buf_reserve(b, 1);
    b->data[b->len++] = c;
    b->data[b->len] = '\0';
}

void buf_push_mem(ByteBuf *b, const void *src, size_t n) {
    if (n == 0) {
        return;
    }
    buf_reserve(b, n);
    memcpy(b->data + b->len, src, n);
    b->len += n;
    b->data[b->len] = '\0';
}

void buf_push_str(ByteBuf *b, const char *s) {
    buf_push_mem(b, s, strlen(s));
}

void buf_push_u64(ByteBuf *b, uint64_t v) {
    char tmp[32];
    int n = snprintf(tmp, sizeof(tmp), "%" PRIu64, v);
    if (n > 0) {
        buf_push_mem(b, tmp, (size_t)n);
    }
}
