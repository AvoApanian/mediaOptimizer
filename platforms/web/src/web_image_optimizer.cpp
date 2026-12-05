#include "image_internal.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <new>
#include <string>
#include <vector>

namespace mediaopt::web {
namespace {

using detail::DecodedImage;
using detail::ImageMetadata;

ImageResult make_error(
    const std::string& message,
    std::size_t input_size = 0
) {
    ImageResult result;
    result.status = Status::Error;
    result.input_size = input_size;
    result.error = message;
    return result;
}

ImageResult keep_original(
    ImageView input,
    const ImageMetadata& metadata,
    const std::string& reason
) {
    ImageResult result;

    result.status = Status::OriginalKept;
    result.input_format = metadata.format;
    result.output_format = metadata.format;

    result.input_size = input.size;
    result.input_width = metadata.width;
    result.input_height = metadata.height;
    result.output_width = metadata.width;
    result.output_height = metadata.height;

    result.output.assign(input.data, input.data + input.size);
    result.reason = reason;

    return result;
}

bool calculate_psnr(
    const DecodedImage& reference,
    const DecodedImage& candidate,
    double& psnr
) {
    if (!reference.valid() ||
        !candidate.valid() ||
        reference.width != candidate.width ||
        reference.height != candidate.height ||
        reference.pixels.size() != candidate.pixels.size() ||
        reference.pixels.empty()) {
        return false;
    }

    long double squared_error = 0.0L;

    for (std::size_t i = 0; i < reference.pixels.size(); ++i) {
        const long double difference =
            static_cast<long double>(reference.pixels[i]) -
            static_cast<long double>(candidate.pixels[i]);

        squared_error += difference * difference;
    }

    const long double mean_squared_error =
        squared_error /
        static_cast<long double>(reference.pixels.size());

    if (mean_squared_error == 0.0L) {
        psnr = std::numeric_limits<double>::infinity();
        return true;
    }

    const long double peak = 255.0L;

    const long double value =
        10.0L * std::log10(
            (peak * peak) / mean_squared_error
        );

    psnr = static_cast<double>(value);

    return std::isfinite(psnr);
}

bool decode_input(
    ImageView input,
    Format format,
    std::uint64_t max_pixels,
    DecodedImage& decoded,
    std::string& error
) {
    switch (format) {
        case Format::JPEG:
            return detail::decode_jpeg(
                input, max_pixels, decoded, error
            );

        case Format::PNG:
            return detail::decode_png(
                input, max_pixels, decoded, error
            );

        case Format::WebP:
            return detail::decode_webp(
                input, max_pixels, decoded, error
            );

        case Format::Unknown:
            error = "Unsupported or unknown image format";
            return false;
    }

    error = "Invalid image format";
    return false;
}

}

ImageResult optimize_image(
    ImageView input,
    const ImageConfig& config
) {
    if (!input.valid()) {
        return make_error("Input image is empty or invalid");
    }

    if (config.max_dimension == 0) {
        return make_error(
            "Maximum image dimension must be greater than zero",
            input.size
        );
    }

    if (config.webp_quality < 0 || config.webp_quality > 100) {
        return make_error(
            "WebP quality must be between 0 and 100",
            input.size
        );
    }

    if (!std::isfinite(config.min_psnr_db) ||
        config.min_psnr_db < 0.0) {
        return make_error(
            "Minimum PSNR must be finite and non-negative",
            input.size
        );
    }

    if (config.max_input_bytes == 0 || config.max_pixels == 0) {
        return make_error(
            "Input size and pixel limits must be greater than zero",
            input.size
        );
    }

    if (input.size > config.max_input_bytes) {
        return make_error(
            "Input image exceeds the configured byte limit",
            input.size
        );
    }

    try {
        ImageMetadata metadata;
        std::string error;

        if (!detail::scan_image_metadata(
                input,
                metadata,
                error
            )) {
            return make_error(
                error.empty()
                    ? "Image metadata validation failed"
                    : error,
                input.size
            );
        }

        if (metadata.format == Format::Unknown ||
            metadata.width == 0 ||
            metadata.height == 0) {
            return make_error(
                "Image format or dimensions could not be determined",
                input.size
            );
        }

        const std::uint64_t pixel_count =
            static_cast<std::uint64_t>(metadata.width) *
            static_cast<std::uint64_t>(metadata.height);

        if (pixel_count > config.max_pixels) {
            return make_error(
                "Image exceeds the configured pixel limit",
                input.size
            );
        }

        if (!metadata.safe_to_optimize) {
            return keep_original(
                input,
                metadata,
                metadata.reason.empty()
                    ? "Image contains metadata or features that cannot be safely preserved"
                    : metadata.reason
            );
        }

        DecodedImage decoded;

        if (!decode_input(
                input,
                metadata.format,
                config.max_pixels,
                decoded,
                error
            )) {
            return make_error(
                error.empty() ? "Image decoding failed" : error,
                input.size
            );
        }

        if (!decoded.valid() ||
            decoded.width != metadata.width ||
            decoded.height != metadata.height) {
            return make_error(
                "Decoded dimensions do not match scanned dimensions",
                input.size
            );
        }

        DecodedImage resized;

        if (!detail::resize_image(
                decoded,
                config.max_dimension,
                resized,
                error
            )) {
            return make_error(
                error.empty() ? "Image resizing failed" : error,
                input.size
            );
        }

        if (!resized.valid()) {
            return make_error(
                "Resizing produced an invalid image",
                input.size
            );
        }

        std::vector<std::uint8_t> encoded;
        double psnr = 0.0;

        const auto evaluate_quality = [&](int quality,
                                          std::vector<std::uint8_t>& candidate,
                                          double& candidate_psnr) -> bool {
            candidate.clear();

            if (!detail::encode_webp(
                    resized,
                    quality,
                    candidate,
                    error
                )) {
                if (error.empty()) {
                    error = "WebP encoding failed";
                }
                return false;
            }

            if (candidate.empty()) {
                error = "WebP encoder produced an empty output";
                return false;
            }

            DecodedImage verification;

            const ImageView candidate_view{
                candidate.data(),
                candidate.size()
            };

            if (!detail::decode_webp(
                    candidate_view,
                    config.max_pixels,
                    verification,
                    error
                )) {
                if (error.empty()) {
                    error = "Encoded WebP verification failed";
                }
                return false;
            }

            if (!verification.valid() ||
                verification.width != resized.width ||
                verification.height != resized.height) {
                error = "Encoded WebP dimensions do not match the expected dimensions";
                return false;
            }

            if (!calculate_psnr(resized, verification, candidate_psnr)) {
                error = "Unable to calculate image quality";
                return false;
            }

            return true;
        };

        bool found_candidate = false;
        std::size_t best_size = input.size;
        double best_psnr = 0.0;

        for (int quality = config.webp_quality;
             quality >= 0;
             --quality) {
            std::vector<std::uint8_t> candidate;
            double candidate_psnr = 0.0;

            if (!evaluate_quality(
                    quality,
                    candidate,
                    candidate_psnr
                )) {
                return make_error(error, input.size);
            }

            if (candidate.size() >= input.size ||
                candidate_psnr < config.min_psnr_db) {
                continue;
            }

            if (!found_candidate ||
                candidate.size() < best_size ||
                (candidate.size() == best_size &&
                 candidate_psnr > best_psnr)) {
                encoded = std::move(candidate);
                best_size = encoded.size();
                best_psnr = candidate_psnr;
                found_candidate = true;
            }
        }

        if (!found_candidate) {
            return keep_original(
                input,
                metadata,
                "No WebP quality setting produced a smaller image while meeting the PSNR threshold"
            );
        }

        psnr = best_psnr;

        ImageResult result;

        result.status = Status::Optimized;
        result.input_format = metadata.format;
        result.output_format = Format::WebP;

        result.input_size = input.size;

        result.input_width = metadata.width;
        result.input_height = metadata.height;

        result.output_width = resized.width;
        result.output_height = resized.height;

        result.output = std::move(encoded);
        result.reason = "Image successfully optimized";

        return result;
    } catch (const std::bad_alloc&) {
        return make_error(
            "Memory allocation failed during image optimization",
            input.size
        );
    } catch (...) {
        return make_error(
            "Unexpected error during image optimization",
            input.size
        );
    }
}

}
