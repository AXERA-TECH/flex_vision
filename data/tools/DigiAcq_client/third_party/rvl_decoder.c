/*
 * RVL codec decoder (Wilson 2017), byte-compatible with msp/sample/uvc/rvl.c.
 *
 * Copied verbatim from python_ref/rvl_decoder.c.  The only change is the
 * RVL_API macro: it used to be hard-wired to __declspec(dllexport), which is
 * meaningless (and noisy) when the file is compiled into an executable, so it
 * can now be overridden from the build system.
 */
#include <stddef.h>
#include <stdint.h>

#if !defined(RVL_API)
#  if defined(_WIN32) && defined(RVL_BUILD_DLL)
#    define RVL_API __declspec(dllexport)
#  else
#    define RVL_API
#  endif
#endif

typedef struct {
    const uint8_t* data;
    size_t size;
    size_t pos;
    uint32_t word;
    int nibbles;
} decoder_t;

static int read_vle(decoder_t* d, uint32_t* value) {
    uint32_t nibble;
    uint32_t result = 0;
    int bits = 29;
    do {
        if (d->nibbles == 0) {
            if (d->pos + 4 > d->size) return 0;
            d->word = (uint32_t)d->data[d->pos] | ((uint32_t)d->data[d->pos + 1] << 8) |
                      ((uint32_t)d->data[d->pos + 2] << 16) | ((uint32_t)d->data[d->pos + 3] << 24);
            d->pos += 4;
            d->nibbles = 8;
        }
        nibble = d->word & 0xf0000000u;
        result |= ((nibble << 1) & UINT32_MAX) >> bits;
        d->word <<= 4;
        --d->nibbles;
        bits -= 3;
        if (bits < 0) return 0;
    } while (nibble & 0x80000000u);
    *value = result;
    return 1;
}

RVL_API int rvl_decompress_bounded(const uint8_t* src, size_t src_size, uint16_t* dst,
                                   size_t num_pixels) {
    if (!src || !dst || src_size == 0) return 0;
    decoder_t d = {src, src_size, 0, 0, 0};
    size_t out = 0;
    int32_t previous = 0;
    while (out < num_pixels) {
        uint32_t zeros = 0;
        uint32_t nonzeros = 0;
        if (!read_vle(&d, &zeros) || zeros > num_pixels - out) return 0;
        for (uint32_t i = 0; i < zeros; ++i) dst[out++] = 0;
        if (!read_vle(&d, &nonzeros) || nonzeros > num_pixels - out) return 0;
        for (uint32_t i = 0; i < nonzeros; ++i) {
            uint32_t zigzag = 0;
            if (!read_vle(&d, &zigzag)) return 0;
            int32_t delta = (int32_t)(zigzag >> 1) ^ -(int32_t)(zigzag & 1u);
            previous += delta;
            dst[out++] = (uint16_t)previous;
        }
    }
    return 1;
}
