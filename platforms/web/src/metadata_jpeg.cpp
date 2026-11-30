#include "image_internal.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace mediaopt::web::detail {
namespace {

bool starts_with(
    const std::uint8_t* data,
    std::size_t size,
    const char* signature,
    std::size_t signature_size
) noexcept {
    return size >= signature_size &&
           std::memcmp(data, signature, signature_size) == 0;
}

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

bool is_supported_sof(std::uint8_t marker) noexcept {
    return marker == 0xC0 ||
           marker == 0xC1 ||
           marker == 0xC2;
}

bool set_error(std::string& error, const char* message) {
    error = message;
    return false;
}

}

bool scan_jpeg_metadata(
    ImageView input,
    ImageMetadata& metadata,
    std::string& error
) {
    if (!input.valid() || input.size < 4) {
        return set_error(error, "JPEG input is too small.");
    }

    if (input.data[0] != 0xFF || input.data[1] != 0xD8) {
        return set_error(error, "Invalid JPEG SOI marker.");
    }

    ImageMetadata result{};
    result.format = Format::JPEG;

    std::size_t position = 2;
    bool found_sof = false;
    bool found_sos = false;
    bool in_entropy = false;
    bool unsupported_process = false;

    std::array<bool, 256> icc_fragments{};
    std::uint16_t icc_fragment_count = 0;
    std::uint8_t icc_fragment_total = 0;

    while (position < input.size) {
        if (in_entropy) {
            bool found_marker = false;

            while (position < input.size) {
                if (input.data[position] != 0xFF) {
                    ++position;
                    continue;
                }

                const std::size_t marker_start = position;

                while (position < input.size &&
                       input.data[position] == 0xFF) {
                    ++position;
                }

                if (position >= input.size) {
                    return set_error(
                        error,
                        "Truncated JPEG marker in entropy data."
                    );
                }

                const std::uint8_t code = input.data[position];

                if (code == 0x00) {
                    ++position;
                    continue;
                }

                if (code >= 0xD0 && code <= 0xD7) {
                    ++position;
                    continue;
                }

                position = marker_start;
                found_marker = true;
                break;
            }

            if (!found_marker) {
                return set_error(
                    error,
                    "JPEG entropy data has no terminating marker."
                );
            }

            in_entropy = false;
        }

        if (position >= input.size ||
            input.data[position] != 0xFF) {
            return set_error(error, "Expected JPEG marker prefix.");
        }

        while (position < input.size &&
               input.data[position] == 0xFF) {
            ++position;
        }

        if (position >= input.size) {
            return set_error(error, "Truncated JPEG marker.");
        }

        const std::uint8_t marker = input.data[position++];

        if (marker == 0x00) {
            return set_error(
                error,
                "Unexpected stuffed byte outside JPEG entropy data."
            );
        }

        if (marker == 0xD9) {
            if (!found_sof || !found_sos) {
                return set_error(
                    error,
                    "JPEG ended before image data was complete."
                );
            }

            if (position != input.size) {
                return set_error(
                    error,
                    "Unexpected data after JPEG EOI marker."
                );
            }

            if (icc_fragment_total != 0) {
                if (icc_fragment_count != icc_fragment_total) {
                    return set_error(
                        error,
                        "JPEG ICC profile is missing fragments."
                    );
                }

                for (std::uint16_t i = 1;
                     i <= icc_fragment_total;
                     ++i) {
                    if (!icc_fragments[i]) {
                        return set_error(
                            error,
                            "JPEG ICC profile has an incomplete sequence."
                        );
                    }
                }
            }

            result.safe_to_optimize =
                !result.animated &&
                !result.has_exif &&
                !result.has_icc &&
                !result.has_xmp &&
                !result.has_iptc &&
                !result.has_comments &&
                !result.has_unknown_chunks &&
                !result.high_bit_depth &&
                !unsupported_process;

            if (unsupported_process) {
                result.reason = "Unsupported JPEG coding process.";
            } else if (result.has_exif) {
                result.reason = "JPEG contains EXIF metadata.";
            } else if (result.has_icc) {
                result.reason = "JPEG contains an ICC color profile.";
            } else if (result.has_xmp) {
                result.reason = "JPEG contains XMP metadata.";
            } else if (result.has_iptc) {
                result.reason = "JPEG contains IPTC or Photoshop metadata.";
            } else if (result.has_comments) {
                result.reason = "JPEG contains comment metadata.";
            } else if (result.has_unknown_chunks) {
                result.reason = "JPEG contains an unknown APP segment.";
            } else if (result.high_bit_depth) {
                result.reason = "JPEG precision is not 8-bit.";
            } else {
                result.reason = "JPEG metadata is safe for conversion.";
            }

            metadata = result;
            error.clear();
            return true;
        }

        if (marker == 0xD8 ||
            (marker >= 0xD0 && marker <= 0xD7)) {
            return set_error(
                error,
                "Unexpected standalone JPEG marker."
            );
        }

        if (marker == 0x01) {
            continue;
        }

        if (input.size - position < 2) {
            return set_error(error, "Truncated JPEG segment length.");
        }

        const std::uint16_t segment_length =
            static_cast<std::uint16_t>(
                (static_cast<std::uint16_t>(input.data[position]) << 8) |
                static_cast<std::uint16_t>(input.data[position + 1])
            );

        if (segment_length < 2 ||
            segment_length > input.size - position) {
            return set_error(error, "Invalid JPEG segment length.");
        }

        const std::size_t payload_size =
            static_cast<std::size_t>(segment_length) - 2;

        const std::uint8_t* payload =
            input.data + position + 2;

        if (is_sof_marker(marker)) {
            if (found_sof || payload_size < 6) {
                return set_error(
                    error,
                    "Invalid or duplicate JPEG frame header."
                );
            }

            const std::uint8_t precision = payload[0];

            const std::uint32_t height =
                (static_cast<std::uint32_t>(payload[1]) << 8) |
                payload[2];

            const std::uint32_t width =
                (static_cast<std::uint32_t>(payload[3]) << 8) |
                payload[4];

            const std::uint8_t components = payload[5];

            if (width == 0 || height == 0 ||
                components == 0 ||
                payload_size !=
                    6 + static_cast<std::size_t>(components) * 3) {
                return set_error(
                    error,
                    "Invalid JPEG frame dimensions or components."
                );
            }

            result.width = width;
            result.height = height;
            result.high_bit_depth = precision != 8;

            if (!is_supported_sof(marker)) {
                unsupported_process = true;
            }

            found_sof = true;
        } else if (marker >= 0xE0 && marker <= 0xEF) {
            switch (marker) {
                case 0xE0:
                    if (!starts_with(
                            payload, payload_size,
                            "JFIF\0", 5) &&
                        !starts_with(
                            payload, payload_size,
                            "JFXX\0", 5)) {
                        result.has_unknown_chunks = true;
                    }
                    break;

                case 0xE1:
                    if (starts_with(
                            payload, payload_size,
                            "Exif\0\0", 6)) {
                        result.has_exif = true;
                    } else if (starts_with(
                                   payload, payload_size,
                                   "http://ns.adobe.com/xap/1.0/",
                                   sizeof("http://ns.adobe.com/xap/1.0/") - 1)) {
                        result.has_xmp = true;
                    } else {
                        result.has_unknown_chunks = true;
                    }
                    break;

                case 0xE2:
                    if (starts_with(
                            payload, payload_size,
                            "ICC_PROFILE\0", 12)) {
                        if (payload_size <= 14) {
                            return set_error(
                                error,
                                "Invalid JPEG ICC profile fragment."
                            );
                        }

                        const std::uint8_t sequence = payload[12];
                        const std::uint8_t total = payload[13];

                        if (sequence == 0 ||
                            total == 0 ||
                            sequence > total) {
                            return set_error(
                                error,
                                "Invalid JPEG ICC fragment sequence."
                            );
                        }

                        if (icc_fragment_total != 0 &&
                            icc_fragment_total != total) {
                            return set_error(
                                error,
                                "Inconsistent JPEG ICC fragment count."
                            );
                        }

                        if (icc_fragments[sequence]) {
                            return set_error(
                                error,
                                "Duplicate JPEG ICC profile fragment."
                            );
                        }

                        icc_fragment_total = total;
                        icc_fragments[sequence] = true;
                        ++icc_fragment_count;
                        result.has_icc = true;
                    } else {
                        result.has_unknown_chunks = true;
                    }
                    break;

                case 0xED:
                    if (starts_with(
                            payload, payload_size,
                            "Photoshop 3.0\0", 14)) {
                        result.has_iptc = true;
                    } else {
                        result.has_unknown_chunks = true;
                    }
                    break;

                case 0xEE:
                    if (!starts_with(
                            payload, payload_size,
                            "Adobe", 5)) {
                        result.has_unknown_chunks = true;
                    }
                    break;

                default:
                    result.has_unknown_chunks = true;
                    break;
            }
        } else if (marker == 0xFE) {
            result.has_comments = true;
        } else if (marker == 0xDA) {
            if (!found_sof || payload_size < 4) {
                return set_error(
                    error,
                    "Invalid JPEG scan header."
                );
            }

            const std::uint8_t components = payload[0];

            if (components == 0 ||
                payload_size !=
                    4 + static_cast<std::size_t>(components) * 2) {
                return set_error(
                    error,
                    "Invalid JPEG scan component list."
                );
            }

            found_sos = true;
            in_entropy = true;
        } else {
            switch (marker) {
                case 0xDB:
                case 0xC4:
                case 0xCC:
                case 0xDD:
                case 0xDC:
                case 0xDF:
                    break;

                default:
                    return set_error(
                        error,
                        "Unsupported or invalid JPEG marker."
                    );
            }
        }

        position += segment_length;
    }

    return set_error(error, "JPEG is missing its EOI marker.");
}

}
