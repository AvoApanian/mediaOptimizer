
#include "image_internal.hpp"

#include <cstring>
#include <utility>

namespace mediaopt::ios::detail {
namespace {

constexpr std::uint8_t PNG_SIGNATURE[] = {
	0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A
};

bool is_chunk(
	const std::uint8_t* type,
	const char* name
) noexcept {
	return std::memcmp(type, name, 4) == 0;
}

} // namespace

bool scan_png_metadata(
	ImageView input,
	ImageMetadata& output,
	std::string& error
) {
	output = {};
	error.clear();

	if (!input.valid() || input.size < 33) {
		error = "PNG input is empty or too small.";
		return false;
	}

	if (std::memcmp(
			input.data,
			PNG_SIGNATURE,
			sizeof(PNG_SIGNATURE)
		) != 0) {
		error = "Invalid PNG signature.";
		return false;
	}

	ImageMetadata metadata;
	metadata.format = ImageFormat::PNG;

	std::size_t position = sizeof(PNG_SIGNATURE);

	bool found_ihdr = false;
	bool found_idat = false;
	bool found_iend = false;

	while (position <= input.size &&
		   input.size - position >= 12) {
		const std::uint32_t length =
			(static_cast<std::uint32_t>(input.data[position]) << 24) |
			(static_cast<std::uint32_t>(input.data[position + 1]) << 16) |
			(static_cast<std::uint32_t>(input.data[position + 2]) << 8) |
			static_cast<std::uint32_t>(input.data[position + 3]);

		const std::uint8_t* type = input.data + position + 4;

		const std::size_t remaining = input.size - position - 12;

		if (length > remaining) {
			error = "PNG chunk exceeds input boundaries.";
			return false;
		}

		const std::uint8_t* payload = input.data + position + 8;

		if (!found_ihdr) {
			if (!is_chunk(type, "IHDR") || length != 13) {
				error = "PNG does not begin with a valid IHDR chunk.";
				return false;
			}

			metadata.width =
				(static_cast<std::uint32_t>(payload[0]) << 24) |
				(static_cast<std::uint32_t>(payload[1]) << 16) |
				(static_cast<std::uint32_t>(payload[2]) << 8) |
				static_cast<std::uint32_t>(payload[3]);

			metadata.height =
				(static_cast<std::uint32_t>(payload[4]) << 24) |
				(static_cast<std::uint32_t>(payload[5]) << 16) |
				(static_cast<std::uint32_t>(payload[6]) << 8) |
				static_cast<std::uint32_t>(payload[7]);

			if (metadata.width == 0 || metadata.height == 0) {
				error = "PNG dimensions are invalid.";
				return false;
			}

			const std::uint8_t bit_depth = payload[8];
			const std::uint8_t color_type = payload[9];
			const std::uint8_t compression = payload[10];
			const std::uint8_t filter = payload[11];
			const std::uint8_t interlace = payload[12];

			const bool valid_depth =
				(color_type == 0 &&
					(bit_depth == 1 || bit_depth == 2 ||
					 bit_depth == 4 || bit_depth == 8 ||
					 bit_depth == 16)) ||
				(color_type == 2 &&
					(bit_depth == 8 || bit_depth == 16)) ||
				(color_type == 3 &&
					(bit_depth == 1 || bit_depth == 2 ||
					 bit_depth == 4 || bit_depth == 8)) ||
				(color_type == 4 &&
					(bit_depth == 8 || bit_depth == 16)) ||
				(color_type == 6 &&
					(bit_depth == 8 || bit_depth == 16));

			if (!valid_depth ||
				compression != 0 ||
				filter != 0 ||
				interlace > 1) {
				error = "PNG IHDR contains unsupported parameters.";
				return false;
			}

			metadata.high_bit_depth = bit_depth == 16;
			found_ihdr = true;
		} else if (is_chunk(type, "IHDR")) {
			error = "PNG contains multiple IHDR chunks.";
			return false;
		}

		if (is_chunk(type, "acTL")) {
			metadata.animated = true;
		}

		if (is_chunk(type, "iCCP")) {
			metadata.has_icc = true;
		}

		if (is_chunk(type, "eXIf")) {
			metadata.has_exif = true;
		}

		if (is_chunk(type, "tEXt") ||
			is_chunk(type, "zTXt") ||
			is_chunk(type, "iTXt")) {
			metadata.has_text = true;
		}

		if (is_chunk(type, "sRGB") ||
			is_chunk(type, "gAMA") ||
			is_chunk(type, "cHRM") ||
			is_chunk(type, "cICP") ||
			is_chunk(type, "mDCV") ||
			is_chunk(type, "cLLI")) {
			metadata.has_unknown_chunks = true;
		}

		if (is_chunk(type, "IDAT")) {
			found_idat = true;
		} else if (found_idat && !is_chunk(type, "IEND")) {
			// Un PNG ne doit pas reprendre IDAT après un autre chunk.
			// Les chunks inconnus restent conservés par prudence.
			if (is_chunk(type, "IDAT")) {
				error = "PNG contains non-contiguous IDAT chunks.";
				return false;
			}
		}

		position += static_cast<std::size_t>(length) + 12;

		if (is_chunk(type, "IEND")) {
			if (length != 0 || !found_idat) {
				error = "Invalid PNG IEND or missing IDAT.";
				return false;
			}

			found_iend = true;
			break;
		}
	}

	if (!found_ihdr || !found_idat || !found_iend ||
		position != input.size) {
		error = "Incomplete PNG structure.";
		return false;
	}

	metadata.safe_to_optimize =
		!metadata.animated &&
		!metadata.has_exif &&
		!metadata.has_icc &&
		!metadata.has_text &&
		!metadata.high_bit_depth &&
		!metadata.has_unknown_chunks;

	metadata.reason = metadata.safe_to_optimize
		? "PNG contains no detected metadata requiring preservation."
		: "PNG metadata, animation or high bit depth cannot be safely preserved.";

	output = std::move(metadata);
	return true;
}

} // namespace mediaopt::ios::detail
