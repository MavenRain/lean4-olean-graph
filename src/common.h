#ifndef OLEAN_GRAPH_COMMON_H
#define OLEAN_GRAPH_COMMON_H

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <inttypes.h>
#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define OLEAN_GRAPH_VERSION "0.1.0"
#define OLEAN_GRAPH_SCHEMA_VERSION 1

/* Die cleanly on unrecoverable OOM. */
void *xmalloc(size_t n);
void *xcalloc(size_t nmemb, size_t size);
void *xrealloc(void *ptr, size_t n);

/* Bump allocator backed by 1 MiB slabs for strings and small records. */
typedef struct ArenaSlab {
    struct ArenaSlab *next;
    size_t used;
    size_t cap;
    uint8_t data[1];
} ArenaSlab;

typedef struct Arena {
    ArenaSlab *head;
    size_t default_slab_cap;
} Arena;

void arena_init(Arena *a, size_t slab_cap);
void arena_free(Arena *a);
void *arena_alloc(Arena *a, size_t size, size_t align);
char *arena_strndup(Arena *a, const char *s, size_t len);
char *arena_strdup(Arena *a, const char *s);

/* Growable byte buffer (always NUL-terminated when used for strings). */
typedef struct ByteBuf {
    char *data;
    size_t len;
    size_t cap;
} ByteBuf;

void buf_init(ByteBuf *b);
void buf_free(ByteBuf *b);
void buf_clear(ByteBuf *b);
void buf_reserve(ByteBuf *b, size_t extra);
void buf_push_byte(ByteBuf *b, char c);
void buf_push_mem(ByteBuf *b, const void *src, size_t n);
void buf_push_str(ByteBuf *b, const char *s);
void buf_push_u64(ByteBuf *b, uint64_t v);

/* Little-endian unaligned readers. */
static inline uint16_t rd_u16_le(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static inline uint32_t rd_u32_le(const uint8_t *p) {
    return (uint32_t)p[0]
        | ((uint32_t)p[1] << 8)
        | ((uint32_t)p[2] << 16)
        | ((uint32_t)p[3] << 24);
}

static inline int32_t rd_i32_le(const uint8_t *p) {
    return (int32_t)rd_u32_le(p);
}

static inline uint64_t rd_u64_le(const uint8_t *p) {
    return (uint64_t)p[0]
        | ((uint64_t)p[1] << 8)
        | ((uint64_t)p[2] << 16)
        | ((uint64_t)p[3] << 24)
        | ((uint64_t)p[4] << 32)
        | ((uint64_t)p[5] << 40)
        | ((uint64_t)p[6] << 48)
        | ((uint64_t)p[7] << 56);
}

/* FNV-1a 64-bit hash helpers. */
static inline uint64_t hash_bytes_fnv1a(const void *data, size_t len) {
    const uint8_t *p = (const uint8_t *)data;
    uint64_t h = UINT64_C(14695981039346656037);
    size_t i;
    for (i = 0; i < len; i++) {
        h ^= (uint64_t)p[i];
        h *= UINT64_C(1099511628211);
    }
    return h;
}

static inline uint64_t hash_u64_mix(uint64_t x) {
    x ^= x >> 30;
    x *= UINT64_C(0xbf58476d1ce4e5b9);
    x ^= x >> 27;
    x *= UINT64_C(0x94d049bb133111eb);
    x ^= x >> 31;
    return x;
}

#endif
