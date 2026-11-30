/// @file
/// A constant time allocator of variable sized blocks from a file, used to
/// store the on-disk hash table (see hashtable.hxx).
///
/// @b Layout @n
/// The file is a @ref FileHeader, followed by blocks that tile the rest of
/// the file with no gaps.  Every block size is a multiple of 16 bytes, and
/// the data of every block is 16-byte aligned.  All fields are stored in
/// native byte order.
///
/// @code
///   offset 0        FileHeader (544 bytes)
///                     magic, version     "HBLK", format version
///                     last_block         block that ends at the end of the file
///                     root               application defined block, or null
///                     size_bytes         2, 4 or 8: the width of a size field
///                     reserved           zero
///                     free_heads[64]     head of each free list, or null
///   offset 544      zero padding (12, 8 or 0 bytes)
///   first_offset    block
///                   block
///                   ...
///   file size       (end of the last block)
///
///   allocated block                     free block
///   +--------------------+              +--------------------+
///   | size_flags         |  BlockHeader | size_flags         |
///   | prev_size          |  (4, 8 or 16)| prev_size          |
///   +--------------------+              +--------------------+
///   | data               |              | next               |  FreeLinks
///   |   (capacity bytes) |              | prev               |  (16 bytes)
///   |                    |              | (unused)           |
///   +--------------------+              +--------------------+
/// @endcode
///
/// The width of the two block header fields is the template parameter
/// @c SizeBytes of @ref BlockFile and @ref BlockHeader, and is recorded in
/// the file header, so that a file is only opened with the width it was
/// created with:
///
/// | SizeBytes | header   | sizes held in   | used flag | largest block             |
/// |-----------|----------|-----------------|-----------|---------------------------|
/// | 2         | 4 bytes  | 16-byte units   | bit 15    | 2^15 x 16 - 16 (~512 KiB) |
/// | 4         | 8 bytes  | 16-byte units   | bit 31    | 2^31 x 16 - 16 (~32 GiB)  |
/// | 8         | 16 bytes | bytes           | bit 0     | limited by the file size  |
///
/// The padding after the file header makes every block start
/// @c block_header_size bytes before a multiple of 16, so that its data is
/// 16-byte aligned.
///
/// - @c size_flags holds the size of the block, including its header, and
///   whether the block is allocated.
/// - @c prev_size is the size of the block that physically precedes this one,
///   or zero for the first block, so that a freed block can find its
///   neighbors in constant time.
/// - A free block keeps its @ref FreeLinks, which link it into the doubly
///   linked free list for its size class, in the space that would otherwise
///   hold data.  So allocated blocks carry no list overhead, and the minimum
///   block size of 32 bytes always has room for the links.
/// - A file pointer (@ref FilePtr) is a byte offset from the start of the
///   file, and identifies a block by its header.  Offset zero is the file
///   header, so it serves as the null pointer.
/// - A freed block is coalesced with its free neighbors, so no two free
///   blocks are adjacent, unless together they would be larger than the
///   largest block.
///
/// @b Storage @n
/// The file is accessed through the @c Storage template parameter of
/// @ref BlockFile, which does not affect the layout:
/// - @ref MappedStorage maps the file into memory (the default).
/// - @ref StreamStorage reads and writes the file with C stdio (fseek, fread
///   and fwrite), and caches the data of the blocks it hands out.  It suits
///   filesystems or platforms where memory mapping is unavailable or
///   unreliable, at some cost in speed.
///
/// @b License: @n Apache License v2.0
/// @copyright Robert Dunnagan
#pragma once

#include <nodel/support/exception.hxx>

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <functional>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <new>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <utility>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <io.h>
#include <cerrno>
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <sys/clonefile.h>
#elif defined(__linux__)
#include <linux/fs.h>
#include <sys/ioctl.h>
#endif
#endif

namespace nodel::htable {

/// A byte offset from the start of a block file.
/// - Offset zero is the file header, so it is never a block, and is used as
///   the null file pointer.
using FilePtr = uint64_t;

constexpr FilePtr null_fptr = 0;

/// Alignment of block sizes, and of block data.
constexpr uint64_t block_alignment = 16;

/// Number of segregated free lists.  Free list @e k holds the free blocks
/// whose size is in [2^k, 2^(k+1)).
constexpr size_t free_list_count = 64;

/////////////////////////////////////////////////////////////////////////////
/// The header at offset zero of a block file.
/// - Fields are stored in native byte order.
/// - Version 2 removed the list of allocated blocks, moved the free list
///   links out of @ref BlockHeader and into @ref FreeLinks, and added
///   @c size_bytes.
/////////////////////////////////////////////////////////////////////////////
struct FileHeader
{
    static constexpr uint32_t magic_value     = 0x4b4c4248;  // "HBLK" little-endian
    static constexpr uint32_t current_version = 2;

    uint32_t magic;
    uint32_t version;
    FilePtr  last_block;                    ///< Block that ends at the end of the file, or null.
    FilePtr  root;                          ///< Application defined block, or null.
    uint32_t size_bytes;                    ///< Width of the @ref BlockHeader fields: 2, 4 or 8.
    uint32_t reserved;                      ///< Zero.
    FilePtr  free_heads[free_list_count];   ///< Heads of the segregated free lists.
};

/////////////////////////////////////////////////////////////////////////////
/// The header at the start of every block, free or allocated.
/// @tparam SizeBytes The width of each field: 2, 4 or 8 bytes.
/// - 2 and 4-byte fields hold sizes in units of 16 bytes, and the used flag
///   is the high bit of @c size_flags.
/// - 8-byte fields hold sizes in bytes, and the used flag is the low bit of
///   @c size_flags, which is otherwise zero since sizes are multiples of 16.
/// - @c prev_size locates the block that physically precedes this one in the
///   file, so that a freed block can be coalesced with its neighbors in
///   constant time.
/////////////////////////////////////////////////////////////////////////////
template <size_t SizeBytes>
struct BlockHeader
{
    static_assert(SizeBytes == 2 || SizeBytes == 4 || SizeBytes == 8,
                  "block header fields must be 2, 4 or 8 bytes");

    using Field = std::conditional_t<SizeBytes == 2, uint16_t,
                  std::conditional_t<SizeBytes == 4, uint32_t, uint64_t>>;

    static constexpr bool     in_units  = SizeBytes < 8;
    static constexpr uint64_t unit      = in_units? block_alignment: 1;
    static constexpr Field    used_flag = in_units? Field(Field{1} << (8 * SizeBytes - 1)): Field{1};
    static constexpr Field    size_mask = Field(~used_flag);

    /// The largest block size, including the header.
    static constexpr uint64_t max_size  = in_units? uint64_t{size_mask} * block_alignment
                                                  : std::numeric_limits<uint64_t>::max() & ~(block_alignment - 1);

    Field size_flags;  ///< Block size, including this header, or'd with @ref used_flag.
    Field prev_size;   ///< Size of the preceding block in the file, or zero.

    uint64_t block_size() const      { return uint64_t(size_flags & size_mask) * unit; }
    uint64_t prev_block_size() const { return uint64_t(prev_size) * unit; }
    bool     is_used() const         { return (size_flags & used_flag) != 0; }

    void set_block_size(uint64_t size, bool used)  { size_flags = Field(Field(size / unit) | (used? used_flag: Field{0})); }
    void set_prev_block_size(uint64_t size)        { prev_size = Field(size / unit); }
};

/////////////////////////////////////////////////////////////////////////////
/// The links of a free block in the free list for its size class, stored
/// immediately after its @ref BlockHeader, where an allocated block keeps
/// its data.
/////////////////////////////////////////////////////////////////////////////
struct FreeLinks
{
    FilePtr next;  ///< Next block in the same free list, or null.
    FilePtr prev;  ///< Previous block in the same free list, or null.
};

static_assert(sizeof(FileHeader) == 32 + 8 * free_list_count);
static_assert(sizeof(BlockHeader<2>) == 4);
static_assert(sizeof(BlockHeader<4>) == 8);
static_assert(sizeof(BlockHeader<8>) == 16);
static_assert(sizeof(FreeLinks) == 16);

struct BlockFileError : public NodelException
{
    BlockFileError(std::string&& msg) : NodelException(std::move(msg)) {}
};

#ifndef _WIN32
/////////////////////////////////////////////////////////////////////////////
/// Waits for the data and metadata of the open file @p fd to reach storage.
/// - On macOS, fsync only hands the data to the drive, which may hold it in
///   a volatile cache, so F_FULLFSYNC is used to flush the drive's cache as
///   well.  It falls back to fsync on filesystems that do not support
///   F_FULLFSYNC, such as SMB volumes.
/// @return Zero on success, otherwise -1 with errno set.
/////////////////////////////////////////////////////////////////////////////
inline
int full_fsync(int fd) {
#ifdef __APPLE__
    if (::fcntl(fd, F_FULLFSYNC) == 0)
        return 0;
#endif
    return ::fsync(fd);
}
#endif

/////////////////////////////////////////////////////////////////////////////
/// Storage for a @ref BlockFile that maps the file into memory.
/// - A storage policy provides random access to the bytes of the file:
///   @c read and @c write copy bytes in and out, and @c data returns a
///   pointer to the data of an allocated block, through which it is read
///   and modified in place.
/// - Here @c data points into the mapping, so modifications are written back
///   by the operating system.  Pointers are invalidated when the file is
///   resized, which remaps it.
/////////////////////////////////////////////////////////////////////////////
class MappedStorage
{
  public:
    MappedStorage() = default;
    ~MappedStorage() { close(); }

    MappedStorage(const MappedStorage&) = delete;
    MappedStorage& operator = (const MappedStorage&) = delete;

    /// Opens, or creates, the file at @p path.
    /// @return The size of the file.
    uint64_t open(const std::filesystem::path& path);
    void     close() noexcept;
    bool     is_open() const;
    uint64_t size() const { return m_size; }
    void     resize(uint64_t new_size);
    void     sync();

    void  read(uint64_t offset, void* p, size_t n) const  { std::memcpy(p, mp_map + offset, n); }
    void  write(uint64_t offset, const void* p, size_t n) { std::memcpy(mp_map + offset, p, n); }
    char* data(uint64_t offset, uint64_t) const           { return mp_map + offset; }
    void  discard(uint64_t) {}
    void  trim() {}

    bool contains(const void* p) const {
        auto addr = reinterpret_cast<uintptr_t>(p);
        auto base = reinterpret_cast<uintptr_t>(mp_map);
        return mp_map != nullptr && addr >= base && addr - base < m_size;
    }

    const std::filesystem::path& path() const { return m_path; }
    void swap(MappedStorage& other) noexcept;

  private:
    void map(uint64_t size);
    void unmap() noexcept;
    [[noreturn]] void raise_os_error(const char* what) const;

    std::filesystem::path m_path;
    char*    mp_map = nullptr;
    uint64_t m_size = 0;
#ifdef _WIN32
    HANDLE m_file    = INVALID_HANDLE_VALUE;
    HANDLE m_mapping = nullptr;
#else
    int m_fd = -1;
#endif
};

inline
uint64_t MappedStorage::open(const std::filesystem::path& path) {
    m_path = path;
#ifdef _WIN32
    m_file = ::CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                           OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (m_file == INVALID_HANDLE_VALUE)
        raise_os_error("open");
    LARGE_INTEGER li;
    if (!::GetFileSizeEx(m_file, &li)) {
        auto err = ::GetLastError();
        close();
        ::SetLastError(err);
        raise_os_error("stat");
    }
    uint64_t size = (uint64_t)li.QuadPart;
#else
    m_fd = ::open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (m_fd < 0)
        raise_os_error("open");
    struct stat st;
    if (::fstat(m_fd, &st) != 0) {
        auto err = errno;
        close();
        errno = err;
        raise_os_error("stat");
    }
    uint64_t size = (uint64_t)st.st_size;
#endif
    if (size > 0) {
        try {
            map(size);
        } catch (...) {
            close();
            throw;
        }
    }
    return size;
}

inline
void MappedStorage::close() noexcept {
    unmap();
#ifdef _WIN32
    if (m_file != INVALID_HANDLE_VALUE) {
        ::CloseHandle(m_file);
        m_file = INVALID_HANDLE_VALUE;
    }
#else
    if (m_fd >= 0) {
        ::close(m_fd);
        m_fd = -1;
    }
#endif
    m_size = 0;
}

inline
bool MappedStorage::is_open() const {
#ifdef _WIN32
    return m_file != INVALID_HANDLE_VALUE;
#else
    return m_fd >= 0;
#endif
}

/// Sets the size of the file, and remaps it.
/// - If the file cannot be resized, it is remapped at its old size.
inline
void MappedStorage::resize(uint64_t new_size) {
    uint64_t old_size = m_size;
    unmap();
#ifdef _WIN32
    LARGE_INTEGER li;
    li.QuadPart = (LONGLONG)new_size;
    bool ok = ::SetFilePointerEx(m_file, li, nullptr, FILE_BEGIN) && ::SetEndOfFile(m_file);
    auto err = ::GetLastError();
#else
    bool ok = ::ftruncate(m_fd, (off_t)new_size) == 0;
    auto err = errno;
#endif
    if (!ok) {
        if (old_size > 0) map(old_size);
#ifdef _WIN32
        ::SetLastError(err);
#else
        errno = err;
#endif
        raise_os_error("resize");
    }
    if (new_size > 0) map(new_size);
    else              m_size = 0;
}

/// Writes modified pages, and the file metadata, to storage and waits for
/// them to complete.
inline
void MappedStorage::sync() {
    if (mp_map == nullptr) return;
#ifdef _WIN32
    if (!::FlushViewOfFile(mp_map, 0) || !::FlushFileBuffers(m_file))
        raise_os_error("sync");
#else
    if (::msync(mp_map, m_size, MS_SYNC) != 0 || full_fsync(m_fd) != 0)
        raise_os_error("sync");
#endif
}

inline
void MappedStorage::map(uint64_t size) {
#ifdef _WIN32
    m_mapping = ::CreateFileMappingW(m_file, nullptr, PAGE_READWRITE,
                                     (DWORD)(size >> 32), (DWORD)(size & 0xffffffff), nullptr);
    if (m_mapping == nullptr)
        raise_os_error("map");
    void* p = ::MapViewOfFile(m_mapping, FILE_MAP_ALL_ACCESS, 0, 0, (SIZE_T)size);
    if (p == nullptr) {
        auto err = ::GetLastError();
        ::CloseHandle(m_mapping);
        m_mapping = nullptr;
        ::SetLastError(err);
        raise_os_error("map");
    }
#else
    void* p = ::mmap(nullptr, (size_t)size, PROT_READ | PROT_WRITE, MAP_SHARED, m_fd, 0);
    if (p == MAP_FAILED)
        raise_os_error("map");
#endif
    mp_map = static_cast<char*>(p);
    m_size = size;
}

inline
void MappedStorage::unmap() noexcept {
    if (mp_map == nullptr) return;
#ifdef _WIN32
    ::UnmapViewOfFile(mp_map);
    ::CloseHandle(m_mapping);
    m_mapping = nullptr;
#else
    ::munmap(mp_map, (size_t)m_size);
#endif
    mp_map = nullptr;
}

inline
void MappedStorage::swap(MappedStorage& other) noexcept {
    std::swap(m_path, other.m_path);
    std::swap(mp_map, other.mp_map);
    std::swap(m_size, other.m_size);
#ifdef _WIN32
    std::swap(m_file, other.m_file);
    std::swap(m_mapping, other.m_mapping);
#else
    std::swap(m_fd, other.m_fd);
#endif
}

inline
void MappedStorage::raise_os_error(const char* what) const {
#ifdef _WIN32
    auto err = std::to_string(::GetLastError());
#else
    std::string err = std::strerror(errno);
#endif
    throw BlockFileError(std::string{what} + " failed: " + err + " (" + m_path.string() + ")");
}

/////////////////////////////////////////////////////////////////////////////
/// Storage for a @ref BlockFile that reads and writes the file with C stdio
/// (fseek, fread and fwrite; _fseeki64 on Windows).
/// - @c read and @c write, which BlockFile uses for the file header, block
///   headers and free list links, go through a cache of @ref page_size
///   pages, so that small accesses rarely reach the file.  Modified pages
///   are written back when the cache exceeds @ref max_page_bytes, and when
///   the storage is synced or closed.
/// - The data of a block is read into an aligned buffer the first time
///   @c data is called for it, and the same buffer is returned until the
///   block is discarded, or the cache is trimmed.  A buffer whose contents
///   have changed, as determined by comparing a hash of them, is written back
///   when the storage is synced or closed, or when the cache is trimmed.  So
///   read only use never writes block data to the file.
/// - The data cache is trimmed, writing back and dropping every buffer, when
///   it exceeds @ref max_cache_bytes at a call to @c trim, which BlockFile
///   makes at the start of each allocation.  So, as with
///   @ref MappedStorage, pointers returned by @c data are invalidated by
///   allocation.
/// - A block's data is read into memory in full, so a very large block
///   needs as much memory.
/// - Pages are kept at least as new as the file: loading a block's data
///   reads any cached pages it overlaps, and writing it back updates them.
/////////////////////////////////////////////////////////////////////////////
class StreamStorage
{
  public:
    static constexpr uint64_t page_size       = 4096;
    /// Size above which the page cache is written back and emptied.
    static constexpr uint64_t max_page_bytes  = uint64_t{16} << 20;
    /// Size above which the block data cache is trimmed.
    static constexpr uint64_t max_cache_bytes = uint64_t{64} << 20;

    StreamStorage() = default;
    ~StreamStorage() { close(); }

    StreamStorage(const StreamStorage&) = delete;
    StreamStorage& operator = (const StreamStorage&) = delete;

    /// Opens, or creates, the file at @p path.
    /// @return The size of the file.
    uint64_t open(const std::filesystem::path& path);
    void     close() noexcept;
    bool     is_open() const  { return mp_file != nullptr; }
    uint64_t size() const     { return m_size; }
    void     resize(uint64_t new_size);
    void     sync();

    void  read(uint64_t offset, void* p, size_t n) const;
    void  write(uint64_t offset, const void* p, size_t n);
    char* data(uint64_t offset, uint64_t size) const;
    void  discard(uint64_t offset);
    void  trim();
    bool  contains(const void* p) const;

    /// The number of bytes of block data in the cache.
    uint64_t cache_bytes() const { return m_cache_bytes; }

    const std::filesystem::path& path() const { return m_path; }
    void swap(StreamStorage& other) noexcept;

  private:
    struct AlignedDelete
    {
        void operator () (char* p) const { ::operator delete[](p, std::align_val_t{block_alignment}); }
    };
    using BufferPtr = std::unique_ptr<char[], AlignedDelete>;

    struct Buffer
    {
        BufferPtr p;
        uint64_t  size;
        size_t    hash;  ///< Hash of the contents last read from, or written to, the file.
    };

    struct Page
    {
        std::unique_ptr<char[]> p;
        bool dirty = false;
    };

    static size_t hash_of(const char* p, uint64_t size) { return std::hash<std::string_view>{}({p, (size_t)size}); }

    Page& page(uint64_t index) const;
    void  flush_pages() const;
    void  read_through(uint64_t offset, char* p, uint64_t n) const;
    void  read_file(uint64_t offset, void* p, size_t n) const;
    void  write_file(uint64_t offset, const void* p, size_t n) const;
    void  seek(uint64_t offset) const;
    void  write_back();
    void  drop(uint64_t offset) const;
    void  clear_cache() const;
    [[noreturn]] void raise_os_error(const char* what) const;

    std::filesystem::path m_path;
    std::FILE* mp_file = nullptr;
    uint64_t   m_size = 0;

    mutable std::unordered_map<uint64_t, Page>   m_pages;      ///< Pages by index.
    mutable std::unordered_map<uint64_t, Buffer> m_cache;      ///< Block data by file offset.
    mutable std::map<const char*, uint64_t>      m_by_address; ///< File offsets by buffer address.
    mutable uint64_t m_cache_bytes = 0;
};

inline
uint64_t StreamStorage::open(const std::filesystem::path& path) {
    m_path = path;
#ifdef _WIN32
    mp_file = ::_wfopen(path.c_str(), L"r+b");
    if (mp_file == nullptr && errno == ENOENT)
        mp_file = ::_wfopen(path.c_str(), L"w+b");
#else
    mp_file = std::fopen(path.c_str(), "r+b");
    if (mp_file == nullptr && errno == ENOENT)
        mp_file = std::fopen(path.c_str(), "w+b");
#endif
    if (mp_file == nullptr)
        raise_os_error("open");

#ifdef _WIN32
    bool ok = ::_fseeki64(mp_file, 0, SEEK_END) == 0;
    auto end = ok? ::_ftelli64(mp_file): -1;
#else
    bool ok = ::fseeko(mp_file, 0, SEEK_END) == 0;
    auto end = ok? ::ftello(mp_file): -1;
#endif
    if (end < 0) {
        auto err = errno;
        close();
        errno = err;
        raise_os_error("stat");
    }
    m_size = (uint64_t)end;
    return m_size;
}

/// Writes back the cached block data and pages, ignoring errors, and closes
/// the file.  Call @ref sync first to detect errors.
inline
void StreamStorage::close() noexcept {
    if (mp_file == nullptr) return;
    try { write_back(); } catch (...) {}
    try { flush_pages(); } catch (...) {}
    std::fclose(mp_file);
    mp_file = nullptr;
    m_size = 0;
    m_pages.clear();
    clear_cache();
}

inline
void StreamStorage::resize(uint64_t new_size) {
    if (new_size < m_size) {
        for (auto it = m_cache.begin(); it != m_cache.end();) {
            auto next = std::next(it);
            if (it->first + it->second.size > new_size) drop(it->first);
            it = next;
        }
        flush_pages();
        m_pages.clear();
    }
    if (std::fflush(mp_file) != 0)
        raise_os_error("resize");
#ifdef _WIN32
    if (auto rc = ::_chsize_s(::_fileno(mp_file), (__int64)new_size); rc != 0) {
        errno = rc;
        raise_os_error("resize");
    }
#else
    if (::ftruncate(::fileno(mp_file), (off_t)new_size) != 0)
        raise_os_error("resize");
#endif
    // A cached page that straddles the old end of the file holds zeros
    // past it, as the extended file does.
    m_size = new_size;
}

/// Writes back the cached block data and pages, and waits for the file to
/// reach storage.  On macOS, the drive's cache is also flushed (see
/// @ref full_fsync).
inline
void StreamStorage::sync() {
    if (mp_file == nullptr) return;
    write_back();
    flush_pages();
    if (std::fflush(mp_file) != 0)
        raise_os_error("sync");
#ifdef _WIN32
    if (::_commit(::_fileno(mp_file)) != 0)
        raise_os_error("sync");
#else
    if (full_fsync(::fileno(mp_file)) != 0)
        raise_os_error("sync");
#endif
}

inline
void StreamStorage::read(uint64_t offset, void* p, size_t n) const {
    auto out = static_cast<char*>(p);
    while (n > 0) {
        uint64_t in_page = offset % page_size;
        size_t k = (size_t)std::min<uint64_t>(n, page_size - in_page);
        std::memcpy(out, page(offset / page_size).p.get() + in_page, k);
        offset += k; out += k; n -= k;
    }
}

inline
void StreamStorage::write(uint64_t offset, const void* p, size_t n) {
    auto in = static_cast<const char*>(p);
    while (n > 0) {
        uint64_t in_page = offset % page_size;
        size_t k = (size_t)std::min<uint64_t>(n, page_size - in_page);
        auto& pg = page(offset / page_size);
        std::memcpy(pg.p.get() + in_page, in, k);
        pg.dirty = true;
        offset += k; in += k; n -= k;
    }
}

/// Returns the cached page at @p index, reading it if necessary.  The part
/// of a page past the end of the file is zero.
inline
StreamStorage::Page& StreamStorage::page(uint64_t index) const {
    if (auto it = m_pages.find(index); it != m_pages.end())
        return it->second;

    if ((m_pages.size() + 1) * page_size > max_page_bytes) {
        flush_pages();
        m_pages.clear();
    }

    Page pg{std::make_unique<char[]>(page_size), false};
    uint64_t start = index * page_size;
    uint64_t avail = start < m_size? std::min(page_size, m_size - start): 0;
    if (avail > 0) read_file(start, pg.p.get(), (size_t)avail);
    std::memset(pg.p.get() + avail, 0, (size_t)(page_size - avail));
    return m_pages.emplace(index, std::move(pg)).first->second;
}

/// Writes every modified page to the file.
inline
void StreamStorage::flush_pages() const {
    for (auto& [index, pg] : m_pages) {
        if (!pg.dirty) continue;
        uint64_t start = index * page_size;
        if (start < m_size)
            write_file(start, pg.p.get(), (size_t)std::min(page_size, m_size - start));
        pg.dirty = false;
    }
}

/// Reads @p n bytes at @p offset, from cached pages where there are any,
/// and otherwise directly from the file, without caching the pages.
inline
void StreamStorage::read_through(uint64_t offset, char* p, uint64_t n) const {
    uint64_t end = offset + n;
    while (offset < end) {
        uint64_t index = offset / page_size;
        uint64_t in_page = offset % page_size;
        if (auto it = m_pages.find(index); it != m_pages.end()) {
            uint64_t k = std::min(end - offset, page_size - in_page);
            std::memcpy(p, it->second.p.get() + in_page, (size_t)k);
            offset += k; p += k;
        } else {
            // read the run of pages that are not cached in one call
            uint64_t run_end = (index + 1) * page_size;
            while (run_end < end && m_pages.find(run_end / page_size) == m_pages.end())
                run_end += page_size;
            uint64_t k = std::min(end, run_end) - offset;
            read_file(offset, p, (size_t)k);
            offset += k; p += k;
        }
    }
}

inline
void StreamStorage::seek(uint64_t offset) const {
#ifdef _WIN32
    bool ok = ::_fseeki64(mp_file, (__int64)offset, SEEK_SET) == 0;
#else
    bool ok = ::fseeko(mp_file, (off_t)offset, SEEK_SET) == 0;
#endif
    if (!ok)
        raise_os_error("seek");
}

inline
void StreamStorage::read_file(uint64_t offset, void* p, size_t n) const {
    seek(offset);
    if (std::fread(p, 1, n, mp_file) != n) {
        if (std::feof(mp_file)) {
            std::clearerr(mp_file);
            throw BlockFileError("read failed: unexpected end of file (" + m_path.string() + ")");
        }
        raise_os_error("read");
    }
}

inline
void StreamStorage::write_file(uint64_t offset, const void* p, size_t n) const {
    seek(offset);
    if (std::fwrite(p, 1, n, mp_file) != n)
        raise_os_error("write");
}

/// Returns a buffer holding the @p size bytes at @p offset, which is the
/// start of the data of an allocated block.
inline
char* StreamStorage::data(uint64_t offset, uint64_t size) const {
    if (auto it = m_cache.find(offset); it != m_cache.end()) {
        if (it->second.size == size)
            return it->second.p.get();
        drop(offset);  // the block has been resized since, so its data is dead
    }

    BufferPtr p{static_cast<char*>(::operator new[](size, std::align_val_t{block_alignment}))};
    read_through(offset, p.get(), size);
    auto hash = hash_of(p.get(), size);
    auto raw = p.get();
    m_cache.emplace(offset, Buffer{std::move(p), size, hash});
    m_by_address.emplace(raw, offset);
    m_cache_bytes += size;
    return raw;
}

/// Drops the buffer for the data at @p offset, if any, without writing it
/// back, because the block has been freed or resized.
inline
void StreamStorage::discard(uint64_t offset) {
    if (m_cache.count(offset)) drop(offset);
}

/// Writes back and drops every buffer, if the data cache is too large.
inline
void StreamStorage::trim() {
    if (m_cache_bytes <= max_cache_bytes) return;
    write_back();
    clear_cache();
}

inline
bool StreamStorage::contains(const void* p) const {
    auto addr = static_cast<const char*>(p);
    auto it = m_by_address.upper_bound(addr);
    if (it == m_by_address.begin()) return false;
    --it;
    return (uint64_t)(addr - it->first) < m_cache.at(it->second).size;
}

/// Writes every buffer whose contents have changed to the file, and to any
/// cached pages that it overlaps.
inline
void StreamStorage::write_back() {
    for (auto& [offset, buffer] : m_cache) {
        auto hash = hash_of(buffer.p.get(), buffer.size);
        if (hash == buffer.hash) continue;

        write_file(offset, buffer.p.get(), (size_t)buffer.size);
        uint64_t end = offset + buffer.size;
        for (uint64_t index = offset / page_size; index * page_size < end; ++index) {
            auto it = m_pages.find(index);
            if (it == m_pages.end()) continue;
            uint64_t from = std::max(offset, index * page_size);
            uint64_t to = std::min(end, (index + 1) * page_size);
            std::memcpy(it->second.p.get() + (from - index * page_size), buffer.p.get() + (from - offset), (size_t)(to - from));
        }
        buffer.hash = hash;
    }
}

inline
void StreamStorage::drop(uint64_t offset) const {
    auto it = m_cache.find(offset);
    m_by_address.erase(it->second.p.get());
    m_cache_bytes -= it->second.size;
    m_cache.erase(it);
}

inline
void StreamStorage::clear_cache() const {
    m_cache.clear();
    m_by_address.clear();
    m_cache_bytes = 0;
}

inline
void StreamStorage::swap(StreamStorage& other) noexcept {
    std::swap(m_path, other.m_path);
    std::swap(mp_file, other.mp_file);
    std::swap(m_size, other.m_size);
    std::swap(m_pages, other.m_pages);
    std::swap(m_cache, other.m_cache);
    std::swap(m_by_address, other.m_by_address);
    std::swap(m_cache_bytes, other.m_cache_bytes);
}

inline
void StreamStorage::raise_os_error(const char* what) const {
    throw BlockFileError(std::string{what} + " failed: " + std::strerror(errno) + " (" + m_path.string() + ")");
}

/////////////////////////////////////////////////////////////////////////////
/// Allocates variable sized blocks from a file, in constant time.  See the
/// file comment for the layout.
/// @tparam SizeBytes The width of the size fields of each @ref BlockHeader:
///   2, 4 or 8 bytes.  Narrower fields save space per block, but limit the
///   size of a block to @ref max_block_size.
/// @tparam Storage How the file is accessed: @ref MappedStorage or
///   @ref StreamStorage.  Files are interchangeable between the two.
/// - Every block begins with a @ref BlockHeader, and blocks tile the file
///   from @ref first_offset to the end of the file.
/// - Allocated blocks are not linked.  They are found by walking the file
///   in order, skipping free blocks, which are rarely adjacent.
/// - Free blocks are linked, through their @ref FreeLinks, into one of
///   @ref free_list_count doubly linked free lists, segregated by size
///   class.  An empty list has a null head.
///   Allocation scans at most @ref free_list_count heads for the smallest
///   non-empty class whose blocks are all large enough, and splits its head
///   if it is larger than needed, so it takes constant time.
/// - A freed block is coalesced with free neighbors, located through the
///   block size and @c prev_size, so deallocation takes constant time.
///   No two free blocks are adjacent, unless their combined size would
///   exceed @ref max_block_size.
/// - When no free block is large enough, the file grows by at least the
///   larger of its current size and @ref min_grow_size (capped at
///   @ref max_grow_size), so growth is amortized constant time.  The new
///   space is divided into free blocks no larger than @ref max_block_size.
/// - The file header is kept in memory, and written to the file by
///   @ref sync and @ref close.
/// - Blocks are identified by their @ref FilePtr, rather than by address.
///   Pointers returned by @ref data are invalidated by @ref allocate, and a
///   block's pointer by its deallocation, but file pointers are not.
/// - The contents of a newly allocated block are unspecified.
/// - The class is not synchronized, and the file must not be opened by more
///   than one instance at a time.
/// - No attempt is made to keep the file consistent if the process exits
///   during an update.
/////////////////////////////////////////////////////////////////////////////
template <size_t SizeBytes = 8, class Storage = MappedStorage>
class BlockFile
{
  public:
    using Header      = BlockHeader<SizeBytes>;
    using StorageType = Storage;

    static constexpr size_t   size_bytes        = SizeBytes;
    static constexpr uint64_t alignment         = block_alignment;
    static constexpr uint64_t header_size       = sizeof(FileHeader);
    static constexpr uint64_t block_header_size = sizeof(Header);
    /// Offset of the first block, which is also the size of an empty file.
    static constexpr uint64_t first_offset      = header_size + (alignment - block_header_size % alignment) % alignment;
    static constexpr uint64_t min_block_size    = 32;
    static constexpr uint64_t max_block_size    = Header::max_size;
    /// The largest size that @ref allocate accepts.
    static constexpr uint64_t max_alloc_size    = std::min(uint64_t{1} << 62, max_block_size - block_header_size);
    static constexpr uint64_t min_grow_size     = 64 * 1024;
    static constexpr uint64_t max_grow_size     = uint64_t{1} << 30;

    static_assert(header_size % alignment == 0);
    static_assert((first_offset + block_header_size) % alignment == 0);
    static_assert(min_block_size % alignment == 0);
    static_assert(min_block_size >= block_header_size + sizeof(FreeLinks));
    static_assert(max_block_size >= 2 * min_block_size);

    /////////////////////////////////////////////////////////////////////////
    /// Forward iterator over the file pointers of the allocated blocks, in
    /// file order.
    /// - Deallocating the current block invalidates the iterator, so advance
    ///   it first.  Deallocating blocks other than the current one is safe.
    /////////////////////////////////////////////////////////////////////////
    class Iterator
    {
      public:
        using iterator_category = std::forward_iterator_tag;
        using value_type        = FilePtr;
        using difference_type   = std::ptrdiff_t;
        using pointer           = const FilePtr*;
        using reference         = FilePtr;

        Iterator() = default;
        Iterator(const BlockFile* p_file, FilePtr block) : mp_file{p_file}, m_block{block} {}

        FilePtr operator * () const { return m_block; }
        Iterator& operator ++ ()    { m_block = mp_file->next(m_block); return *this; }
        Iterator operator ++ (int)  { auto prev = *this; ++(*this); return prev; }
        bool operator == (const Iterator& other) const { return m_block == other.m_block; }

      private:
        const BlockFile* mp_file = nullptr;
        FilePtr m_block = null_fptr;
    };

    BlockFile() = default;
    explicit BlockFile(const std::filesystem::path& path) { open(path); }
    ~BlockFile() { close(); }

    BlockFile(const BlockFile&) = delete;
    BlockFile& operator = (const BlockFile&) = delete;

    BlockFile(BlockFile&& other) noexcept { swap(other); }
    BlockFile& operator = (BlockFile&& other) noexcept { close(); swap(other); return *this; }

    void open(const std::filesystem::path& path);
    void close() noexcept;
    void sync();
    void validate() const;
    bool is_open() const { return m_storage.is_open(); }

    FilePtr allocate(uint64_t size);
    void    deallocate(FilePtr block);

    void*       data(FilePtr block)           { return m_storage.data(block + block_header_size, capacity(block)); }
    const void* data(FilePtr block) const     { return m_storage.data(block + block_header_size, capacity(block)); }
    uint64_t    capacity(FilePtr block) const { return size_of(check_block(block)) - block_header_size; }
    bool        is_used(FilePtr block) const  { return used(check_block(block)); }

    /// Traversal of the allocated blocks, in file order.
    FilePtr first() const;
    FilePtr next(FilePtr block) const;
    Iterator begin() const                  { return {this, first()}; }
    Iterator end() const                    { return {this, null_fptr}; }

    /// Traversal of free list @e k.
    FilePtr first_free(size_t k) const      { return m_hdr.free_heads[k]; }
    FilePtr next_free(FilePtr block) const  { return read_links(check_free(block)).next; }
    FilePtr prev_free(FilePtr block) const  { return read_links(check_free(block)).prev; }

    /// Traversal of every block in file order.
    FilePtr first_in_file() const           { return file_size() > first_offset? first_offset: null_fptr; }
    FilePtr next_in_file(FilePtr block) const;

    uint32_t version() const   { return m_hdr.version; }
    uint64_t file_size() const { return m_storage.size(); }

    /// An application defined block, such as the root of a data structure,
    /// so that it can be found when the file is reopened.
    /// - Deallocating the root block sets the root to null.
    FilePtr root() const            { return m_hdr.root; }
    void    set_root(FilePtr block) { header().root = block == null_fptr? block: check_block(block); }

    /// Returns true if @p p points into block data returned by @ref data.
    /// Such pointers are invalidated by @ref allocate.
    bool contains(const void* p) const { return m_storage.contains(p); }

    const Storage& storage() const { return m_storage; }

  private:
    /// The file header, which is marked to be written back.
    FileHeader& header() { m_hdr_dirty = true; return m_hdr; }
    void        flush_header();

    Header read_header(FilePtr block) const               { Header h; m_storage.read(block, &h, sizeof(h)); return h; }
    void   write_header(FilePtr block, const Header& h)   { m_storage.write(block, &h, sizeof(h)); }
    FreeLinks read_links(FilePtr block) const             { FreeLinks l; m_storage.read(block + block_header_size, &l, sizeof(l)); return l; }
    void   write_links(FilePtr block, const FreeLinks& l) { m_storage.write(block + block_header_size, &l, sizeof(l)); }

    uint64_t size_of(FilePtr block) const      { return read_header(block).block_size(); }
    uint64_t prev_size_of(FilePtr block) const { return read_header(block).prev_block_size(); }
    bool     used(FilePtr block) const         { return read_header(block).is_used(); }

    void set_header(FilePtr block, uint64_t size, uint64_t prev_size, bool used);
    void set_block_size(FilePtr block, uint64_t size, bool used);
    void set_prev_size(FilePtr block, uint64_t prev_size);

    /// Drops any data cached for @p block, whose size or state is changing.
    void forget(FilePtr block) { m_storage.discard(block + block_header_size); }

    /// True if free blocks of sizes @p a and @p b may be coalesced.
    static bool can_merge(uint64_t a, uint64_t b) { return a <= max_block_size - b; }

    static uint64_t round_up(uint64_t n)     { return (n + alignment - 1) & ~(alignment - 1); }
    static size_t   class_of(uint64_t size)  { return std::bit_width(size) - 1; }  // floor(log2(size))
    static size_t   fit_class(uint64_t size) { return std::bit_width(size - 1); }  // ceil(log2(size))

    FilePtr check_block(FilePtr block) const;
    FilePtr check_free(FilePtr block) const;
    void    check_header() const;
    void    corrupt(const char* what) const;

    void    link_free(FilePtr block);
    void    unlink_free(FilePtr block);
    void    split(FilePtr block, uint64_t size);
    FilePtr release(FilePtr block);
    FilePtr grow(uint64_t size);

    void    swap(BlockFile& other) noexcept;

    Storage    m_storage;
    FileHeader m_hdr{};
    bool       m_hdr_dirty = false;
};

/// A block file accessed with C stdio rather than memory mapping.
template <size_t SizeBytes = 8>
using StreamBlockFile = BlockFile<SizeBytes, StreamStorage>;

/////////////////////////////////////////////////////////////////////////////
/// Opens the block file at @p path, creating and initializing it if it does
/// not exist or is empty.
/// - Only the file header, and the blocks it points to directly, are
///   checked, so opening takes constant time.  Call @ref validate to check
///   the whole file.
/// @throw BlockFileError if the file was created with a different
///   @c SizeBytes.
/////////////////////////////////////////////////////////////////////////////
template <size_t SizeBytes, class Storage>
void BlockFile<SizeBytes, Storage>::open(const std::filesystem::path& path) {
    if (is_open())
        throw BlockFileError("block file is already open");

    uint64_t size = m_storage.open(path);
    try {
        if (size == 0) {
            m_storage.resize(first_offset);
            m_hdr = FileHeader{};
            m_hdr.magic      = FileHeader::magic_value;
            m_hdr.version    = FileHeader::current_version;
            m_hdr.size_bytes = SizeBytes;
            m_hdr_dirty = true;
            flush_header();
        } else {
            if (size < header_size)
                throw BlockFileError("invalid block file size (" + path.string() + ")");
            m_storage.read(0, &m_hdr, sizeof(m_hdr));
            m_hdr_dirty = false;
            check_header();
        }
    } catch (...) {
        m_hdr_dirty = false;
        m_storage.close();
        throw;
    }
}

/////////////////////////////////////////////////////////////////////////////
/// Writes the file header, and any cached block data, and closes the file.
/// Errors are ignored, so call @ref sync first to detect them.
/////////////////////////////////////////////////////////////////////////////
template <size_t SizeBytes, class Storage>
void BlockFile<SizeBytes, Storage>::close() noexcept {
    if (!is_open()) return;
    try { flush_header(); } catch (...) {}
    m_hdr_dirty = false;
    m_storage.close();
}

/////////////////////////////////////////////////////////////////////////////
/// Writes the file header, and modified block data, to storage and waits
/// for them to complete.
/// - On macOS, the drive's cache is also flushed (see @ref full_fsync).
/////////////////////////////////////////////////////////////////////////////
template <size_t SizeBytes, class Storage>
void BlockFile<SizeBytes, Storage>::sync() {
    if (!is_open()) return;
    flush_header();
    m_storage.sync();
}

template <size_t SizeBytes, class Storage>
void BlockFile<SizeBytes, Storage>::flush_header() {
    if (!m_hdr_dirty) return;
    m_storage.write(0, &m_hdr, sizeof(m_hdr));
    m_hdr_dirty = false;
}

/////////////////////////////////////////////////////////////////////////////
/// Allocates a block with at least @p size bytes of data.
/// @throw BlockFileError if @p size exceeds @ref max_alloc_size.
/// @return The file pointer of the new block.
/////////////////////////////////////////////////////////////////////////////
template <size_t SizeBytes, class Storage>
FilePtr BlockFile<SizeBytes, Storage>::allocate(uint64_t size) {
    if (!is_open())
        throw BlockFileError("block file is not open");
    if (size > max_alloc_size)
        throw BlockFileError("block size too large");

    m_storage.trim();
    uint64_t block_size = std::max(round_up(block_header_size + size), min_block_size);

    // Every block in a class at or above fit_class is large enough.  Failing
    // that, the head of the class below may still be large enough.
    const auto& heads = m_hdr.free_heads;
    size_t k = fit_class(block_size);
    FilePtr block = null_fptr;
    for (size_t j = k; j < free_list_count && block == null_fptr; ++j)
        block = heads[j];
    if (block == null_fptr && k > 0 && heads[k - 1] != null_fptr && size_of(heads[k - 1]) >= block_size)
        block = heads[k - 1];

    if (block == null_fptr)
        block = grow(block_size);

    unlink_free(block);
    split(block, block_size);
    forget(block);
    set_block_size(block, size_of(block), true);
    return block;
}

/////////////////////////////////////////////////////////////////////////////
/// Returns @p block to the free lists, coalescing it with adjacent free
/// blocks.
/// @throw BlockFileError if @p block is not an allocated block.
/////////////////////////////////////////////////////////////////////////////
template <size_t SizeBytes, class Storage>
void BlockFile<SizeBytes, Storage>::deallocate(FilePtr block) {
    if (!is_open())
        throw BlockFileError("block file is not open");
    check_block(block);

    // A file pointer that is not the start of an allocated block is caught,
    // unless it happens to point at data that looks like a block header
    // whose size and prev_size agree with real blocks on either side.
    auto size = size_of(block);
    auto prev_size = prev_size_of(block);
    auto after = block + size;
    if (!used(block) ||
        (prev_size == 0? block != first_offset: size_of(check_block(block - prev_size)) != prev_size) ||
        (after == file_size()? m_hdr.last_block != block: prev_size_of(check_block(after)) != size))
        throw BlockFileError("not an allocated block: " + std::to_string(block));

    forget(block);
    set_block_size(block, size, false);
    if (m_hdr.root == block) header().root = null_fptr;
    release(block);
}

/////////////////////////////////////////////////////////////////////////////
/// Returns the first allocated block in the file, or null_fptr.
/////////////////////////////////////////////////////////////////////////////
template <size_t SizeBytes, class Storage>
FilePtr BlockFile<SizeBytes, Storage>::first() const {
    auto block = first_in_file();
    while (block != null_fptr && !used(check_block(block)))
        block = next_in_file(block);
    return block;
}

/////////////////////////////////////////////////////////////////////////////
/// Returns the allocated block that follows @p block in the file, or
/// null_fptr.
/////////////////////////////////////////////////////////////////////////////
template <size_t SizeBytes, class Storage>
FilePtr BlockFile<SizeBytes, Storage>::next(FilePtr block) const {
    do {
        block = next_in_file(block);
    } while (block != null_fptr && !used(block));
    return block;
}

/////////////////////////////////////////////////////////////////////////////
/// Returns the block that follows @p block in the file, or null_fptr.
/////////////////////////////////////////////////////////////////////////////
template <size_t SizeBytes, class Storage>
FilePtr BlockFile<SizeBytes, Storage>::next_in_file(FilePtr block) const {
    auto end = check_block(block) + size_of(block);
    return end < file_size()? end: null_fptr;
}

/////////////////////////////////////////////////////////////////////////////
/// Returns @p block if it lies entirely within the file, otherwise throws.
/////////////////////////////////////////////////////////////////////////////
template <size_t SizeBytes, class Storage>
FilePtr BlockFile<SizeBytes, Storage>::check_block(FilePtr block) const {
    auto fsize = file_size();
    if (block < first_offset || (block - first_offset) % alignment != 0 || fsize < min_block_size ||
        block > fsize - min_block_size)
        throw BlockFileError("invalid block file pointer: " + std::to_string(block));
    auto h = read_header(block);
    auto size = h.block_size();
    auto prev_size = h.prev_block_size();
    if (size < min_block_size || size % alignment != 0 || size > fsize - block ||
        prev_size % alignment != 0 || prev_size > block - first_offset)
        throw BlockFileError("corrupt block header at " + std::to_string(block));
    return block;
}

/////////////////////////////////////////////////////////////////////////////
/// Returns @p block if it is a valid free block, otherwise throws.
/////////////////////////////////////////////////////////////////////////////
template <size_t SizeBytes, class Storage>
FilePtr BlockFile<SizeBytes, Storage>::check_free(FilePtr block) const {
    if (used(check_block(block)))
        throw BlockFileError("not a free block: " + std::to_string(block));
    return block;
}

template <size_t SizeBytes, class Storage>
void BlockFile<SizeBytes, Storage>::corrupt(const char* what) const {
    throw BlockFileError(std::string{"corrupt "} + what + " (" + m_storage.path().string() + ")");
}

/////////////////////////////////////////////////////////////////////////////
/// Checks the file header, and the blocks it points to directly, in
/// constant time.  This is done on @ref open.
/////////////////////////////////////////////////////////////////////////////
template <size_t SizeBytes, class Storage>
void BlockFile<SizeBytes, Storage>::check_header() const {
    auto& hdr = m_hdr;
    auto path = m_storage.path().string();
    if (hdr.magic != FileHeader::magic_value)
        throw BlockFileError("not a block file (" + path + ")");
    if (hdr.version != FileHeader::current_version)
        throw BlockFileError("unsupported block file version " + std::to_string(hdr.version) + " (" + path + ")");
    if (hdr.size_bytes != SizeBytes)
        throw BlockFileError("block file has " + std::to_string(hdr.size_bytes) + "-byte sizes, expected " +
                             std::to_string(SizeBytes) + " (" + path + ")");

    auto fsize = file_size();
    if (fsize < first_offset || (fsize - first_offset) % alignment != 0)
        throw BlockFileError("invalid block file size (" + path + ")");

    if (fsize == first_offset) {
        if (hdr.last_block != null_fptr) corrupt("last block");
    } else {
        if (hdr.last_block == null_fptr || hdr.last_block + size_of(check_block(hdr.last_block)) != fsize)
            corrupt("last block");
        if (prev_size_of(check_block(first_offset)) != 0)
            corrupt("first block");
    }

    for (size_t k = 0; k < free_list_count; ++k) {
        if (auto head = hdr.free_heads[k]; head != null_fptr) {
            check_block(head);
            if (used(head) || class_of(size_of(head)) != k || read_links(head).prev != null_fptr)
                corrupt("free list");
        }
    }

    if (hdr.root != null_fptr && !used(check_block(hdr.root)))
        corrupt("root");
}

/////////////////////////////////////////////////////////////////////////////
/// Checks the structure of the whole file, in time proportional to the
/// number of blocks:
/// - Blocks tile the file, their @c prev_size fields are consistent, and
///   no two free blocks that could be coalesced are adjacent.
/// - Each free list holds free blocks of its size class, which together are
///   exactly the free blocks.  Every list is consistently doubly linked, and
///   acyclic.
/// @throw BlockFileError describing the first inconsistency found.
/////////////////////////////////////////////////////////////////////////////
template <size_t SizeBytes, class Storage>
void BlockFile<SizeBytes, Storage>::validate() const {
    if (!is_open())
        throw BlockFileError("block file is not open");
    check_header();

    uint64_t free_count = 0;
    FilePtr last = null_fptr;
    for (FilePtr curr = first_in_file(); curr != null_fptr; curr = next_in_file(curr)) {
        if (prev_size_of(curr) != (last == null_fptr? 0: size_of(last)))
            corrupt("block sizes");
        if (!used(curr)) {
            if (last != null_fptr && !used(last) && can_merge(size_of(last), size_of(curr)))
                corrupt("free blocks");
            ++free_count;
        }
        last = curr;
    }
    if (m_hdr.last_block != last)
        corrupt("last block");

    uint64_t count = 0;
    for (size_t k = 0; k < free_list_count; ++k) {
        FilePtr prev = null_fptr;
        for (auto curr = m_hdr.free_heads[k]; curr != null_fptr; prev = curr, curr = read_links(curr).next) {
            check_block(curr);
            if (used(curr) || class_of(size_of(curr)) != k || read_links(curr).prev != prev || ++count > free_count)
                corrupt("free list");
        }
    }
    if (count != free_count)
        corrupt("free list");
}

template <size_t SizeBytes, class Storage>
void BlockFile<SizeBytes, Storage>::set_header(FilePtr block, uint64_t size, uint64_t prev_size, bool used) {
    Header h{};
    h.set_block_size(size, used);
    h.set_prev_block_size(prev_size);
    write_header(block, h);
}

template <size_t SizeBytes, class Storage>
void BlockFile<SizeBytes, Storage>::set_block_size(FilePtr block, uint64_t size, bool used) {
    auto h = read_header(block);
    h.set_block_size(size, used);
    write_header(block, h);
}

template <size_t SizeBytes, class Storage>
void BlockFile<SizeBytes, Storage>::set_prev_size(FilePtr block, uint64_t prev_size) {
    auto h = read_header(block);
    h.set_prev_block_size(prev_size);
    write_header(block, h);
}

/// Adds the free @p block to the head of the free list for its size.
template <size_t SizeBytes, class Storage>
void BlockFile<SizeBytes, Storage>::link_free(FilePtr block) {
    auto k = class_of(size_of(block));
    auto& head = header().free_heads[k];
    write_links(block, {head, null_fptr});
    if (head != null_fptr) {
        auto links = read_links(head);
        links.prev = block;
        write_links(head, links);
    }
    head = block;
}

/// Removes the free @p block from the free list for its size, which must not
/// have changed since it was linked.
template <size_t SizeBytes, class Storage>
void BlockFile<SizeBytes, Storage>::unlink_free(FilePtr block) {
    auto k = class_of(size_of(block));
    auto links = read_links(block);
    if (links.prev == null_fptr) {
        header().free_heads[k] = links.next;
    } else {
        auto prev = read_links(links.prev);
        prev.next = links.next;
        write_links(links.prev, prev);
    }
    if (links.next != null_fptr) {
        auto next = read_links(links.next);
        next.prev = links.prev;
        write_links(links.next, next);
    }
}

/////////////////////////////////////////////////////////////////////////////
/// Shrinks the unlinked free @p block to @p size bytes, if the remainder is
/// large enough to be a block, and links the remainder into the free lists.
/// - The remainder is not coalesced with the block that follows it.  That
///   block was not free, or was too large to coalesce with the whole of
///   @p block, and so with the remainder too.
/////////////////////////////////////////////////////////////////////////////
template <size_t SizeBytes, class Storage>
void BlockFile<SizeBytes, Storage>::split(FilePtr block, uint64_t size) {
    auto h = read_header(block);
    auto block_size = h.block_size();
    if (block_size - size < min_block_size)
        return;

    FilePtr rest = block + size;
    uint64_t rest_size = block_size - size;
    forget(rest);
    set_header(rest, rest_size, size, false);
    h.set_block_size(size, h.is_used());
    write_header(block, h);

    if (auto after = rest + rest_size; after < file_size()) set_prev_size(after, rest_size);
    else                                                    header().last_block = rest;

    link_free(rest);
}

/////////////////////////////////////////////////////////////////////////////
/// Coalesces the unlinked free @p block with its free neighbors, where the
/// result is not too large, and links the result into the free lists.
/// @return The file pointer of the coalesced block.
/////////////////////////////////////////////////////////////////////////////
template <size_t SizeBytes, class Storage>
FilePtr BlockFile<SizeBytes, Storage>::release(FilePtr block) {
    auto h = read_header(block);
    uint64_t size = h.block_size();
    auto fsize = file_size();

    if (auto after = block + size; after < fsize) {
        auto after_h = read_header(after);
        if (!after_h.is_used() && can_merge(size, after_h.block_size())) {
            unlink_free(after);
            forget(after);
            size += after_h.block_size();
        }
    }

    if (auto prev_size = h.prev_block_size(); prev_size != 0) {
        FilePtr before = block - prev_size;
        if (!used(before) && can_merge(size, prev_size)) {
            unlink_free(before);
            forget(before);
            size += prev_size;
            block = before;
        }
    }

    set_block_size(block, size, false);
    if (auto after = block + size; after < fsize) set_prev_size(after, size);
    else                                          header().last_block = block;

    link_free(block);
    return block;
}

/////////////////////////////////////////////////////////////////////////////
/// Returns a free block of at least @p size bytes at the end of the file,
/// growing the file if the last block is not free or is too small.
/// - The new space is divided into blocks of at most @ref max_block_size.
///   The first of them extends the free tail of the file, if there is one,
///   to at least @p size bytes.
/////////////////////////////////////////////////////////////////////////////
template <size_t SizeBytes, class Storage>
FilePtr BlockFile<SizeBytes, Storage>::grow(uint64_t size) {
    FilePtr last = m_hdr.last_block;
    uint64_t last_size = last == null_fptr? 0: size_of(last);
    uint64_t tail_size = (last == null_fptr || used(last))? 0: last_size;
    if (tail_size >= size)
        return last;

    uint64_t old_size = file_size();
    uint64_t increment = std::clamp(old_size, min_grow_size, max_grow_size);
    increment = round_up(std::max(size - tail_size, increment));

    // Since size <= max_block_size, the first piece is large enough, with the
    // tail.  A last piece too small to be a block is enlarged.
    uint64_t first_piece = std::min(increment, max_block_size - tail_size);
    if (auto rest = (increment - first_piece) % max_block_size; rest != 0 && rest < min_block_size)
        increment += min_block_size - rest;
    if (increment > std::numeric_limits<uint64_t>::max() - old_size)
        throw BlockFileError("block file too large");

    m_storage.resize(old_size + increment);
    auto fsize = file_size();

    // The pieces are marked used until they are released in order, so that
    // each one is coalesced only with the blocks before it.
    auto piece_size = [&] (FilePtr piece) {
        return piece == old_size? first_piece: std::min(fsize - piece, max_block_size);
    };
    uint64_t prev_size = last_size;
    for (FilePtr piece = old_size; piece < fsize; piece += prev_size) {
        forget(piece);
        set_header(piece, piece_size(piece), prev_size, true);
        prev_size = piece_size(piece);
        header().last_block = piece;
    }

    FilePtr result = null_fptr;
    for (FilePtr piece = old_size; piece < fsize;) {
        auto next = piece + piece_size(piece);
        auto block = release(piece);
        if (result == null_fptr) result = block;
        piece = next;
    }
    return result;
}

template <size_t SizeBytes, class Storage>
void BlockFile<SizeBytes, Storage>::swap(BlockFile& other) noexcept {
    m_storage.swap(other.m_storage);
    std::swap(m_hdr, other.m_hdr);
    std::swap(m_hdr_dirty, other.m_hdr_dirty);
}

/////////////////////////////////////////////////////////////////////////////
/// Copies the file at @p src to @p dst, which must not exist.
/// - Where the filesystem supports it (APFS, Btrfs, XFS), the copy is a
///   copy-on-write clone, which takes time independent of the file size.
///   Otherwise the data is copied.
/// - The file at @p src should be closed, or synced, so that the copy
///   includes all modifications.
/// @throw BlockFileError on failure.
/////////////////////////////////////////////////////////////////////////////
inline
void clone_file(const std::filesystem::path& src, const std::filesystem::path& dst) {
#if defined(__APPLE__)
    if (::clonefile(src.c_str(), dst.c_str(), 0) == 0)
        return;
#elif defined(__linux__)
    if (int src_fd = ::open(src.c_str(), O_RDONLY | O_CLOEXEC); src_fd >= 0) {
        int dst_fd = ::open(dst.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
        bool cloned = dst_fd >= 0 && ::ioctl(dst_fd, FICLONE, src_fd) == 0;
        if (dst_fd >= 0) ::close(dst_fd);
        ::close(src_fd);
        if (cloned) return;
        if (dst_fd >= 0) ::unlink(dst.c_str());
    }
#endif
    std::error_code ec;
    if (!std::filesystem::copy_file(src, dst, ec))
        throw BlockFileError("copy failed: " + ec.message() + " (" + src.string() + ")");
}

/////////////////////////////////////////////////////////////////////////////
/// Waits for changes to the entries of directory @p dir, such as a rename,
/// to reach storage.  This does nothing on Windows.
/// - On macOS, the drive's cache is also flushed (see @ref full_fsync).
/// @throw BlockFileError on failure.
/////////////////////////////////////////////////////////////////////////////
inline
void sync_directory(const std::filesystem::path& dir) {
#ifndef _WIN32
    auto path = dir.empty()? std::filesystem::path{"."}: dir;
    int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        throw BlockFileError(std::string{"open failed: "} + std::strerror(errno) + " (" + path.string() + ")");
    int rc = full_fsync(fd);
    int err = errno;
    ::close(fd);
    if (rc != 0)
        throw BlockFileError(std::string{"sync failed: "} + std::strerror(err) + " (" + path.string() + ")");
#endif
}

} // namespace nodel::htable
