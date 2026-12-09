#include <cstdio>
#include <cstring>
#include "sd_logger/log_ring.hpp"
#include "sd_logger/log_rotation.hpp"

#define CHECK(test) do { if (!(test)) { std::fprintf(stderr, "SD logger check failed at %d: %s\n", __LINE__, #test); return 1; } } while (false)

static int test_ring()
{
    char storage[8];
    char out[16] = {};
    LogRing ring(storage, sizeof(storage));
    CHECK(ring.size() == 0 && ring.capacity() == 8);
    CHECK(ring.write("abcde", 5));
    CHECK(ring.read(out, 3) == 3 && std::memcmp(out, "abc", 3) == 0);

    // Wraps around the end of the storage.
    CHECK(ring.write("fghij", 5));
    CHECK(ring.size() == 7);
    CHECK(ring.read(out, sizeof(out)) == 7 && std::memcmp(out, "defghij", 7) == 0);
    CHECK(ring.size() == 0);

    // A chunk that does not fit is rejected whole and counted.
    CHECK(ring.write("12345678", 8));
    CHECK(!ring.write("9", 1));
    CHECK(!ring.write("0", 1));
    CHECK(ring.size() == 8);
    CHECK(ring.take_dropped() == 2);
    CHECK(ring.take_dropped() == 0);
    CHECK(ring.read(out, 8) == 8 && std::memcmp(out, "12345678", 8) == 0);
    CHECK(!ring.write("123456789", 9));
    CHECK(ring.take_dropped() == 1);
    CHECK(ring.write("", 0) && ring.size() == 0);
    CHECK(ring.read(out, 4) == 0);
    return 0;
}

static int test_names()
{
    using namespace sd_log;
    char name[NAME_SIZE];
    CHECK(format_name(name, sizeof(name), {7, 0}) && std::strcmp(name, "boot-0007.log") == 0);
    CHECK(format_name(name, sizeof(name), {7, 3}) && std::strcmp(name, "boot-0007-3.log") == 0);
    CHECK(format_name(name, sizeof(name), {123456, 0}) && std::strcmp(name, "boot-123456.log") == 0);
    CHECK(!format_name(name, 8, {7, 0}));

    FileId id;
    CHECK(parse_name("boot-0007.log", id) && id.boot == 7 && id.part == 0);
    CHECK(parse_name("boot-0007-3.log", id) && id.boot == 7 && id.part == 3);
    CHECK(parse_name("BOOT-0012.LOG", id) && id.boot == 12 && id.part == 0);
    CHECK(parse_name("boot-123456-10.log", id) && id.boot == 123456 && id.part == 10);
    CHECK(!parse_name("boot-.log", id));
    CHECK(!parse_name("boot-0000.log", id));
    CHECK(!parse_name("boot-0007-.log", id));
    CHECK(!parse_name("boot-0007-0.log", id));
    CHECK(!parse_name("boot-0007.log.bak", id));
    CHECK(!parse_name("boot-0007.txt", id));
    CHECK(!parse_name("boot-99999999999.log", id));
    CHECK(!parse_name("notes.log", id));
    CHECK(!parse_name("", id));
    CHECK(id.boot == 123456 && id.part == 10);

    CHECK(older({1, 5}, {2, 0}));
    CHECK(older({2, 0}, {2, 1}));
    CHECK(!older({2, 1}, {2, 1}));
    return 0;
}

static int test_rotation()
{
    using namespace sd_log;
    const Limits limits{.file_bytes = 100, .total_bytes = 350, .max_files = 4};
    CHECK(!needs_new_part(0, 500, limits));
    CHECK(!needs_new_part(60, 40, limits));
    CHECK(needs_new_part(60, 41, limits));
    CHECK(needs_new_part(100, 1, limits));
    CHECK(needs_new_part(150, 1, limits));

    DirectoryUsage empty(5);
    CHECK(!empty.over(limits, 100) && empty.newest_boot() == 0);

    // Removes the oldest file first, by boot and then by part.
    DirectoryUsage usage(5);
    usage.add({3, 1}, 100);
    usage.add({2, 0}, 100);
    usage.add({3, 0}, 100);
    CHECK(usage.total() == 300 && usage.count() == 3 && usage.newest_boot() == 3);
    CHECK(!usage.over(limits, 50));
    CHECK(usage.over(limits, 100));
    CHECK(usage.oldest().boot == 2 && usage.oldest().part == 0);

    // The file count is capped as well.
    DirectoryUsage many(9);
    for (uint32_t boot = 1; boot <= 4; ++boot) many.add({boot, 0}, 1);
    CHECK(many.over(limits, 1));
    CHECK(many.oldest().boot == 1);

    // Files of the running boot are never chosen.
    DirectoryUsage own(5);
    own.add({5, 0}, 200);
    own.add({5, 1}, 200);
    CHECK(own.newest_boot() == 5);
    CHECK(!own.over(limits, 100));
    own.add({6, 0}, 10);
    CHECK(own.over(limits, 100) && own.oldest().boot == 6);
    return 0;
}

int main()
{
    if (test_ring() != 0 || test_names() != 0 || test_rotation() != 0) return 1;
    return 0;
}
