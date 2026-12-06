#include "../image_internal.hpp"

#include <cstring>
#include <utility>

namespace mediaopt::ios::detail {
namespace {

bool is_sof_marker(std::uint8_t marker) noexcept {
    switch (marker) {
        case 0xC0:
        case 0xC1:
        case 0xC2:
        case 0xC3:
        case 0xC5:
        case 0xC6:
        case 0xC7:
        case 0xC9:
        case 0xCA:
        case 0xCB:
        case 0xCD:
        case 0xCE:
        case 0xCF:
            return true;

        default:
            return false;
    }
}

bool is_standalone_marker(std::uint8_t marker) noexcept {
    return marker == 0x01 ||
           (marker >= 0xD0 && marker <= 0xD7);
}

bool has_prefix(
    const std::uint8_t* data,
    std::size_t size,
    const char* prefix,
    std::size_t prefix_size
) noexcept {
    return size >= prefix_size &&
           std::memcmp(data, prefix, prefix_size) == 0;
}

// Avance jusqu'au prochain marqueur JPEG,
// en ignorant les octets échappés et les restart markers.
bool skip_entropy_data(
    ImageView input,
    std::size_t& position
) noexcept {
    while (position < input.size) {
        if (input.data[position] != 0xFF) {
            ++position;
            continue;
        }

        const std::size_t marker_start = position;
        ++position;

        while (position < input.size &&
               input.data[position] == 0xFF) {
            ++position;
        }

        if (position >= input.size) {
            return false;
        }

        const std::uint8_t marker = input.data[position];

        // Octet FF00 : octet FF échappé dans les données.
        if (marker == 0x00) {
            ++position;
            continue;
        }

        // Marqueurs de redémarrage dans les données compressées.
        if (marker >= 0xD0 && marker <= 0xD7) {
            ++position;
            continue;
        }

        position = marker_start;
        return true;
    }

    return false;
}

void inspect_application_segment(
    std::uint8_t marker,
    const std::uint8_t* data,
    std::size_t size,
    ImageMetadata& metadata
) noexcept {
    static constexpr char exif[] = "Exif\0\0";
    static constexpr char xmp[] =
        "http://ns.adobe.com/xap/1.0/\0";
    static constexpr char icc[] = "ICC_PROFILE\0";
    static constexpr char photoshop[] = "Photoshop 3.0\0";

    switch (marker) {
        case 0xE1:
            if (has_prefix(data, size, exif, sizeof(exif) - 1)) {
                metadata.has_exif = true;
            } else if (has_prefix(
                           data, size, xmp, sizeof(xmp) - 1)) {
                metadata.has_xmp = true;
            } else {
                metadata.has_unknown_chunks = true;
            }
            break;

        case 0xE2:
            if (has_prefix(data, size, icc, sizeof(icc) - 1)) {
                metadata.has_icc = true;
            } else {
                metadata.has_unknown_chunks = true;
            }
            break;

        case 0xED:
            if (has_prefix(
                    data, size, photoshop, sizeof(photoshop) - 1)) {
                metadata.has_iptc = true;
            } else {
                metadata.has_unknown_chunks = true;
            }
            break;

        case 0xE0: {
            static constexpr char jfif[] = "JFIF\0";

            if (size < 14 ||
                std::memcmp(data, jfif, sizeof(jfif) - 1) != 0) {
                metadata.has_unknown_chunks = true;
                break;
            }

            const std::size_t thumbnail_width = data[12];
            const std::size_t thumbnail_height = data[13];

            const std::size_t thumbnail_size =
                thumbnail_width * thumbnail_height * 3;

            if (thumbnail_size != size - 14) {
                metadata.has_unknown_chunks = true;
            }

            break;
        }

        case 0xE3:
        case 0xE4:
        case 0xE5:
        case 0xE6:
        case 0xE7:
        case 0xE8:
        case 0xE9:
        case 0xEA:
        case 0xEB:
        case 0xEC:
        case 0xEE:
        case 0xEF:
            // Ces segments peuvent contenir des informations
            // qui ne seraient pas conservées par une recompression.
            metadata.has_unknown_chunks = true;
            break;

        default:
            metadata.has_unknown_chunks = true;
            break;
    }
}

} // namespace

bool scan_jpeg_metadata(
    ImageView input,
    ImageMetadata& output,
    std::string& error
) {
    output = {};
    error.clear();

    if (!input.valid() || input.size < 4) {
        error = "JPEG input is empty or too small.";
        return false;
    }

    if (input.data[0] != 0xFF || input.data[1] != 0xD8) {
        error = "Invalid JPEG SOI marker.";
        return false;
    }

    ImageMetadata metadata;
    metadata.format = ImageFormat::JPEG;

    std::size_t position = 2;

    bool found_frame = false;
    bool found_scan = false;
    bool found_eoi = false;

    while (position < input.size) {
        if (input.data[position] != 0xFF) {
            error = "Expected JPEG marker.";
            return false;
        }

        while (position < input.size &&
               input.data[position] == 0xFF) {
            ++position;
        }

        if (position >= input.size) {
            error = "Incomplete JPEG marker.";
            return false;
        }

        const std::uint8_t marker = input.data[position++];

        if (marker == 0x00 || marker == 0xD8) {
            error = "Unexpected JPEG marker.";
            return false;
        }

        if (marker == 0xD9) {
            found_eoi = true;
            break;
        }

        if (is_standalone_marker(marker)) {
            continue;
        }

        if (input.size - position < 2) {
            error = "Truncated JPEG segment length.";
            return false;
        }

        const std::uint16_t segment_length =
            static_cast<std::uint16_t>(
                (static_cast<std::uint16_t>(input.data[position]) << 8) |
                input.data[position + 1]
            );

        if (segment_length < 2 ||
            segment_length > input.size - position) {
            error = "Invalid JPEG segment length.";
            return false;
        }

        const std::size_t payload_size = segment_length - 2;
        const std::uint8_t* payload = input.data + position + 2;

        if (is_sof_marker(marker)) {
            if (found_frame || payload_size < 6) {
                error = "Invalid or unsupported JPEG frame.";
                return false;
            }

            const std::uint8_t precision = payload[0];

            const std::uint16_t height =
                static_cast<std::uint16_t>(
                    (static_cast<std::uint16_t>(payload[1]) << 8) |
                    payload[2]
                );

            const std::uint16_t width =
                static_cast<std::uint16_t>(
                    (static_cast<std::uint16_t>(payload[3]) << 8) |
                    payload[4]
                );

            const std::uint8_t components = payload[5];

            if (width == 0 || height == 0 ||
                components == 0 ||
                payload_size !=
                    6 + static_cast<std::size_t>(components) * 3) {
                error = "Invalid JPEG frame dimensions or components.";
                return false;
            }

            metadata.width = width;
            metadata.height = height;
            metadata.high_bit_depth = precision != 8;

            found_frame = true;
        } else if (marker >= 0xE0 && marker <= 0xEF) {
            inspect_application_segment(
                marker, payload, payload_size, metadata
            );
        } else if (marker == 0xFE) {
            metadata.has_comments = true;
        } else if (marker == 0xDA) {
            if (!found_frame || payload_size < 4) {
                error = "JPEG scan found without a valid frame.";
                return false;
            }

            found_scan = true;
        } else if (
            marker != 0xC4 && // DHT
            marker != 0xDB && // DQT
            marker != 0xDD && // DRI
            marker != 0xCC    // DAC
        ) {
            metadata.has_unknown_chunks = true;
        }

        position += segment_length;

        if (marker == 0xDA) {
            if (!skip_entropy_data(input, position)) {
                error = "Invalid or truncated JPEG scan data.";
                return false;
            }
        }
    }

    if (!found_frame || !found_scan || !found_eoi) {
        error = "Incomplete JPEG image.";
        return false;
    }

    if (position != input.size) {
        error = "Unexpected data after JPEG EOI marker.";
        return false;
    }

    metadata.safe_to_optimize =
        !metadata.animated &&
        !metadata.has_exif &&
        !metadata.has_icc &&
        !metadata.has_xmp &&
        !metadata.has_iptc &&
        !metadata.has_comments &&
        !metadata.has_text &&
        !metadata.has_unknown_chunks &&
        !metadata.high_bit_depth;

    metadata.reason = metadata.safe_to_optimize
        ? "JPEG contains no detected metadata requiring preservation."
        : "JPEG contains metadata or features that cannot yet be safely preserved.";

    output = std::move(metadata);
    return true;
}

} // namespace mediaopt::ios::detail
