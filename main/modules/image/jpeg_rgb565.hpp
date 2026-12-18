#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>

namespace image {

using Buffer = std::shared_ptr<uint8_t>;

// 16-byte aligned buffer; placed in PSRAM on ESP.
Buffer allocate(size_t size);

// Decodes a baseline JPEG to RGB565 in native little-endian order, one row
// after another without padding. Progressive, corrupt or oversized images
// return an empty buffer.
Buffer decode_jpeg_rgb565(const Buffer &encoded, size_t size, unsigned max_dimension,
                          unsigned &width, unsigned &height);

} // namespace image
