#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <thread>
#include <vector>
#include <jpeglib.h>
#include "modules/clock_wallpaper/clock_wallpaper.h"
#include "modules/clock_wallpaper/clock_wallpaper_core.hpp"

namespace fs = std::filesystem;
using namespace std::chrono_literals;
using namespace clock_wallpaper;

#define CHECK(condition) do { if (!(condition)) { \
    std::fprintf(stderr, "check failed at line %d: %s\n", __LINE__, #condition); return 1; \
} } while (false)

namespace {

// Left half red, right half blue; `swap` reverses the two colours.
std::vector<uint8_t> jpeg(unsigned width, unsigned height, bool progressive = false, bool swap = false)
{
    jpeg_compress_struct c{};
    jpeg_error_mgr err{};
    c.err = jpeg_std_error(&err);
    jpeg_create_compress(&c);
    unsigned char *out = nullptr;
    unsigned long length = 0;
    jpeg_mem_dest(&c, &out, &length);
    c.image_width = width; c.image_height = height; c.input_components = 3; c.in_color_space = JCS_RGB;
    jpeg_set_defaults(&c);
    if (progressive) jpeg_simple_progression(&c);
    jpeg_start_compress(&c, TRUE);
    std::vector<uint8_t> row(width * 3);
    for (unsigned x = 0; x < width; ++x) {
        const bool red = (x < width / 2) != swap;
        row[x * 3] = red ? 255 : 0;
        row[x * 3 + 1] = 0;
        row[x * 3 + 2] = red ? 0 : 255;
    }
    for (unsigned y = 0; y < height; ++y) {
        JSAMPROW rows[] = {row.data()};
        jpeg_write_scanlines(&c, rows, 1);
    }
    jpeg_finish_compress(&c);
    std::vector<uint8_t> result(out, out + length);
    free(out);
    jpeg_destroy_compress(&c);
    return result;
}

void write(const fs::path &path, const std::vector<uint8_t> &bytes)
{
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    f.write(reinterpret_cast<const char *>(bytes.data()), bytes.size());
}

uint16_t pixel(const uint8_t *pixels, unsigned x, unsigned y)
{
    const uint8_t *p = pixels + (size_t(y) * kSize + x) * 2;
    return uint16_t(p[1]) << 8 | p[0];
}
bool red(uint16_t rgb) { return (rgb & 0xF800) >= 0xE000 && (rgb & 0x001F) < 0x04; }
bool blue(uint16_t rgb) { return (rgb & 0x001F) >= 0x1C && (rgb & 0xF800) < 0x2000; }

template<class Fn> bool wait_for(Fn fn)
{
    const auto deadline = std::chrono::steady_clock::now() + 3s;
    while (!fn()) {
        if (std::chrono::steady_clock::now() >= deadline) return false;
        std::this_thread::sleep_for(5ms);
    }
    return true;
}

int test_load(const fs::path &root)
{
    const fs::path file = root / "image.jpg";
    Pixels pixels;

    CHECK(load_static(file.c_str(), pixels) == LoadResult::Missing);
    CHECK(!pixels);

    write(file, jpeg(kSize, kSize));
    CHECK(load_static(file.c_str(), pixels) == LoadResult::Ok);
    CHECK(pixels);
    CHECK(red(pixel(pixels.get(), 8, 8)) && red(pixel(pixels.get(), 8, kSize - 8)));
    CHECK(blue(pixel(pixels.get(), kSize - 8, 8)) && blue(pixel(pixels.get(), kSize - 8, kSize - 8)));

    // A wide image keeps its centred square, so both colours stay visible.
    write(file, jpeg(720, 360));
    CHECK(load_static(file.c_str(), pixels) == LoadResult::Ok);
    CHECK(red(pixel(pixels.get(), 8, 180)) && blue(pixel(pixels.get(), kSize - 8, 180)));

    // A tall image is cropped top and bottom and scaled down.
    write(file, jpeg(512, 1024));
    CHECK(load_static(file.c_str(), pixels) == LoadResult::Ok);
    CHECK(red(pixel(pixels.get(), 8, 8)) && blue(pixel(pixels.get(), kSize - 8, kSize - 8)));

    // A small image is scaled up.
    write(file, jpeg(64, 48));
    CHECK(load_static(file.c_str(), pixels) == LoadResult::Ok);
    CHECK(red(pixel(pixels.get(), 8, 8)) && blue(pixel(pixels.get(), kSize - 8, kSize - 8)));

    write(file, jpeg(kMaxDimension + 1, 8));
    CHECK(load_static(file.c_str(), pixels) == LoadResult::Unsupported);
    CHECK(!pixels);

    write(file, jpeg(kSize, kSize, true));
    CHECK(load_static(file.c_str(), pixels) == LoadResult::Unsupported);

    auto oversized = jpeg(kSize, kSize);
    oversized.resize(kMaxEncoded + 1);
    write(file, oversized);
    CHECK(load_static(file.c_str(), pixels) == LoadResult::TooLarge);

    write(file, std::vector<uint8_t>(2048, 0x55));
    CHECK(load_static(file.c_str(), pixels) == LoadResult::Unsupported);

    write(file, {});
    CHECK(load_static(file.c_str(), pixels) == LoadResult::Unsupported);

    fs::create_directory(root / "folder.jpg");
    CHECK(load_static((root / "folder.jpg").c_str(), pixels) == LoadResult::Missing);
    return 0;
}

int test_tracker()
{
    FileTracker tracker;
    const FileStamp first{1000, 10};
    const FileStamp second{1000, 12};
    CHECK(tracker.update(true, false, {}) == Action::Keep);
    CHECK(tracker.update(true, true, first) == Action::Load);
    CHECK(tracker.update(true, true, first) == Action::Keep);
    // The card not answering leaves the wallpaper in place.
    CHECK(tracker.update(false, false, {}) == Action::Keep);
    CHECK(tracker.update(true, true, first) == Action::Keep);
    CHECK(tracker.update(true, true, second) == Action::Load);
    CHECK(tracker.update(true, false, {}) == Action::Clear);
    CHECK(tracker.update(true, false, {}) == Action::Keep);
    CHECK(tracker.update(true, true, second) == Action::Load);
    return 0;
}

int test_service(const fs::path &root)
{
    const fs::path directory = root / "wallpaper";
    const fs::path file = directory / "clock.jpg";
    fs::create_directory(directory);
    clock_wallpaper_set_directory(directory.c_str());

    CHECK(!clock_wallpaper_has_update());
    CHECK(clock_wallpaper_take() == nullptr);

    // No file: nothing to show and nothing reported.
    clock_wallpaper_request();
    std::this_thread::sleep_for(100ms);
    CHECK(!clock_wallpaper_has_update());

    write(file, jpeg(kSize, kSize));
    clock_wallpaper_request();
    CHECK(wait_for([] { return clock_wallpaper_has_update(); }));
    const uint8_t *shown = clock_wallpaper_take();
    CHECK(shown && red(pixel(shown, 8, 8)));
    CHECK(!clock_wallpaper_has_update());

    // The same file is not decoded again.
    clock_wallpaper_request();
    std::this_thread::sleep_for(100ms);
    CHECK(!clock_wallpaper_has_update());

    // A replaced file is picked up on the next request.
    write(file, jpeg(400, 400, false, true));
    clock_wallpaper_request();
    CHECK(wait_for([] { return clock_wallpaper_has_update(); }));
    shown = clock_wallpaper_take();
    CHECK(shown && blue(pixel(shown, 8, 8)));

    // An unusable file falls back to no wallpaper.
    write(file, jpeg(kSize + 8, kSize, true));
    clock_wallpaper_request();
    CHECK(wait_for([] { return clock_wallpaper_has_update(); }));
    CHECK(clock_wallpaper_take() == nullptr);

    write(file, jpeg(kSize, kSize));
    clock_wallpaper_request();
    CHECK(wait_for([] { return clock_wallpaper_has_update(); }));
    CHECK(clock_wallpaper_take() != nullptr);

    fs::remove(file);
    clock_wallpaper_request();
    CHECK(wait_for([] { return clock_wallpaper_has_update(); }));
    CHECK(clock_wallpaper_take() == nullptr);
    return 0;
}

int test_selection(const fs::path &root)
{
    const fs::path directory = root / "pictures";
    fs::create_directory(directory);
    CHECK(list_files(directory.c_str()).empty());
    CHECK(list_files((root / "absent").c_str()).empty());
    CHECK(pick_file({}, "clock.jpg", 1).empty());

    for (const char *name : {"b.jpg", "A.JPEG", "clock.jpg", "notes.txt", ".hidden.jpg", "selected.txt"}) {
        write(directory / name, jpeg(8, 8));
    }
    fs::create_directory(directory / "folder.jpg");
    const std::vector<std::string> names = list_files(directory.c_str());
    CHECK((names == std::vector<std::string>{"A.JPEG", "b.jpg", "clock.jpg"}));

    // No choice yet: clock.jpg wins, else the first name.
    CHECK(pick_file(names, "", 0) == "clock.jpg");
    CHECK(pick_file({"x.jpg", "y.jpg"}, "gone.jpg", 0) == "x.jpg");
    CHECK(pick_file(names, "b.jpg", 0) == "b.jpg");
    // Steps wrap around in both directions.
    CHECK(pick_file(names, "b.jpg", 1) == "clock.jpg");
    CHECK(pick_file(names, "clock.jpg", 1) == "A.JPEG");
    CHECK(pick_file(names, "A.JPEG", -1) == "clock.jpg");
    CHECK(pick_file(names, "A.JPEG", -10) == "clock.jpg");
    CHECK(pick_file(names, "gone.jpg", 1) == "A.JPEG");
    CHECK(pick_file(names, "gone.jpg", -1) == "clock.jpg");
    CHECK(pick_file({"only.jpg"}, "only.jpg", 1) == "only.jpg");

    fs::remove(directory / "selected.txt");
    CHECK(read_selection(directory.c_str()).empty());
    write_selection(directory.c_str(), "b.jpg");
    CHECK(read_selection(directory.c_str()) == "b.jpg");
    { std::ofstream f(directory / "selected.txt"); f << "../secret.jpg\n"; }
    CHECK(read_selection(directory.c_str()).empty());
    { std::ofstream f(directory / "selected.txt"); f << "notes.txt\n"; }
    CHECK(read_selection(directory.c_str()).empty());
    return 0;
}

// Runs after test_service in the same directory, which is empty by then.
int test_step(const fs::path &root)
{
    const fs::path directory = root / "wallpaper";
    const auto shown_after = [](void (*trigger)()) -> const uint8_t * {
        trigger();
        return wait_for([] { return clock_wallpaper_has_update(); }) ? clock_wallpaper_take() : nullptr;
    };

    // A step with no pictures changes nothing.
    clock_wallpaper_step(1);
    std::this_thread::sleep_for(100ms);
    CHECK(!clock_wallpaper_has_update());

    write(directory / "a.jpg", jpeg(kSize, kSize));
    write(directory / "clock.jpg", jpeg(kSize, kSize, false, true));
    const uint8_t *shown = shown_after([] { clock_wallpaper_request(); });
    CHECK(shown && blue(pixel(shown, 8, 8)));

    shown = shown_after([] { clock_wallpaper_step(1); });
    CHECK(shown && red(pixel(shown, 8, 8)));
    CHECK(read_selection(directory.c_str()) == "a.jpg");
    shown = shown_after([] { clock_wallpaper_step(-1); });
    CHECK(shown && blue(pixel(shown, 8, 8)));
    CHECK(read_selection(directory.c_str()) == "clock.jpg");

    // The chosen picture stays across later checks.
    shown = shown_after([] { clock_wallpaper_step(1); });
    CHECK(shown && red(pixel(shown, 8, 8)));
    clock_wallpaper_request();
    std::this_thread::sleep_for(100ms);
    CHECK(!clock_wallpaper_has_update());

    // Removing the chosen picture falls back to another one.
    fs::remove(directory / "a.jpg");
    shown = shown_after([] { clock_wallpaper_request(); });
    CHECK(shown && blue(pixel(shown, 8, 8)));

    // With a single picture a step keeps it.
    clock_wallpaper_step(1);
    std::this_thread::sleep_for(100ms);
    CHECK(!clock_wallpaper_has_update());
    return 0;
}

struct Stream {
    std::vector<uint8_t> bytes;
    size_t position = 0;
    size_t piece = 4096;
    static size_t read(void *context, uint8_t *data, size_t size)
    {
        auto *stream = static_cast<Stream *>(context);
        const size_t count = std::min({size, stream->piece, stream->bytes.size() - stream->position});
        std::copy_n(stream->bytes.begin() + stream->position, count, data);
        stream->position += count;
        return count;
    }
};

void append(std::vector<uint8_t> &to, const std::vector<uint8_t> &from) { to.insert(to.end(), from.begin(), from.end()); }

int test_frames()
{
    using Result = FrameReader::Result;
    const std::vector<uint8_t> first = jpeg(kSize, kSize);
    const std::vector<uint8_t> second = jpeg(kSize, kSize, false, true);
    const std::vector<uint8_t> small = jpeg(16, 16);
    std::vector<uint8_t> buffer(kMaxFrame);
    const uint8_t *frame = nullptr;
    size_t size = 0;

    CHECK(is_animation("a.mjpeg") && is_animation("B.MJPG") && !is_animation("a.jpg") && !is_animation("mjpeg"));

    // Frames come out whole whatever the size of the pieces read.
    for (size_t piece : {size_t(1), size_t(7), size_t(4096), kMaxFrame}) {
        Stream stream;
        stream.piece = piece;
        append(stream.bytes, first);
        append(stream.bytes, second);
        append(stream.bytes, small);
        FrameReader reader(buffer.data(), buffer.size());
        CHECK(reader.next(Stream::read, &stream, frame, size) == Result::Frame);
        CHECK(size == first.size() && std::equal(first.begin(), first.end(), frame));
        CHECK(reader.next(Stream::read, &stream, frame, size) == Result::Frame);
        CHECK(size == second.size() && std::equal(second.begin(), second.end(), frame));
        CHECK(reader.next(Stream::read, &stream, frame, size) == Result::Frame);
        CHECK(size == small.size() && std::equal(small.begin(), small.end(), frame));
        CHECK(reader.next(Stream::read, &stream, frame, size) == Result::End);
        // The source starts again after the end.
        stream.position = 0;
        CHECK(reader.next(Stream::read, &stream, frame, size) == Result::Frame);
        CHECK(size == first.size());
    }

    // Bytes between frames are skipped and a cut last frame is dropped.
    {
        Stream stream;
        stream.bytes = {0x00, 0xFF, 0x12, 0xD8, 0xFF};
        append(stream.bytes, first);
        stream.bytes.insert(stream.bytes.end(), {0xAA, 0xFF, 0xD9, 0x00});
        append(stream.bytes, second);
        stream.bytes.insert(stream.bytes.end(), first.begin(), first.begin() + first.size() / 2);
        FrameReader reader(buffer.data(), buffer.size());
        CHECK(reader.next(Stream::read, &stream, frame, size) == Result::Frame);
        CHECK(size == first.size() && std::equal(first.begin(), first.end(), frame));
        CHECK(reader.next(Stream::read, &stream, frame, size) == Result::Frame);
        CHECK(size == second.size() && std::equal(second.begin(), second.end(), frame));
        CHECK(reader.next(Stream::read, &stream, frame, size) == Result::End);
    }

    // A frame larger than the buffer is reported, then reading goes on.
    {
        Stream stream;
        append(stream.bytes, first);
        append(stream.bytes, small);
        std::vector<uint8_t> tight(small.size() + 64);
        FrameReader reader(tight.data(), tight.size());
        CHECK(first.size() > tight.size());
        CHECK(reader.next(Stream::read, &stream, frame, size) == Result::TooLarge);
        Result result = Result::TooLarge;
        while (result == Result::TooLarge) result = reader.next(Stream::read, &stream, frame, size);
        CHECK(result == Result::Frame && size == small.size());
    }

    // No frame at all.
    {
        Stream stream;
        stream.bytes.assign(1000, 0x55);
        FrameReader reader(buffer.data(), buffer.size());
        CHECK(reader.next(Stream::read, &stream, frame, size) == Result::End);
        Stream empty;
        CHECK(reader.next(Stream::read, &empty, frame, size) == Result::End);
    }
    return 0;
}

// Runs last in the same directory, which holds clock.jpg (blue left half) by then.
int test_animation(const fs::path &root)
{
    const fs::path directory = root / "wallpaper";
    std::vector<uint8_t> film;
    append(film, jpeg(kSize, kSize));
    append(film, jpeg(kSize, kSize, false, true));
    write(directory / "film.mjpeg", film);
    std::vector<uint8_t> wrong;
    append(wrong, jpeg(kSize / 2, kSize / 2));
    write(directory / "zz-wrong.mjpeg", wrong);
    // Order: clock.jpg, film.mjpeg, zz-wrong.mjpeg.

    const auto next_frame = []() -> const uint8_t * {
        return wait_for([] { return clock_wallpaper_has_update(); }) ? clock_wallpaper_take() : nullptr;
    };

    clock_wallpaper_set_visible(true);
    clock_wallpaper_step(1);
    // The two frames alternate while the animation runs.
    const uint8_t *shown = next_frame();
    CHECK(shown && red(pixel(shown, 8, 8)));
    CHECK(wait_for([] { return clock_wallpaper_is_playing(); }));
    for (int i = 0; i < 2; ++i) {
        shown = next_frame();
        CHECK(shown && blue(pixel(shown, 8, 8)));
        shown = next_frame();
        CHECK(shown && red(pixel(shown, 8, 8)));
    }
    CHECK(read_selection(directory.c_str()) == "film.mjpeg");

    // A frame that is not taken holds the animation back instead of piling up.
    CHECK(wait_for([] { return clock_wallpaper_has_update(); }));
    std::this_thread::sleep_for(400ms);
    const uint8_t *held = clock_wallpaper_take();
    CHECK(held && !clock_wallpaper_has_update());

    // Hidden: the animation stops and the last frame stays.
    clock_wallpaper_set_visible(false);
    CHECK(wait_for([] { return !clock_wallpaper_is_playing(); }));
    if (clock_wallpaper_has_update()) clock_wallpaper_take();
    std::this_thread::sleep_for(300ms);
    CHECK(!clock_wallpaper_has_update());

    // Visible again: it starts from the first frame.
    clock_wallpaper_set_visible(true);
    shown = next_frame();
    CHECK(shown && red(pixel(shown, 8, 8)));
    CHECK(wait_for([] { return clock_wallpaper_is_playing(); }));

    // A file with frames of another size is refused.
    clock_wallpaper_step(1);
    CHECK(wait_for([] { return !clock_wallpaper_is_playing(); }));
    CHECK(wait_for([&] {
        if (clock_wallpaper_has_update()) shown = clock_wallpaper_take();
        return shown == nullptr;
    }));

    // Back to a still picture.
    clock_wallpaper_step(1);
    CHECK(wait_for([&] {
        if (clock_wallpaper_has_update()) shown = clock_wallpaper_take();
        return shown && blue(pixel(shown, 8, 8));
    }));
    CHECK(!clock_wallpaper_is_playing());
    CHECK(read_selection(directory.c_str()) == "clock.jpg");
    return 0;
}

} // namespace

int main()
{
    char pattern[] = "/tmp/clock_wallpaper_test_XXXXXX";
    char *base = mkdtemp(pattern);
    CHECK(base);
    const fs::path root(base);
    const int result = test_load(root) || test_tracker() || test_selection(root) || test_frames() || test_service(root) || test_step(root) || test_animation(root);
    fs::remove_all(root);
    return result;
}
