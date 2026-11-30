/* P01 host build (macOS): the engine sources include <malloc.h> and call glibc's memalign().
 * <stdlib.h> has malloc/free/calloc/realloc and posix_memalign; memalign is expressed with it here. */
#include <stdlib.h>

static inline void *memalign(size_t alignment, size_t size) {
    void *p = NULL;
    if (posix_memalign(&p, alignment, size) != 0) return NULL;
    return p;
}
