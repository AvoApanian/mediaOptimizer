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

bool parse_dqt(
    const std::uint8_t* payload,
    std::size_t size,
    std::array<bool, 4>& defined,
    std::array<std::uint8_t, 4>& precision
) noexcept {
    std::size_t position = 0;

    if (size == 0) {
        return false;
    }

    while (position < size) {
        const std::uint8_t info = payload[position++];
        const std::uint8_t pq = info >> 4;
        const std::uint8_t tq = info & 0x0F;

        if (pq > 1 || tq > 3) {
            return false;
        }

        const std::size_t bytes_per_value =
            pq == 0 ? 1 : 2;

        const std::size_t table_size = 64 * bytes_per_value;

        if (table_size > size - position) {
            return false;
        }

        for (std::size_t i = 0; i < 64; ++i) {
            std::uint16_t value = payload[position++];

            if (pq == 1) {
                value = static_cast<std::uint16_t>(
                    (value << 8) | payload[position++]
                );
            }

            if (value == 0) {
                return false;
            }
        }

        defined[tq] = true;
        precision[tq] = pq;
    }

    return true;
}

bool validate_dc_huffman_symbols(
    const std::array<bool, 256>& symbols,
    std::uint8_t maximum_category
) noexcept {
    for (std::size_t symbol = 0; symbol < symbols.size(); ++symbol) {
        if (symbols[symbol] && symbol > maximum_category) {
            return false;
        }
    }

    return true;
}

bool validate_ac_huffman_symbols(
    const std::array<bool, 256>& symbols,
    std::uint8_t maximum_size,
    bool progressive,
    bool refinement
) noexcept {
    for (std::size_t symbol = 0; symbol < symbols.size(); ++symbol) {
        if (!symbols[symbol]) {
            continue;
        }

        const std::uint8_t run =
            static_cast<std::uint8_t>(symbol >> 4);
        const std::uint8_t size =
            static_cast<std::uint8_t>(symbol & 0x0F);

        if (refinement) {
            if (size > 1) {
                return false;
            }
        } else if (!progressive && size == 0) {
            if (run != 0 && run != 15) {
                return false;
            }
        } else if (size > maximum_size) {
            return false;
        }
    }

    return true;
}

bool parse_dht(
    const std::uint8_t* payload,
    std::size_t size,
    std::array<std::array<bool, 4>, 2>& defined,
    std::array<std::array<std::array<bool, 256>, 4>, 2>&
        symbols_by_table
) noexcept {
    std::size_t position = 0;

    if (size == 0) {
        return false;
    }

    while (position < size) {
        const std::uint8_t info = payload[position++];
        const std::uint8_t table_class = info >> 4;
        const std::uint8_t table_id = info & 0x0F;

        if (table_class > 1 || table_id > 3 ||
            size - position < 16) {
            return false;
        }

        std::array<std::uint8_t, 16> counts{};
        std::size_t symbol_count = 0;
        int available_codes = 1;

        for (std::size_t i = 0; i < counts.size(); ++i) {
            counts[i] = payload[position + i];
            symbol_count += counts[i];

            available_codes =
                available_codes * 2 - counts[i];

            if (available_codes < 0) {
                return false;
            }
        }

        position += 16;

        if (symbol_count == 0 ||
            symbol_count > 256 ||
            symbol_count > size - position ||
            available_codes == 0) {
            return false;
        }

        std::array<bool, 256> symbols{};
        auto& stored_symbols =
            symbols_by_table[table_class][table_id];

        stored_symbols.fill(false);

        for (std::size_t i = 0; i < symbol_count; ++i) {
            const std::uint8_t symbol = payload[position++];

            if (symbols[symbol]) {
                return false;
            }

            symbols[symbol] = true;
            stored_symbols[symbol] = true;
        }

        defined[table_class][table_id] = true;
    }

    return true;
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
    std::uint8_t sof_marker = 0;
    std::uint16_t restart_interval = 0;
    std::uint8_t expected_restart_marker = 0;

    std::array<bool, 256> sof_component_ids{};
    std::array<std::uint8_t, 256> component_quantization_table{};
    std::array<bool, 256> sequential_component_seen{};

    std::array<bool, 4> quantization_tables{};
    std::array<std::uint8_t, 4> quantization_precision{};
    std::array<std::array<bool, 4>, 2> huffman_tables{};
    std::array<std::array<std::array<bool, 256>, 4>, 2>
        huffman_symbols{};
    std::array<std::array<std::int8_t, 64>, 256>
        progressive_coefficient_al{};

    for (auto& component : progressive_coefficient_al) {
        component.fill(-1);
    }
    std::uint8_t sof_component_count = 0;
    std::uint8_t sof_precision = 0;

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
                    const std::uint8_t expected =
                        static_cast<std::uint8_t>(
                            0xD0 + expected_restart_marker
                        );

                    if (restart_interval == 0) {
                        return set_error(
                            error,
                            "JPEG restart marker found without a DRI interval."
                        );
                    }

                    if (code != expected) {
                        return set_error(
                            error,
                            "JPEG restart markers are out of sequence."
                        );
                    }

                    expected_restart_marker =
                        static_cast<std::uint8_t>(
                            (expected_restart_marker + 1) & 7
                        );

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

            if (sof_marker == 0xC0 || sof_marker == 0xC1) {
                for (std::uint16_t id = 0; id < 256; ++id) {
                    if (sof_component_ids[id] &&
                        !sequential_component_seen[id]) {
                        return set_error(
                            error,
                            "JPEG is missing a sequential component scan."
                        );
                    }
                }
            } else if (sof_marker == 0xC2) {
                for (std::uint16_t id = 0; id < 256; ++id) {
                    if (sof_component_ids[id] &&
                        progressive_coefficient_al[id][0] < 0) {
                        return set_error(
                            error,
                            "Progressive JPEG is missing a DC scan."
                        );
                    }
                }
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
                !result.has_adobe &&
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
            } else if (result.has_adobe) {
                result.reason = "JPEG contains Adobe APP14 color metadata.";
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

            sof_marker = marker;
            const std::uint8_t precision = payload[0];

            if ((marker == 0xC0 && precision != 8) ||
                ((marker == 0xC1 || marker == 0xC2) &&
                 precision != 8 && precision != 12)) {
                return set_error(
                    error,
                    "Unsupported JPEG frame precision."
                );
            }

            sof_precision = precision;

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

            std::uint16_t total_sampling_blocks = 0;

            for (std::uint16_t i = 0; i < components; ++i) {
                const std::size_t offset =
                    6 + static_cast<std::size_t>(i) * 3;

                const std::uint8_t component_id = payload[offset];
                const std::uint8_t sampling = payload[offset + 1];
                const std::uint8_t horizontal = sampling >> 4;
                const std::uint8_t vertical = sampling & 0x0F;
                const std::uint8_t quantization_table =
                    payload[offset + 2];

                if (sof_component_ids[component_id]) {
                    return set_error(
                        error,
                        "Duplicate JPEG frame component identifier."
                    );
                }

                if (horizontal == 0 || horizontal > 4 ||
                    vertical == 0 || vertical > 4) {
                    return set_error(
                        error,
                        "Invalid JPEG component sampling factor."
                    );
                }

                total_sampling_blocks =
                    static_cast<std::uint16_t>(
                        total_sampling_blocks +
                        static_cast<std::uint16_t>(
                            horizontal * vertical
                        )
                    );

                if (total_sampling_blocks > 10) {
                    return set_error(
                        error,
                        "JPEG frame exceeds the maximum MCU sampling blocks."
                    );
                }

                if (quantization_table > 3) {
                    return set_error(
                        error,
                        "Invalid JPEG quantization table selector."
                    );
                }

                sof_component_ids[component_id] = true;
                component_quantization_table[component_id] =
                    quantization_table;
            }

            sof_component_count = components;

            result.width = width;
            result.height = height;
            result.high_bit_depth = precision != 8;

            if (!is_supported_sof(marker)) {
                unsupported_process = true;
            }

            found_sof = true;
        } else if (marker == 0xDB) {
            if (!parse_dqt(
                    payload,
                    payload_size,
                    quantization_tables,
                    quantization_precision)) {
                return set_error(
                    error,
                    "Invalid JPEG quantization table segment."
                );
            }
        } else if (marker == 0xC4) {
            if (!parse_dht(
                    payload,
                    payload_size,
                    huffman_tables,
                    huffman_symbols)) {
                return set_error(
                    error,
                    "Invalid JPEG Huffman table segment."
                );
            }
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
                    } else {
                        if (payload_size != 12 ||
                            payload[11] > 2) {
                            return set_error(
                                error,
                                "Invalid Adobe APP14 JPEG segment."
                            );
                        }

                        result.has_adobe = true;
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
                components > sof_component_count ||
                payload_size !=
                    4 + static_cast<std::size_t>(components) * 2) {
                return set_error(
                    error,
                    "Invalid JPEG scan component list."
                );
            }

            std::array<bool, 256> scan_component_ids{};

            for (std::uint16_t i = 0; i < components; ++i) {
                const std::size_t offset =
                    1 + static_cast<std::size_t>(i) * 2;

                const std::uint8_t component_id = payload[offset];
                const std::uint8_t tables = payload[offset + 1];
                const std::uint8_t dc_table = tables >> 4;
                const std::uint8_t ac_table = tables & 0x0F;

                if (!sof_component_ids[component_id]) {
                    return set_error(
                        error,
                        "Unknown JPEG scan component identifier."
                    );
                }

                if (scan_component_ids[component_id]) {
                    return set_error(
                        error,
                        "Duplicate JPEG scan component identifier."
                    );
                }

                if (dc_table > 3 || ac_table > 3) {
                    return set_error(
                        error,
                        "Invalid JPEG Huffman table selector."
                    );
                }

                scan_component_ids[component_id] = true;
            }

            const std::size_t spectral_offset =
                1 + static_cast<std::size_t>(components) * 2;

            const std::uint8_t spectral_start =
                payload[spectral_offset];
            const std::uint8_t spectral_end =
                payload[spectral_offset + 1];
            const std::uint8_t approximation =
                payload[spectral_offset + 2];

            const std::uint8_t successive_high =
                approximation >> 4;
            const std::uint8_t successive_low =
                approximation & 0x0F;

            if (sof_marker == 0xC0 || sof_marker == 0xC1) {
                if (spectral_start != 0 ||
                    spectral_end != 63 ||
                    approximation != 0) {
                    return set_error(
                        error,
                        "Invalid sequential JPEG scan parameters."
                    );
                }

                for (std::uint16_t i = 0; i < components; ++i) {
                    const std::size_t offset =
                        1 + static_cast<std::size_t>(i) * 2;

                    const std::uint8_t component_id = payload[offset];

                    if (sequential_component_seen[component_id]) {
                        return set_error(
                            error,
                            "JPEG component appears in multiple sequential scans."
                        );
                    }

                    sequential_component_seen[component_id] = true;
                }
            } else if (sof_marker == 0xC2) {
                if (spectral_start > 63 ||
                    spectral_end > 63 ||
                    spectral_start > spectral_end ||
                    successive_high > 13 ||
                    successive_low > 13 ||
                    (successive_high != 0 &&
                     successive_high != successive_low + 1)) {
                    return set_error(
                        error,
                        "Invalid progressive JPEG scan parameters."
                    );
                }

                if ((spectral_start == 0 && spectral_end != 0) ||
                    (spectral_start != 0 && components != 1)) {
                    return set_error(
                        error,
                        "Invalid progressive JPEG spectral selection."
                    );
                }

                for (std::uint16_t i = 0; i < components; ++i) {
                    const std::size_t offset =
                        1 + static_cast<std::size_t>(i) * 2;

                    const std::uint8_t component_id = payload[offset];

                    if (spectral_start != 0 &&
                        progressive_coefficient_al[component_id][0] < 0) {
                        return set_error(
                            error,
                            "Progressive JPEG AC scan precedes its DC scan."
                        );
                    }

                    for (std::uint16_t coefficient = spectral_start;
                         coefficient <= spectral_end;
                         ++coefficient) {
                        std::int8_t& previous_al =
                            progressive_coefficient_al[component_id][coefficient];

                        if (successive_high == 0) {
                            if (previous_al != -1) {
                                return set_error(
                                    error,
                                    "Duplicate progressive JPEG coefficient transmission."
                                );
                            }
                        } else if (previous_al !=
                                   static_cast<std::int8_t>(successive_high)) {
                            return set_error(
                                error,
                                "Invalid progressive JPEG coefficient refinement order."
                            );
                        }

                        previous_al =
                            static_cast<std::int8_t>(successive_low);
                    }
                }
            }

            if (is_supported_sof(sof_marker)) {
                const bool needs_dc_huffman =
                    sof_marker != 0xC2 ||
                    (spectral_start == 0 && successive_high == 0);

                const bool needs_ac_huffman =
                    sof_marker != 0xC2 ||
                    spectral_start != 0;

                for (std::uint16_t i = 0; i < components; ++i) {
                    const std::size_t offset =
                        1 + static_cast<std::size_t>(i) * 2;

                    const std::uint8_t component_id = payload[offset];
                    const std::uint8_t tables = payload[offset + 1];
                    const std::uint8_t dc_table = tables >> 4;
                    const std::uint8_t ac_table = tables & 0x0F;
                    const std::uint8_t quant_table =
                        component_quantization_table[component_id];

                    if (!quantization_tables[quant_table]) {
                        return set_error(
                            error,
                            "JPEG scan references an undefined quantization table."
                        );
                    }

                    if (sof_marker == 0xC0 &&
                        quantization_precision[quant_table] != 0) {
                        return set_error(
                            error,
                            "Baseline JPEG requires 8-bit quantization tables."
                        );
                    }

                    if (needs_dc_huffman &&
                        !huffman_tables[0][dc_table]) {
                        return set_error(
                            error,
                            "JPEG scan references an undefined DC Huffman table."
                        );
                    }

                    if (needs_ac_huffman &&
                        !huffman_tables[1][ac_table]) {
                        return set_error(
                            error,
                            "JPEG scan references an undefined AC Huffman table."
                        );
                    }

                    const std::uint8_t maximum_dc_category =
                        sof_precision == 8 ? 11 : 15;

                    const std::uint8_t maximum_ac_size =
                        sof_precision == 8 ? 10 : 14;

                    if (needs_dc_huffman &&
                        !validate_dc_huffman_symbols(
                            huffman_symbols[0][dc_table],
                            maximum_dc_category)) {
                        return set_error(
                            error,
                            "JPEG DC Huffman table contains an invalid category."
                        );
                    }

                    const bool ac_refinement =
                        sof_marker == 0xC2 &&
                        spectral_start != 0 &&
                        successive_high != 0;

                    if (needs_ac_huffman &&
                        !validate_ac_huffman_symbols(
                            huffman_symbols[1][ac_table],
                            maximum_ac_size,
                            sof_marker == 0xC2,
                            ac_refinement)) {
                        return set_error(
                            error,
                            "JPEG AC Huffman table contains an invalid symbol."
                        );
                    }
                }
            }

            expected_restart_marker = 0;
            found_sos = true;
            in_entropy = true;
        } else if (marker == 0xDD) {
            if (payload_size != 2) {
                return set_error(
                    error,
                    "Invalid JPEG restart interval segment."
                );
            }

            restart_interval =
                static_cast<std::uint16_t>(
                    (static_cast<std::uint16_t>(payload[0]) << 8) |
                    payload[1]
                );
        } else {
            switch (marker) {
                case 0xCC:
                case 0xDC:
                case 0xDF:
                    return set_error(
                        error,
                        "Unsupported JPEG coding marker."
                    );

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
