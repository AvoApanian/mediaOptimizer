#include "image_internal.hpp"

#include <climits>
#include <csetjmp>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <new>

#include <jpeglib.h>

namespace mediaopt::ios::detail {
namespace {

constexpr std::uint64_t MAX_PIXELS =
    100ULL * 1000ULL * 1000ULL;

struct JpegError {
    jpeg_error_mgr base;
    jmp_buf jump;
};

void jpeg_error_exit(j_common_ptr info) {
    auto* error = reinterpret_cast<JpegError*>(info->err);
    longjmp(error->jump, 1);
}

struct JpegDecodeState {
    jpeg_decompress_struct decoder{};
    JpegError error{};
    unsigned char* rgba = nullptr;
    unsigned char* row = nullptr;
    bool created = false;
};

void cleanup_jpeg_state(JpegDecodeState* state) {
    if (!state) {
        return;
    }

    if (state->created) {
        jpeg_destroy_decompress(&state->decoder);
        state->created = false;
    }

    std::free(state->row);
    std::free(state->rgba);
    delete state;
}

bool dimensions_valid(int width, int height) {
    if (width <= 0 || height <= 0) {
        return false;
    }

    const auto pixels =
        static_cast<std::uint64_t>(width) *
        static_cast<std::uint64_t>(height);

    return pixels <= MAX_PIXELS;
}

bool decode_jpeg_raw(
    ImageView input,
    unsigned char** output,
    int* output_width,
    int* output_height
) {
    *output = nullptr;
    *output_width = 0;
    *output_height = 0;

    if (!input.valid() ||
        input.size > std::numeric_limits<unsigned long>::max()) {
        return false;
    }

    auto* state = new (std::nothrow) JpegDecodeState{};

    if (!state) {
        return false;
    }

    state->decoder.err = jpeg_std_error(&state->error.base);
    state->error.base.error_exit = jpeg_error_exit;

    if (setjmp(state->error.jump)) {
        cleanup_jpeg_state(state);
        return false;
    }

    state->created = true;
    jpeg_create_decompress(&state->decoder);

    jpeg_mem_src(
        &state->decoder,
        input.data,
        static_cast<unsigned long>(input.size)
    );

    if (jpeg_read_header(&state->decoder, TRUE) != JPEG_HEADER_OK) {
        cleanup_jpeg_state(state);
        return false;
    }

    if (state->decoder.jpeg_color_space != JCS_RGB &&
        state->decoder.jpeg_color_space != JCS_YCbCr) {
        cleanup_jpeg_state(state);
        return false;
    }

    state->decoder.out_color_space = JCS_RGB;

    if (!jpeg_start_decompress(&state->decoder)) {
        cleanup_jpeg_state(state);
        return false;
    }

    if (state->decoder.output_width > static_cast<JDIMENSION>(INT_MAX) ||
        state->decoder.output_height > static_cast<JDIMENSION>(INT_MAX)) {
        cleanup_jpeg_state(state);
        return false;
    }

    const int width = static_cast<int>(state->decoder.output_width);
    const int height = static_cast<int>(state->decoder.output_height);

    if (!dimensions_valid(width, height) ||
        state->decoder.output_components != 3) {
        cleanup_jpeg_state(state);
        return false;
    }

    const std::size_t w = static_cast<std::size_t>(width);
    const std::size_t h = static_cast<std::size_t>(height);

    if (w > std::numeric_limits<std::size_t>::max() / 4 ||
        h > std::numeric_limits<std::size_t>::max() / (w * 4) ||
        w > std::numeric_limits<std::size_t>::max() / 3) {
        cleanup_jpeg_state(state);
        return false;
    }

    const std::size_t row_size = w * 3;
    const std::size_t rgba_size = w * h * 4;

    state->row = static_cast<unsigned char*>(std::malloc(row_size));
    state->rgba = static_cast<unsigned char*>(std::malloc(rgba_size));

    if (!state->row || !state->rgba) {
        cleanup_jpeg_state(state);
        return false;
    }

    while (state->decoder.output_scanline <
           state->decoder.output_height) {
        JSAMPROW row_pointer = state->row;

        if (jpeg_read_scanlines(
                &state->decoder,
                &row_pointer,
                1
            ) != 1) {
            cleanup_jpeg_state(state);
            return false;
        }

        const std::size_t y =
            static_cast<std::size_t>(
                state->decoder.output_scanline - 1
            );

        for (int x = 0; x < width; ++x) {
            const std::size_t src =
                static_cast<std::size_t>(x) * 3;

            const std::size_t dst =
                (y * w + static_cast<std::size_t>(x)) * 4;

            state->rgba[dst] = state->row[src];
            state->rgba[dst + 1] = state->row[src + 1];
            state->rgba[dst + 2] = state->row[src + 2];
            state->rgba[dst + 3] = 255;
        }
    }

    if (!jpeg_finish_decompress(&state->decoder)) {
        cleanup_jpeg_state(state);
        return false;
    }

    jpeg_destroy_decompress(&state->decoder);
    state->created = false;

    std::free(state->row);
    state->row = nullptr;

    *output = state->rgba;
    *output_width = width;
    *output_height = height;

    state->rgba = nullptr;
    delete state;

    return true;
}

} // namespace

bool decode_jpeg(
    ImageView input,
    DecodedImage& output,
    std::string& error
) {
    output = {};

    unsigned char* decoded = nullptr;
    int width = 0;
    int height = 0;

    if (!decode_jpeg_raw(input, &decoded, &width, &height)) {
        error = "JPEG decoding failed or its format is unsupported.";
        return false;
    }

    const std::size_t decoded_size =
        static_cast<std::size_t>(width) *
        static_cast<std::size_t>(height) * 4;

    try {
        output.pixels.assign(decoded, decoded + decoded_size);
    } catch (...) {
        std::free(decoded);
        output = {};
        error = "Not enough memory to decode JPEG.";
        return false;
    }

    std::free(decoded);

    output.width = static_cast<std::uint32_t>(width);
    output.height = static_cast<std::uint32_t>(height);

    return output.valid();
}

} // namespace mediaopt::ios::detail
