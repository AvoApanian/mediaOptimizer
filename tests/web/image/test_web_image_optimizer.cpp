#include "mediaOptimizer/web_image_optimizer.hpp"

#include <array>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>

using mediaopt::web::Format;
using mediaopt::web::ImageConfig;
using mediaopt::web::ImageResult;
using mediaopt::web::ImageView;
using mediaopt::web::Status;
using mediaopt::web::optimize_image;

namespace {

int passed = 0;
int failed = 0;

void check(bool condition, const std::string& name) {
	if (condition) {
		++passed;
		std::cout << "[PASS] " << name << '\n';
	} else {
		++failed;
		std::cout << "[FAIL] " << name << '\n';
	}
}

std::vector<std::uint8_t> load_file(const char* path) {
	std::ifstream file(path, std::ios::binary);

	if (!file) {
		return {};
	}

	return {
		std::istreambuf_iterator<char>(file),
		std::istreambuf_iterator<char>()
	};
}

ImageResult optimize(const std::vector<std::uint8_t>& bytes) {
	return optimize_image(
		ImageView{bytes.data(), bytes.size()}
	);
}

bool validate_result(const ImageResult& result) {
	if (result.status == Status::Optimized) {
		return result.output_format == Format::WebP &&
			!result.output.empty() &&
			result.output.size() < result.input_size &&
			result.output_width > 0 &&
			result.output_height > 0;
	}

	if (result.status == Status::OriginalKept) {
		return !result.output.empty() &&
			result.output.size() == result.input_size &&
			result.output_format == result.input_format &&
			result.output_width == result.input_width &&
			result.output_height == result.input_height;
	}

	return false;
}

const char* status_name(Status status) {
	switch (status) {
		case Status::Optimized:
			return "Optimized";
		case Status::OriginalKept:
			return "OriginalKept";
		case Status::Error:
			return "Error";
	}

	return "Unknown";
}

void print_result(const char* name, const ImageResult& result) {
	std::cout << "\n========== " << name << " ==========\n";
	std::cout << "Status: " << status_name(result.status) << '\n';
	std::cout << "Input format: "
		<< static_cast<int>(result.input_format) << '\n';
	std::cout << "Output format: "
		<< static_cast<int>(result.output_format) << '\n';
	std::cout << "Input size: " << result.input_size << " bytes\n";
	std::cout << "Output size: " << result.output_size() << " bytes\n";
	std::cout << "Input dimensions: "
		<< result.input_width << "x" << result.input_height << '\n';
	std::cout << "Output dimensions: "
		<< result.output_width << "x" << result.output_height << '\n';
	std::cout << "Reason: "
		<< (result.reason.empty() ? "(none)" : result.reason) << '\n';
	std::cout << "Error: "
		<< (result.error.empty() ? "(none)" : result.error) << '\n';
}

}

int main(int argc, char** argv) {
	if (argc != 9) {
		std::cerr
			<< "Usage: test_web_image_optimizer PNG JPEG WEBP "
			<< "GRAY8 GRAY_ALPHA8 RGB8 RGB_DETAILED GRAY1\n";
		return 2;
	}

	const auto png = load_file(argv[1]);
	const auto jpeg = load_file(argv[2]);
	const auto webp = load_file(argv[3]);

	check(!png.empty(), "Load PNG fixture");
	check(!jpeg.empty(), "Load JPEG fixture");
	check(!webp.empty(), "Load WebP fixture");

	if (png.empty() || jpeg.empty() || webp.empty()) {
		return 2;
	}

	const ImageResult png_result = optimize(png);
	const ImageResult jpeg_result = optimize(jpeg);
	const ImageResult webp_result = optimize(webp);

	print_result("PNG", png_result);
	print_result("JPEG", jpeg_result);
	print_result("WebP", webp_result);

	check(png_result.success(), "PNG optimization returns a non-error result");
	check(jpeg_result.success(), "JPEG optimization returns a non-error result");
	check(webp_result.success(), "WebP optimization returns a non-error result");

	check(validate_result(png_result), "PNG result respects output invariants");
	check(validate_result(jpeg_result), "JPEG result respects output invariants");
	check(validate_result(webp_result), "WebP result respects output invariants");

	const std::array<const char*, 5> fixture_names = {
		"PNG grayscale 8-bit Adam7",
		"PNG grayscale 16-bit Adam7",
		"PNG RGB Adam7",
		"PNG grayscale with alpha Adam7",
		"PNG RGBA Adam7"
	};

	const std::array<Status, 5> expected_statuses = {
		Status::Optimized,
		Status::OriginalKept,
		Status::Optimized,
		Status::Optimized,
		Status::Optimized
	};

	for (std::size_t i = 0; i < fixture_names.size(); ++i) {
		const auto input = load_file(argv[i + 4]);

		check(!input.empty(), std::string("Load ") + fixture_names[i]);

		if (input.empty()) {
			continue;
		}

		const ImageResult result = optimize(input);

		print_result(fixture_names[i], result);

		check(
			result.status == expected_statuses[i],
			std::string(fixture_names[i]) + " expected status"
		);

		check(
			result.input_format == Format::PNG,
			std::string(fixture_names[i]) + " input format"
		);

		check(
			result.input_width == 32 && result.input_height == 32,
			std::string(fixture_names[i]) + " input dimensions"
		);

		check(
			result.success(),
			std::string(fixture_names[i]) + " returns no error"
		);

		check(
			validate_result(result),
			std::string(fixture_names[i]) + " output invariants"
		);
	}

	ImageConfig invalid_quality;
	invalid_quality.webp_quality = 101;

	const ImageResult quality_result = optimize_image(
		ImageView{png.data(), png.size()},
		invalid_quality
	);

	check(
		quality_result.status == Status::Error,
		"Reject invalid WebP quality"
	);

	ImageConfig invalid_dimension;
	invalid_dimension.max_dimension = 0;

	const ImageResult dimension_result = optimize_image(
		ImageView{png.data(), png.size()},
		invalid_dimension
	);

	check(
		dimension_result.status == Status::Error,
		"Reject zero maximum dimension"
	);

	ImageConfig invalid_psnr;
	invalid_psnr.min_psnr_db = -1.0;

	const ImageResult psnr_result = optimize_image(
		ImageView{png.data(), png.size()},
		invalid_psnr
	);

	check(
		psnr_result.status == Status::Error,
		"Reject negative PSNR threshold"
	);

	const ImageResult empty_result = optimize_image({});

	check(
		empty_result.status == Status::Error,
		"Reject empty input"
	);

	std::cout
		<< "\nPassed: " << passed
		<< "\nFailed: " << failed
		<< '\n';

	return failed == 0 ? 0 : 1;
}
