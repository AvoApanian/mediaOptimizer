#include "image_internal.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <new>
#include <string>
#include <utility>
#include <vector>

namespace mediaopt::web::detail {
namespace {

constexpr double pi = 3.14159265358979323846;
constexpr double lanczos_radius = 3.0;
constexpr double alpha_epsilon = 1.0e-8;

struct FilterSpan {
    std::uint32_t first = 0;
    std::vector<double> weights;
};

double sinc(double value) noexcept {
    if (std::abs(value) < 1.0e-12) {
        return 1.0;
    }

    const double argument = pi * value;
    return std::sin(argument) / argument;
}

double lanczos(double value) noexcept {
    value = std::abs(value);

    if (value >= lanczos_radius) {
        return 0.0;
    }

    return sinc(value) * sinc(value / lanczos_radius);
}

std::uint8_t clamp_channel(double value) noexcept {
    value = std::clamp(value, 0.0, 255.0);
    return static_cast<std::uint8_t>(std::lround(value));
}

bool build_filter_spans(
    std::uint32_t source_size,
    std::uint32_t destination_size,
    std::vector<FilterSpan>& spans,
    std::string& error
) {
    if (source_size == 0 || destination_size == 0) {
        error = "Invalid filter dimensions.";
        return false;
    }

    const double scale =
        static_cast<double>(source_size) / destination_size;

    // Widen the Lanczos support when downscaling to avoid aliasing.
    const double filter_scale = std::max(1.0, scale);
    const double support = lanczos_radius * filter_scale;

    try {
        spans.clear();
        spans.resize(destination_size);

        for (std::uint32_t destination = 0;
             destination < destination_size;
             ++destination) {
            const double center =
                (static_cast<double>(destination) + 0.5) * scale - 0.5;

            const double first_value = std::max(
                0.0,
                std::ceil(center - support)
            );

            const double last_value = std::min(
                static_cast<double>(source_size - 1),
                std::floor(center + support)
            );

            if (last_value < first_value) {
                error = "Unable to calculate Lanczos filter support.";
                return false;
            }

            const auto first =
                static_cast<std::uint32_t>(first_value);

            const auto last =
                static_cast<std::uint32_t>(last_value);

            FilterSpan& span = spans[destination];
            span.first = first;

            const std::size_t count =
                static_cast<std::size_t>(last - first) + 1;

            span.weights.reserve(count);

            double weight_sum = 0.0;

            for (std::uint32_t source = first;
                 source <= last;
                 ++source) {
                const double distance =
                    (static_cast<double>(source) - center) /
                    filter_scale;

                const double weight = lanczos(distance);

                span.weights.push_back(weight);
                weight_sum += weight;
            }

            if (!std::isfinite(weight_sum) ||
                std::abs(weight_sum) < 1.0e-12) {
                const std::uint32_t nearest = std::clamp(
                    static_cast<std::uint32_t>(
                        std::clamp(
                            std::floor(center + 0.5),
                            0.0,
                            static_cast<double>(source_size - 1)
                        )
                    ),
                    first,
                    last
                );

                span.first = nearest;
                span.weights.assign(1, 1.0);
                continue;
            }

            for (double& weight : span.weights) {
                weight /= weight_sum;
            }
        }
    } catch (...) {
        error = "Not enough memory to build Lanczos filters.";
        return false;
    }

    return true;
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

    const std::uint32_t output_width = std::max(
        1U,
        static_cast<std::uint32_t>(
            std::floor(input.width * scale + 0.5)
        )
    );

    const std::uint32_t output_height = std::max(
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

    const std::size_t row_values =
        static_cast<std::size_t>(output_width) * 4;

    if (row_values > std::numeric_limits<std::size_t>::max() /
                         sizeof(double)) {
        error = "Output row is too large for this platform.";
        return false;
    }

    std::vector<FilterSpan> horizontal_filters;
    std::vector<FilterSpan> vertical_filters;

    if (!build_filter_spans(
            input.width,
            output_width,
            horizontal_filters,
            error
        ) ||
        !build_filter_spans(
            input.height,
            output_height,
            vertical_filters,
            error
        )) {
        return false;
    }

    std::size_t cache_rows = 0;

    for (const FilterSpan& span : vertical_filters) {
        cache_rows = std::max(cache_rows, span.weights.size());
    }

    if (cache_rows == 0 ||
        cache_rows > std::numeric_limits<std::size_t>::max() /
                         row_values) {
        error = "Invalid Lanczos row cache dimensions.";
        return false;
    }

    const std::size_t cache_values = cache_rows * row_values;

    if (cache_values > std::numeric_limits<std::size_t>::max() /
                           sizeof(double)) {
        error = "Lanczos row cache is too large.";
        return false;
    }

    DecodedImage result;
    result.width = output_width;
    result.height = output_height;

    std::vector<double> row_cache;
    std::vector<double> accumulated_row;
    std::vector<std::uint32_t> cached_source_rows;

    try {
        result.pixels.resize(output_size);
        row_cache.resize(cache_values);
        accumulated_row.resize(row_values);
        cached_source_rows.assign(
            cache_rows,
            std::numeric_limits<std::uint32_t>::max()
        );
    } catch (...) {
        error = "Not enough memory to resize the image.";
        return false;
    }

    // The cache stores horizontally filtered rows in premultiplied RGBA.
    // Rows are computed on demand and reused by nearby output rows.
    for (std::uint32_t output_y = 0;
         output_y < output_height;
         ++output_y) {
        std::fill(
            accumulated_row.begin(),
            accumulated_row.end(),
            0.0
        );

        const FilterSpan& vertical = vertical_filters[output_y];

        for (std::size_t vertical_index = 0;
             vertical_index < vertical.weights.size();
             ++vertical_index) {
            const std::uint32_t source_y =
                vertical.first +
                static_cast<std::uint32_t>(vertical_index);

            const std::size_t cache_slot =
                static_cast<std::size_t>(source_y) % cache_rows;

            const std::size_t cache_offset =
                cache_slot * row_values;

            if (cached_source_rows[cache_slot] != source_y) {
                // Horizontal Lanczos pass.
                for (std::uint32_t output_x = 0;
                     output_x < output_width;
                     ++output_x) {
                    const FilterSpan& horizontal =
                        horizontal_filters[output_x];

                    double red = 0.0;
                    double green = 0.0;
                    double blue = 0.0;
                    double alpha = 0.0;

                    for (std::size_t horizontal_index = 0;
                         horizontal_index < horizontal.weights.size();
                         ++horizontal_index) {
                        const std::uint32_t source_x =
                            horizontal.first +
                            static_cast<std::uint32_t>(
                                horizontal_index
                            );

                        const std::size_t source_offset =
                            (
                                static_cast<std::size_t>(source_y) *
                                input.width +
                                source_x
                            ) * 4;

                        const double weight =
                            horizontal.weights[horizontal_index];

                        const double source_alpha =
                            input.pixels[source_offset + 3] / 255.0;

                        red += input.pixels[source_offset] *
                               source_alpha * weight;

                        green += input.pixels[source_offset + 1] *
                                 source_alpha * weight;

                        blue += input.pixels[source_offset + 2] *
                                source_alpha * weight;

                        alpha += source_alpha * weight;
                    }

                    const std::size_t destination =
                        cache_offset +
                        static_cast<std::size_t>(output_x) * 4;

                    row_cache[destination] = red;
                    row_cache[destination + 1] = green;
                    row_cache[destination + 2] = blue;
                    row_cache[destination + 3] = alpha;
                }

                cached_source_rows[cache_slot] = source_y;
            }

            // Vertical Lanczos pass.
            const double vertical_weight =
                vertical.weights[vertical_index];

            for (std::size_t value = 0;
                 value < row_values;
                 ++value) {
                accumulated_row[value] +=
                    row_cache[cache_offset + value] *
                    vertical_weight;
            }
        }

        // Convert premultiplied RGBA back to straight RGBA.
        for (std::uint32_t output_x = 0;
             output_x < output_width;
             ++output_x) {
            const std::size_t offset =
                static_cast<std::size_t>(output_x) * 4;

            const std::size_t destination =
                (
                    static_cast<std::size_t>(output_y) *
                    output_width +
                    output_x
                ) * 4;

            const double filtered_alpha =
                accumulated_row[offset + 3];

            if (filtered_alpha > alpha_epsilon) {
                result.pixels[destination] = clamp_channel(
                    accumulated_row[offset] / filtered_alpha
                );

                result.pixels[destination + 1] = clamp_channel(
                    accumulated_row[offset + 1] / filtered_alpha
                );

                result.pixels[destination + 2] = clamp_channel(
                    accumulated_row[offset + 2] / filtered_alpha
                );
            } else {
                result.pixels[destination] = 0;
                result.pixels[destination + 1] = 0;
                result.pixels[destination + 2] = 0;
            }

            result.pixels[destination + 3] = clamp_channel(
                std::clamp(filtered_alpha, 0.0, 1.0) * 255.0
            );
        }
    }

    output = std::move(result);
    error.clear();
    return true;
}

}
