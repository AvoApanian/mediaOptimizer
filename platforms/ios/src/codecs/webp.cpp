#include "image_internal.hpp"

#include <webp/decode.h>
#include <webp/encode.h>

#include <cstdint>
#include <limits>
#include <string>

namespace mediaopt::ios::detail {
namespace {

constexpr std::uint64_t kMaxPixelCount = 100'000'000ULL;

bool valid_dimensions(
	std::uint32_t width,
	std::uint32_t height
) noexcept {
	if (width == 0 || height == 0) {
		return false;
	}

	const std::uint64_t pixel_count =
		static_cast<std::uint64_t>(width) * height;

	return pixel_count <= kMaxPixelCount &&
		pixel_count <= std::numeric_limits<std::size_t>::max() / 4 &&
		width <= static_cast<std::uint32_t>(
			std::numeric_limits<int>::max()) &&
		height <= static_cast<std::uint32_t>(
			std::numeric_limits<int>::max()) &&
		width <= static_cast<std::uint32_t>(
			std::numeric_limits<int>::max() / 4);
}

} // namespace

bool decode_webp(
	ImageView input,
	DecodedImage& output,
	std::string& error
) {
	output = {};

	ImageMetadata metadata;

	if (!scan_webp_metadata(input, metadata, error)) {
		return false;
	}

	if (!metadata.safe_to_optimize) {
		error = metadata.reason.empty()
			? "WebP image cannot be safely optimized."
			: metadata.reason;
		return false;
	}

	int width = 0;
	int height = 0;

	std::uint8_t* decoded = WebPDecodeRGBA(
		input.data,
		input.size,
		&width,
		&height
	);

	if (decoded == nullptr) {
		error = "WebP pixel decoding failed.";
		return false;
	}

	if (width <= 0 || height <= 0 ||
		!valid_dimensions(
			static_cast<std::uint32_t>(width),
			static_cast<std::uint32_t>(height))) {
		WebPFree(decoded);
		error = "Decoded WebP dimensions are invalid or too large.";
		return false;
	}

	const std::size_t decoded_size =
		static_cast<std::size_t>(width) *
		static_cast<std::size_t>(height) * 4;

	try {
		output.width = static_cast<std::uint32_t>(width);
		output.height = static_cast<std::uint32_t>(height);
		output.pixels.assign(decoded, decoded + decoded_size);
	} catch (...) {
		WebPFree(decoded);
		output = {};
		error = "Not enough memory to store decoded WebP pixels.";
		return false;
	}

	WebPFree(decoded);
	return true;
}

bool encode_webp(
	const DecodedImage& input,
	int quality,
	std::vector<std::uint8_t>& output,
	std::string& error
) {
	output.clear();

	if (!input.valid() ||
		!valid_dimensions(input.width, input.height)) {
		error = "Invalid RGBA image supplied to WebP encoder.";
		return false;
	}

	if (quality < 0 || quality > 100) {
		error = "WebP quality must be between 0 and 100.";
		return false;
	}

	WebPConfig config{};

	if (!WebPConfigPreset(
			&config,
			WEBP_PRESET_DEFAULT,
			static_cast<float>(quality))) {
		error = "Unable to initialize WebP encoder configuration.";
		return false;
	}

	config.quality = static_cast<float>(quality);
	config.method = 6;

	if (!WebPValidateConfig(&config)) {
		error = "Invalid WebP encoder configuration.";
		return false;
	}

	WebPPicture picture{};

	if (!WebPPictureInit(&picture)) {
		error = "Unable to initialize WebP picture.";
		return false;
	}

	picture.width = static_cast<int>(input.width);
	picture.height = static_cast<int>(input.height);

	WebPMemoryWriter writer;
	WebPMemoryWriterInit(&writer);

	picture.writer = WebPMemoryWrite;
	picture.custom_ptr = &writer;

	if (!WebPPictureImportRGBA(
			&picture,
			input.pixels.data(),
			static_cast<int>(input.width * 4U))) {
		WebPMemoryWriterClear(&writer);
		WebPPictureFree(&picture);
		error = "Unable to import RGBA pixels into WebP encoder.";
		return false;
	}

	const bool encoded = WebPEncode(&config, &picture) != 0;

	if (!encoded || writer.mem == nullptr || writer.size == 0) {
		WebPMemoryWriterClear(&writer);
		WebPPictureFree(&picture);
		error = "WebP encoding failed.";
		return false;
	}

	try {
		output.assign(writer.mem, writer.mem + writer.size);
	} catch (...) {
		output.clear();
		WebPMemoryWriterClear(&writer);
		WebPPictureFree(&picture);
		error = "Not enough memory to store encoded WebP output.";
		return false;
	}

	WebPMemoryWriterClear(&writer);
	WebPPictureFree(&picture);

	return true;
}

} // namespace mediaopt::ios::detail
