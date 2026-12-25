#pragma once
// Fixed-size zeroed array straight from mmap. Used for every large table.
#if !defined(__EMSCRIPTEN__)
#include <sys/mman.h>
#endif

#include <cstdlib>
#include <new>
#include <type_traits>
#include <utility>

#include "le/common/platform.hpp"

namespace le {

enum class Pages {
    Lazy,       // touched on first use: right for thousands of mostly-empty ladders
    Prefault,   // touched now + huge pages requested: right for hot tables
};

template <class T>
class MappedArray {
    // Zero bytes must be a valid T, because we never run constructors.
    static_assert(std::is_trivially_copyable_v<T> && std::is_trivially_destructible_v<T>);

public:
    MappedArray() = default;
    MappedArray(std::size_t n, Pages pages) : size_(n), bytes_(n * sizeof(T)) {
        if (n == 0) return;
#if defined(__EMSCRIPTEN__)  // no pages to map in WebAssembly
        void* p = std::calloc(n, sizeof(T));
        if (!p) throw std::bad_alloc{};
        data_ = static_cast<T*>(p);
        (void)pages;
#else
        void* p = mmap(nullptr, bytes_, PROT_READ | PROT_WRITE,
                       MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
        if (p == MAP_FAILED) throw std::bad_alloc{};
        data_ = static_cast<T*>(p);
        if (pages == Pages::Prefault) {
            // 2 MB pages: one TLB entry covers 512x more memory. Advisory only.
            madvise(p, bytes_, MADV_HUGEPAGE);
            auto* c = static_cast<volatile char*>(p);
            for (std::size_t i = 0; i < bytes_; i += 4096) c[i] = 0;
        }
#endif
    }
    ~MappedArray() {
#if defined(__EMSCRIPTEN__)
        std::free(data_);
#else
        if (data_) munmap(data_, bytes_);
#endif
    }
    MappedArray(MappedArray&& o) noexcept
        : data_(std::exchange(o.data_, nullptr)),
          size_(std::exchange(o.size_, 0)),
          bytes_(std::exchange(o.bytes_, 0)) {}
    MappedArray& operator=(MappedArray&& o) noexcept {
        std::swap(data_, o.data_);
        std::swap(size_, o.size_);
        std::swap(bytes_, o.bytes_);
        return *this;
    }

    LE_INLINE T& operator[](std::size_t i) noexcept { return data_[i]; }
    LE_INLINE const T& operator[](std::size_t i) const noexcept { return data_[i]; }
    std::size_t size() const noexcept { return size_; }
    explicit operator bool() const noexcept { return data_ != nullptr; }

private:
    T* data_ = nullptr;
    std::size_t size_ = 0, bytes_ = 0;
};

}  // namespace le
