#include "mediaOptimizer/video_optimizer.hpp"

#include <filesystem>
#include <iostream>

namespace fs = std::filesystem;

int main(int argc, char* argv[]) {
	if (argc < 2 || argc > 3) {
		std::cerr << "Usage: " << argv[0]
			<< " input [output]\n";
		return 1;
	}

	const fs::path input = argv[1];

	const fs::path output = argc == 3
		? fs::path(argv[2])
		: input.parent_path() /
			(input.stem().string() + "_out.mp4");

	mediaopt::VideoConfig config;

	const mediaopt::Result result =
		mediaopt::optimize_video(input, output, config);

	std::cout << "\n========== VIDEO OPTIMIZATION ==========\n";
	std::cout << "Input  : " << result.input_path << '\n';
	std::cout << "Output : " << result.output_path << '\n';

	if (!result.success()) {
		std::cerr << "Error  : " << result.error << '\n';
		return 1;
	}

	std::cout << "Input size  : " << result.input_size << " bytes\n";
	std::cout << "Output size : " << result.output_size << " bytes\n";

	if (result.status == mediaopt::Status::Optimized) {
		std::cout << "Status : Optimized\n";
	}
	else if (result.status == mediaopt::Status::OriginalKept) {
		std::cout << "Status : Original kept\n";
	}

	std::cout << "Reason : " << result.reason << '\n';
	std::cout << "========================================\n";

	return 0;
}
