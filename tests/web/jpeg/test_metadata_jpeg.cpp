#include "image_internal.hpp"

#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

using namespace mediaopt::web;
using namespace mediaopt::web::detail;

static int failures = 0;
static int tests = 0;

static void marker(
    std::vector<std::uint8_t>& data,
    std::uint8_t code,
    const std::vector<std::uint8_t>& payload
) {
    data.push_back(0xFF);
    data.push_back(code);

    const std::uint16_t length =
        static_cast<std::uint16_t>(payload.size() + 2);

    data.push_back(static_cast<std::uint8_t>(length >> 8));
    data.push_back(static_cast<std::uint8_t>(length));

    data.insert(data.end(), payload.begin(), payload.end());
}


static void insert_marker_before_sos(
    std::vector<std::uint8_t>& data,
    std::uint8_t code,
    const std::vector<std::uint8_t>& payload
) {
    std::vector<std::uint8_t> segment;
    marker(segment, code, payload);

    for (std::size_t i = 0; i + 1 < data.size(); ++i) {
        if (data[i] == 0xFF && data[i + 1] == 0xDA) {
            data.insert(
                data.begin() + static_cast<std::vector<std::uint8_t>::difference_type>(i),
                segment.begin(),
                segment.end()
            );
            return;
        }
    }
}

static void add_valid_tables(std::vector<std::uint8_t>& data) {
    marker(data, 0xDB, {
        0x00,
        1, 1, 1, 1, 1, 1, 1, 1,
        1, 1, 1, 1, 1, 1, 1, 1,
        1, 1, 1, 1, 1, 1, 1, 1,
        1, 1, 1, 1, 1, 1, 1, 1,
        1, 1, 1, 1, 1, 1, 1, 1,
        1, 1, 1, 1, 1, 1, 1, 1,
        1, 1, 1, 1, 1, 1, 1, 1,
        1, 1, 1, 1, 1, 1, 1, 1
    });

    marker(data, 0xC4, {
        0x00,
        1, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0,
        0
    });

    marker(data, 0xC4, {
        0x10,
        1, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0,
        0
    });
}

static std::size_t sos_table_selector_offset(
    const std::vector<std::uint8_t>& data
) {
    for (std::size_t i = 0; i + 6 < data.size(); ++i) {
        if (data[i] == 0xFF && data[i + 1] == 0xDA) {
            return i + 6;
        }
    }

    return data.size();
}

static std::vector<std::uint8_t> make_jpeg(
    bool progressive = false
) {
    std::vector<std::uint8_t> data = {0xFF, 0xD8};

    marker(data, progressive ? 0xC2 : 0xC0, {
        8, 0, 1, 0, 1, 1, 1, 0x11, 0
    });

    add_valid_tables(data);

    if (progressive) {
        marker(data, 0xDA, {1, 1, 0, 0, 0, 0});
        data.insert(data.end(), {0x11, 0xFF, 0x00, 0x22});

        marker(data, 0xDA, {1, 1, 0, 1, 63, 0});
        data.insert(data.end(), {0x33, 0x44});
    } else {
        marker(data, 0xDA, {1, 1, 0, 0, 63, 0});
        data.insert(data.end(), {0x11, 0xFF, 0x00, 0x22});
    }

    data.push_back(0xFF);
    data.push_back(0xD9);

    return data;
}

static std::vector<std::uint8_t> make_restart_jpeg(
    const std::vector<std::uint8_t>& restart_codes,
    const std::vector<std::uint8_t>& dri_payload = {0, 1},
    bool include_dri = true
) {
    std::vector<std::uint8_t> data = {0xFF, 0xD8};

    marker(data, 0xC0, {
        8, 0, 1, 0, 24,
        1, 1, 0x11, 0
    });

    add_valid_tables(data);

    if (include_dri) {
        marker(data, 0xDD, dri_payload);
    }

    marker(data, 0xDA, {1, 1, 0, 0, 63, 0});

    data.push_back(0x11);

    for (const std::uint8_t code : restart_codes) {
        data.push_back(0xFF);
        data.push_back(code);
        data.push_back(0x22);
    }

    data.push_back(0xFF);
    data.push_back(0xD9);

    return data;
}

static std::vector<std::uint8_t> make_two_component_jpeg(
    bool duplicate_sof_id = false,
    bool unknown_sos_id = false,
    bool duplicate_sos_id = false
) {
    std::vector<std::uint8_t> data = {0xFF, 0xD8};

    const std::uint8_t second_sof_id =
        duplicate_sof_id ? 1 : 2;

    const std::uint8_t second_sos_id =
        duplicate_sos_id ? 1 :
        unknown_sos_id ? 3 : 2;

    marker(data, 0xC0, {
        8,
        0, 1,
        0, 1,
        2,
        1, 0x11, 0,
        second_sof_id, 0x11, 0
    });

    add_valid_tables(data);

    marker(data, 0xDA, {
        2,
        1, 0,
        second_sos_id, 0,
        0, 63, 0
    });

    data.push_back(0x11);
    data.push_back(0xFF);
    data.push_back(0xD9);

    return data;
}


static std::vector<std::uint8_t> make_sampling_jpeg(
    std::uint8_t y_sampling,
    std::uint8_t cb_sampling,
    std::uint8_t cr_sampling
) {
    std::vector<std::uint8_t> data = {0xFF, 0xD8};

    marker(data, 0xC0, {
        8, 0, 1, 0, 1,
        3,
        1, y_sampling, 0,
        2, cb_sampling, 0,
        3, cr_sampling, 0
    });

    add_valid_tables(data);

    marker(data, 0xDA, {
        3,
        1, 0,
        2, 0,
        3, 0,
        0, 63, 0
    });

    data.push_back(0x11);
    data.push_back(0xFF);
    data.push_back(0xD9);

    return data;
}


static std::vector<std::uint8_t> make_progressive_scans(
    const std::vector<std::vector<std::uint8_t>>& scans
) {
    std::vector<std::uint8_t> data = {0xFF, 0xD8};

    marker(data, 0xC2, {
        8, 0, 1, 0, 1,
        1, 1, 0x11, 0
    });

    add_valid_tables(data);

    for (const auto& scan_payload : scans) {
        marker(data, 0xDA, scan_payload);
        data.push_back(0x11);
    }

    data.push_back(0xFF);
    data.push_back(0xD9);

    return data;
}


static std::size_t find_segment(
    const std::vector<std::uint8_t>& data,
    std::uint8_t wanted,
    std::size_t occurrence = 0
) {
    std::size_t position = 2;

    while (position + 4 <= data.size()) {
        if (data[position] != 0xFF) {
            return data.size();
        }

        const std::size_t start = position;

        while (position < data.size() && data[position] == 0xFF) {
            ++position;
        }

        if (position >= data.size()) {
            return data.size();
        }

        const std::uint8_t code = data[position];

        if (code == 0xDA || code == 0xD9) {
            return data.size();
        }

        if (code == 0xD8 || code == 0x01 ||
            (code >= 0xD0 && code <= 0xD7)) {
            ++position;
            continue;
        }

        if (position + 2 >= data.size()) {
            return data.size();
        }

        const std::uint16_t length =
            static_cast<std::uint16_t>(
                (static_cast<std::uint16_t>(data[position + 1]) << 8) |
                data[position + 2]
            );

        if (length < 2 || length > data.size() - position - 1) {
            return data.size();
        }

        if (code == wanted) {
            if (occurrence == 0) {
                return start;
            }

            --occurrence;
        }

        position += 1 + length;
    }

    return data.size();
}

static bool remove_segment(
    std::vector<std::uint8_t>& data,
    std::uint8_t code,
    std::size_t occurrence = 0
) {
    const std::size_t start = find_segment(data, code, occurrence);

    if (start == data.size()) {
        return false;
    }

    std::size_t position = start + 1;

    while (position < data.size() && data[position] == 0xFF) {
        ++position;
    }

    const std::uint16_t length =
        static_cast<std::uint16_t>(
            (static_cast<std::uint16_t>(data[position + 1]) << 8) |
            data[position + 2]
        );

    const std::size_t end = position + 1 + length;

    data.erase(
        data.begin() + static_cast<std::ptrdiff_t>(start),
        data.begin() + static_cast<std::ptrdiff_t>(end)
    );

    return true;
}


static bool append_segment_payload(
    std::vector<std::uint8_t>& data,
    std::uint8_t code,
    const std::vector<std::uint8_t>& extra
) {
    const std::size_t start = find_segment(data, code);

    if (start == data.size() || start + 4 > data.size()) {
        return false;
    }

    const std::uint16_t old_length =
        static_cast<std::uint16_t>(
            (static_cast<std::uint16_t>(data[start + 2]) << 8) |
            data[start + 3]
        );

    if (extra.size() > 65535U - old_length) {
        return false;
    }

    const std::size_t end = start + 2 + old_length;

    data.insert(
        data.begin() + static_cast<std::ptrdiff_t>(end),
        extra.begin(),
        extra.end()
    );

    const std::uint16_t new_length =
        static_cast<std::uint16_t>(old_length + extra.size());

    data[start + 2] = static_cast<std::uint8_t>(new_length >> 8);
    data[start + 3] = static_cast<std::uint8_t>(new_length);

    return true;
}

static bool scan(const std::vector<std::uint8_t>& data) {
    ImageMetadata metadata{};
    std::string error;

    return scan_jpeg_metadata(
        {data.data(), data.size()},
        metadata,
        error
    );
}

static void expect_valid(
    const std::string& name,
    const std::vector<std::uint8_t>& data
) {
    ++tests;

    if (!scan(data)) {
        ++failures;
        std::cout << "[FAIL] " << name << " (rejected unexpectedly)\n";
    } else {
        std::cout << "[PASS] " << name << '\n';
    }
}

static void expect_invalid(
    const std::string& name,
    const std::vector<std::uint8_t>& data
) {
    ++tests;

    if (scan(data)) {
        ++failures;
        std::cout << "[FAIL] " << name << " (accepted unexpectedly)\n";
    } else {
        std::cout << "[PASS] " << name << '\n';
    }
}

int main() {
    expect_valid("Baseline JPEG", make_jpeg());
    expect_valid("Progressive JPEG", make_jpeg(true));
    expect_valid("Two-component JPEG", make_two_component_jpeg());

    expect_valid(
        "Sampling factors total below MCU limit",
        make_sampling_jpeg(0x22, 0x11, 0x11)
    );

    expect_valid(
        "Sampling factors total exactly MCU limit",
        make_sampling_jpeg(0x42, 0x11, 0x11)
    );

    expect_invalid(
        "Sampling factors exceed MCU block limit",
        make_sampling_jpeg(0x42, 0x21, 0x11)
    );

    expect_valid(
        "Restart markers RST0 RST1",
        make_restart_jpeg({0xD0, 0xD1})
    );

    expect_invalid(
        "Restart marker without DRI",
        make_restart_jpeg({0xD0}, {}, false)
    );

    expect_invalid(
        "Restart marker with zero DRI interval",
        make_restart_jpeg({0xD0}, {0, 0})
    );

    expect_invalid(
        "Restart sequence starts with RST1",
        make_restart_jpeg({0xD1})
    );

    expect_invalid(
        "Restart sequence skips RST1",
        make_restart_jpeg({0xD0, 0xD2})
    );

    expect_invalid(
        "Malformed DRI segment length",
        make_restart_jpeg({0xD0}, {0})
    );

    expect_valid(
        "DRI with no restart markers",
        make_restart_jpeg({}, {0, 1})
    );

    {
        auto data = make_jpeg();
        const std::size_t sof = find_segment(data, 0xC0);
        data[sof + 1] = 0xCC;
        expect_invalid("DAC coding marker unsupported", data);
    }

    {
        auto data = make_jpeg();
        const std::size_t sof = find_segment(data, 0xC0);
        data[sof + 1] = 0xDC;
        expect_invalid("DNL marker unsupported", data);
    }

    {
        auto data = make_jpeg();
        const std::size_t sof = find_segment(data, 0xC0);
        data[sof + 1] = 0xDF;
        expect_invalid("EXP marker unsupported", data);
    }

    {
        auto data = make_jpeg();
        insert_marker_before_sos(data, 0xEE, {
            'A', 'd', 'o', 'b', 'e',
            0, 100, 0, 0, 0, 0, 0
        });

        ImageMetadata metadata{};
        std::string error;

        const bool valid = scan_jpeg_metadata(
            {data.data(), data.size()},
            metadata,
            error
        );

        ++tests;

        if (!valid || !metadata.has_adobe ||
            metadata.safe_to_optimize) {
            ++failures;
            std::cout << "[FAIL] Adobe APP14 must preserve original image\n";
        } else {
            std::cout << "[PASS] Adobe APP14 must preserve original image\n";
        }
    }

    {
        auto data = make_jpeg();

        const std::vector<std::uint8_t> adobe = {
            'A', 'd', 'o', 'b', 'e',
            0, 100, 0, 0, 0, 0, 0
        };

        insert_marker_before_sos(data, 0xEE, adobe);
        insert_marker_before_sos(data, 0xEE, adobe);

        ImageMetadata metadata{};
        std::string error;

        const bool valid = scan_jpeg_metadata(
            {data.data(), data.size()},
            metadata,
            error
        );

        ++tests;

        if (!valid || !metadata.has_adobe ||
            metadata.safe_to_optimize) {
            ++failures;
            std::cout << "[FAIL] Duplicate Adobe APP14 segments must preserve original image\\n";
        } else {
            std::cout << "[PASS] Duplicate Adobe APP14 segments must preserve original image\\n";
        }
    }

    {
        auto data = make_jpeg();

        insert_marker_before_sos(data, 0xEE, {
            'A', 'd', 'o', 'b', 'e',
            0, 100, 0, 0, 0, 0, 0
        });

        insert_marker_before_sos(data, 0xEE, {
            'A', 'd', 'o', 'b', 'e',
            0, 100, 0, 0, 0, 0, 1
        });

        ImageMetadata metadata{};
        std::string error;

        const bool valid = scan_jpeg_metadata(
            {data.data(), data.size()},
            metadata,
            error
        );

        ++tests;

        if (!valid || !metadata.has_adobe ||
            metadata.safe_to_optimize) {
            ++failures;
            std::cout << "[FAIL] Conflicting Adobe APP14 transforms must preserve original image\\n";
        } else {
            std::cout << "[PASS] Conflicting Adobe APP14 transforms must preserve original image\\n";
        }
    }

    {
        auto data = make_jpeg();
        insert_marker_before_sos(data, 0xEE, {'A', 'd', 'o', 'b', 'e'});
        expect_invalid("Truncated Adobe APP14 segment", data);
    }

    {
        auto data = make_jpeg();
        insert_marker_before_sos(data, 0xEE, {
            'A', 'd', 'o', 'b', 'e',
            0, 100, 0, 0, 0, 0, 3
        });
        expect_invalid("Invalid Adobe APP14 transform", data);
    }

    {
        auto data = make_jpeg();
        data[13] = 0x00;
        expect_invalid("Zero SOF sampling factor", data);
    }

    {
        auto data = make_jpeg();
        data[13] = 0x50;
        expect_invalid("Invalid SOF sampling factor", data);
    }

    {
        auto data = make_jpeg();
        data[14] = 0x04;
        expect_invalid("Invalid quantization table selector", data);
    }

    expect_invalid(
        "Duplicate SOF component identifier",
        make_two_component_jpeg(true)
    );

    expect_invalid(
        "Unknown SOS component identifier",
        make_two_component_jpeg(false, true)
    );

    expect_invalid(
        "Duplicate SOS component identifier",
        make_two_component_jpeg(false, false, true)
    );

    {
        auto data = make_jpeg();
        data[sos_table_selector_offset(data)] = 0x40;
        expect_invalid("Invalid DC Huffman table selector", data);
    }

    {
        auto data = make_jpeg();
        data[sos_table_selector_offset(data)] = 0x04;
        expect_invalid("Invalid AC Huffman table selector", data);
    }


    expect_valid(
        "Progressive DC refinement",
        make_progressive_scans({
            {1, 1, 0, 0, 0, 0x01},
            {1, 1, 0, 0, 0, 0x10}
        })
    );

    expect_valid(
        "Progressive AC refinement",
        make_progressive_scans({
            {1, 1, 0, 0, 0, 0x00},
            {1, 1, 0, 1, 5, 0x01},
            {1, 1, 0, 1, 5, 0x10}
        })
    );

    expect_invalid(
        "Progressive AC before DC",
        make_progressive_scans({
            {1, 1, 0, 1, 5, 0x00}
        })
    );

    expect_invalid(
        "Duplicate progressive AC initial scan",
        make_progressive_scans({
            {1, 1, 0, 0, 0, 0x00},
            {1, 1, 0, 1, 5, 0x00},
            {1, 1, 0, 1, 5, 0x00}
        })
    );

    expect_invalid(
        "Invalid progressive refinement order",
        make_progressive_scans({
            {1, 1, 0, 0, 0, 0x01},
            {1, 1, 0, 0, 0, 0x21}
        })
    );


    {
        auto data = make_jpeg();
        const std::size_t offset = find_segment(data, 0xDB);
        data[offset + 4] = 0x04;
        expect_invalid("DQT invalid table identifier", data);
    }

    {
        auto data = make_jpeg();
        const std::size_t offset = find_segment(data, 0xDB);
        data[offset + 4] = 0x20;
        expect_invalid("DQT invalid precision", data);
    }

    {
        auto data = make_jpeg();
        const std::size_t offset = find_segment(data, 0xDB);
        data[offset + 5] = 0;
        expect_invalid("DQT zero coefficient", data);
    }

    {
        auto data = make_jpeg();
        const std::size_t offset = find_segment(data, 0xC4);
        data[offset + 4] = 0x20;
        expect_invalid("DHT invalid table class", data);
    }

    {
        auto data = make_jpeg();
        const std::size_t offset = find_segment(data, 0xC4);
        data[offset + 4] = 0x04;
        expect_invalid("DHT invalid table identifier", data);
    }

    {
        auto data = make_jpeg();
        const std::size_t offset = find_segment(data, 0xC4);
        data[offset + 5] = 3;
        expect_invalid("DHT oversubscribed Huffman tree", data);
    }

    {
        auto data = make_jpeg();
        remove_segment(data, 0xDB);
        expect_invalid("Missing quantization table", data);
    }

    {
        auto data = make_jpeg();
        remove_segment(data, 0xC4, 0);
        expect_invalid("Missing DC Huffman table", data);
    }

    {
        auto data = make_jpeg();
        remove_segment(data, 0xC4, 1);
        expect_invalid("Missing AC Huffman table", data);
    }


    {
        auto data = make_jpeg();

        std::vector<std::uint8_t> table(65, 1);
        table[0] = 0x01;

        if (append_segment_payload(data, 0xDB, table)) {
            expect_valid("Multiple DQT tables in one segment", data);
        } else {
            std::cerr << "[FAIL] Multiple DQT tables in one segment: fixture error\n";
            ++tests;
            ++failures;
        }
    }

    {
        auto data = make_jpeg();

        std::vector<std::uint8_t> table(18, 0);
        table[0] = 0x01;
        table[1] = 1;

        if (append_segment_payload(data, 0xC4, table)) {
            expect_valid("Multiple DHT tables in one segment", data);
        } else {
            std::cerr << "[FAIL] Multiple DHT tables in one segment: fixture error\n";
            ++tests;
            ++failures;
        }
    }

    {
        auto data = make_jpeg();

        std::vector<std::uint8_t> table(65, 1);
        table[0] = 0x00;

        if (append_segment_payload(data, 0xDB, table)) {
            expect_valid("DQT table redefinition", data);
        } else {
            std::cerr << "[FAIL] DQT table redefinition: fixture error\n";
            ++tests;
            ++failures;
        }
    }

    {
        auto data = make_jpeg();

        std::vector<std::uint8_t> table(18, 0);
        table[0] = 0x00;
        table[1] = 1;

        if (append_segment_payload(data, 0xC4, table)) {
            expect_valid("DHT table redefinition", data);
        } else {
            std::cerr << "[FAIL] DHT table redefinition: fixture error\n";
            ++tests;
            ++failures;
        }
    }


    {
        auto data = make_jpeg();
        const std::size_t offset = find_segment(data, 0xC4, 0);
        data[offset + 21] = 11;
        expect_valid("8-bit DC category 11", data);
    }

    {
        auto data = make_jpeg();
        const std::size_t offset = find_segment(data, 0xC4, 0);
        data[offset + 21] = 12;
        expect_invalid("8-bit DC category 12", data);
    }

    {
        auto data = make_jpeg();
        const std::size_t sof = find_segment(data, 0xC0);
        const std::size_t dht = find_segment(data, 0xC4, 0);
        data[sof + 1] = 0xC1;
        data[sof + 4] = 12;
        data[dht + 21] = 15;
        expect_valid("12-bit DC category 15", data);
    }

    {
        auto data = make_jpeg();
        const std::size_t sof = find_segment(data, 0xC0);
        const std::size_t dht = find_segment(data, 0xC4, 0);
        data[sof + 1] = 0xC1;
        data[sof + 4] = 12;
        data[dht + 21] = 16;
        expect_invalid("12-bit DC category 16", data);
    }

    {
        auto data = make_jpeg();
        const std::size_t dht = find_segment(data, 0xC4, 1);
        data[dht + 21] = 10;
        expect_valid("8-bit AC size 10", data);
    }

    {
        auto data = make_jpeg();
        const std::size_t dht = find_segment(data, 0xC4, 1);
        data[dht + 21] = 11;
        expect_invalid("8-bit AC size 11", data);
    }

    {
        auto data = make_jpeg();
        const std::size_t sof = find_segment(data, 0xC0);
        const std::size_t dht = find_segment(data, 0xC4, 1);
        data[sof + 1] = 0xC1;
        data[sof + 4] = 12;
        data[dht + 21] = 14;
        expect_valid("12-bit AC size 14", data);
    }

    {
        auto data = make_jpeg();
        const std::size_t sof = find_segment(data, 0xC0);
        const std::size_t dht = find_segment(data, 0xC4, 1);
        data[sof + 1] = 0xC1;
        data[sof + 4] = 12;
        data[dht + 21] = 15;
        expect_invalid("12-bit AC size 15", data);
    }

    {
        auto data = make_jpeg();
        const std::size_t sof = find_segment(data, 0xC0);
        data[sof + 4] = 12;
        expect_invalid("SOF0 rejects 12-bit precision", data);
    }

    {
        auto data = make_jpeg();
        const std::size_t sof = find_segment(data, 0xC0);
        data[sof + 1] = 0xC1;
        data[sof + 4] = 16;
        expect_invalid("SOF1 rejects 16-bit precision", data);
    }

    {
        auto data = make_jpeg(true);
        const std::size_t sof = find_segment(data, 0xC2);
        data[sof + 4] = 16;
        expect_invalid("SOF2 rejects 16-bit precision", data);
    }

    {
        auto data = make_jpeg();
        const std::size_t sof = find_segment(data, 0xC0);
        data[sof + 1] = 0xC1;
        data[sof + 4] = 12;
        expect_valid("SOF1 accepts 12-bit precision", data);
    }

    {
        auto data = make_jpeg(true);
        const std::size_t sof = find_segment(data, 0xC2);
        data[sof + 4] = 12;
        expect_valid("SOF2 accepts 12-bit precision", data);
    }

    {
        auto data = make_progressive_scans({
            {1, 1, 0, 0, 0, 0x00},
            {1, 1, 0, 1, 5, 0x01},
            {1, 1, 0, 1, 5, 0x10}
        });
        const std::size_t dht = find_segment(data, 0xC4, 1);
        data[dht + 21] = 0x01;
        expect_valid("Progressive AC refinement symbol size 1", data);
    }

    {
        auto data = make_progressive_scans({
            {1, 1, 0, 0, 0, 0x00},
            {1, 1, 0, 1, 5, 0x01},
            {1, 1, 0, 1, 5, 0x10}
        });
        const std::size_t dht = find_segment(data, 0xC4, 1);
        data[dht + 21] = 0x02;
        expect_invalid("Progressive AC refinement rejects size 2", data);
    }

    {
        auto data = make_jpeg();
        const std::size_t dht = find_segment(data, 0xC4, 1);
        data[dht + 21] = 0x10;
        expect_invalid("Sequential AC rejects EOBRUN symbol", data);
    }

    {
        auto data = make_progressive_scans({
            {1, 1, 0, 0, 0, 0x00},
            {1, 1, 0, 1, 5, 0x00}
        });
        const std::size_t dht = find_segment(data, 0xC4, 1);
        data[dht + 21] = 0x10;
        expect_valid("Progressive AC initial EOBRUN", data);
    }

    {
        auto data = make_progressive_scans({
            {1, 1, 0, 0, 0, 0x00},
            {1, 1, 0, 1, 5, 0x00}
        });
        const std::size_t dht = find_segment(data, 0xC4, 1);
        data[dht + 21] = 0xE0;
        expect_valid("Progressive AC initial long EOBRUN", data);
    }

    {
        auto data = make_progressive_scans({
            {1, 1, 0, 0, 0, 0x00},
            {1, 1, 0, 1, 5, 0x01},
            {1, 1, 0, 1, 5, 0x10}
        });
        const std::size_t dht = find_segment(data, 0xC4, 1);
        data[dht + 21] = 0x10;
        expect_valid("Progressive AC refinement EOBRUN", data);
    }

    std::cout << "\n========== RESULTS ==========\n";
    std::cout << "Tests: " << tests << '\n';
    std::cout << "Failures: " << failures << '\n';

    return failures == 0 ? 0 : 1;
}
