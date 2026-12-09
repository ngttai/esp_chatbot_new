#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

// Byte ring that accepts a chunk whole or not at all. The caller serializes access.
class LogRing {
public:
    LogRing(char *storage, size_t capacity) : storage_(storage), capacity_(capacity) {}

    bool write(const char *data, size_t length)
    {
        if (length == 0) return true;
        if (length > capacity_ - size_) {
            ++dropped_;
            return false;
        }
        const size_t tail = (head_ + size_) % capacity_;
        const size_t first = length < capacity_ - tail ? length : capacity_ - tail;
        std::memcpy(storage_ + tail, data, first);
        std::memcpy(storage_, data + first, length - first);
        size_ += length;
        return true;
    }

    size_t read(char *out, size_t max)
    {
        const size_t length = max < size_ ? max : size_;
        const size_t first = length < capacity_ - head_ ? length : capacity_ - head_;
        std::memcpy(out, storage_ + head_, first);
        std::memcpy(out + first, storage_, length - first);
        head_ = (head_ + length) % capacity_;
        size_ -= length;
        return length;
    }

    size_t size() const { return size_; }
    size_t capacity() const { return capacity_; }

    // Returns the number of rejected chunks since the last call.
    uint32_t take_dropped()
    {
        const uint32_t dropped = dropped_;
        dropped_ = 0;
        return dropped;
    }

private:
    char *storage_;
    size_t capacity_;
    size_t head_ = 0;
    size_t size_ = 0;
    uint32_t dropped_ = 0;
};
