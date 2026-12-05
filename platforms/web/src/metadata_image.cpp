#include "image_internal.hpp"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>

#include <webp/decode.h>
#include <webp/demux.h>
#include <webp/mux_types.h>

namespace mediaopt::web::detail {
namespace {

constexpr std::uint8_t png_signature[] = {
    0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A
};

bool set_error(std::string& error, const char* message) {
    error = message;
    return false;
}

std::uint32_t read_be32(const std::uint8_t* data) noexcept {
    return (static_cast<std::uint32_t>(data[0]) << 24) |
           (static_cast<std::uint32_t>(data[1]) << 16) |
           (static_cast<std::uint32_t>(data[2]) << 8) |
           static_cast<std::uint32_t>(data[3]);
}

std::uint32_t read_le32(const std::uint8_t* data) noexcept {
    return static_cast<std::uint32_t>(data[0]) |
           (static_cast<std::uint32_t>(data[1]) << 8) |
           (static_cast<std::uint32_t>(data[2]) << 16) |
           (static_cast<std::uint32_t>(data[3]) << 24);
}

std::uint32_t png_crc32(
    const std::uint8_t* data,
    std::size_t size
) noexcept {
    std::uint32_t crc = 0xFFFFFFFFU;

    for (std::size_t i = 0; i < size; ++i) {
        crc ^= data[i];

        for (unsigned int bit = 0; bit < 8; ++bit) {
            const std::uint32_t mask =
                0U - (crc & 1U);

            crc = (crc >> 1) ^ (0xEDB88320U & mask);
        }
    }

    return crc ^ 0xFFFFFFFFU;
}

bool is_png(ImageView input) noexcept {
    return input.data != nullptr &&
           input.size >= sizeof(png_signature) &&
           std::memcmp(
               input.data,
               png_signature,
               sizeof(png_signature)
           ) == 0;
}

bool is_jpeg(ImageView input) noexcept {
    return input.data != nullptr &&
           input.size >= 3 &&
           input.data[0] == 0xFF &&
           input.data[1] == 0xD8 &&
           input.data[2] == 0xFF;
}

bool is_webp(ImageView input) noexcept {
    return input.data != nullptr &&
           input.size >= 12 &&
           std::memcmp(input.data, "RIFF", 4) == 0 &&
           std::memcmp(input.data + 8, "WEBP", 4) == 0;
}

bool valid_png_chunk_type(const std::uint8_t* type) noexcept {
    for (std::size_t i = 0; i < 4; ++i) {
        const std::uint8_t c = type[i];

        if (!((c >= 'A' && c <= 'Z') ||
              (c >= 'a' && c <= 'z'))) {
            return false;
        }
    }

    return (type[2] & 0x20) == 0;
}

bool png_known_critical(const std::uint8_t* type) noexcept {
    return std::memcmp(type, "IHDR", 4) == 0 ||
           std::memcmp(type, "PLTE", 4) == 0 ||
           std::memcmp(type, "IDAT", 4) == 0 ||
           std::memcmp(type, "IEND", 4) == 0;
}

bool valid_png_bit_depth(
    std::uint8_t color_type,
    std::uint8_t bit_depth
) noexcept {
    switch (color_type) {
        case 0:
            return bit_depth == 1 ||
                   bit_depth == 2 ||
                   bit_depth == 4 ||
                   bit_depth == 8 ||
                   bit_depth == 16;

        case 2:
        case 4:
        case 6:
            return bit_depth == 8 || bit_depth == 16;

        case 3:
            return bit_depth == 1 ||
                   bit_depth == 2 ||
                   bit_depth == 4 ||
                   bit_depth == 8;

        default:
            return false;
    }
}

bool scan_png(
    ImageView input,
    ImageMetadata& metadata,
    std::string& error
) {
    if (!is_png(input)) {
        return set_error(error, "Invalid PNG signature.");
    }

    std::size_t position = sizeof(png_signature);

    bool found_ihdr = false;
    bool found_plte = false;
    bool found_idat = false;
    bool idat_finished = false;
    bool found_iend = false;

    std::uint8_t color_type = 0;
    std::uint8_t bit_depth = 0;

    metadata.format = Format::PNG;

    while (position < input.size) {
        if (input.size - position < 12) {
            return set_error(error, "Truncated PNG chunk header.");
        }

        const std::uint32_t chunk_length =
            read_be32(input.data + position);

        const std::uint8_t* type = input.data + position + 4;

        if (!valid_png_chunk_type(type)) {
            return set_error(error, "Invalid PNG chunk type.");
        }

        const std::size_t available = input.size - position - 12;

        if (chunk_length > available) {
            return set_error(error, "PNG chunk exceeds input bounds.");
        }

        const std::uint8_t* payload = type + 4;

        const std::size_t next_position =
            position + 12 + static_cast<std::size_t>(chunk_length);

        const std::uint32_t expected_crc =
            read_be32(payload + chunk_length);

        const std::uint32_t actual_crc =
            png_crc32(type, 4 + static_cast<std::size_t>(chunk_length));

        if (actual_crc != expected_crc) {
            return set_error(error, "PNG chunk CRC mismatch.");
        }

        const bool is_critical = (type[0] & 0x20) == 0;

        if (!found_ihdr && std::memcmp(type, "IHDR", 4) != 0) {
            return set_error(error, "PNG IHDR must be the first chunk.");
        }

        if (std::memcmp(type, "IHDR", 4) == 0) {
            if (found_ihdr || chunk_length != 13) {
                return set_error(error, "Invalid PNG IHDR chunk.");
            }

            metadata.width = read_be32(payload);
            metadata.height = read_be32(payload + 4);
            bit_depth = payload[8];
            color_type = payload[9];

            if (metadata.width == 0 || metadata.height == 0) {
                return set_error(error, "PNG dimensions cannot be zero.");
            }

            if (!valid_png_bit_depth(color_type, bit_depth)) {
                return set_error(error, "Invalid PNG color type or bit depth.");
            }

            if (payload[10] != 0 ||
                payload[11] != 0 ||
                payload[12] > 1) {
                return set_error(error, "Unsupported PNG compression, filter or interlace method.");
            }

            metadata.high_bit_depth = bit_depth > 8;
            found_ihdr = true;
        } else if (std::memcmp(type, "PLTE", 4) == 0) {
            if (found_plte || found_idat ||
                chunk_length == 0 ||
                chunk_length > 768 ||
                chunk_length % 3 != 0 ||
                color_type == 0 ||
                color_type == 4) {
                return set_error(error, "Invalid PNG PLTE chunk.");
            }

            found_plte = true;
        } else if (std::memcmp(type, "IDAT", 4) == 0) {
            if (idat_finished) {
                return set_error(error, "PNG IDAT chunks must be consecutive.");
            }

            if (color_type == 3 && !found_plte) {
                return set_error(error, "Indexed PNG is missing PLTE.");
            }

            found_idat = true;
        } else {
            if (found_idat && !idat_finished) {
                idat_finished = true;
            }

            if (std::memcmp(type, "IEND", 4) == 0) {
                if (!found_idat || chunk_length != 0) {
                    return set_error(error, "Invalid PNG IEND chunk.");
                }

                found_iend = true;

                if (next_position != input.size) {
                    return set_error(error, "Unexpected data after PNG IEND.");
                }

                position = next_position;
                break;
            }

            if (std::memcmp(type, "acTL", 4) == 0 ||
                std::memcmp(type, "fcTL", 4) == 0 ||
                std::memcmp(type, "fdAT", 4) == 0) {
                metadata.animated = true;
                metadata.safe_to_optimize = false;
                metadata.reason = "Animated PNG is not supported.";
            }

            if (std::memcmp(type, "eXIf", 4) == 0) {
                metadata.has_exif = true;
            } else if (std::memcmp(type, "iCCP", 4) == 0) {
                metadata.has_icc = true;
            } else if (std::memcmp(type, "tEXt", 4) == 0 ||
                       std::memcmp(type, "zTXt", 4) == 0 ||
                       std::memcmp(type, "iTXt", 4) == 0) {
                metadata.has_text = true;

                if (chunk_length >= 7 &&
                    std::memcmp(payload, "Comment", 7) == 0) {
                    metadata.has_comments = true;
                }

                if (chunk_length >= 16 &&
                    std::memcmp(payload, "XML:com.adobe.xmp", 16) == 0) {
                    metadata.has_xmp = true;
                }
            }

            if (!is_critical) {
                metadata.has_unknown_chunks = true;
            } else if (!png_known_critical(type)) {
                return set_error(error, "Unknown critical PNG chunk.");
            }
        }

        position = next_position;
    }

    if (!found_ihdr || !found_idat || !found_iend) {
        return set_error(error, "PNG is missing a required chunk.");
    }

    if (metadata.animated) {
        metadata.safe_to_optimize = false;
    } else if (metadata.has_exif ||
               metadata.has_icc ||
               metadata.has_xmp ||
               metadata.has_text ||
               metadata.has_unknown_chunks ||
               metadata.high_bit_depth) {
        metadata.safe_to_optimize = false;
        metadata.reason = "PNG contains metadata or features that cannot be safely preserved.";
    } else {
        metadata.safe_to_optimize = true;
    }

    return true;
}

bool known_webp_chunk(const std::uint8_t* type) noexcept {
    return std::memcmp(type, "VP8 ", 4) == 0 ||
           std::memcmp(type, "VP8L", 4) == 0 ||
           std::memcmp(type, "VP8X", 4) == 0 ||
           std::memcmp(type, "ALPH", 4) == 0 ||
           std::memcmp(type, "ANIM", 4) == 0 ||
           std::memcmp(type, "ANMF", 4) == 0 ||
           std::memcmp(type, "ICCP", 4) == 0 ||
           std::memcmp(type, "EXIF", 4) == 0 ||
           std::memcmp(type, "XMP ", 4) == 0;
}

bool scan_webp(
    ImageView input,
    ImageMetadata& metadata,
    std::string& error
) {
    if (!is_webp(input)) {
        return set_error(error, "Invalid WebP RIFF signature.");
    }

    const std::uint32_t riff_size = read_le32(input.data + 4);

    if (riff_size < 4 ||
        static_cast<std::uint64_t>(riff_size) + 8 != input.size) {
        return set_error(error, "Invalid WebP RIFF size.");
    }

    WebPData webp_data{};
    webp_data.bytes = input.data;
    webp_data.size = input.size;

    WebPDemuxer* demux = WebPDemux(&webp_data);

    if (demux == nullptr) {
        return set_error(error, "Invalid WebP container.");
    }

    const std::uint32_t width =
        WebPDemuxGetI(demux, WEBP_FF_CANVAS_WIDTH);

    const std::uint32_t height =
        WebPDemuxGetI(demux, WEBP_FF_CANVAS_HEIGHT);

    const std::uint32_t webp_format_flags =
        WebPDemuxGetI(demux, WEBP_FF_FORMAT_FLAGS);

    const std::uint32_t frame_count =
        WebPDemuxGetI(demux, WEBP_FF_FRAME_COUNT);

    WebPDemuxDelete(demux);

    if (width == 0 || height == 0 || frame_count == 0) {
        return set_error(error, "Invalid WebP dimensions or frame count.");
    }

    metadata.format = Format::WebP;
    metadata.width = width;
    metadata.height = height;

    metadata.has_icc = (webp_format_flags & ICCP_FLAG) != 0;
    metadata.has_exif = (webp_format_flags & EXIF_FLAG) != 0;
    metadata.has_xmp = (webp_format_flags & XMP_FLAG) != 0;
    metadata.animated =
        (webp_format_flags & ANIMATION_FLAG) != 0 || frame_count > 1;

    std::size_t position = 12;
    bool found_image_data = false;
    bool found_vp8x = false;

    while (position < input.size) {
        if (input.size - position < 8) {
            return set_error(error, "Truncated WebP chunk header.");
        }

        const std::uint8_t* type = input.data + position;
        const std::uint32_t chunk_size = read_le32(input.data + position + 4);

        const std::size_t remaining = input.size - position - 8;

        if (chunk_size > remaining) {
            return set_error(error, "WebP chunk exceeds RIFF bounds.");
        }

        const std::size_t padded_size =
            static_cast<std::size_t>(chunk_size) + (chunk_size & 1U);

        if (padded_size > remaining) {
            return set_error(error, "Truncated WebP chunk padding.");
        }

        const std::uint8_t* payload = input.data + position + 8;

        if (std::memcmp(type, "VP8X", 4) == 0) {
            if (found_vp8x || chunk_size != 10) {
                return set_error(error, "Invalid WebP VP8X chunk.");
            }

            found_vp8x = true;

            const std::uint8_t flags = payload[0];

            if ((flags & 0xC1U) != 0) {
                return set_error(error, "Invalid reserved WebP VP8X flags.");
            }

            metadata.animated = (flags & ANIMATION_FLAG) != 0;
            metadata.has_xmp = (flags & XMP_FLAG) != 0;
            metadata.has_exif = (flags & EXIF_FLAG) != 0;
            metadata.has_icc = (flags & ICCP_FLAG) != 0;
        } else if (std::memcmp(type, "ICCP", 4) == 0) {
            metadata.has_icc = true;
        } else if (std::memcmp(type, "EXIF", 4) == 0) {
            metadata.has_exif = true;
        } else if (std::memcmp(type, "XMP ", 4) == 0) {
            metadata.has_xmp = true;
        } else if (std::memcmp(type, "ANIM", 4) == 0 ||
                   std::memcmp(type, "ANMF", 4) == 0) {
            metadata.animated = true;
        }

        if (std::memcmp(type, "VP8 ", 4) == 0 ||
            std::memcmp(type, "VP8L", 4) == 0 ||
            std::memcmp(type, "ANMF", 4) == 0) {
            found_image_data = true;
        }

        if (!known_webp_chunk(type)) {
            metadata.has_unknown_chunks = true;
        }

        position += 8 + padded_size;
    }

    if (position != input.size || !found_image_data) {
        return set_error(error, "WebP is missing valid image data.");
    }

    if (metadata.animated) {
        metadata.safe_to_optimize = false;
        metadata.reason = "Animated WebP is not supported.";
    } else if (metadata.has_icc ||
               metadata.has_exif ||
               metadata.has_xmp ||
               metadata.has_unknown_chunks) {
        metadata.safe_to_optimize = false;
        metadata.reason = "WebP contains metadata or unknown chunks.";
    } else {
        metadata.safe_to_optimize = true;
    }

    return true;
}

}

bool scan_image_metadata(
    ImageView input,
    ImageMetadata& metadata,
    std::string& error
) {
    metadata = ImageMetadata{};
    error.clear();

    if (!input.valid()) {
        return set_error(error, "Invalid or empty image input.");
    }

    if (is_jpeg(input)) {
        metadata.format = Format::JPEG;
        return scan_jpeg_metadata(input, metadata, error);
    }

    if (is_png(input)) {
        return scan_png(input, metadata, error);
    }

    if (is_webp(input)) {
        return scan_webp(input, metadata, error);
    }

    return set_error(error, "Unsupported image format.");
}

}
