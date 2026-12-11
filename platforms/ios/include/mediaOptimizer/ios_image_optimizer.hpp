#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace mediaopt::ios {

enum class Status : std::uint8_t {
	Optimized,
	OriginalKept,
	Error
};

enum class ImageFormat : std::uint8_t {
	Unknown,
	JPEG,
	PNG,
	WebP
};

struct ImageInput {
	const std::uint8_t* data = nullptr;
	std::size_t size = 0;

	[[nodiscard]] bool valid() const noexcept {
		return data != nullptr && size > 0;
	}
};

struct ImageConfig {
	int max_dim = 2560;
	int webp_quality = 80;
	double min_psnr_db = 22.0;
	std::size_t max_input_bytes = 128ULL * 1024ULL * 1024ULL;
};

struct ImageResult {
	Status status = Status::Error;

	ImageFormat input_format = ImageFormat::Unknown;
	ImageFormat output_format = ImageFormat::Unknown;

	std::uint32_t input_width = 0;
	std::uint32_t input_height = 0;

	std::uint32_t output_width = 0;
	std::uint32_t output_height = 0;

	std::vector<std::uint8_t> data;

	double psnr_db = 0.0;

	std::string reason;
	std::string error;

	[[nodiscard]] bool success() const noexcept {
		return status != Status::Error;
	}

	[[nodiscard]] bool was_optimized() const noexcept {
		return status == Status::Optimized;
	}
};

[[nodiscard]] ImageResult optimize_image(
	ImageInput input,
	const ImageConfig& config = {}
);

} // namespace mediaopt::ios
