/* Freestanding stdio.h shim for portable Dreamcast C99 game sources on PS1 (backed by psyqo/xprintf.h). */
#pragma once
#include <stddef.h>
#include "psyqo/xprintf.h"

#ifndef stderr
#define stderr ((void *)0)
#endif
#ifndef stdout
#define stdout ((void *)0)
#endif
#define fprintf(stream, ...) ((void)(stream), printf(__VA_ARGS__))
