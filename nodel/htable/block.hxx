/// @b License: @n Apache License v2.0
/// @copyright Robert Dunnagan
#pragma once

#include <nodel/support/exception.hxx>

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <iterator>
#include <limits>
#include <string>
#include <utility>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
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

/// Number of segregated free lists.  Free list @e k holds the free blocks
/// whose size is in [2^k, 2^(k+1)).
constexpr size_t free_list_count = 64;

/////////////////////////////////////////////////////////////////////////////
/// The header at offset zero of a block file.
/// - Fields are stored in native byte order.
/////////////////////////////////////////////////////////////////////////////
struct FileHeader
{
    static constexpr uint32_t magic_value     = 0x4b4c4248;  // "HBLK" little-endian
    static constexpr uint32_t current_version = 1;

    uint32_t magic;
    uint32_t version;
    FilePtr  used_head;                     ///< Most recently allocated block.
    FilePtr  last_block;                    ///< Block that ends at the end of the file.
    FilePtr  root;                          ///< Application defined block, or null.
    FilePtr  free_heads[free_list_count];   ///< Heads of the segregated free lists.
};

/////////////////////////////////////////////////////////////////////////////
/// The header at the start of every block, free or allocated.
/// - @c next and @c prev link the block into the used list, or into the
///   free list for its size.
/// - @c prev_size locates the block that physically precedes this one in the
///   file, so that a freed block can be coalesced with its neighbors in
///   constant time.
/////////////////////////////////////////////////////////////////////////////
struct BlockHeader
{
    static constexpr uint64_t used_flag = 1;  ///< Low bit of @c size_flags.

    FilePtr  next;        ///< Next block in the same list.
    FilePtr  prev;        ///< Previous block in the same list.
    uint64_t size_flags;  ///< Block size, including this header, or'd with @ref used_flag.
    uint64_t prev_size;   ///< Size of the preceding block in the file, or zero.
};

static_assert(sizeof(FileHeader) == 32 + 8 * free_list_count);
static_assert(sizeof(BlockHeader) == 32);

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
/// Allocates variable sized blocks from a memory mapped file, in constant
/// time.
/// - Every block begins with a @ref BlockHeader, and blocks tile the file
///   from the end of the @ref FileHeader to the end of the file.
/// - Allocated blocks are linked into a doubly linked used list, most
///   recently allocated first.
/// - Free blocks are linked into one of @ref free_list_count doubly linked
///   free lists, segregated by size class.  An empty list has a null head.
///   Allocation scans at most @ref free_list_count heads for the smallest
///   non-empty class whose blocks are all large enough, and splits its head
///   if it is larger than needed, so it takes constant time.
/// - A freed block is coalesced with free neighbors, located through the
///   block size and @c prev_size, so deallocation takes constant time.
///   No two free blocks are ever adjacent.
/// - When no free block is large enough, the file grows by at least the
///   larger of its current size and @ref min_grow_size (capped at
///   @ref max_grow_size), so growth is amortized constant time.
/// - Blocks are identified by their @ref FilePtr, rather than by address,
///   because the file is remapped when it grows.  Pointers returned by
///   @ref data are invalidated by @ref allocate, but file pointers are not.
/// - The contents of a newly allocated block are unspecified.
/// - The class is not synchronized, and the file must not be opened by more
///   than one instance at a time.
/// - No attempt is made to keep the file consistent if the process exits
///   during an update.
/////////////////////////////////////////////////////////////////////////////
class BlockFile
{
  public:
    static constexpr uint64_t alignment      = 16;
    static constexpr uint64_t header_size    = sizeof(FileHeader);
    static constexpr uint64_t min_block_size = sizeof(BlockHeader) + alignment;
    static constexpr uint64_t max_alloc_size = uint64_t{1} << 62;
    static constexpr uint64_t min_grow_size  = 64 * 1024;
    static constexpr uint64_t max_grow_size  = uint64_t{1} << 30;

    static_assert(header_size % alignment == 0);
    static_assert(sizeof(BlockHeader) % alignment == 0);

    /////////////////////////////////////////////////////////////////////////
    /// Forward iterator over the file pointers of the allocated blocks.
    /// - Deallocating the current block invalidates the iterator, so advance
    ///   it first.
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
    bool is_open() const { return mp_map != nullptr; }

    FilePtr allocate(uint64_t size);
    void    deallocate(FilePtr block);

    void*       data(FilePtr block)           { return mp_map + check_block(block) + sizeof(BlockHeader); }
    const void* data(FilePtr block) const     { return mp_map + check_block(block) + sizeof(BlockHeader); }
    uint64_t    capacity(FilePtr block) const { return size_of(check_block(block)) - sizeof(BlockHeader); }
    bool        is_used(FilePtr block) const  { return block_at(check_block(block)).size_flags & BlockHeader::used_flag; }

    /// Traversal of the used list, or of a free list.
    FilePtr first() const                   { return header().used_head; }
    FilePtr next(FilePtr block) const       { return block_at(check_block(block)).next; }
    FilePtr prev(FilePtr block) const       { return block_at(check_block(block)).prev; }
    FilePtr first_free(size_t k) const      { return header().free_heads[k]; }
    Iterator begin() const                  { return {this, first()}; }
    Iterator end() const                    { return {this, null_fptr}; }

    /// Traversal of every block in file order.
    FilePtr first_in_file() const           { return m_size > header_size? header_size: null_fptr; }
    FilePtr next_in_file(FilePtr block) const;

    uint32_t version() const   { return header().version; }
    uint64_t file_size() const { return m_size; }

    /// An application defined block, such as the root of a data structure,
    /// so that it can be found when the file is reopened.
    /// - Deallocating the root block sets the root to null.
    FilePtr root() const            { return header().root; }
    void    set_root(FilePtr block) { header().root = block == null_fptr? block: check_block(block); }

    /// Returns true if @p p points into the mapped file.  Such pointers are
    /// invalidated by @ref allocate.
    bool contains(const void* p) const {
        auto addr = reinterpret_cast<uintptr_t>(p);
        auto base = reinterpret_cast<uintptr_t>(mp_map);
        return mp_map != nullptr && addr >= base && addr - base < m_size;
    }

  private:
    FileHeader&        header()       { return *reinterpret_cast<FileHeader*>(mp_map); }
    const FileHeader&  header() const { return *reinterpret_cast<const FileHeader*>(mp_map); }
    BlockHeader&       block_at(FilePtr block)       { return *reinterpret_cast<BlockHeader*>(mp_map + block); }
    const BlockHeader& block_at(FilePtr block) const { return *reinterpret_cast<const BlockHeader*>(mp_map + block); }

    uint64_t size_of(FilePtr block) const { return block_at(block).size_flags & ~BlockHeader::used_flag; }
    bool     used(FilePtr block) const    { return block_at(block).size_flags & BlockHeader::used_flag; }

    static uint64_t round_up(uint64_t n)     { return (n + alignment - 1) & ~(alignment - 1); }
    static size_t   class_of(uint64_t size)  { return std::bit_width(size) - 1; }  // floor(log2(size))
    static size_t   fit_class(uint64_t size) { return std::bit_width(size - 1); }  // ceil(log2(size))

    FilePtr check_block(FilePtr block) const;
    void    check_header() const;
    void    corrupt(const char* what) const;

    void    link_used(FilePtr block);
    void    unlink_used(FilePtr block);
    void    link_free(FilePtr block);
    void    unlink_free(FilePtr block);
    void    split(FilePtr block, uint64_t size);
    FilePtr release(FilePtr block);
    FilePtr grow(uint64_t size);

    void    resize(uint64_t new_size);
    void    map(uint64_t size);
    void    unmap() noexcept;
    void    swap(BlockFile& other) noexcept;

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

/////////////////////////////////////////////////////////////////////////////
/// Opens the block file at @p path, creating and initializing it if it does
/// not exist or is empty.
/// - Only the file header, and the blocks it points to directly, are
///   checked, so opening takes constant time.  Call @ref validate to check
///   the whole file.
/////////////////////////////////////////////////////////////////////////////
inline
void BlockFile::open(const std::filesystem::path& path) {
    if (is_open())
        throw BlockFileError("block file is already open");

    m_path = path;
    uint64_t size = 0;

#ifdef _WIN32
    m_file = ::CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                           OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (m_file == INVALID_HANDLE_VALUE)
        raise_os_error("open");
    LARGE_INTEGER li;
    if (!::GetFileSizeEx(m_file, &li)) {
        close();
        raise_os_error("stat");
    }
    size = (uint64_t)li.QuadPart;
#else
    m_fd = ::open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (m_fd < 0)
        raise_os_error("open");
    struct stat st;
    if (::fstat(m_fd, &st) != 0) {
        close();
        raise_os_error("stat");
    }
    size = (uint64_t)st.st_size;
#endif

    try {
        if (size == 0) {
            resize(header_size);
            auto& hdr = header();
            std::memset(&hdr, 0, sizeof(hdr));
            hdr.magic   = FileHeader::magic_value;
            hdr.version = FileHeader::current_version;
        } else {
            if (size < header_size || size % alignment != 0)
                throw BlockFileError("invalid block file size (" + m_path.string() + ")");
            map(size);
            check_header();
        }
    } catch (...) {
        close();
        throw;
    }
}

/////////////////////////////////////////////////////////////////////////////
/// Unmaps and closes the file.  Modified pages are written back by the
/// operating system, but call @ref sync to wait for them to reach the disk.
/////////////////////////////////////////////////////////////////////////////
inline
void BlockFile::close() noexcept {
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

/////////////////////////////////////////////////////////////////////////////
/// Writes modified pages, and the file metadata, such as its size, to
/// storage and waits for them to complete.
/// - On macOS, the drive's cache is also flushed (see @ref full_fsync).
/////////////////////////////////////////////////////////////////////////////
inline
void BlockFile::sync() {
    if (!is_open()) return;
#ifdef _WIN32
    if (!::FlushViewOfFile(mp_map, 0) || !::FlushFileBuffers(m_file))
        raise_os_error("sync");
#else
    if (::msync(mp_map, m_size, MS_SYNC) != 0 || full_fsync(m_fd) != 0)
        raise_os_error("sync");
#endif
}

/////////////////////////////////////////////////////////////////////////////
/// Allocates a block with at least @p size bytes of data, and adds it to the
/// head of the used list.
/// @return The file pointer of the new block.
/////////////////////////////////////////////////////////////////////////////
inline
FilePtr BlockFile::allocate(uint64_t size) {
    if (!is_open())
        throw BlockFileError("block file is not open");
    if (size > max_alloc_size)
        throw BlockFileError("block size too large");

    uint64_t block_size = std::max(round_up(sizeof(BlockHeader) + size), min_block_size);

    // Every block in a class at or above fit_class is large enough.  Failing
    // that, the head of the class below may still be large enough.
    auto& heads = header().free_heads;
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
    block_at(block).size_flags |= BlockHeader::used_flag;
    link_used(block);
    return block;
}

/////////////////////////////////////////////////////////////////////////////
/// Removes @p block from the used list, and returns it to the free lists,
/// coalescing it with adjacent free blocks.
/// @throw BlockFileError if @p block is not an allocated block.
/////////////////////////////////////////////////////////////////////////////
inline
void BlockFile::deallocate(FilePtr block) {
    if (!is_open())
        throw BlockFileError("block file is not open");
    check_block(block);

    // A file pointer that is not the start of an allocated block is caught,
    // unless it happens to point at data that looks like a linked header.
    auto& hdr = header();
    auto& bh = block_at(block);
    if (!used(block) ||
        (bh.prev == null_fptr? hdr.used_head != block: block_at(check_block(bh.prev)).next != block) ||
        (bh.next != null_fptr && block_at(check_block(bh.next)).prev != block))
        throw BlockFileError("not an allocated block: " + std::to_string(block));

    unlink_used(block);
    bh.size_flags &= ~BlockHeader::used_flag;
    if (hdr.root == block) hdr.root = null_fptr;
    release(block);
}

/////////////////////////////////////////////////////////////////////////////
/// Returns the block that follows @p block in the file, or null_fptr.
/////////////////////////////////////////////////////////////////////////////
inline
FilePtr BlockFile::next_in_file(FilePtr block) const {
    auto end = check_block(block) + size_of(block);
    return end < m_size? end: null_fptr;
}

/////////////////////////////////////////////////////////////////////////////
/// Returns @p block if it lies entirely within the file, otherwise throws.
/////////////////////////////////////////////////////////////////////////////
inline
FilePtr BlockFile::check_block(FilePtr block) const {
    if (block < header_size || block % alignment != 0 || block > m_size - min_block_size)
        throw BlockFileError("invalid block file pointer: " + std::to_string(block));
    auto& bh = block_at(block);
    auto size = size_of(block);
    if (size < min_block_size || size % alignment != 0 || size > m_size - block ||
        bh.prev_size % alignment != 0 || bh.prev_size > block - header_size)
        throw BlockFileError("corrupt block header at " + std::to_string(block));
    return block;
}

inline
void BlockFile::corrupt(const char* what) const {
    throw BlockFileError(std::string{"corrupt "} + what + " (" + m_path.string() + ")");
}

/////////////////////////////////////////////////////////////////////////////
/// Checks the file header, and the blocks it points to directly, in
/// constant time.  This is done on @ref open.
/////////////////////////////////////////////////////////////////////////////
inline
void BlockFile::check_header() const {
    auto& hdr = header();
    if (hdr.magic != FileHeader::magic_value)
        throw BlockFileError("not a block file (" + m_path.string() + ")");
    if (hdr.version != FileHeader::current_version)
        throw BlockFileError("unsupported block file version " + std::to_string(hdr.version) +
                             " (" + m_path.string() + ")");

    if (m_size == header_size) {
        if (hdr.last_block != null_fptr) corrupt("last block");
    } else {
        if (hdr.last_block == null_fptr || hdr.last_block + size_of(check_block(hdr.last_block)) != m_size)
            corrupt("last block");
    }

    if (hdr.used_head != null_fptr) {
        check_block(hdr.used_head);
        if (!used(hdr.used_head) || block_at(hdr.used_head).prev != null_fptr)
            corrupt("used list");
    }

    for (size_t k = 0; k < free_list_count; ++k) {
        if (auto head = hdr.free_heads[k]; head != null_fptr) {
            check_block(head);
            if (used(head) || class_of(size_of(head)) != k || block_at(head).prev != null_fptr)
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
///   no two free blocks are adjacent.
/// - The used list holds exactly the used blocks, and each free list holds
///   free blocks of its size class, which together are exactly the free
///   blocks.  Every list is consistently doubly linked, and acyclic.
/// @throw BlockFileError describing the first inconsistency found.
/////////////////////////////////////////////////////////////////////////////
inline
void BlockFile::validate() const {
    if (!is_open())
        throw BlockFileError("block file is not open");
    check_header();
    auto& hdr = header();

    uint64_t used_count = 0;
    uint64_t free_count = 0;
    FilePtr last = null_fptr;
    for (FilePtr curr = first_in_file(); curr != null_fptr; curr = next_in_file(curr)) {
        if (block_at(curr).prev_size != (last == null_fptr? 0: size_of(last)))
            corrupt("block sizes");
        if (used(curr)) {
            ++used_count;
        } else {
            if (last != null_fptr && !used(last))
                corrupt("free blocks");
            ++free_count;
        }
        last = curr;
    }
    if (hdr.last_block != last)
        corrupt("last block");

    uint64_t count = 0;
    FilePtr prev = null_fptr;
    for (auto curr = hdr.used_head; curr != null_fptr; prev = curr, curr = block_at(curr).next) {
        check_block(curr);
        if (!used(curr) || block_at(curr).prev != prev || ++count > used_count)
            corrupt("used list");
    }
    if (count != used_count)
        corrupt("used list");

    count = 0;
    for (size_t k = 0; k < free_list_count; ++k) {
        prev = null_fptr;
        for (auto curr = hdr.free_heads[k]; curr != null_fptr; prev = curr, curr = block_at(curr).next) {
            check_block(curr);
            if (used(curr) || class_of(size_of(curr)) != k || block_at(curr).prev != prev || ++count > free_count)
                corrupt("free list");
        }
    }
    if (count != free_count)
        corrupt("free list");
}

inline
void BlockFile::link_used(FilePtr block) {
    auto& hdr = header();
    auto& bh = block_at(block);
    bh.prev = null_fptr;
    bh.next = hdr.used_head;
    if (bh.next != null_fptr) block_at(bh.next).prev = block;
    hdr.used_head = block;
}

inline
void BlockFile::unlink_used(FilePtr block) {
    auto& bh = block_at(block);
    if (bh.prev == null_fptr) header().used_head = bh.next;
    else                      block_at(bh.prev).next = bh.next;
    if (bh.next != null_fptr) block_at(bh.next).prev = bh.prev;
    bh.next = bh.prev = null_fptr;
}

/// Adds the free @p block to the head of the free list for its size.
inline
void BlockFile::link_free(FilePtr block) {
    auto k = class_of(size_of(block));
    auto& head = header().free_heads[k];
    auto& bh = block_at(block);
    bh.prev = null_fptr;
    bh.next = head;
    if (head != null_fptr) block_at(head).prev = block;
    head = block;
}

/// Removes the free @p block from the free list for its size, which must not
/// have changed since it was linked.
inline
void BlockFile::unlink_free(FilePtr block) {
    auto k = class_of(size_of(block));
    auto& head = header().free_heads[k];
    auto& bh = block_at(block);
    if (bh.prev == null_fptr) head = bh.next;
    else                      block_at(bh.prev).next = bh.next;
    if (bh.next != null_fptr) block_at(bh.next).prev = bh.prev;
    bh.next = bh.prev = null_fptr;
}

/////////////////////////////////////////////////////////////////////////////
/// Shrinks the unlinked free @p block to @p size bytes, if the remainder is
/// large enough to be a block, and links the remainder into the free lists.
/// - The remainder cannot be coalesced, since the block that follows it was
///   not free.
/////////////////////////////////////////////////////////////////////////////
inline
void BlockFile::split(FilePtr block, uint64_t size) {
    auto& bh = block_at(block);
    auto block_size = size_of(block);
    if (block_size - size < min_block_size)
        return;

    FilePtr rest = block + size;
    uint64_t rest_size = block_size - size;
    block_at(rest) = {null_fptr, null_fptr, rest_size, size};
    bh.size_flags = (bh.size_flags & BlockHeader::used_flag) | size;

    if (auto after = rest + rest_size; after < m_size) block_at(after).prev_size = rest_size;
    else                                               header().last_block = rest;

    link_free(rest);
}

/////////////////////////////////////////////////////////////////////////////
/// Coalesces the unlinked free @p block with its free neighbors, and links
/// the result into the free lists.
/// @return The file pointer of the coalesced block.
/////////////////////////////////////////////////////////////////////////////
inline
FilePtr BlockFile::release(FilePtr block) {
    uint64_t size = size_of(block);

    if (auto after = block + size; after < m_size && !used(after)) {
        size += size_of(after);
        unlink_free(after);
    }

    if (auto prev_size = block_at(block).prev_size; prev_size != 0) {
        FilePtr before = block - prev_size;
        if (!used(before)) {
            unlink_free(before);
            size += prev_size;
            block = before;
        }
    }

    block_at(block).size_flags = size;
    if (auto after = block + size; after < m_size) block_at(after).prev_size = size;
    else                                           header().last_block = block;

    link_free(block);
    return block;
}

/////////////////////////////////////////////////////////////////////////////
/// Returns a free block of at least @p size bytes at the end of the file,
/// growing the file if the last block is not free or is too small.
/////////////////////////////////////////////////////////////////////////////
inline
FilePtr BlockFile::grow(uint64_t size) {
    FilePtr last = header().last_block;
    uint64_t last_size = last == null_fptr? 0: size_of(last);
    uint64_t tail_size = (last == null_fptr || used(last))? 0: last_size;
    if (tail_size >= size)
        return last;

    uint64_t old_size = m_size;
    uint64_t increment = std::clamp(old_size, min_grow_size, max_grow_size);
    increment = round_up(std::max(size - tail_size, increment));
    if (increment > std::numeric_limits<uint64_t>::max() - old_size)
        throw BlockFileError("block file too large");

    resize(old_size + increment);
    block_at(old_size) = {null_fptr, null_fptr, increment, last_size};
    header().last_block = old_size;
    return release(old_size);
}

/////////////////////////////////////////////////////////////////////////////
/// Sets the size of the file, and remaps it.
/// - If the file cannot be resized, it is remapped at its old size.
/////////////////////////////////////////////////////////////////////////////
inline
void BlockFile::resize(uint64_t new_size) {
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
    map(new_size);
}

inline
void BlockFile::map(uint64_t size) {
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
void BlockFile::unmap() noexcept {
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
void BlockFile::swap(BlockFile& other) noexcept {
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
void BlockFile::raise_os_error(const char* what) const {
#ifdef _WIN32
    auto err = std::to_string(::GetLastError());
#else
    std::string err = std::strerror(errno);
#endif
    throw BlockFileError(std::string{what} + " failed: " + err + " (" + m_path.string() + ")");
}

/////////////////////////////////////////////////////////////////////////////
/// Copies the file at @p src to @p dst, which must not exist.
/// - Where the filesystem supports it (APFS, Btrfs, XFS), the copy is a
///   copy-on-write clone, which takes time independent of the file size.
///   Otherwise the data is copied.
/// - Modifications made through a mapping of @p src are seen by the copy,
///   whether or not they have been written to the disk.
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
