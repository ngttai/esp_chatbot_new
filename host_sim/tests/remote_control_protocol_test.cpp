#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#include "remote_control/rc_protocol.hpp"

#define CHECK(test) do { if (!(test)) { std::fprintf(stderr, "Remote control check failed at %d: %s\n", __LINE__, #test); return 1; } } while (false)

using namespace remote_control;

static std::vector<uint8_t> encode(const std::vector<uint8_t> &pixels)
{
    std::vector<uint8_t> out;
    rle16_encode(pixels.data(), pixels.size() / 2, [&out](const uint8_t *data, size_t size) {
        out.insert(out.end(), data, data + size);
    });
    return out;
}

static std::vector<uint8_t> decode(const std::vector<uint8_t> &data)
{
    std::vector<uint8_t> out;
    size_t index = 0;
    while (index < data.size()) {
        const uint8_t control = data[index++];
        if (control < 128) {
            const size_t count = (static_cast<size_t>(control) + 1) * 2;
            out.insert(out.end(), data.begin() + index, data.begin() + index + count);
            index += count;
        } else {
            for (int i = 0; i < control - 126; i++) {
                out.push_back(data[index]);
                out.push_back(data[index + 1]);
            }
            index += 2;
        }
    }
    return out;
}

static int test_parse()
{
    Command command;
    CHECK(parse_line("@rc 12 tap 180 120\r\n", command) == ParseResult::Ok);
    CHECK(command.id == 12 && command.name == "tap" && command.args.size() == 2);
    CHECK(command.args[0] == "180" && command.args[1] == "120");

    command = {};
    CHECK(parse_line("@rc 3 tap-label \"Run all tests\"", command) == ParseResult::Ok);
    CHECK(command.args.size() == 1 && command.args[0] == "Run all tests");

    command = {};
    CHECK(parse_line("@rc 4 tap-label \"a\\\"b\\\\\" tail", command) == ParseResult::Ok);
    CHECK(command.args.size() == 2 && command.args[0] == "a\"b\\" && command.args[1] == "tail");

    command = {};
    CHECK(parse_line("@rc 5 ping", command) == ParseResult::Ok && command.args.empty());

    // Lines that are not commands are ignored without an error reply.
    CHECK(parse_line("I (10) app: hello", command) == ParseResult::NotCommand);
    CHECK(parse_line("@rcx 1 ping", command) == ParseResult::NotCommand);
    CHECK(parse_line("", command) == ParseResult::NotCommand);
    CHECK(parse_line("@rc", command) == ParseResult::NotCommand);

    CHECK(parse_line("@rc x ping", command) == ParseResult::BadId);
    CHECK(parse_line("@rc 99999999999 ping", command) == ParseResult::BadId);
    CHECK(parse_line("@rc 7", command) == ParseResult::MissingName);
    CHECK(parse_line("@rc 7 tap-label \"open", command) == ParseResult::BadQuote);
    CHECK(parse_line("@rc 7 swipe 1 2 3 4 5 6 7 8 9", command) == ParseResult::TooManyArgs);
    return 0;
}

static int test_numbers()
{
    uint32_t u = 0;
    int32_t i = 0;
    CHECK(parse_uint("0", u) && u == 0);
    CHECK(parse_uint("4294967295", u) && u == 4294967295U);
    CHECK(!parse_uint("4294967296", u));
    CHECK(!parse_uint("", u) && !parse_uint("12a", u) && !parse_uint("-1", u));
    CHECK(parse_int("-15", i) && i == -15);
    CHECK(parse_int("2147483647", i) && i == 2147483647);
    CHECK(!parse_int("2147483648", i) && !parse_int("-", i) && !parse_int("1.5", i));
    return 0;
}

static int test_assembler()
{
    LineAssembler assembler;
    const std::string input = "@rc 1 ping\r\n\n@rc 2 state\n";
    std::vector<std::string> lines;
    for (const char c : input) {
        if (assembler.feed(c)) lines.push_back(assembler.line());
    }
    CHECK(lines.size() == 2 && lines[0] == "@rc 1 ping" && lines[1] == "@rc 2 state");

    // An overlong line is dropped whole; the next line is still received.
    lines.clear();
    const std::string noisy = std::string(MAX_LINE_BYTES + 50, 'x') + "\n@rc 3 wake\n";
    for (const char c : noisy) {
        if (assembler.feed(c)) lines.push_back(assembler.line());
    }
    CHECK(lines.size() == 1 && lines[0] == "@rc 3 wake");
    return 0;
}

static int test_checksum_and_base64()
{
    const char *digits = "123456789";
    CHECK(crc32_update(0, reinterpret_cast<const uint8_t *>(digits), 9) == 0xCBF43926U);
    // Feeding the data in pieces gives the same value.
    uint32_t crc = crc32_update(0, reinterpret_cast<const uint8_t *>(digits), 4);
    crc = crc32_update(crc, reinterpret_cast<const uint8_t *>(digits + 4), 5);
    CHECK(crc == 0xCBF43926U);

    const char *cases[][2] = {{"", ""}, {"f", "Zg=="}, {"fo", "Zm8="}, {"foo", "Zm9v"}, {"foobar", "Zm9vYmFy"}};
    for (const auto &item : cases) {
        std::string out;
        base64_append(reinterpret_cast<const uint8_t *>(item[0]), std::strlen(item[0]), out);
        CHECK(out == item[1]);
    }
    return 0;
}

static int test_rle()
{
    // A run of identical pixels becomes one three-byte record.
    std::vector<uint8_t> flat;
    for (int i = 0; i < 100; i++) { flat.push_back(0x12); flat.push_back(0x34); }
    CHECK(encode(flat) == (std::vector<uint8_t>{226, 0x12, 0x34}));

    // Runs longer than the record limit are split.
    std::vector<uint8_t> long_run;
    for (int i = 0; i < 130; i++) { long_run.push_back(1); long_run.push_back(2); }
    CHECK(encode(long_run) == (std::vector<uint8_t>{255, 1, 2, 0, 1, 2}));

    // Distinct pixels are kept as a literal block.
    CHECK(encode({1, 0, 2, 0, 3, 0}) == (std::vector<uint8_t>{2, 1, 0, 2, 0, 3, 0}));
    CHECK(encode({}).empty());

    // Mixed content round-trips, including literal blocks longer than one record.
    std::vector<uint8_t> mixed;
    uint32_t seed = 12345;
    for (int i = 0; i < 4000; i++) {
        seed = seed * 1103515245U + 12345U;
        const bool repeat = ((seed >> 16) & 7) < 3;
        const uint8_t low = static_cast<uint8_t>(seed >> 8);
        const uint8_t high = static_cast<uint8_t>(seed >> 20);
        const int count = repeat ? 1 + static_cast<int>((seed >> 24) & 0x3F) * 5 : 1;
        for (int n = 0; n < count; n++) { mixed.push_back(low); mixed.push_back(high); }
    }
    CHECK(decode(encode(mixed)) == mixed);
    std::vector<uint8_t> distinct;
    for (int i = 0; i < 300; i++) { distinct.push_back(static_cast<uint8_t>(i)); distinct.push_back(static_cast<uint8_t>(i >> 8)); }
    CHECK(decode(encode(distinct)) == distinct);
    CHECK(encode(distinct).size() == 300 * 2 + 3);
    return 0;
}

int main()
{
    if (test_parse() != 0 || test_numbers() != 0 || test_assembler() != 0 || test_checksum_and_base64() != 0 ||
            test_rle() != 0) return 1;
    return 0;
}
