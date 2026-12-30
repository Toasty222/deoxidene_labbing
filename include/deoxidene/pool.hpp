#pragma once

#include <cstddef>
#include <cstdint>
#include <exception>
#include <memory>
#include <optional>
#include <vector>

#include "deoxidene/result.hpp"

namespace deoxidene {

enum class PoolError : std::uint8_t { kInvalidHandle };

template <typename T>
class Pool {
  public:
    // Handles are local to the pool that issued them. Generation zero means free.
    struct Handle {
        std::size_t index{};
        std::uint64_t generation{};

        auto operator==(const Handle&) const -> bool = default;
    };

    explicit Pool(std::size_t capacity) : slots_(capacity) {
        free_.reserve(capacity);
        for (std::size_t i = capacity; i > 0; --i) {
            free_.push_back(i - 1);
        }
    }

    [[nodiscard]] auto acquire() noexcept -> std::optional<Handle> {
        if (free_.empty()) {
            return std::nullopt;
        }
        if (next_generation_ == 0) {
            std::terminate();  // Never reissue a handle after counter wraparound.
        }
        const Handle handle{free_.back(), next_generation_++};
        free_.pop_back();
        slots_[handle.index].generation = handle.generation;
        return handle;
    }

    [[nodiscard]] auto release(Handle handle) noexcept -> Result<void, PoolError> {
        if (!valid(handle)) {
            return Fail(PoolError::kInvalidHandle);
        }
        slots_[handle.index].generation = 0;
        free_.push_back(handle.index);
        return {};
    }

    [[nodiscard]] auto get(Handle handle) noexcept -> T* {
        return valid(handle) ? std::addressof(slots_[handle.index].value) : nullptr;
    }
    [[nodiscard]] auto get(Handle handle) const noexcept -> const T* {
        return valid(handle) ? std::addressof(slots_[handle.index].value) : nullptr;
    }

    [[nodiscard]] auto operator[](Handle handle) noexcept -> T& {
        auto* value = get(handle);
        if (value == nullptr) {
            std::terminate();
        }
        return *value;
    }

    [[nodiscard]] auto capacity() const noexcept -> std::size_t { return slots_.size(); }
    [[nodiscard]] auto in_use() const noexcept -> std::size_t { return capacity() - free_.size(); }

  private:
    struct Slot {
        T value{};
        std::uint64_t generation{};
    };

    [[nodiscard]] auto valid(Handle handle) const noexcept -> bool {
        return handle.index < capacity() && handle.generation != 0 &&
               slots_[handle.index].generation == handle.generation;
    }

    std::vector<Slot> slots_;
    std::vector<std::size_t> free_;
    std::uint64_t next_generation_ = 1;
};

}  // namespace deoxidene
