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

// Decodes baseline JPEG frames of one fixed size into caller buffers.
class FrameDecoder {
public:
    FrameDecoder();
    ~FrameDecoder();
    FrameDecoder(const FrameDecoder &) = delete;
    FrameDecoder &operator=(const FrameDecoder &) = delete;

    // `out` comes from allocate() and holds width * height * 2 bytes. Returns
    // false when the frame is unusable or has another size.
    bool decode(const uint8_t *data, size_t size, unsigned width, unsigned height, uint8_t *out);

private:
    void *handle_ = nullptr;
};

} // namespace image
