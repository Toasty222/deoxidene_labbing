// Linked only into the frame budget test. Count across the caller and all job
// workers. Taking two snapshots also excludes startup and teardown allocations.
#include <atomic>
#include <cstddef>
#include <cstdlib>
#include <new>

#ifdef _WIN32
#include <malloc.h>
#endif

namespace {

constinit std::atomic<std::size_t> allocations{0};

auto allocate(std::size_t bytes, std::size_t alignment = 0) noexcept -> void* {
    allocations.fetch_add(1, std::memory_order_relaxed);
    if (bytes == 0) {
        bytes = 1;
    }
    if (alignment == 0) {
        return std::malloc(bytes);
    }
#ifdef _WIN32
    return _aligned_malloc(bytes, alignment);
#else
    void* pointer = nullptr;
    return posix_memalign(&pointer, alignment, bytes) == 0 ? pointer : nullptr;
#endif
}

void free_aligned(void* pointer) noexcept {
#ifdef _WIN32
    _aligned_free(pointer);
#else
    std::free(pointer);
#endif
}

auto require_memory(void* pointer) -> void* {
    if (!pointer) {
        std::abort();  // An out-of-memory test process cannot continue.
    }
    return pointer;
}

}  // namespace

auto allocation_count() noexcept -> std::size_t {
    return allocations.load(std::memory_order_relaxed);
}

auto operator new(std::size_t size) -> void* { return require_memory(allocate(size)); }
auto operator new[](std::size_t size) -> void* { return ::operator new(size); }
auto operator new(std::size_t size, const std::nothrow_t&) noexcept -> void* { return allocate(size); }
auto operator new[](std::size_t size, const std::nothrow_t&) noexcept -> void* { return allocate(size); }

auto operator new(std::size_t size, std::align_val_t align) -> void* {
    return require_memory(allocate(size, static_cast<std::size_t>(align)));
}
auto operator new[](std::size_t size, std::align_val_t align) -> void* { return ::operator new(size, align); }
auto operator new(std::size_t size, std::align_val_t align, const std::nothrow_t&) noexcept -> void* {
    return allocate(size, static_cast<std::size_t>(align));
}
auto operator new[](std::size_t size, std::align_val_t align, const std::nothrow_t&) noexcept -> void* {
    return ::operator new(size, align, std::nothrow);
}

void operator delete(void* p) noexcept { std::free(p); }
void operator delete[](void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }
void operator delete[](void* p, std::size_t) noexcept { std::free(p); }
void operator delete(void* p, const std::nothrow_t&) noexcept { std::free(p); }
void operator delete[](void* p, const std::nothrow_t&) noexcept { std::free(p); }
void operator delete(void* p, std::align_val_t) noexcept { free_aligned(p); }
void operator delete[](void* p, std::align_val_t) noexcept { free_aligned(p); }
void operator delete(void* p, std::size_t, std::align_val_t) noexcept { free_aligned(p); }
void operator delete[](void* p, std::size_t, std::align_val_t) noexcept { free_aligned(p); }
void operator delete(void* p, std::align_val_t, const std::nothrow_t&) noexcept { free_aligned(p); }
void operator delete[](void* p, std::align_val_t, const std::nothrow_t&) noexcept { free_aligned(p); }
