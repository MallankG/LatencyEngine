// LAB 07: What does it cost to touch memory for the first time, and do bigger
// pages help afterwards?
//
// mmap only PROMISES memory. The OS finds a real page when you first touch it.
// That interruption is a "page fault". Pages are normally 4 KB. We can ask for
// 2 MB "huge" pages, so one address translation covers 512 times more memory.
//
// Predict first: (1) How much slower is the first touch than the second?
// (2) Random reads over 256 MB: does page size matter if the data is the same?
//
// Run:  ./build/labs/lab07_page_faults_hugepages
// Check that huge pages are allowed:
//   cat /sys/kernel/mm/transparent_hugepage/enabled    (want always or madvise)
// Huge pages are only a request. The last column shows what we really got.
//
// Try changing: kBytes to 4 MB. All translations now fit in the CPU's
// translation cache (the TLB), so huge pages should help much less.
#include <sys/mman.h>

#include <cstdio>
#include <fstream>
#include <string>

#include "le/common/clock.hpp"

constexpr std::size_t kBytes = 256ULL << 20;
constexpr std::size_t kPage = 4096;

long huge_mb_in_use() {  // for this process, from the kernel's own accounting
    std::ifstream f("/proc/self/smaps_rollup");
    for (std::string word; f >> word;)
        if (word == "AnonHugePages:" && f >> word) return std::stol(word) / 1024;
    return 0;
}

double touch_every_page(volatile char* p) {
    const auto t0 = le::ticks_begin();
    for (std::size_t i = 0; i < kBytes; i += kPage) p[i] = 1;
    const auto t1 = le::ticks_end();
    return static_cast<double>(t1 - t0) * le::ns_per_tick() / static_cast<double>(kBytes / kPage);
}

double random_reads(const volatile char* p) {
    constexpr std::size_t kReads = 5'000'000;
    std::uint64_t at = 1;
    const auto t0 = le::ticks_begin();
    for (std::size_t i = 0; i < kReads; ++i) {
        // Cheap random generator. Adding the byte we read (always 0 or 1) makes
        // each address depend on the previous read, so reads cannot overlap.
        at = at * 6364136223846793005ULL + 1442695040888963407ULL + static_cast<std::uint64_t>(p[(at >> 20) % kBytes]);
    }
    const auto t1 = le::ticks_end();
    return static_cast<double>(t1 - t0) * le::ns_per_tick() / static_cast<double>(kReads);
}

int main() {
    std::printf("%-12s %18s %18s %14s %10s\n", "", "1st touch (ns/4KB)", "2nd touch (ns/4KB)", "random read", "huge MB");
    for (int repeat = 0; repeat < 3; ++repeat) {
        for (const bool huge : {false, true}) {
            void* m = mmap(nullptr, kBytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
            if (m == MAP_FAILED) return 1;
            madvise(m, kBytes, huge ? MADV_HUGEPAGE : MADV_NOHUGEPAGE);
            auto* p = static_cast<volatile char*>(m);
            const double first = touch_every_page(p), second = touch_every_page(p);
            const double read = random_reads(p);
            std::printf("%-12s %18.1f %18.1f %11.1f ns %10ld\n", huge ? "2 MB pages" : "4 KB pages", first, second, read, huge_mb_in_use());
            munmap(m, kBytes);
        }
    }
}
