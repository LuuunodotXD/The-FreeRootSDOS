#ifndef DEFLATE_H
#define DEFLATE_H
#include <stdint.h>
#include "inflate.h"

// Compresses src[0..n) into a gzip stream (RFC 1952), delivered in pieces to 'sink'.
//   level: 0 = stored only, 1 = fastest ... 9 = best (6 is a good default; negative = default)
//   name:  original file name stored in the header (may be NULL)
// Needs about 180 KB of heap while it runs. Returns INF_OK or INF_ENOMEM / INF_ESINK.
int gzip_compress(const uint8_t *src, uint32_t n, int level, const char *name,
                  inf_sink_fn sink, void *ud, uint32_t *outlen);

// Same thing, but a bare deflate stream (RFC 1951) without the gzip wrapper, as stored inside .zip files.
int deflate_raw(const uint8_t *src, uint32_t n, int level, inf_sink_fn sink, void *ud, uint32_t *outlen);

#endif
