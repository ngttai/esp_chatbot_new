#include "jpeg_rgb565.hpp"

#include <cstdlib>
#include <cstring>
#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#include "esp_jpeg_dec.h"
#else
#include <csetjmp>
#include <cstdio>
#include <jpeglib.h>
#endif

namespace image {

Buffer allocate(size_t size)
{
#ifdef ESP_PLATFORM
    return Buffer(static_cast<uint8_t *>(heap_caps_aligned_alloc(16, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)), free);
#else
    return Buffer(static_cast<uint8_t *>(malloc(size)), free);
#endif
}

#ifndef ESP_PLATFORM
namespace {
struct JpegError { jpeg_error_mgr base; jmp_buf jump; };
void jpeg_failed(j_common_ptr ptr) { longjmp(reinterpret_cast<JpegError *>(ptr->err)->jump, 1); }
} // namespace
#endif

Buffer decode_jpeg_rgb565(const Buffer &encoded, size_t size, unsigned max_dimension,
                          unsigned &width, unsigned &height)
{
#ifdef ESP_PLATFORM
    jpeg_dec_config_t config = DEFAULT_JPEG_DEC_CONFIG();
    config.output_type = JPEG_PIXEL_FORMAT_RGB565_LE;
    jpeg_dec_handle_t decoder = nullptr;
    if (jpeg_dec_open(&config, &decoder) != JPEG_ERR_OK) return {};
    jpeg_dec_io_t io{};
    io.inbuf = encoded.get();
    io.inbuf_len = static_cast<int>(size);
    jpeg_dec_header_info_t header{};
    Buffer pixels;
    int length = 0;
    if (jpeg_dec_parse_header(decoder, &io, &header) == JPEG_ERR_OK && header.width && header.height &&
        header.width <= max_dimension && header.height <= max_dimension &&
        jpeg_dec_get_outbuf_len(decoder, &length) == JPEG_ERR_OK &&
        size_t(length) >= size_t(header.width) * header.height * 2 &&
        size_t(length) <= size_t(max_dimension) * max_dimension * 2) {
        pixels = allocate(length);
        io.outbuf = pixels.get();
        if (!pixels || jpeg_dec_process(decoder, &io) != JPEG_ERR_OK) pixels.reset();
        width = header.width;
        height = header.height;
    }
    jpeg_dec_close(decoder);
    return pixels;
#else
    // All state changed by libjpeg lives on the heap across its error longjmp.
    struct State {
        jpeg_decompress_struct decoder{};
        JpegError error{};
        Buffer pixels;
        Buffer row;
    };
    auto state = std::make_unique<State>();
    auto *decoder = &state->decoder;
    state->row = allocate(size_t(max_dimension) * 3);
    if (!state->row) return {};
    decoder->err = jpeg_std_error(&state->error.base);
    state->error.base.error_exit = jpeg_failed;
    if (setjmp(state->error.jump)) { jpeg_destroy_decompress(decoder); return {}; }
    jpeg_create_decompress(decoder);
    jpeg_mem_src(decoder, encoded.get(), size);
    jpeg_read_header(decoder, TRUE);
    if (decoder->progressive_mode || !decoder->image_width || !decoder->image_height ||
        decoder->image_width > max_dimension || decoder->image_height > max_dimension) {
        jpeg_destroy_decompress(decoder); return {};
    }
    decoder->out_color_space = JCS_RGB;
    jpeg_start_decompress(decoder);
    width = decoder->output_width;
    height = decoder->output_height;
    state->pixels = allocate(size_t(width) * height * 2);
    if (!state->pixels) { jpeg_destroy_decompress(decoder); return {}; }
    while (decoder->output_scanline < height) {
        const unsigned y = decoder->output_scanline;
        JSAMPROW rows[] = {state->row.get()};
        jpeg_read_scanlines(decoder, rows, 1);
        for (unsigned x = 0; x < width; ++x) {
            const uint8_t *rgb = state->row.get() + x * 3;
            const uint16_t pixel = uint16_t(rgb[0] >> 3) << 11 | uint16_t(rgb[1] >> 2) << 5 | (rgb[2] >> 3);
            state->pixels.get()[(y * width + x) * 2] = pixel & 255;
            state->pixels.get()[(y * width + x) * 2 + 1] = pixel >> 8;
        }
    }
    jpeg_finish_decompress(decoder);
    jpeg_destroy_decompress(decoder);
    return state->pixels;
#endif
}

#ifdef ESP_PLATFORM
FrameDecoder::FrameDecoder()
{
    jpeg_dec_config_t config = DEFAULT_JPEG_DEC_CONFIG();
    config.output_type = JPEG_PIXEL_FORMAT_RGB565_LE;
    jpeg_dec_handle_t decoder = nullptr;
    if (jpeg_dec_open(&config, &decoder) == JPEG_ERR_OK) handle_ = decoder;
}

FrameDecoder::~FrameDecoder()
{
    if (handle_) jpeg_dec_close(static_cast<jpeg_dec_handle_t>(handle_));
}

bool FrameDecoder::decode(const uint8_t *data, size_t size, unsigned width, unsigned height, uint8_t *out)
{
    if (!handle_ || !data || !out) return false;
    auto decoder = static_cast<jpeg_dec_handle_t>(handle_);
    jpeg_dec_io_t io{};
    io.inbuf = const_cast<uint8_t *>(data);
    io.inbuf_len = static_cast<int>(size);
    jpeg_dec_header_info_t header{};
    int length = 0;
    if (jpeg_dec_parse_header(decoder, &io, &header) != JPEG_ERR_OK) return false;
    if (header.width != width || header.height != height) return false;
    if (jpeg_dec_get_outbuf_len(decoder, &length) != JPEG_ERR_OK) return false;
    if (size_t(length) != size_t(width) * height * 2) return false;
    io.outbuf = out;
    return jpeg_dec_process(decoder, &io) == JPEG_ERR_OK;
}
#else
FrameDecoder::FrameDecoder() = default;
FrameDecoder::~FrameDecoder() = default;

bool FrameDecoder::decode(const uint8_t *data, size_t size, unsigned width, unsigned height, uint8_t *out)
{
    if (!data || !out) return false;
    unsigned decoded_width = 0;
    unsigned decoded_height = 0;
    const Buffer borrowed(const_cast<uint8_t *>(data), [](uint8_t *) {});
    const Buffer pixels = decode_jpeg_rgb565(borrowed, size, width > height ? width : height,
                                             decoded_width, decoded_height);
    if (!pixels || decoded_width != width || decoded_height != height) return false;
    memcpy(out, pixels.get(), size_t(width) * height * 2);
    return true;
}
#endif

} // namespace image
