#pragma once
// Sanitizers make a program 5 to 15 times slower. The tests with many random runs do
// fewer of them there: a data race or a bad read shows up in the first few already.
namespace {
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
constexpr bool kSlowBuild = true;
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer)
constexpr bool kSlowBuild = true;
#else
constexpr bool kSlowBuild = false;
#endif
#else
constexpr bool kSlowBuild = false;
#endif
constexpr int runs_here(int normal) { return kSlowBuild ? normal / 10 : normal; }
}  // namespace
