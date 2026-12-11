#include "mediaOptimizer/ios_image_optimizer.hpp"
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

namespace mediaopt::ios {
namespace {

using detail::DecodedImage;
using detail::ImageMetadata;
using detail::ImageView;

constexpr std::uint64_t MAX_IMAGE_PIXELS = 100'000'000ULL;

ImageFormat convert_format(detail::ImageFormat format) noexcept {
	switch (format) {
		case detail::ImageFormat::JPEG:
			return ImageFormat::JPEG;

		case detail::ImageFormat::PNG:
			return ImageFormat::PNG;

		case detail::ImageFormat::WebP:
			return ImageFormat::WebP;

		case detail::ImageFormat::Unknown:
			return ImageFormat::Unknown;
	}

	return ImageFormat::Unknown;
}

ImageResult make_error(
	const std::string& message
) {
	ImageResult result;
	result.status = Status::Error;
	result.error = message;
	return result;
}

ImageResult keep_original(
	ImageInput input,
	const ImageMetadata& metadata,
	const std::string& reason
) {
	ImageResult result;

	result.status = Status::OriginalKept;
	result.input_format = convert_format(metadata.format);
	result.output_format = result.input_format;

	result.input_width = metadata.width;
	result.input_height = metadata.height;
	result.output_width = metadata.width;
	result.output_height = metadata.height;

	result.data.assign(input.data, input.data + input.size);
	result.reason = reason;

	return result;
}

bool scan_metadata(
	ImageView input,
	ImageMetadata& metadata,
	std::string& error
) {
	if (input.size >= 8 &&
		input.data[0] == 0x89 &&
		input.data[1] == 0x50 &&
		input.data[2] == 0x4E &&
		input.data[3] == 0x47) {
		return detail::scan_png_metadata(input, metadata, error);
	}

	if (input.size >= 3 &&
		input.data[0] == 0xFF &&
		input.data[1] == 0xD8 &&
		input.data[2] == 0xFF) {
		return detail::scan_jpeg_metadata(input, metadata, error);
	}

	if (input.size >= 12 &&
		input.data[0] == 'R' &&
		input.data[1] == 'I' &&
		input.data[2] == 'F' &&
		input.data[3] == 'F' &&
		input.data[8] == 'W' &&
		input.data[9] == 'E' &&
		input.data[10] == 'B' &&
		input.data[11] == 'P') {
		return detail::scan_webp_metadata(input, metadata, error);
	}

	error = "Unsupported or unknown image format.";
	return false;
}

bool decode_image(
	ImageView input,
	detail::ImageFormat format,
	DecodedImage& output,
	std::string& error
) {
	switch (format) {
		case detail::ImageFormat::JPEG:
			return detail::decode_jpeg(input, output, error);

		case detail::ImageFormat::PNG:
			return detail::decode_png(input, output, error);

		case detail::ImageFormat::WebP:
			return detail::decode_webp(input, output, error);

		case detail::ImageFormat::Unknown:
			error = "Unsupported image format.";
			return false;
	}

	error = "Invalid image format.";
	return false;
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
		reference.pixels.size() != candidate.pixels.size()) {
		return false;
	}

	long double squared_error = 0.0L;

	for (std::size_t i = 0; i < reference.pixels.size(); ++i) {
		const long double difference =
			static_cast<long double>(reference.pixels[i]) -
			static_cast<long double>(candidate.pixels[i]);

		squared_error += difference * difference;
	}

	const long double mse =
		squared_error /
		static_cast<long double>(reference.pixels.size());

	if (mse == 0.0L) {
		psnr = std::numeric_limits<double>::infinity();
		return true;
	}

	const long double peak = 255.0L;

	const long double value =
		10.0L * std::log10((peak * peak) / mse);

	psnr = static_cast<double>(value);
	return std::isfinite(psnr);
}

} // namespace

ImageResult optimize_image(
	ImageInput input,
	const ImageConfig& config
) {
	if (!input.valid()) {
		return make_error("Input image is empty or invalid.");
	}

	if (config.max_dim < 0 ||
		config.webp_quality < 0 ||
		config.webp_quality > 100 ||
		!std::isfinite(config.min_psnr_db) ||
		config.min_psnr_db < 0.0) {
		return make_error("Invalid image optimization configuration.");
	}

	if (config.max_input_bytes == 0) {
		return make_error("Maximum input size must be greater than zero.");
	}

	if (input.size > config.max_input_bytes) {
		return make_error("Input image exceeds the configured byte limit.");
	}

	try {
		const ImageView image_view{
			input.data,
			input.size
		};

		ImageMetadata metadata;
		std::string error;

		if (!scan_metadata(image_view, metadata, error)) {
			return make_error(
				error.empty()
					? "Image metadata validation failed."
					: error
			);
		}

		if (metadata.format == detail::ImageFormat::Unknown ||
			metadata.width == 0 ||
			metadata.height == 0) {
			return make_error(
				"Image format or dimensions could not be determined."
			);
		}

		const std::uint64_t pixel_count =
			static_cast<std::uint64_t>(metadata.width) *
			metadata.height;

		if (pixel_count > MAX_IMAGE_PIXELS) {
			return make_error(
				"Image exceeds the 100 million pixel limit."
			);
		}

		if (!metadata.safe_to_optimize) {
			return keep_original(
				input,
				metadata,
				metadata.reason.empty()
					? "Image contains metadata or features that cannot be safely preserved."
					: metadata.reason
			);
		}

		DecodedImage decoded;

		if (!decode_image(
				image_view,
				metadata.format,
				decoded,
				error
			)) {
			return make_error(
				error.empty()
					? "Image decoding failed."
					: error
			);
		}

		if (!decoded.valid() ||
			decoded.width != metadata.width ||
			decoded.height != metadata.height) {
			return make_error(
				"Decoded dimensions do not match scanned dimensions."
			);
		}

		DecodedImage resized;

		if (!detail::resize_image(
				decoded,
				static_cast<std::uint32_t>(config.max_dim),
				resized,
				error
			)) {
			return make_error(
				error.empty()
					? "Image resizing failed."
					: error
			);
		}

		if (!resized.valid()) {
			return make_error("Resizing produced an invalid image.");
		}

		const bool was_resized =
			resized.width != decoded.width ||
			resized.height != decoded.height;

		std::vector<std::uint8_t> encoded;

		if (!detail::encode_webp(
				resized,
				config.webp_quality,
				encoded,
				error
			)) {
			return make_error(
				error.empty()
					? "WebP encoding failed."
					: error
			);
		}

		if (encoded.empty()) {
			return make_error("WebP encoder produced an empty output.");
		}

		DecodedImage verification;

		const ImageView encoded_view{
			encoded.data(),
			encoded.size()
		};

		if (!detail::decode_webp(
				encoded_view,
				verification,
				error
			)) {
			return make_error(
				error.empty()
					? "Encoded WebP verification failed."
					: error
			);
		}

		if (!verification.valid() ||
			verification.width != resized.width ||
			verification.height != resized.height) {
			return make_error(
				"Encoded WebP dimensions do not match the expected dimensions."
			);
		}

		double psnr = 0.0;

		if (!calculate_psnr(resized, verification, psnr)) {
			return make_error("Unable to calculate image quality.");
		}

		if (psnr < config.min_psnr_db) {
			return keep_original(
				input,
				metadata,
				"WebP quality is below the configured minimum PSNR."
			);
		}

		if (encoded.size() >= input.size && !was_resized) {
			return keep_original(
				input,
				metadata,
				"WebP output is not smaller than the original."
			);
		}

		ImageResult result;

		result.status = Status::Optimized;
		result.input_format = convert_format(metadata.format);
		result.output_format = ImageFormat::WebP;

		result.input_width = metadata.width;
		result.input_height = metadata.height;

		result.output_width = resized.width;
		result.output_height = resized.height;

		result.data = std::move(encoded);
		result.psnr_db = psnr;
		result.reason = "Image successfully optimized.";

		return result;
	} catch (const std::bad_alloc&) {
		return make_error(
			"Memory allocation failed during image optimization."
		);
	} catch (...) {
		return make_error(
			"Unexpected error during image optimization."
		);
	}
}

} // namespace mediaopt::ios
