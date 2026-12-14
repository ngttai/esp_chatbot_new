/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <string_view>
#include <vector>

// Text protocol of the remote control channel. Pure C++ so it builds on the host.
namespace remote_control {

inline constexpr std::string_view COMMAND_PREFIX = "@rc";
inline constexpr size_t MAX_LINE_BYTES = 200;
inline constexpr size_t MAX_ARGS = 8;

struct Command {
    uint32_t id = 0;
    std::string name;
    std::vector<std::string> args;
};

enum class ParseResult : uint8_t {
    Ok,
    NotCommand, // Line does not start with the prefix; ignore it silently.
    BadId,
    MissingName,
    BadQuote,
    TooManyArgs,
};

inline bool parse_uint(std::string_view text, uint32_t &value)
{
    if (text.empty() || text.size() > 10) return false;
    uint64_t result = 0;
    for (const char c : text) {
        if (c < '0' || c > '9') return false;
        result = result * 10 + static_cast<uint64_t>(c - '0');
    }
    if (result > UINT32_MAX) return false;
    value = static_cast<uint32_t>(result);
    return true;
}

inline bool parse_int(std::string_view text, int32_t &value)
{
    const bool negative = !text.empty() && text.front() == '-';
    uint32_t magnitude = 0;
    if (!parse_uint(negative ? text.substr(1) : text, magnitude) || magnitude > INT32_MAX) return false;
    value = negative ? -static_cast<int32_t>(magnitude) : static_cast<int32_t>(magnitude);
    return true;
}

// Splits on spaces; a double-quoted token may contain spaces, with \" and \\ escapes.
inline bool split_tokens(std::string_view text, std::vector<std::string> &tokens)
{
    size_t index = 0;
    while (index < text.size()) {
        while (index < text.size() && (text[index] == ' ' || text[index] == '\t')) index++;
        if (index >= text.size()) break;
        std::string token;
        if (text[index] == '"') {
            index++;
            bool closed = false;
            while (index < text.size()) {
                const char c = text[index++];
                if (c == '\\' && index < text.size()) {
                    token.push_back(text[index++]);
                } else if (c == '"') {
                    closed = true;
                    break;
                } else {
                    token.push_back(c);
                }
            }
            if (!closed) return false;
        } else {
            while (index < text.size() && text[index] != ' ' && text[index] != '\t') token.push_back(text[index++]);
        }
        tokens.push_back(std::move(token));
    }
    return true;
}

inline ParseResult parse_line(std::string_view line, Command &command)
{
    while (!line.empty() && (line.back() == '\r' || line.back() == '\n' || line.back() == ' ')) line.remove_suffix(1);
    if (line.substr(0, COMMAND_PREFIX.size()) != COMMAND_PREFIX) return ParseResult::NotCommand;
    line.remove_prefix(COMMAND_PREFIX.size());
    if (line.empty() || line.front() != ' ') return ParseResult::NotCommand;

    std::vector<std::string> tokens;
    if (!split_tokens(line, tokens)) return ParseResult::BadQuote;
    if (tokens.empty() || !parse_uint(tokens[0], command.id)) return ParseResult::BadId;
    if (tokens.size() < 2 || tokens[1].empty()) return ParseResult::MissingName;
    if (tokens.size() - 2 > MAX_ARGS) return ParseResult::TooManyArgs;
    command.name = std::move(tokens[1]);
    command.args.assign(std::make_move_iterator(tokens.begin() + 2), std::make_move_iterator(tokens.end()));
    return ParseResult::Ok;
}

// Collects received bytes into lines. An overlong line is dropped up to its terminator.
class LineAssembler {
public:
    // Returns true when a complete line is available in line().
    bool feed(char c)
    {
        if (c == '\n' || c == '\r') {
            const bool complete = !overflow_ && !buffer_.empty();
            if (complete) line_.swap(buffer_);
            buffer_.clear();
            overflow_ = false;
            return complete;
        }
        if (overflow_) return false;
        if (buffer_.size() >= MAX_LINE_BYTES) {
            overflow_ = true;
            buffer_.clear();
            return false;
        }
        buffer_.push_back(c);
        return false;
    }

    const std::string &line() const
    {
        return line_;
    }

private:
    std::string buffer_;
    std::string line_;
    bool overflow_ = false;
};

inline uint32_t crc32_update(uint32_t crc, const uint8_t *data, size_t size)
{
    crc = ~crc;
    for (size_t i = 0; i < size; i++) {
        crc ^= data[i];
        for (int bit = 0; bit < 8; bit++) crc = (crc >> 1) ^ (0xEDB88320U & (0U - (crc & 1U)));
    }
    return ~crc;
}

inline void base64_append(const uint8_t *data, size_t size, std::string &out)
{
    static constexpr char ALPHABET[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t i = 0;
    for (; i + 2 < size; i += 3) {
        const uint32_t v = (static_cast<uint32_t>(data[i]) << 16) | (static_cast<uint32_t>(data[i + 1]) << 8) | data[i + 2];
        out.push_back(ALPHABET[(v >> 18) & 0x3F]);
        out.push_back(ALPHABET[(v >> 12) & 0x3F]);
        out.push_back(ALPHABET[(v >> 6) & 0x3F]);
        out.push_back(ALPHABET[v & 0x3F]);
    }
    if (i + 1 == size) {
        const uint32_t v = static_cast<uint32_t>(data[i]) << 16;
        out.push_back(ALPHABET[(v >> 18) & 0x3F]);
        out.push_back(ALPHABET[(v >> 12) & 0x3F]);
        out.append("==");
    } else if (i + 2 == size) {
        const uint32_t v = (static_cast<uint32_t>(data[i]) << 16) | (static_cast<uint32_t>(data[i + 1]) << 8);
        out.push_back(ALPHABET[(v >> 18) & 0x3F]);
        out.push_back(ALPHABET[(v >> 12) & 0x3F]);
        out.push_back(ALPHABET[(v >> 6) & 0x3F]);
        out.push_back('=');
    }
}

// Run-length encoder for 16-bit pixels. Each record starts with a control byte:
// 0..127 means that many plus one literal pixels follow, 128..255 means the next
// pixel repeats control minus 126 times. Output goes to the sink in small pieces.
template <typename Sink>
void rle16_encode(const uint8_t *pixels, size_t pixel_count, Sink &&sink)
{
    static constexpr size_t MAX_LITERAL = 128;
    static constexpr size_t MAX_RUN = 129;
    uint8_t record[1 + MAX_LITERAL * 2];
    size_t index = 0;
    const auto same = [pixels](size_t a, size_t b) {
        return pixels[a * 2] == pixels[b * 2] && pixels[a * 2 + 1] == pixels[b * 2 + 1];
    };
    while (index < pixel_count) {
        size_t run = 1;
        while (index + run < pixel_count && run < MAX_RUN && same(index, index + run)) run++;
        if (run >= 2) {
            record[0] = static_cast<uint8_t>(run + 126);
            record[1] = pixels[index * 2];
            record[2] = pixels[index * 2 + 1];
            sink(static_cast<const uint8_t *>(record), static_cast<size_t>(3));
            index += run;
            continue;
        }
        size_t literal = 0;
        while (index + literal < pixel_count && literal < MAX_LITERAL) {
            const size_t at = index + literal;
            if (at + 1 < pixel_count && same(at, at + 1)) break;
            record[1 + literal * 2] = pixels[at * 2];
            record[2 + literal * 2] = pixels[at * 2 + 1];
            literal++;
        }
        record[0] = static_cast<uint8_t>(literal - 1);
        sink(static_cast<const uint8_t *>(record), 1 + literal * 2);
        index += literal;
    }
}

} // namespace remote_control
