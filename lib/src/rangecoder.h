// LightHaar - MIT licence, see LICENSE.
//
// Adaptive binary range coder (same construction as the LZMA one):
// 11-bit probabilities, shift-by-5 adaptation, carry propagation through a
// cached byte. Cost is O(1) per coded bit, no multiplication-free tricks
// needed beyond one 32-bit multiply.
//
// The decoder never reads outside its input: past the end it sees zeros, so a
// truncated or corrupt stream decodes to garbage values, never to a crash.
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace lh {

constexpr int kProbBits = 11;
constexpr uint16_t kProbInit = 1u << (kProbBits - 1);
constexpr int kMoveBits = 5;
constexpr uint32_t kTopValue = 1u << 24;

class RangeEncoder {
public:
    explicit RangeEncoder(std::vector<uint8_t>& out) : out_(out) {}

    void encode(uint16_t& prob, int bit)
    {
        const uint32_t bound = (range_ >> kProbBits) * prob;
        if (bit == 0) {
            range_ = bound;
            prob = uint16_t(prob + (((1u << kProbBits) - prob) >> kMoveBits));
        } else {
            low_ += bound;
            range_ -= bound;
            prob = uint16_t(prob - (prob >> kMoveBits));
        }
        while (range_ < kTopValue) {
            range_ <<= 8;
            shift_low();
        }
    }

    // Equiprobable bits, `count` <= 24, most significant first.
    void encode_direct(uint32_t value, int count)
    {
        for (int i = count - 1; i >= 0; --i) {
            range_ >>= 1;
            if ((value >> i) & 1) low_ += range_;
            while (range_ < kTopValue) {
                range_ <<= 8;
                shift_low();
            }
        }
    }

    void flush()
    {
        for (int i = 0; i < 5; ++i) shift_low();
    }

private:
    void shift_low()
    {
        if (uint32_t(low_) < 0xFF000000u || (low_ >> 32) != 0) {
            uint8_t carry = uint8_t(low_ >> 32);
            uint8_t temp = cache_;
            do {
                out_.push_back(uint8_t(temp + carry));
                temp = 0xFF;
            } while (--cache_size_ != 0);
            cache_ = uint8_t(low_ >> 24);
        }
        ++cache_size_;
        low_ = (low_ & 0x00FFFFFFu) << 8;
    }

    std::vector<uint8_t>& out_;
    uint64_t low_ = 0;
    uint32_t range_ = 0xFFFFFFFFu;
    uint8_t cache_ = 0;
    uint64_t cache_size_ = 1;
};

class RangeDecoder {
public:
    RangeDecoder(const uint8_t* data, size_t size) : data_(data), end_(data + size)
    {
        for (int i = 0; i < 5; ++i) code_ = (code_ << 8) | next_byte();
    }

    int decode(uint16_t& prob)
    {
        const uint32_t bound = (range_ >> kProbBits) * prob;
        int bit;
        if (code_ < bound) {
            range_ = bound;
            prob = uint16_t(prob + (((1u << kProbBits) - prob) >> kMoveBits));
            bit = 0;
        } else {
            code_ -= bound;
            range_ -= bound;
            prob = uint16_t(prob - (prob >> kMoveBits));
            bit = 1;
        }
        while (range_ < kTopValue) {
            range_ <<= 8;
            code_ = (code_ << 8) | next_byte();
        }
        return bit;
    }

    uint32_t decode_direct(int count)
    {
        uint32_t value = 0;
        for (int i = 0; i < count; ++i) {
            range_ >>= 1;
            uint32_t bit = 0;
            if (code_ >= range_) {
                code_ -= range_;
                bit = 1;
            }
            value = (value << 1) | bit;
            while (range_ < kTopValue) {
                range_ <<= 8;
                code_ = (code_ << 8) | next_byte();
            }
        }
        return value;
    }

    // True once the decoder needed bytes beyond the end of its input.
    bool overrun() const { return overrun_; }

private:
    uint32_t next_byte()
    {
        if (data_ < end_) return *data_++;
        overrun_ = true;
        return 0;
    }

    const uint8_t* data_;
    const uint8_t* end_;
    uint32_t code_ = 0;
    uint32_t range_ = 0xFFFFFFFFu;
    bool overrun_ = false;
};

} // namespace lh
