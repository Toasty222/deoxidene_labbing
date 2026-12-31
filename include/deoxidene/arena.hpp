#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <type_traits>
#include <vector>

#include "deoxidene/result.hpp"

namespace deoxidene {

enum class ArenaError : std::uint8_t { kExhausted };

class Arena {
  public:
    explicit Arena(std::size_t capacity_bytes) : storage_(capacity_bytes) {}

    template <typename T>
        requires std::is_trivially_destructible_v<T> && (alignof(T) <= alignof(std::max_align_t))
    [[nodiscard]] auto allocate(std::size_t count) -> Result<std::span<T>, ArenaError> {
        if (count == 0) {
            return Ok<std::span<T>, ArenaError>({});
        }
        std::size_t remaining = storage_.size() - used_;
        if (count > remaining / sizeof(T)) {
            return Fail<ArenaError, std::span<T>>(ArenaError::kExhausted);
        }
        const std::size_t bytes = count * sizeof(T);
        // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-pointer-arithmetic): bounded by used_ <= storage_.size().
        void* raw = storage_.data() + used_;
        if (!std::align(alignof(T), bytes, raw, remaining)) {
            return Fail<ArenaError, std::span<T>>(ArenaError::kExhausted);
        }
        auto* first = static_cast<T*>(raw);
        std::uninitialized_value_construct_n(first, count);
        used_ = static_cast<std::size_t>(static_cast<const std::byte*>(raw) - storage_.data()) + bytes;
        return Ok<std::span<T>, ArenaError>(std::span<T>{first, count});
    }

    void reset() noexcept { used_ = 0; }
    [[nodiscard]] auto used() const noexcept -> std::size_t { return used_; }
    [[nodiscard]] auto capacity() const noexcept -> std::size_t { return storage_.size(); }

  private:
    std::vector<std::byte> storage_;
    std::size_t used_ = 0;
};

}  // namespace deoxidene
