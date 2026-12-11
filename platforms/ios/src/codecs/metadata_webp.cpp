#include "image_internal.hpp"

#include <webp/decode.h>
#include <webp/demux.h>

#include <cstdint>
#include <string>

namespace mediaopt::ios::detail {
namespace {

constexpr std::uint64_t kMaxPixelCount = 100'000'000ULL;

std::uint32_t read_u32_le(const std::uint8_t* data) noexcept {
	return static_cast<std::uint32_t>(data[0]) |
		(static_cast<std::uint32_t>(data[1]) << 8U) |
		(static_cast<std::uint32_t>(data[2]) << 16U) |
		(static_cast<std::uint32_t>(data[3]) << 24U);
}

bool known_chunk(const std::uint8_t* type) noexcept {
	return
		(type[0] == 'V' && type[1] == 'P' &&
			type[2] == '8' &&
			(type[3] == ' ' || type[3] == 'L' || type[3] == 'X')) ||
		(type[0] == 'A' && type[1] == 'L' &&
			type[2] == 'P' && type[3] == 'H') ||
		(type[0] == 'A' && type[1] == 'N' &&
			type[2] == 'I' && type[3] == 'M') ||
		(type[0] == 'A' && type[1] == 'N' &&
			type[2] == 'M' && type[3] == 'F') ||
		(type[0] == 'I' && type[1] == 'C' &&
			type[2] == 'C' && type[3] == 'P') ||
		(type[0] == 'E' && type[1] == 'X' &&
			type[2] == 'I' && type[3] == 'F') ||
		(type[0] == 'X' && type[1] == 'M' &&
			type[2] == 'P' && type[3] == ' ');
}

bool inspect_riff_chunks(
	ImageView input,
	bool& has_unknown_chunks,
	std::string& error
) {
	if (input.size < 12 ||
		input.data[0] != 'R' || input.data[1] != 'I' ||
		input.data[2] != 'F' || input.data[3] != 'F' ||
		input.data[8] != 'W' || input.data[9] != 'E' ||
		input.data[10] != 'B' || input.data[11] != 'P') {
		error = "Invalid WebP RIFF header.";
		return false;
	}

	const std::uint64_t riff_size = read_u32_le(input.data + 4);

	if (riff_size + 8ULL != input.size) {
		error = "WebP RIFF size does not match the input size.";
		return false;
	}

	std::size_t offset = 12;
	has_unknown_chunks = false;

	while (offset < input.size) {
		if (input.size - offset < 8) {
			error = "Truncated WebP chunk header.";
			return false;
		}

		const std::uint32_t chunk_size =
			read_u32_le(input.data + offset + 4);

		const std::uint64_t padded_size =
			static_cast<std::uint64_t>(chunk_size) +
			(chunk_size & 1U);

		const std::uint64_t next_offset =
			static_cast<std::uint64_t>(offset) + 8ULL + padded_size;

		if (next_offset > input.size) {
			error = "WebP chunk extends beyond the input buffer.";
			return false;
		}

		if (!known_chunk(input.data + offset)) {
			has_unknown_chunks = true;
		}

		offset = static_cast<std::size_t>(next_offset);
	}

	return offset == input.size;
}

} // namespace

bool scan_webp_metadata(
	ImageView input,
	ImageMetadata& output,
	std::string& error
) {
	output = {};
	output.format = ImageFormat::WebP;

	if (!input.valid()) {
		error = "Invalid WebP input buffer.";
		return false;
	}

	WebPBitstreamFeatures features{};

	if (WebPGetFeatures(
			input.data,
			input.size,
			&features) != VP8_STATUS_OK) {
		error = "Invalid or unsupported WebP image.";
		return false;
	}

	if (features.width <= 0 || features.height <= 0) {
		error = "WebP image has invalid dimensions.";
		return false;
	}

	output.width = static_cast<std::uint32_t>(features.width);
	output.height = static_cast<std::uint32_t>(features.height);
	output.animated = features.has_animation != 0;

	const std::uint64_t pixel_count =
		static_cast<std::uint64_t>(output.width) * output.height;

	if (pixel_count > kMaxPixelCount) {
		error = "WebP image exceeds the 100-megapixel limit.";
		return false;
	}

	WebPData webp_data{input.data, input.size};
	WebPDemuxer* demuxer = WebPDemux(&webp_data);

	if (demuxer == nullptr) {
		error = "Unable to inspect WebP container metadata.";
		return false;
	}

	const std::uint32_t flags =
		WebPDemuxGetI(demuxer, WEBP_FF_FORMAT_FLAGS);

	output.animated =
		output.animated || (flags & ANIMATION_FLAG) != 0;

	output.has_icc = (flags & ICCP_FLAG) != 0;
	output.has_exif = (flags & EXIF_FLAG) != 0;
	output.has_xmp = (flags & XMP_FLAG) != 0;

	WebPDemuxDelete(demuxer);

	if (!inspect_riff_chunks(
			input,
			output.has_unknown_chunks,
			error)) {
		return false;
	}

	output.safe_to_optimize =
		!output.animated &&
		!output.has_icc &&
		!output.has_exif &&
		!output.has_xmp &&
		!output.has_unknown_chunks;

	if (output.animated) {
		output.reason =
			"Animated WebP is preserved without conversion.";
	} else if (output.has_icc || output.has_exif || output.has_xmp) {
		output.reason =
			"WebP contains metadata that this backend does not preserve.";
	} else if (output.has_unknown_chunks) {
		output.reason =
			"WebP contains unknown chunks that cannot be safely preserved.";
	}

	return true;
}

} // namespace mediaopt::ios::detail
