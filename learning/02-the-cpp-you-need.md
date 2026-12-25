# 2. The C++ you need

Only what this project uses, with a place to see each one.

## RAII: cleanup you cannot forget

A class takes a resource in its constructor and gives it back in its destructor. When the object goes out of scope, even through an exception, cleanup happens.

```cpp
{
    MappedArray<Level> levels(4096, Pages::Lazy);  // mmap
    // use it
}                                                  // munmap, always
```

## Moves: transfer, do not copy

If two `MappedArray` objects held the same pointer, both would free it. So copying is not allowed, but **moving** is: the new object takes the pointer and the old one is left empty.

```cpp
MappedArray(MappedArray&& o) noexcept
    : data_(std::exchange(o.data_, nullptr)) ...
```

`std::exchange(x, nullptr)` returns the old value of `x` and sets `x` to `nullptr`. `noexcept` matters: `std::vector` only moves elements while growing if the move cannot throw.

## Templates: decided at compile time

`MatchingEngine::process(cmd, emit)` accepts any callable. The compiler makes a separate copy of the code for each caller and can paste `emit` straight in (**inlining**).

A `virtual` function finds its target at run time through a table. The call itself is only a few ns, but it usually blocks inlining, and inlining is what lets the compiler simplify everything around it.

The cost: code must live in headers, builds are slower, error messages are longer.

## Layout: you decide the bytes

```cpp
struct Bad  { std::uint8_t a; std::uint64_t b; std::uint8_t c; };  // 24 bytes
struct Good { std::uint64_t b; std::uint8_t a; std::uint8_t c; };  // 16 bytes
```

An 8-byte number must start at a multiple of 8, so the compiler adds unused **padding**. Put big members first.

A **trivially copyable** type can be copied with `memcpy`. The queue and the journal need that, so they check it with `static_assert`.

## Undefined behaviour

Some mistakes are not errors in C++. They mean "anything may happen", and the optimizer assumes they never do. Two that matter here:

**Reading network bytes through a cast:**

```cpp
auto x = *reinterpret_cast<const uint32_t*>(p);        // WRONG: alignment + aliasing rules
uint32_t x; std::memcpy(&x, p, 4);                     // right, and just as fast
```

The compiler turns that `memcpy` into one load instruction. See `load_be` in [codec.hpp](../engine/include/le/itch/codec.hpp).

**Signed overflow:** `INT_MAX + 1` is undefined. The ladder computes `key - base` in 64 bits so 32-bit prices cannot overflow.

Sanitizers (chapter 11) catch many of these while tests run.

## Bit tricks used here

| Code | Meaning |
|:---|:---|
| `x & (n - 1)` | `x % n`, when n is a power of two |
| `std::countl_zero(x)` | Zeros before the highest set bit. `63 - that` is the highest bit's position |
| `x & (x - 1)` | Clears the lowest set bit |
| `1ULL << i` | A 64-bit number with only bit i set. `1 << i` breaks at 31 |

## `constexpr`, `noexcept`, attributes

- `constexpr`: can run at compile time.
- `noexcept`: promises not to throw. If it does throw, the program ends.
- `alignas(128)`: start this member at a multiple of 128 bytes (chapter 7).
- `LE_COLD`: rarely used code. The compiler moves it away from the hot path.

## Questions

1. What happens at scope end if `MappedArray` had a default copy constructor?
2. Why is `memcpy` of 4 bytes not slow?
3. Why must the queue's capacity be a power of two?
4. What do you lose by making everything a template?
