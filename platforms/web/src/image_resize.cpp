#include "image_internal.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <utility>
#include <vector>

namespace mediaopt::web::detail {
namespace {

std::uint8_t clamp_channel(double value) noexcept {
    value = std::clamp(value, 0.0, 255.0);
    return static_cast<std::uint8_t>(std::lround(value));
}

double interpolate(
    double top_left,
    double top_right,
    double bottom_left,
    double bottom_right,
    double horizontal,
    double vertical
) noexcept {
    const double top =
        top_left + (top_right - top_left) * horizontal;

    const double bottom =
        bottom_left + (bottom_right - bottom_left) * horizontal;

    return top + (bottom - top) * vertical;
}

}

bool resize_image(
    const DecodedImage& input,
    std::uint32_t max_dimension,
    DecodedImage& output,
    std::string& error
) {
    if (input.width == 0 || input.height == 0) {
        error = "Invalid input image dimensions.";
        return false;
    }

    if (max_dimension == 0) {
        error = "Maximum image dimension cannot be zero.";
        return false;
    }

    const std::uint64_t pixel_count =
        static_cast<std::uint64_t>(input.width) * input.height;

    const std::uint64_t max_size =
        static_cast<std::uint64_t>(
            std::numeric_limits<std::size_t>::max()
        );

    if (pixel_count > max_size / 4) {
        error = "Input image is too large for this platform.";
        return false;
    }

    const std::size_t expected_size =
        static_cast<std::size_t>(pixel_count) * 4;

    if (input.pixels.size() != expected_size) {
        error = "Invalid input RGBA buffer size.";
        return false;
    }

    const std::uint32_t largest_dimension =
        std::max(input.width, input.height);

    if (largest_dimension <= max_dimension) {
        try {
            DecodedImage result = input;
            output = std::move(result);
        } catch (...) {
            error = "Not enough memory to copy the input image.";
            return false;
        }

        error.clear();
        return true;
    }

    const double scale =
        static_cast<double>(max_dimension) /
        static_cast<double>(largest_dimension);

    const std::uint32_t output_width =
        std::max(
            1U,
            static_cast<std::uint32_t>(
                std::floor(input.width * scale + 0.5)
            )
        );

    const std::uint32_t output_height =
        std::max(
            1U,
            static_cast<std::uint32_t>(
                std::floor(input.height * scale + 0.5)
            )
        );

    const std::uint64_t output_pixel_count =
        static_cast<std::uint64_t>(output_width) * output_height;

    if (output_pixel_count > max_size / 4) {
        error = "Output image is too large for this platform.";
        return false;
    }

    const std::size_t output_size =
        static_cast<std::size_t>(output_pixel_count) * 4;

    DecodedImage result;
    result.width = output_width;
    result.height = output_height;

    try {
        result.pixels.resize(output_size);
    } catch (...) {
        error = "Not enough memory to resize the image.";
        return false;
    }

    const double scale_x =
        static_cast<double>(input.width) / output_width;

    const double scale_y =
        static_cast<double>(input.height) / output_height;

    for (std::uint32_t y = 0; y < output_height; ++y) {
        const double source_y = std::clamp(
            (static_cast<double>(y) + 0.5) * scale_y - 0.5,
            0.0,
            static_cast<double>(input.height - 1)
        );

        const std::uint32_t y0 =
            static_cast<std::uint32_t>(source_y);

        const std::uint32_t y1 =
            std::min(y0 + 1, input.height - 1);

        const double vertical = source_y - y0;

        for (std::uint32_t x = 0; x < output_width; ++x) {
            const double source_x = std::clamp(
                (static_cast<double>(x) + 0.5) * scale_x - 0.5,
                0.0,
                static_cast<double>(input.width - 1)
            );

            const std::uint32_t x0 =
                static_cast<std::uint32_t>(source_x);

            const std::uint32_t x1 =
                std::min(x0 + 1, input.width - 1);

            const double horizontal = source_x - x0;

            const std::size_t offsets[4] = {
                (static_cast<std::size_t>(y0) * input.width + x0) * 4,
                (static_cast<std::size_t>(y0) * input.width + x1) * 4,
                (static_cast<std::size_t>(y1) * input.width + x0) * 4,
                (static_cast<std::size_t>(y1) * input.width + x1) * 4
            };

            const std::size_t destination =
                (static_cast<std::size_t>(y) * output_width + x) * 4;

            const double alpha[4] = {
                input.pixels[offsets[0] + 3] / 255.0,
                input.pixels[offsets[1] + 3] / 255.0,
                input.pixels[offsets[2] + 3] / 255.0,
                input.pixels[offsets[3] + 3] / 255.0
            };

            const double output_alpha = interpolate(
                alpha[0],
                alpha[1],
                alpha[2],
                alpha[3],
                horizontal,
                vertical
            );

            for (std::size_t channel = 0; channel < 3; ++channel) {
                const double premultiplied[4] = {
                    input.pixels[offsets[0] + channel] * alpha[0],
                    input.pixels[offsets[1] + channel] * alpha[1],
                    input.pixels[offsets[2] + channel] * alpha[2],
                    input.pixels[offsets[3] + channel] * alpha[3]
                };

                const double value = interpolate(
                    premultiplied[0],
                    premultiplied[1],
                    premultiplied[2],
                    premultiplied[3],
                    horizontal,
                    vertical
                );

                result.pixels[destination + channel] =
                    output_alpha > 0.0
                        ? clamp_channel(value / output_alpha)
                        : 0;
            }

            result.pixels[destination + 3] =
                clamp_channel(output_alpha * 255.0);
        }
    }

    output = std::move(result);

    error.clear();
    return true;
}

}
