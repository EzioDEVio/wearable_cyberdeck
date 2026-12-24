/* Minimal protobuf reader/writer - just enough for the Meshtastic serial API */
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

enum { PB_VARINT = 0, PB_I64 = 1, PB_LEN = 2, PB_I32 = 5 };

typedef struct {
    const uint8_t *p;
    const uint8_t *end;
    bool err;
} pb_reader_t;

typedef struct {
    uint32_t field;
    uint8_t  wt;
    uint64_t v;              /* varint / fixed value */
    const uint8_t *data;     /* PB_LEN payload */
    size_t   len;
} pb_field_t;

void     pb_reader_init(pb_reader_t *r, const uint8_t *buf, size_t len);
/* Read next field; returns false at end or on error */
bool     pb_next(pb_reader_t *r, pb_field_t *f);
static inline float pb_as_float(const pb_field_t *f)
{
    union {
        uint32_t u;
        float f;
    } c = {.u = (uint32_t)f->v};
    return c.f;
}
static inline int32_t pb_as_sint32(const pb_field_t *f)
{
    uint32_t n = (uint32_t)f->v;
    return (int32_t)((n >> 1) ^ (uint32_t)(-(int32_t)(n & 1)));
}

typedef struct {
    uint8_t *buf;
    size_t   cap;
    size_t   len;
    bool     err;
} pb_writer_t;

void pb_writer_init(pb_writer_t *w, uint8_t *buf, size_t cap);
void pb_put_varint_field(pb_writer_t *w, uint32_t field, uint64_t v);
void pb_put_fixed32_field(pb_writer_t *w, uint32_t field, uint32_t v);
void pb_put_bytes_field(pb_writer_t *w, uint32_t field, const void *data, size_t len);
