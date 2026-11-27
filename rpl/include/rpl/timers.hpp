#pragma once

#include <algorithm>
#include <cstdint>
#include <limits>
#include <random>
#include <stdexcept>

namespace rpl {

using Millis = std::uint64_t;
inline constexpr std::uint8_t initial_sequence = 240;
inline constexpr unsigned sequence_window = 16;
enum class Order { older, equal, newer, unordered };

[[nodiscard]] constexpr std::uint8_t advance(std::uint8_t value) {
    return static_cast<std::uint8_t>(value == 127 || value == 255 ? 0 : value + 1);
}

[[nodiscard]] constexpr Order compare_sequence(std::uint8_t a, std::uint8_t b) {
    if (a == b) {
        return Order::equal;
    }
    const bool linear_a = a >= 128;
    const bool linear_b = b >= 128;
    if (linear_a && linear_b) {
        if (static_cast<unsigned>(a > b ? a - b : b - a) > sequence_window) {
            return Order::unordered;
        }
        return a > b ? Order::newer : Order::older;
    }
    if (linear_a != linear_b) {
        const auto linear = linear_a ? a : b;
        const auto circular = linear_a ? b : a;
        const bool circular_newer = static_cast<unsigned>(256 + circular - linear) <= sequence_window;
        return circular_newer == !linear_a ? Order::newer : Order::older;
    }
    // The comparison window follows the serial space across the 127 -> 0 wrap.
    const auto forward = (static_cast<unsigned>(a) + 128U - b) % 128U;
    if (forward <= sequence_window) {
        return Order::newer;
    }
    if (128U - forward <= sequence_window) {
        return Order::older;
    }
    return Order::unordered;
}

class Trickle {
public:
    void configure(std::uint8_t min_exp, std::uint8_t doublings, std::uint8_t redundancy) {
        if (min_exp == 0 || min_exp > 32 || doublings > 32 || min_exp + doublings > 48) {
            throw std::invalid_argument("Trickle interval outside simulator range");
        }
        minimum_ = Millis{1} << min_exp;
        maximum_ = minimum_ << doublings;
        k_ = redundancy;
        interval_ = minimum_;
    }

    void next_interval() { interval_ = std::min(interval_ * 2, maximum_); }
    bool reset() {
        if (interval_ == minimum_) {
            return false;
        }
        interval_ = minimum_;
        return true;
    }

    template<class Generator>
    Millis begin_interval(Generator& generator) {
        consistent_ = 0;
        // Discrete millisecond times in [I/2, I), rounded up at the lower bound.
        std::uniform_int_distribution<Millis> offset((interval_ + 1) / 2, interval_ - 1);
        return offset(generator);
    }

    void consistent() {
        if (consistent_ != std::numeric_limits<std::uint16_t>::max()) {
            ++consistent_;
        }
    }
    [[nodiscard]] bool should_transmit() const { return k_ == 0 || consistent_ < k_; }
    [[nodiscard]] Millis interval() const { return interval_; }

private:
    Millis minimum_ = 8;
    Millis maximum_ = 8 << 20;
    Millis interval_ = minimum_;
    std::uint16_t consistent_ = 0;
    std::uint8_t k_ = 10;
};

}  // namespace rpl
