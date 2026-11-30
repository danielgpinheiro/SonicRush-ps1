/* P02 census stub: declarations only, so the R3000 code-size census can compile the gameplay modules
 * that include <stdlib.h>. The real PS1 libc comes from psyqo/psxlibc in the P03 build. */
#ifndef CENSUS_STDLIB_H
#define CENSUS_STDLIB_H
#include <stddef.h>
void *malloc(size_t);
void free(void *);
void *realloc(void *, size_t);
void *calloc(size_t, size_t);
int abs(int);
long labs(long);
int atoi(const char *);
long strtol(const char *, char **, int);
void qsort(void *, size_t, size_t, int (*)(const void *, const void *));
void exit(int);
char *getenv(const char *);
int rand(void);
void srand(unsigned);
#endif
