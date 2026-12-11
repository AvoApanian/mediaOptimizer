
#include "image_internal.hpp"

#include <limits>

#include <png.h>

namespace mediaopt::ios::detail {
namespace {

constexpr std::uint64_t MAX_PIXELS =
	100ULL * 1000ULL * 1000ULL;

bool dimensions_valid(
	png_uint_32 width,
	png_uint_32 height
) noexcept {
	if (width == 0 || height == 0) {
		return false;
	}

	const std::uint64_t pixels =
		static_cast<std::uint64_t>(width) * height;

	return pixels <= MAX_PIXELS &&
		pixels <= std::numeric_limits<std::size_t>::max() / 4;
}

} // namespace

bool decode_png(
	ImageView input,
	DecodedImage& output,
	std::string& error
) {
	output = {};
	error.clear();

	if (!input.valid()) {
		error = "PNG input is empty.";
		return false;
	}

	png_image image{};
	image.version = PNG_IMAGE_VERSION;

	if (!png_image_begin_read_from_memory(
			&image,
			input.data,
			input.size)) {
		error = "Invalid PNG image.";
		png_image_free(&image);
		return false;
	}

	if (!dimensions_valid(image.width, image.height)) {
		error = "PNG dimensions exceed the supported limit.";
		png_image_free(&image);
		return false;
	}

	image.format = PNG_FORMAT_RGBA;

	try {
		output.width = image.width;
		output.height = image.height;
		output.pixels.resize(PNG_IMAGE_SIZE(image));
	} catch (...) {
		output = {};
		error = "Not enough memory to decode PNG.";
		png_image_free(&image);
		return false;
	}

	if (!png_image_finish_read(
			&image,
			nullptr,
			output.pixels.data(),
			0,
			nullptr)) {
		output = {};
		error = "PNG pixel decoding failed.";
		png_image_free(&image);
		return false;
	}

	png_image_free(&image);

	if (!output.valid()) {
		output = {};
		error = "Decoded PNG buffer has invalid dimensions.";
		return false;
	}

	return true;
}

} // namespace mediaopt::ios::detail
