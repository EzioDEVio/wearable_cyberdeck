#include <string.h>
#include "pb.h"

void pb_reader_init(pb_reader_t *r, const uint8_t *buf, size_t len)
{
    r->p = buf;
    r->end = buf + len;
    r->err = false;
}

static bool rd_varint(pb_reader_t *r, uint64_t *out)
{
    uint64_t v = 0;
    for (int shift = 0; shift < 64; shift += 7) {
        if (r->p >= r->end) {
            r->err = true;
            return false;
        }
        uint8_t b = *r->p++;
        v |= (uint64_t)(b & 0x7F) << shift;
        if (!(b & 0x80)) {
            *out = v;
            return true;
        }
    }
    r->err = true;
    return false;
}

bool pb_next(pb_reader_t *r, pb_field_t *f)
{
    if (r->err || r->p >= r->end) {
        return false;
    }
    uint64_t key;
    if (!rd_varint(r, &key)) {
        return false;
    }
    f->field = (uint32_t)(key >> 3);
    f->wt = key & 7;
    f->v = 0;
    f->data = NULL;
    f->len = 0;
    switch (f->wt) {
    case PB_VARINT:
        return rd_varint(r, &f->v);
    case PB_I64:
        if (r->end - r->p < 8) {
            r->err = true;
            return false;
        }
        memcpy(&f->v, r->p, 8);
        r->p += 8;
        return true;
    case PB_I32: {
        if (r->end - r->p < 4) {
            r->err = true;
            return false;
        }
        uint32_t u;
        memcpy(&u, r->p, 4);
        f->v = u;
        r->p += 4;
        return true;
    }
    case PB_LEN: {
        uint64_t l;
        if (!rd_varint(r, &l) || (uint64_t)(r->end - r->p) < l) {
            r->err = true;
            return false;
        }
        f->data = r->p;
        f->len = (size_t)l;
        r->p += l;
        return true;
    }
    default:
        r->err = true;
        return false;
    }
}

void pb_writer_init(pb_writer_t *w, uint8_t *buf, size_t cap)
{
    w->buf = buf;
    w->cap = cap;
    w->len = 0;
    w->err = false;
}

static void wr_byte(pb_writer_t *w, uint8_t b)
{
    if (w->len >= w->cap) {
        w->err = true;
        return;
    }
    w->buf[w->len++] = b;
}

static void wr_varint(pb_writer_t *w, uint64_t v)
{
    do {
        uint8_t b = v & 0x7F;
        v >>= 7;
        wr_byte(w, b | (v ? 0x80 : 0));
    } while (v);
}

void pb_put_varint_field(pb_writer_t *w, uint32_t field, uint64_t v)
{
    wr_varint(w, ((uint64_t)field << 3) | PB_VARINT);
    wr_varint(w, v);
}

void pb_put_fixed32_field(pb_writer_t *w, uint32_t field, uint32_t v)
{
    wr_varint(w, ((uint64_t)field << 3) | PB_I32);
    for (int i = 0; i < 4; i++) {
        wr_byte(w, (v >> (8 * i)) & 0xFF);
    }
}

void pb_put_bytes_field(pb_writer_t *w, uint32_t field, const void *data, size_t len)
{
    wr_varint(w, ((uint64_t)field << 3) | PB_LEN);
    wr_varint(w, len);
    if (w->len + len > w->cap) {
        w->err = true;
        return;
    }
    if (len) {
        memcpy(w->buf + w->len, data, len);
    }
    w->len += len;
}
