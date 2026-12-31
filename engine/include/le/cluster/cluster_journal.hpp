#pragma once
// The shared journal of one copy as a memory-mapped file. It is the Log that
// raft::Node works on: entries, the vote, and what may have been lost.
//
//   [ header, 4096 bytes ][ entry 1 ][ entry 2 ] ...      64 bytes each
//
// A dead PROCESS loses nothing: what it wrote belongs to the kernel. A dead MACHINE
// loses what was not yet on the disk. With `wait_for_disk` nothing is confirmed before
// it is there. Without it, a copy that comes back after a power failure says so
// (recovering) and has no voice until the leader has filled in what is missing.
//
// The two modes also write differently. Without waiting, an entry is stored straight into
// the mapped file: no system call. With waiting, it is written with pwrite + fdatasync. A
// change through the mapping would make ext4 save the time of the change as well, and that
// made every wait 3 to 8 times longer here.
#include <fcntl.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <string>
#include <vector>

#include "le/net/socket.hpp"  // Fd
#include "le/raft/types.hpp"

namespace le::cluster {

struct ClusterJournalHeader {
    struct Vote {  // two places, written in turn: a half-written one is not the newest good one
        std::uint64_t count = 0;  // the higher one is newer
        raft::Term term = 0;
        std::int32_t who = raft::kNobody;
        std::uint64_t check = 0;
        std::uint64_t expected_check() const noexcept {
            const std::uint64_t h = (count + 1) * 0x9E3779B97F4A7C15ULL +
                                    (std::uint64_t{term} << 32 | static_cast<std::uint32_t>(who)) *
                                        0xBF58476D1CE4E5B9ULL;
            return h ^ (h >> 32);
        }
    };
    char magic[8];
    std::uint32_t version;
    std::uint32_t node;         // whose journal this is. Another copy's vote is not ours
    std::uint64_t cluster;      // fingerprint of the settings
    std::uint64_t capacity;
    alignas(512) Vote vote[2];  // each could be torn by a power failure, but not both
    alignas(512) std::uint64_t count;  // entries. Only a hint, see ClusterJournal()
    std::uint64_t clean;        // 1 = closed properly, everything is on the disk
    std::uint64_t recovering;   // 1 = confirmed entries may be missing
    std::uint64_t waited;       // 1 = nothing was confirmed before it was on the disk
    char boot[40];              // which start of the machine this was written in

    static constexpr char kMagic[8] = {'L', 'E', 'C', 'L', 'S', 'T', '\n', 0};
    static constexpr std::uint32_t kVersion = 1;
};
inline constexpr std::size_t kClusterDataOffset = 4096;
static_assert(sizeof(ClusterJournalHeader) <= kClusterDataOffset);

// Changes with every start of the machine. The same = the power did not fail.
inline std::string this_boot() {
    char id[40] = {};
    const net::Fd fd(::open("/proc/sys/kernel/random/boot_id", O_RDONLY | O_CLOEXEC));
    const ssize_t n = fd ? ::read(fd.get(), id, 36) : -1;
    if (n != 36) throw std::runtime_error("cannot read the boot id of this machine");
    return id;
}

// How many good entries `list` starts with.
inline std::uint64_t good_entries(const raft::Entry* list, std::uint64_t room) noexcept {
    std::uint64_t n = 0;
    while (n < room && list[n].good(n + 1)) ++n;
    return n;
}

struct ClusterJournalConfig {
    std::string path;
    raft::NodeId node = 0;
    std::uint64_t cluster = 0;
    std::uint64_t capacity = 1U << 22;
    bool wait_for_disk = false;
    // Make an empty file. Only for the first start of the whole cluster: a copy that has
    // lost its file has also forgotten its votes and what it confirmed.
    bool create = false;
    // A person has decided to go on with what is there.
    bool accept_loss = false;
    std::string boot = this_boot();  // tests pretend that the power failed
};

class ClusterJournal {
public:
    explicit ClusterJournal(const ClusterJournalConfig& cfg)
        : wait_(cfg.wait_for_disk),
          capacity_(cfg.capacity),
          fd_(::open(cfg.path.c_str(), O_RDWR | O_CLOEXEC | (cfg.create ? O_CREAT | O_EXCL : 0), 0644)) {
        if (!fd_ && errno == ENOENT)
            throw std::runtime_error("journal " + cfg.path +
                                     " does not exist. A new cluster needs --new-cluster=1. If this copy was "
                                     "in the cluster before and lost its file, it must not come back");
        if (!fd_ && errno == EEXIST)
            throw std::runtime_error("journal " + cfg.path + " exists already, so this is no new cluster");
        if (!fd_) net::throw_errno("journal: cannot open " + cfg.path);
        if (flock(fd_.get(), LOCK_EX | LOCK_NB) != 0)
            net::throw_errno("journal: in use by another process: " + cfg.path);
        try {
            cfg.create ? make(cfg) : open(cfg);
        } catch (...) {
            if (base_ != nullptr) munmap(base_, bytes_);
            if (cfg.create) ::unlink(cfg.path.c_str());  // ours and useless
            throw;
        }
    }
    ~ClusterJournal() {
        if (write_out(bytes_of(safe_), bytes_of(last_))) {
            safe_ = last_;
            header().clean = 1;  // only now: the entries are safely on the disk
            header().count = last_;
            (void)write_out(0, kClusterDataOffset);
        }
        munmap(base_, bytes_);
    }
    ClusterJournal(const ClusterJournal&) = delete;
    ClusterJournal& operator=(const ClusterJournal&) = delete;

    // ---------------- the Log that raft::Node wants ----------------

    raft::Index last() const noexcept { return last_; }
    LE_INLINE const raft::Entry& at(raft::Index i) const noexcept { return entries_[i - 1]; }
    LE_INLINE bool append(const raft::Entry& e) noexcept {
        if (LE_UNLIKELY(last_ == capacity_)) return false;
        entries_[last_++] = e;
        header().count = last_;
        return true;
    }
    // The old entries must be gone from the DISK before others take their place.
    // Otherwise a power failure could leave a mix of both, with every check sum right.
    LE_COLD void cut(raft::Index i) {
        if (i >= last_) return;
        std::memset(static_cast<void*>(entries_ + i), 0, (last_ - i) * sizeof(raft::Entry));
        const raft::Index end = last_;
        last_ = i;
        safe_ = std::min(safe_, i);
        flush(bytes_of(i), bytes_of(end));
        flush_header();
    }
    void sync() {
        flush(bytes_of(safe_), bytes_of(last_));
        safe_ = last_;
        ++syncs_;
    }
    LE_INLINE raft::Index durable() const noexcept { return wait_ ? safe_ : last_; }
    raft::Term term() const noexcept { return term_; }
    int voted_for() const noexcept { return voted_for_; }
    LE_COLD void save_vote(raft::Term term, int who) {
        term_ = term;
        voted_for_ = who;
        ++votes_;
        ClusterJournalHeader::Vote v;
        v.count = votes_;
        v.term = term;
        v.who = who;
        v.check = v.expected_check();
        header().vote[votes_ % 2] = v;
        flush_header();
    }
    bool recovering() const noexcept { return recovering_; }
    LE_COLD void recovered() {
        // First the entries, then the word that they are complete.
        flush(kClusterDataOffset, bytes_of(last_));
        safe_ = last_;
        recovering_ = false;
        header().recovering = 0;
        flush_header();
    }

    // ---------------- for the program ----------------

    bool waits_for_disk() const noexcept { return wait_; }
    std::uint64_t capacity() const noexcept { return capacity_; }
    std::uint64_t syncs() const noexcept { return syncs_; }

private:
    ClusterJournalHeader& header() const noexcept { return *reinterpret_cast<ClusterJournalHeader*>(base_); }
    static std::size_t bytes_of(std::uint64_t entries) noexcept {
        return kClusterDataOffset + entries * sizeof(raft::Entry);
    }
    // A failing disk must not go unnoticed: confirming an entry now would be a lie, and
    // after an error the kernel may have dropped the data. So this copy stops.
    void flush(std::size_t from, std::size_t to) {
        if (!write_out(from, to)) net::throw_errno("journal: the disk does not take the data");
    }
    void flush_header() {
        // Never more than what the file has, or a killed program would look damaged.
        header().count = wait_ ? safe_ : last_;
        flush(0, kClusterDataOffset);
    }
    bool write_out(std::size_t from, std::size_t to) noexcept {
        if (from >= to) return true;
        if (!wait_) {
            from &= ~std::size_t{4095};
            return msync(base_ + from, to - from, MS_SYNC) == 0;
        }
        while (from < to) {
            const ssize_t n = ::pwrite(fd_.get(), base_ + from, to - from, static_cast<off_t>(from));
            if (n <= 0) return false;
            from += static_cast<std::size_t>(n);
        }
        return fdatasync(fd_.get()) == 0;
    }
    void map() {
        // Private = our own copy in memory. Nothing gets into the file but by write_out().
        void* p = mmap(nullptr, bytes_, PROT_READ | PROT_WRITE, (wait_ ? MAP_PRIVATE : MAP_SHARED) | MAP_POPULATE,
                       fd_.get(), 0);
        if (p == MAP_FAILED) net::throw_errno("journal: mmap");
        base_ = static_cast<std::uint8_t*>(p);
        entries_ = reinterpret_cast<raft::Entry*>(base_ + kClusterDataOffset);
    }
    void make(const ClusterJournalConfig& cfg) {
        bytes_ = bytes_of(capacity_);
        if (const int err = posix_fallocate(fd_.get(), 0, static_cast<off_t>(bytes_)); err != 0) {
            errno = err;
            net::throw_errno("journal: cannot reserve space for " + cfg.path);
        }
        // Reserved blocks count as empty until they are written once, and changing that
        // costs a second trip to the disk. So if we are going to wait for it, write now.
        if (wait_) {
            const std::vector<char> zeros(1 << 20);
            for (std::size_t at = 0; at < bytes_;) {
                const ssize_t n = ::pwrite(fd_.get(), zeros.data(), std::min(zeros.size(), bytes_ - at),
                                           static_cast<off_t>(at));
                if (n <= 0) net::throw_errno("journal: cannot write " + cfg.path);
                at += static_cast<std::size_t>(n);
            }
        }
        map();
        ClusterJournalHeader& h = header();
        h.version = ClusterJournalHeader::kVersion;
        h.node = cfg.node;
        h.cluster = cfg.cluster;
        h.capacity = capacity_;
        begin(cfg);
        // The magic goes last: a file without it was never used by anybody.
        std::memcpy(h.magic, ClusterJournalHeader::kMagic, 8);
        flush(0, kClusterDataOffset);
        if (fsync(fd_.get()) != 0) net::throw_errno("journal: fsync " + cfg.path);
        sync_directory(cfg.path);
    }
    void open(const ClusterJournalConfig& cfg) {
        const auto bad = [&](const std::string& why) {
            throw std::runtime_error("journal " + cfg.path + ": " + why);
        };
        struct stat st {};
        if (fstat(fd_.get(), &st) != 0) net::throw_errno("journal: stat " + cfg.path);
        bytes_ = bytes_of(capacity_);
        if (static_cast<std::size_t>(st.st_size) != bytes_) bad("has another size than the settings say");
        map();
        ClusterJournalHeader& h = header();
        if (std::memcmp(h.magic, ClusterJournalHeader::kMagic, 8) != 0) bad("is not a cluster journal");
        if (h.version != ClusterJournalHeader::kVersion) bad("was written by an incompatible version");
        if (h.node != cfg.node) bad("belongs to copy " + std::to_string(h.node));
        if (h.cluster != cfg.cluster || h.capacity != capacity_) bad("belongs to a cluster with other settings");

        const ClusterJournalHeader::Vote* newest = nullptr;
        for (const auto& v : h.vote)
            if (v.count != 0 && v.check == v.expected_check() && (newest == nullptr || v.count > newest->count))
                newest = &v;
        if (newest != nullptr) {
            term_ = newest->term;
            voted_for_ = newest->who;
            votes_ = newest->count;
        }
        // The entries themselves say where the list ends.
        last_ = safe_ = good_entries(entries_, capacity_);
        const bool power_failed = std::strncmp(h.boot, cfg.boot.c_str(), sizeof h.boot) != 0;
        // With waiting, what is missing after a power failure was never confirmed. What
        // counts is how the file was WRITTEN, not how it will be from now on.
        const bool forgot = h.clean == 0 && power_failed && h.waited == 0;
        // Leftovers behind the end would come back to life once we have written up to them.
        // (Look first: writing zeros over zeros would send the whole file to the disk.)
        static constexpr raft::Entry kEmpty{};
        std::uint64_t left_from = capacity_, left_to = 0;
        bool good_behind = false;
        for (std::uint64_t i = last_; i < capacity_; ++i) {
            if (std::memcmp(entries_ + i, &kEmpty, sizeof kEmpty) == 0) continue;
            good_behind |= entries_[i].good(i + 1);
            std::memset(static_cast<void*>(entries_ + i), 0, sizeof kEmpty);
            left_from = std::min(left_from, i);
            left_to = i + 1;
        }
        // The power did not fail, and still there is a hole in the list or its end is gone.
        const bool damaged = (h.clean != 0 || !power_failed) && (last_ < h.count || good_behind);
        recovering_ = (h.recovering != 0 || forgot || damaged) && !cfg.accept_loss;
        begin(cfg);
        flush(bytes_of(left_from), bytes_of(left_to));
        flush(0, wait_ ? kClusterDataOffset : bytes_);
    }
    void begin(const ClusterJournalConfig& cfg) {
        ClusterJournalHeader& h = header();
        h.count = last_;
        h.clean = 0;
        h.recovering = recovering_;
        h.waited = wait_;
        std::memset(h.boot, 0, sizeof h.boot);
        std::memcpy(h.boot, cfg.boot.data(), std::min(cfg.boot.size(), sizeof h.boot - 1));
    }
    // A new file is only safe when its name is on the disk too.
    static void sync_directory(const std::string& path) {
        const auto cut = path.rfind('/');
        const std::string dir = cut == std::string::npos ? "." : path.substr(0, cut + 1);
        const net::Fd fd(::open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
        if (!fd || fsync(fd.get()) != 0) net::throw_errno("journal: fsync " + dir);
    }

    const bool wait_;
    const std::uint64_t capacity_;
    net::Fd fd_;
    std::size_t bytes_ = 0;
    std::uint8_t* base_ = nullptr;
    raft::Entry* entries_ = nullptr;
    raft::Index last_ = 0, safe_ = 0;
    raft::Term term_ = 0;
    int voted_for_ = raft::kNobody;
    std::uint64_t votes_ = 0, syncs_ = 0;
    bool recovering_ = false;
};

// The entries of a journal that no program has open any more. For tests and tools.
struct ClusterJournalFile {
    ClusterJournalHeader header{};
    std::vector<raft::Entry> entries;

    explicit ClusterJournalFile(const std::string& path) {
        const net::Fd fd(::open(path.c_str(), O_RDONLY | O_CLOEXEC));
        if (!fd) net::throw_errno("journal: cannot open " + path);
        if (::pread(fd.get(), &header, sizeof header, 0) != static_cast<ssize_t>(sizeof header) ||
            std::memcmp(header.magic, ClusterJournalHeader::kMagic, 8) != 0)
            throw std::runtime_error("journal " + path + " is not a cluster journal");
        std::vector<raft::Entry> part(1 << 14);
        for (;;) {
            const ssize_t n = ::pread(fd.get(), part.data(), part.size() * sizeof(raft::Entry),
                                      static_cast<off_t>(kClusterDataOffset + entries.size() * sizeof(raft::Entry)));
            const auto got = n > 0 ? static_cast<std::size_t>(n) / sizeof(raft::Entry) : 0;
            for (std::size_t i = 0; i < got; ++i) {
                if (!part[i].good(entries.size() + 1)) return;
                entries.push_back(part[i]);
            }
            if (got == 0) return;
        }
    }
};

}  // namespace le::cluster
