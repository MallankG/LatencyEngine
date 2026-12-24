#pragma once
// Append-only file of every Command, in the order the engine processed them.
// The engine is deterministic, so replaying the file rebuilds the exact state.
//
// The file is memory-mapped: an append is a 48-byte memcpy with no system call.
// What that survives: the PROCESS crashing, because written pages belong to the
// kernel's page cache and the kernel still writes them out. What it does not
// survive: power loss or a kernel crash. That would need fsync (~ms) or a copy
// on a second machine, which is what real exchanges do.
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <cstddef>
#include <cstring>
#include <limits>
#include <span>
#include <stdexcept>
#include <string>
#include <system_error>

#include "le/match/messages.hpp"
#include "le/net/socket.hpp"  // Fd

namespace le {

struct JournalHeader {
    char magic[8];
    std::uint32_t version;
    std::uint32_t command_size;
    std::uint32_t n_symbols;   // the engine must be rebuilt with the same
    std::uint32_t max_orders;  // configuration, or order ids would differ
    std::uint64_t checksum;    // over the fields above
    alignas(64) std::uint64_t count;  // commands written; own cache line, changes all the time

    static constexpr char kMagic[8] = {'L', 'E', 'J', 'R', 'N', 'L', '\n', 0};
    static constexpr std::uint32_t kVersion = 1;
    std::uint64_t expected_checksum() const noexcept {
        std::uint64_t h = 0xcbf29ce484222325ULL;  // FNV-1a
        const auto* p = reinterpret_cast<const unsigned char*>(this);
        for (std::size_t i = 0; i < offsetof(JournalHeader, checksum); ++i)
            h = (h ^ p[i]) * 0x100000001b3ULL;
        return h;
    }
};
inline constexpr std::size_t kJournalDataOffset = 4096;  // commands start on their own page
static_assert(sizeof(JournalHeader) <= kJournalDataOffset);

class JournalWriter {
public:
    // Refuses to overwrite an existing file: that file may be the only record.
    JournalWriter(const std::string& path, std::size_t n_symbols, std::uint32_t max_orders,
                  std::uint64_t capacity)
        : fd_(::open(path.c_str(), O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, 0644)),
          capacity_(capacity) {
        if (!fd_) net::throw_errno("journal: cannot create " + path);
        bytes_ = kJournalDataOffset + capacity * sizeof(Command);
        // Reserve real disk blocks now. A sparse file on a full disk would kill
        // us with SIGBUS in the middle of trading.
        if (const int err = posix_fallocate(fd_.get(), 0, static_cast<off_t>(bytes_)); err != 0) {
            ::unlink(path.c_str());
            errno = err;
            net::throw_errno("journal: cannot reserve space for " + path);
        }
        // MAP_POPULATE: take the page faults now, not on the hot path.
        void* p = mmap(nullptr, bytes_, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_POPULATE,
                       fd_.get(), 0);
        if (p == MAP_FAILED) net::throw_errno("journal: mmap " + path);
        base_ = static_cast<std::uint8_t*>(p);
        header_ = new (p) JournalHeader{};
        std::memcpy(header_->magic, JournalHeader::kMagic, 8);
        header_->version = JournalHeader::kVersion;
        header_->command_size = sizeof(Command);
        header_->n_symbols = static_cast<std::uint32_t>(n_symbols);
        header_->max_orders = max_orders;
        header_->checksum = header_->expected_checksum();
    }
    ~JournalWriter() {
        munmap(base_, bytes_);
        // Clean exit: give back the unused tail. A failure here is harmless.
        (void)!ftruncate(fd_.get(),
                         static_cast<off_t>(kJournalDataOffset + count_ * sizeof(Command)));
    }
    JournalWriter(const JournalWriter&) = delete;
    JournalWriter& operator=(const JournalWriter&) = delete;

    // False when full. The caller must then refuse the command.
    LE_INLINE bool append(const Command& c) noexcept {
        if (LE_UNLIKELY(count_ == capacity_)) return false;
        std::memcpy(base_ + kJournalDataOffset + count_ * sizeof c, &c, sizeof c);
        // release: the command bytes are in place before the count includes them,
        // so a crash between the two loses a command but never exposes garbage.
        std::atomic_ref(header_->count).store(++count_, std::memory_order_release);
        return true;
    }
    std::uint64_t count() const noexcept { return count_; }
    std::uint64_t remaining() const noexcept { return capacity_ - count_; }

private:
    net::Fd fd_;
    std::uint64_t capacity_, count_ = 0;
    std::size_t bytes_ = 0;
    std::uint8_t* base_ = nullptr;
    JournalHeader* header_ = nullptr;
};

// Read-only view of a finished (or crashed) journal. Throws if it is not valid.
class JournalReader {
public:
    explicit JournalReader(const std::string& path)
        : fd_(::open(path.c_str(), O_RDONLY | O_CLOEXEC)) {
        if (!fd_) net::throw_errno("journal: cannot open " + path);
        struct stat st {};
        if (fstat(fd_.get(), &st) != 0) net::throw_errno("journal: fstat");
        bytes_ = static_cast<std::size_t>(st.st_size);
        if (bytes_ < kJournalDataOffset) bad(path, "too short for a header");
        // Check the header through a copy first, so that nothing needs undoing.
        JournalHeader h{};
        if (::pread(fd_.get(), &h, sizeof h, 0) != static_cast<ssize_t>(sizeof h))
            net::throw_errno("journal: read header");
        if (std::memcmp(h.magic, JournalHeader::kMagic, 8) != 0) bad(path, "not a journal");
        if (h.version != JournalHeader::kVersion || h.command_size != sizeof(Command))
            bad(path, "written by an incompatible version");
        if (h.checksum != h.expected_checksum()) bad(path, "header is corrupt");
        if (h.count > (bytes_ - kJournalDataOffset) / sizeof(Command))
            bad(path, "file is shorter than its command count");
        void* p = mmap(nullptr, bytes_, PROT_READ, MAP_PRIVATE, fd_.get(), 0);
        if (p == MAP_FAILED) net::throw_errno("journal: mmap " + path);
        base_ = static_cast<const std::uint8_t*>(p);
        header_ = h;
    }
    ~JournalReader() { munmap(const_cast<std::uint8_t*>(base_), bytes_); }
    JournalReader(const JournalReader&) = delete;
    JournalReader& operator=(const JournalReader&) = delete;

    std::uint32_t n_symbols() const noexcept { return header_.n_symbols; }
    std::uint32_t max_orders() const noexcept { return header_.max_orders; }
    std::span<const Command> commands() const noexcept {
        return {reinterpret_cast<const Command*>(base_ + kJournalDataOffset), header_.count};
    }

private:
    [[noreturn]] static void bad(const std::string& path, const char* why) {
        throw std::runtime_error("journal " + path + ": " + why);
    }
    net::Fd fd_;
    std::size_t bytes_ = 0;
    const std::uint8_t* base_ = nullptr;
    JournalHeader header_{};
};

}  // namespace le
