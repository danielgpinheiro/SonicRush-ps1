/* Freestanding stdlib.h shim for portable Dreamcast C99 game sources on PS1 (backed by psyqo/nugget allocator). */
#pragma once
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

void *malloc(size_t size);
void *calloc(size_t nmemb, size_t size);
void *realloc(void *ptr, size_t size);
void free(void *ptr);
int abs(int x);
void qsort(void *base, size_t nmemb, size_t size, int (*compar)(const void *, const void *));
static inline char *getenv(const char *name) { (void)name; return NULL; }
static inline long strtol(const char *s, char **end, int base) {
    (void)base;
    if (end) *end = (char *)s;
    return 0;
}

#ifdef __cplusplus
}
#endif
