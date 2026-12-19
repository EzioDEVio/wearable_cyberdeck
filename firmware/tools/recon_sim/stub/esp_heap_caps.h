#ifndef ESP_HEAP_CAPS_STUB_H
#define ESP_HEAP_CAPS_STUB_H
#include <stdlib.h>
#define MALLOC_CAP_SPIRAM  (1<<0)
#define MALLOC_CAP_8BIT    (1<<1)
#define MALLOC_CAP_INTERNAL (1<<2)
static inline void *heap_caps_malloc(size_t sz, unsigned caps){ (void)caps; return malloc(sz); }
static inline void  heap_caps_free(void *p){ free(p); }
#endif
