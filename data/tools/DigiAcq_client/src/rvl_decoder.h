// C interface of third_party/rvl_decoder.c (the untouched Python-reference
// decoder).  Declared here so the C++ code does not need its own prototype.
#pragma once

#include <cstddef>
#include <cstdint>

extern "C" {
// Returns non-zero on success, 0 when the stream is malformed or truncated.
int rvl_decompress_bounded(const uint8_t* src, size_t src_size, uint16_t* dst,
                           size_t num_pixels);
}
