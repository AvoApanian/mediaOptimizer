
#pragma once

#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <vector>

namespace mediaopt::ios::detail {

enum class ImageFormat : std::uint8_t {
	Unknown,
	JPEG,
	PNG,
	WebP
};

struct ImageView {
	const std::uint8_t* data = nullptr;
	std::size_t size = 0;

	[[nodiscard]] bool valid() const noexcept {
		return data != nullptr && size > 0;
	}
};

struct ImageMetadata {
	ImageFormat format = ImageFormat::Unknown;

	std::uint32_t width = 0;
	std::uint32_t height = 0;

	bool animated = false;

	bool has_exif = false;
	bool has_icc = false;
	bool has_xmp = false;
	bool has_iptc = false;
	bool has_comments = false;
	bool has_text = false;
	bool has_unknown_chunks = false;

	bool high_bit_depth = false;
	bool safe_to_optimize = false;

	std::string reason;
};

struct DecodedImage {
	std::uint32_t width = 0;
	std::uint32_t height = 0;

	// Pixels RGBA : 4 octets par pixel.
	std::vector<std::uint8_t> pixels;

	[[nodiscard]] bool valid() const noexcept {
		if (width == 0 || height == 0) {
			return false;
		}

		const std::uint64_t pixel_count =
			static_cast<std::uint64_t>(width) * height;

		if (pixel_count >
			std::numeric_limits<std::size_t>::max() / 4) {
			return false;
		}

		return pixels.size() ==
			static_cast<std::size_t>(pixel_count) * 4;
	}
};

[[nodiscard]] bool scan_jpeg_metadata(
	ImageView input,
	ImageMetadata& output,
	std::string& error
);

[[nodiscard]] bool decode_jpeg(
	ImageView input,
	DecodedImage& output,
	std::string& error
);

[[nodiscard]] bool scan_png_metadata(
	ImageView input,
	ImageMetadata& output,
	std::string& error
);

[[nodiscard]] bool decode_png(
	ImageView input,
	DecodedImage& output,
	std::string& error
);

[[nodiscard]] bool scan_webp_metadata(
	ImageView input,
	ImageMetadata& output,
	std::string& error
);

[[nodiscard]] bool decode_webp(
	ImageView input,
	DecodedImage& output,
	std::string& error
);

[[nodiscard]] bool resize_image(
	const DecodedImage& input,
	std::uint32_t max_dimension,
	DecodedImage& output,
	std::string& error
);

[[nodiscard]] bool encode_webp(
	const DecodedImage& input,
	int quality,
	std::vector<std::uint8_t>& output,
	std::string& error
);

} // namespace mediaopt::ios::detail
