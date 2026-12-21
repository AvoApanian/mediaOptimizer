#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace mediaopt::web {

enum class VideoStatus : std::uint8_t {
	Optimized,
	OriginalKept,
	Error
};

struct VideoView {
	const std::uint8_t* data = nullptr;
	std::size_t size = 0;

	bool valid() const noexcept {
		return data != nullptr && size > 0;
	}
};

struct VideoConfig {
	double max_fps = 60.0;
	std::uint32_t max_width = 2560;
	std::uint32_t max_height = 1440;
	int crf = 35;

	std::size_t max_input_bytes = 512ULL * 1024ULL * 1024ULL;
};

struct VideoResult {
	VideoStatus status = VideoStatus::Error;

	std::vector<std::uint8_t> output;

	std::size_t input_size = 0;

	std::uint32_t input_width = 0;
	std::uint32_t input_height = 0;

	std::uint32_t output_width = 0;
	std::uint32_t output_height = 0;

	double input_fps = 0.0;
	double output_fps = 0.0;
	double duration_seconds = 0.0;

	std::string reason;
	std::string error;

	bool success() const noexcept {
		return status != VideoStatus::Error;
	}

	bool was_optimized() const noexcept {
		return status == VideoStatus::Optimized;
	}

	bool kept_original() const noexcept {
		return status == VideoStatus::OriginalKept;
	}

	std::size_t output_size() const noexcept {
		return output.size();
	}
};

[[nodiscard]] VideoResult optimize_video(
	VideoView input,
	const VideoConfig& config = {}
);

}
