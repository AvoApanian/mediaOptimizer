#include "image_internal.hpp"

#include <cstdint>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>

using mediaopt::web::ImageView;
using mediaopt::web::Format;
using mediaopt::web::detail::ImageMetadata;
using mediaopt::web::detail::scan_image_metadata;

namespace {

int passed = 0;
int failed = 0;

void check(bool condition, const std::string& name) {
    if (condition) {
        ++passed;
        std::cout << "[PASS] " << name << '\n';
    } else {
        ++failed;
        std::cerr << "[FAIL] " << name << '\n';
    }
}

std::vector<std::uint8_t> load_file(const std::string& path) {
    std::ifstream file(path, std::ios::binary);

    if (!file) {
        return {};
    }

    return {
        std::istreambuf_iterator<char>(file),
        std::istreambuf_iterator<char>()
    };
}

bool scan(
    const std::vector<std::uint8_t>& data,
    ImageMetadata& metadata,
    std::string& error
) {
    return scan_image_metadata(
        ImageView{data.data(), data.size()},
        metadata,
        error
    );
}

}

int main(int argc, char** argv) {
    if (argc != 4) {
        std::cerr
            << "Usage: test_metadata_image <png_gray> <png_rgba> <webp>\n";
        return 2;
    }

    const auto png_gray = load_file(argv[1]);
    const auto png_rgba = load_file(argv[2]);
    const auto webp = load_file(argv[3]);

    check(!png_gray.empty(), "Load grayscale PNG fixture");
    check(!png_rgba.empty(), "Load RGBA PNG fixture");
    check(!webp.empty(), "Load WebP fixture");

    if (png_gray.empty() || png_rgba.empty() || webp.empty()) {
        return 2;
    }

    ImageMetadata metadata{};
    std::string error;

    check(
        scan(png_gray, metadata, error) &&
        metadata.format == Format::PNG &&
        metadata.width == 32 &&
        metadata.height == 32,
        "Valid grayscale PNG"
    );

    metadata = {};
    error.clear();

    check(
        scan(png_rgba, metadata, error) &&
        metadata.format == Format::PNG &&
        metadata.width == 91 &&
        metadata.height == 69,
        "Valid interlaced RGBA PNG"
    );

    auto corrupted_png = png_gray;
    corrupted_png[20] ^= 0x01;

    metadata = {};
    error.clear();

    check(
        !scan(corrupted_png, metadata, error) &&
        error.find("CRC") != std::string::npos,
        "Reject PNG with corrupted IHDR CRC"
    );

    auto truncated_png = png_gray;
    truncated_png.resize(20);

    metadata = {};
    error.clear();

    check(
        !scan(truncated_png, metadata, error),
        "Reject truncated PNG"
    );

    metadata = {};
    error.clear();

    check(
        scan(webp, metadata, error) &&
        metadata.format == Format::WebP &&
        metadata.width == 128 &&
        metadata.height == 128,
        "Valid WebP through WebPDemux"
    );

    auto corrupted_webp = webp;
    corrupted_webp[4] = 0;
    corrupted_webp[5] = 0;
    corrupted_webp[6] = 0;
    corrupted_webp[7] = 0;

    metadata = {};
    error.clear();

    check(
        !scan(corrupted_webp, metadata, error),
        "Reject WebP with invalid RIFF size"
    );

    std::cout << "\n";
    std::cout << "Passed: " << passed << '\n';
    std::cout << "Failed: " << failed << '\n';

    return failed == 0 ? 0 : 1;
}
