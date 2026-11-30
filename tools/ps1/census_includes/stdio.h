/* P02 census stub: the host-debug logging the modules still contain (printf/fopen) must compile for the
 * size census; the PS1 build routes these through its own debug output, never the C library. */
#ifndef CENSUS_STDIO_H
#define CENSUS_STDIO_H
#include <stddef.h>
#include <stdarg.h>
typedef struct FILE FILE;
extern FILE *stdout, *stderr, *stdin;
int printf(const char *, ...);
int fprintf(FILE *, const char *, ...);
int snprintf(char *, size_t, const char *, ...);
int vsnprintf(char *, size_t, const char *, va_list);
int sprintf(char *, const char *, ...);
FILE *fopen(const char *, const char *);
int fclose(FILE *);
size_t fread(void *, size_t, size_t, FILE *);
size_t fwrite(const void *, size_t, size_t, FILE *);
char *fgets(char *, int, FILE *);
int fseek(FILE *, long, int);
long ftell(FILE *);
void rewind(FILE *);
int puts(const char *);
int putchar(int);
#define NULL ((void *)0)
#define SEEK_SET 0
#define SEEK_CUR 1
#define SEEK_END 2
#endif
