#pragma once
#include <algorithm>
#include <cstdint>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>

namespace majiro::checkpoint {
inline void require(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
}
inline void hex(std::string& output, uint32_t value) {
    static constexpr char digits[] = "0123456789abcdef";
    for (int shift = 28; shift >= 0; shift -= 4) output += digits[(value >> shift) & 15];
}
inline uint32_t unhex(const std::string& input, size_t& at) {
    require(at <= input.size() && input.size() - at >= 8, "truncated checkpoint pixel");
    uint32_t value = 0;
    for (int i = 0; i < 8; ++i) {
        char c = input[at++];
        require((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'), "invalid checkpoint hex");
        value = (value << 4) | uint32_t(c <= '9' ? c - '0' : c - 'a' + 10);
    }
    return value;
}
template<class Page> uint32_t pixel(const Page& page, size_t at) {
    return uint32_t(page.rgba[at * 4]) | uint32_t(page.rgba[at * 4 + 1]) << 8 |
        uint32_t(page.rgba[at * 4 + 2]) << 16 | uint32_t(page.rgba[at * 4 + 3]) << 24;
}
// Base64 keeps arbitrary RGBA literals safe inside the existing line command
// and Lua save codec, using four characters per three bytes instead of hex.
template<class Page> void literal(std::string& output, const Page& page, size_t first, size_t end) {
    static constexpr char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    const size_t bytes = (end - first) * 4;
    const auto* source = page.rgba.data() + first * 4;
    output += "B" + std::to_string(end - first) + ":";
    const auto start = output.size();
    output.resize(start + (bytes + 2) / 3 * 4);
    char* target = output.data() + start;
    size_t i = 0;
    for (; i + 3 <= bytes; i += 3, target += 4) {
        const uint32_t value = uint32_t(source[i]) << 16 | uint32_t(source[i + 1]) << 8 | source[i + 2];
        target[0] = alphabet[value >> 18];
        target[1] = alphabet[(value >> 12) & 63];
        target[2] = alphabet[(value >> 6) & 63];
        target[3] = alphabet[value & 63];
    }
    if (i < bytes) {
        const bool two = i + 1 < bytes;
        const uint32_t value = uint32_t(source[i]) << 16 | (two ? uint32_t(source[i + 1]) << 8 : 0);
        target[0] = alphabet[value >> 18];
        target[1] = alphabet[(value >> 12) & 63];
        target[2] = two ? alphabet[(value >> 6) & 63] : '=';
        target[3] = '=';
    }
}
inline unsigned unbase64(char value) {
    if (value >= 'A' && value <= 'Z') return unsigned(value - 'A');
    if (value >= 'a' && value <= 'z') return unsigned(value - 'a') + 26;
    if (value >= '0' && value <= '9') return unsigned(value - '0') + 52;
    if (value == '+') return 62;
    if (value == '/') return 63;
    throw std::runtime_error("invalid checkpoint base64");
}
template<class Page> const Page& page_value(const Page& page) { return page; }
template<class Page> const Page& page_value(const std::shared_ptr<const Page>& page) { return *page; }

// Data commands are bounded independently of the number/size of live pages.
// Literal blocks preserve arbitrary pixels; runs keep cleared pages small.
template<class Entry, class Append> size_t export_block(const Entry& entry, size_t at, Append append) {
    const auto& page = page_value(entry.second);
    const size_t count = page.rgba.size() / 4;
    require(at <= count && at % 4096 == 0, "invalid checkpoint pixel cursor");
    if (at == 0) {
        std::string palette;
        for (auto color : page.palette) hex(palette, color);
        append("page_state " + std::to_string(entry.first) + " " + std::to_string(page.w) +
            " " + std::to_string(page.h) + " " + std::to_string(page.depth) + " " +
            std::to_string(page.drawmode) + " " + std::to_string(page.antidata) + " " +
            std::to_string(page.owns_alpha) + " " + std::to_string(page.release_requested) +
            " " + std::to_string(page.alpha) + " " + palette);
    }
    if (at == count) return at;
    const size_t end = std::min(count, at + 4096);
    std::string data = "page_pixels " + std::to_string(entry.first) + " " + std::to_string(at) + " ";
    while (at < end) {
        const auto value = pixel(page, at);
        size_t run = 1;
        while (at + run < end && pixel(page, at + run) == value) ++run;
        if (run >= 3) {
            data += "R" + std::to_string(run) + ":";
            hex(data, value); at += run;
        } else {
            const size_t first = at;
            at += run;
            while (at < end) {
                if (at + 2 < end && pixel(page, at) == pixel(page, at + 1) &&
                    pixel(page, at) == pixel(page, at + 2)) break;
                ++at;
            }
            if (at - first < 2) {
                data += "L" + std::to_string(at - first) + ":";
                for (size_t i = first; i < at; ++i) hex(data, pixel(page, i));
            } else literal(data, page, first, at);
        }
    }
    append(data);
    return at;
}
// The legacy one-shot API remains bounded. Production saves consume one block
// at a time: graphics objects are already stored as independent bounded batches,
// so the total resident scene must not be restricted to one transport buffer.
template<class Map> std::string export_chunk(const Map& pages, int id, size_t offset) {
    auto entry = id == 0 ? pages.begin() : pages.find(id);
    require(id >= 0 && (id != 0 || offset == 0), "invalid checkpoint page cursor");
    require(entry != pages.end() || (id == 0 && pages.empty()), "unknown checkpoint page cursor");
    std::string body;
    if (entry != pages.end()) {
        offset = export_block(*entry, offset, [&](const std::string& command) {
            require(command.size() < 55000, "checkpoint pixel command too large");
            body += std::to_string(command.size()) + "\n" + command;
        });
        if (offset == page_value(entry->second).rgba.size() / 4) { ++entry; offset = 0; }
    }
    require(body.size() < 55000, "checkpoint pixel chunk too large");
    return "OK " + std::to_string(entry == pages.end() ? 0 : entry->first) + " " +
        std::to_string(offset) + "\n" + body;
}
template<class Map> std::string export_pages(const Map& pages) {
    std::string result = "OK\n";
    auto append = [&](const std::string& command) {
        require(command.size() < 55000, "checkpoint pixel command too large");
        require(result.size() + command.size() + 16 <= 16u * 1024 * 1024,
                "checkpoint pixels exceed portable save bound");
        result += std::to_string(command.size()) + "\n" + command;
    };
    for (const auto& entry : pages) {
        const size_t count = page_value(entry.second).rgba.size() / 4;
        size_t at = 0;
        do { at = export_block(entry, at, append); } while (at < count);
    }
    return result;
}
template<class Page> void restore_pixels(Page& page, size_t offset, const std::string& data) {
    const size_t capacity = page.rgba.size() / 4;
    require(offset <= capacity, "checkpoint pixel offset outside page");
    size_t at = 0, written = 0;
    auto put = [&](uint32_t value) {
        require(offset < capacity && ++written <= 4096, "checkpoint pixels outside page");
        for (unsigned channel = 0; channel < 4; ++channel)
            page.rgba[offset * 4 + channel] = uint8_t(value >> (channel * 8));
        ++offset;
    };
    while (at < data.size()) {
        const char kind = data[at++];
        require(kind == 'L' || kind == 'R' || kind == 'B', "invalid checkpoint pixel encoding");
        size_t count = 0, digits = 0;
        while (at < data.size() && data[at] >= '0' && data[at] <= '9') {
            require(++digits <= 4, "checkpoint pixel run exceeds bound");
            count = count * 10 + size_t(data[at++] - '0');
        }
        require(digits && count > 0 && count <= 4096 - written &&
            count <= capacity - offset && at < data.size() && data[at++] == ':',
            "invalid checkpoint pixel run");
        if (kind == 'R') {
            auto value = unhex(data, at);
            for (size_t i = 0; i < count; ++i) put(value);
        } else if (kind == 'L') {
            for (size_t i = 0; i < count; ++i) put(unhex(data, at));
        } else {
            const size_t bytes = count * 4, encoded = (bytes + 2) / 3 * 4;
            require(encoded <= data.size() - at, "truncated checkpoint base64");
            size_t decoded = 0;
            uint32_t packed = 0;
            for (size_t i = 0; i < encoded; i += 4) {
                const unsigned a = unbase64(data[at++]), b = unbase64(data[at++]);
                const bool third = decoded + 1 < bytes, fourth = decoded + 2 < bytes;
                const char c = data[at++], d = data[at++];
                require(third || (c == '=' && (b & 15) == 0), "invalid checkpoint base64 padding");
                const unsigned cv = third ? unbase64(c) : 0;
                require(fourth || (d == '=' && (!third || (cv & 3) == 0)), "invalid checkpoint base64 padding");
                const unsigned dv = fourth ? unbase64(d) : 0;
                const uint32_t value = (a << 18) | (b << 12) | (cv << 6) | dv;
                for (int shift = 16; shift >= 0 && decoded < bytes; shift -= 8) {
                    packed |= uint32_t(uint8_t(value >> shift)) << ((decoded % 4) * 8);
                    ++decoded;
                    if (decoded % 4 == 0) { put(packed); packed = 0; }
                }
            }
        }
    }
    require(written > 0, "empty checkpoint pixel data");
}
}
