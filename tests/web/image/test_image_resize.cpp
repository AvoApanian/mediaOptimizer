#include "image_internal.hpp"

#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

using mediaopt::web::detail::DecodedImage;
using mediaopt::web::detail::resize_image;

namespace {

int passed = 0;
int failed = 0;

void check(bool condition, const char* name) {
    if (condition) {
        ++passed;
        std::cout << "[PASS] " << name << '\n';
    } else {
        ++failed;
        std::cerr << "[FAIL] " << name << '\n';
    }
}

DecodedImage make_image(
    std::uint32_t width,
    std::uint32_t height,
    std::uint8_t red,
    std::uint8_t green,
    std::uint8_t blue,
    std::uint8_t alpha
) {
    DecodedImage image;
    image.width = width;
    image.height = height;
    image.pixels.resize(
        static_cast<std::size_t>(width) * height * 4
    );

    for (std::size_t i = 0; i < image.pixels.size(); i += 4) {
        image.pixels[i] = red;
        image.pixels[i + 1] = green;
        image.pixels[i + 2] = blue;
        image.pixels[i + 3] = alpha;
    }

    return image;
}

}

int main() {
    DecodedImage output;
    std::string error;

    {
        const auto input = make_image(2, 1, 20, 40, 60, 255);

        check(
            resize_image(input, 4, output, error) &&
            output.width == 2 &&
            output.height == 1 &&
            output.pixels == input.pixels,
            "Do not upscale images"
        );
    }

    {
        const auto input = make_image(400, 200, 40, 80, 120, 255);

        check(
            resize_image(input, 100, output, error) &&
            output.width == 100 &&
            output.height == 50 &&
            output.valid(),
            "Preserve aspect ratio when downscaling"
        );

        check(
            output.pixels[0] == 40 &&
            output.pixels[1] == 80 &&
            output.pixels[2] == 120 &&
            output.pixels[3] == 255,
            "Preserve uniform image colors"
        );
    }

    {
        auto input = make_image(2, 1, 0, 0, 0, 255);

        input.pixels[0] = 255;
        input.pixels[1] = 0;
        input.pixels[2] = 0;

        input.pixels[4] = 0;
        input.pixels[5] = 0;
        input.pixels[6] = 255;
        input.pixels[7] = 0;

        check(
            resize_image(input, 1, output, error) &&
            output.width == 1 &&
            output.height == 1,
            "Resize image containing transparent pixels"
        );

        check(
            output.pixels[0] >= 250 &&
            output.pixels[1] <= 2 &&
            output.pixels[2] <= 2 &&
            output.pixels[3] >= 120 &&
            output.pixels[3] <= 136,
            "Premultiplied alpha prevents transparent color halos"
        );
    }

    {
        const auto input = make_image(2, 1, 255, 0, 255, 0);

        check(
            resize_image(input, 1, output, error) &&
            output.pixels[3] == 0 &&
            output.pixels[0] == 0 &&
            output.pixels[1] == 0 &&
            output.pixels[2] == 0,
            "Fully transparent pixels do not leak RGB colors"
        );
    }

    {
        DecodedImage input;
        input.width = 16;
        input.height = 16;
        input.pixels.resize(16 * 16 * 4);

        for (std::uint32_t y = 0; y < 16; ++y) {
            for (std::uint32_t x = 0; x < 16; ++x) {
                const std::uint8_t value =
                    ((x + y) % 2 == 0) ? 0 : 255;

                const std::size_t offset =
                    (static_cast<std::size_t>(y) * 16 + x) * 4;

                input.pixels[offset] = value;
                input.pixels[offset + 1] = value;
                input.pixels[offset + 2] = value;
                input.pixels[offset + 3] = 255;
            }
        }

        check(
            resize_image(input, 1, output, error) &&
            output.width == 1 &&
            output.height == 1,
            "Downscale high-frequency checkerboard"
        );

        check(
            output.pixels[0] >= 120 &&
            output.pixels[0] <= 136,
            "Anti-aliasing preserves average checkerboard brightness"
        );
    }

    {
        DecodedImage input;
        input.width = 0;
        input.height = 10;

        check(
            !resize_image(input, 10, output, error) &&
            !error.empty(),
            "Reject zero input dimensions"
        );
    }

    {
        const auto input = make_image(2, 2, 0, 0, 0, 255);

        check(
            !resize_image(input, 0, output, error) &&
            !error.empty(),
            "Reject zero maximum dimension"
        );
    }

    {
        DecodedImage input;
        input.width = 2;
        input.height = 2;
        input.pixels.resize(3);

        check(
            !resize_image(input, 1, output, error) &&
            !error.empty(),
            "Reject invalid RGBA buffer size"
        );
    }

    std::cout << "\nPassed: " << passed
              << "\nFailed: " << failed << '\n';

    return failed == 0 ? 0 : 1;
}
