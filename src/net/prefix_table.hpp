#pragma once

#include <array>
#include <cstdint>
#include <limits>
#include <optional>
#include <stdexcept>
#include <utility>
#include <vector>

namespace lab::net {

// A build-once binary radix trie. Values are owned by the table and
// lookups borrow them until the next insertion.
template <typename Value>
class Ipv4PrefixTable {
public:
    bool insert(std::uint32_t address, unsigned prefix, Value value) {
        if (prefix > 32) {
            throw std::invalid_argument("IPv4 prefix exceeds /32");
        }

        auto index = std::uint32_t{0};
        for (unsigned depth = 0; depth < prefix; ++depth) {
            const auto branch = bit(address, depth);
            auto child = nodes_[index].children[branch];
            if (child == missing) {
                if (nodes_.size() == missing) {
                    throw std::length_error("IPv4 prefix table is full");
                }
                child = static_cast<std::uint32_t>(nodes_.size());
                nodes_.emplace_back();
                nodes_[index].children[branch] = child;
            }
            index = child;
        }

        auto& entry = nodes_[index].value;
        if (entry) {
            return false;
        }
        entry.emplace(std::move(value));
        return true;
    }

    [[nodiscard]] const Value* lookup(std::uint32_t address) const {
        auto index = std::uint32_t{0};
        const Value* best = nodes_[0].value ? &*nodes_[0].value : nullptr;
        for (unsigned depth = 0; depth < 32; ++depth) {
            const auto child = nodes_[index].children[bit(address, depth)];
            if (child == missing) {
                break;
            }
            index = child;
            if (const auto& match = nodes_[index].value) {
                best = &*match;
            }
        }
        return best;
    }

private:
    static constexpr auto missing = std::numeric_limits<std::uint32_t>::max();
    struct Node {
        std::array<std::uint32_t, 2> children{missing, missing};
        std::optional<Value> value;
    };

    static unsigned bit(std::uint32_t address, unsigned depth) {
        return (address >> (31 - depth)) & 1U;
    }

    std::vector<Node> nodes_{1};
};

}  // namespace lab::net
