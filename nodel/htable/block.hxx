/// @file
/// A constant time allocator of variable sized blocks from a memory mapped
/// file, used to store the on-disk hash table (see hashtable.hxx).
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
#include <type_traits>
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
/// Allocates variable sized blocks from a memory mapped file, in constant
/// time.  See the file comment for the layout.
/// @tparam SizeBytes The width of the size fields of each @ref BlockHeader:
///   2, 4 or 8 bytes.  Narrower fields save space per block, but limit the
///   size of a block to @ref max_block_size.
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
/// - Blocks are identified by their @ref FilePtr, rather than by address,
///   because the file is remapped when it grows.  Pointers returned by
///   @ref data are invalidated by @ref allocate, but file pointers are not.
/// - The contents of a newly allocated block are unspecified.
/// - The class is not synchronized, and the file must not be opened by more
///   than one instance at a time.
/// - No attempt is made to keep the file consistent if the process exits
///   during an update.
/////////////////////////////////////////////////////////////////////////////
template <size_t SizeBytes = 8>
class BlockFile
{
  public:
    using Header = BlockHeader<SizeBytes>;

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
    bool is_open() const { return mp_map != nullptr; }

    FilePtr allocate(uint64_t size);
    void    deallocate(FilePtr block);

    void*       data(FilePtr block)           { return mp_map + check_block(block) + block_header_size; }
    const void* data(FilePtr block) const     { return mp_map + check_block(block) + block_header_size; }
    uint64_t    capacity(FilePtr block) const { return size_of(check_block(block)) - block_header_size; }
    bool        is_used(FilePtr block) const  { return used(check_block(block)); }

    /// Traversal of the allocated blocks, in file order.
    FilePtr first() const;
    FilePtr next(FilePtr block) const;
    Iterator begin() const                  { return {this, first()}; }
    Iterator end() const                    { return {this, null_fptr}; }

    /// Traversal of free list @e k.
    FilePtr first_free(size_t k) const      { return header().free_heads[k]; }
    FilePtr next_free(FilePtr block) const  { return links_at(check_free(block)).next; }
    FilePtr prev_free(FilePtr block) const  { return links_at(check_free(block)).prev; }

    /// Traversal of every block in file order.
    FilePtr first_in_file() const           { return m_size > first_offset? first_offset: null_fptr; }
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
    FileHeader&       header()       { return *reinterpret_cast<FileHeader*>(mp_map); }
    const FileHeader& header() const { return *reinterpret_cast<const FileHeader*>(mp_map); }
    Header&           block_at(FilePtr block)       { return *reinterpret_cast<Header*>(mp_map + block); }
    const Header&     block_at(FilePtr block) const { return *reinterpret_cast<const Header*>(mp_map + block); }
    FreeLinks&        links_at(FilePtr block)       { return *reinterpret_cast<FreeLinks*>(mp_map + block + block_header_size); }
    const FreeLinks&  links_at(FilePtr block) const { return *reinterpret_cast<const FreeLinks*>(mp_map + block + block_header_size); }

    uint64_t size_of(FilePtr block) const      { return block_at(block).block_size(); }
    uint64_t prev_size_of(FilePtr block) const { return block_at(block).prev_block_size(); }
    bool     used(FilePtr block) const         { return block_at(block).is_used(); }

    /// True if free blocks of sizes @p a and @p b may be coalesced.
    static bool can_merge(uint64_t a, uint64_t b) { return a <= max_block_size - b; }

    static uint64_t round_up(uint64_t n)     { return (n + alignment - 1) & ~(alignment - 1); }
    static size_t   class_of(uint64_t size)  { return std::bit_width(size) - 1; }  // floor(log2(size))
    static size_t   fit_class(uint64_t size) { return std::bit_width(size - 1); }  // ceil(log2(size))

    FilePtr check_block(FilePtr block) const;
    FilePtr check_free(FilePtr block) const;
    void    check_header() const;
    void    corrupt(const char* what) const;

    void    set_header(FilePtr block, uint64_t size, uint64_t prev_size, bool used);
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
/// @throw BlockFileError if the file was created with a different
///   @c SizeBytes.
/////////////////////////////////////////////////////////////////////////////
template <size_t SizeBytes>
void BlockFile<SizeBytes>::open(const std::filesystem::path& path) {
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
            resize(first_offset);
            std::memset(mp_map, 0, first_offset);
            auto& hdr = header();
            hdr.magic      = FileHeader::magic_value;
            hdr.version    = FileHeader::current_version;
            hdr.size_bytes = SizeBytes;
        } else {
            if (size < header_size)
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
template <size_t SizeBytes>
void BlockFile<SizeBytes>::close() noexcept {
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
template <size_t SizeBytes>
void BlockFile<SizeBytes>::sync() {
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
/// Allocates a block with at least @p size bytes of data.
/// @throw BlockFileError if @p size exceeds @ref max_alloc_size.
/// @return The file pointer of the new block.
/////////////////////////////////////////////////////////////////////////////
template <size_t SizeBytes>
FilePtr BlockFile<SizeBytes>::allocate(uint64_t size) {
    if (!is_open())
        throw BlockFileError("block file is not open");
    if (size > max_alloc_size)
        throw BlockFileError("block size too large");

    uint64_t block_size = std::max(round_up(block_header_size + size), min_block_size);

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
    block_at(block).set_block_size(size_of(block), true);
    return block;
}

/////////////////////////////////////////////////////////////////////////////
/// Returns @p block to the free lists, coalescing it with adjacent free
/// blocks.
/// @throw BlockFileError if @p block is not an allocated block.
/////////////////////////////////////////////////////////////////////////////
template <size_t SizeBytes>
void BlockFile<SizeBytes>::deallocate(FilePtr block) {
    if (!is_open())
        throw BlockFileError("block file is not open");
    check_block(block);

    // A file pointer that is not the start of an allocated block is caught,
    // unless it happens to point at data that looks like a block header
    // whose size and prev_size agree with real blocks on either side.
    auto& hdr = header();
    auto size = size_of(block);
    auto prev_size = prev_size_of(block);
    auto after = block + size;
    if (!used(block) ||
        (prev_size == 0? block != first_offset: size_of(check_block(block - prev_size)) != prev_size) ||
        (after == m_size? hdr.last_block != block: prev_size_of(check_block(after)) != size))
        throw BlockFileError("not an allocated block: " + std::to_string(block));

    block_at(block).set_block_size(size, false);
    if (hdr.root == block) hdr.root = null_fptr;
    release(block);
}

/////////////////////////////////////////////////////////////////////////////
/// Returns the first allocated block in the file, or null_fptr.
/////////////////////////////////////////////////////////////////////////////
template <size_t SizeBytes>
FilePtr BlockFile<SizeBytes>::first() const {
    auto block = first_in_file();
    while (block != null_fptr && !used(check_block(block)))
        block = next_in_file(block);
    return block;
}

/////////////////////////////////////////////////////////////////////////////
/// Returns the allocated block that follows @p block in the file, or
/// null_fptr.
/////////////////////////////////////////////////////////////////////////////
template <size_t SizeBytes>
FilePtr BlockFile<SizeBytes>::next(FilePtr block) const {
    do {
        block = next_in_file(block);
    } while (block != null_fptr && !used(block));
    return block;
}

/////////////////////////////////////////////////////////////////////////////
/// Returns the block that follows @p block in the file, or null_fptr.
/////////////////////////////////////////////////////////////////////////////
template <size_t SizeBytes>
FilePtr BlockFile<SizeBytes>::next_in_file(FilePtr block) const {
    auto end = check_block(block) + size_of(block);
    return end < m_size? end: null_fptr;
}

/////////////////////////////////////////////////////////////////////////////
/// Returns @p block if it lies entirely within the file, otherwise throws.
/////////////////////////////////////////////////////////////////////////////
template <size_t SizeBytes>
FilePtr BlockFile<SizeBytes>::check_block(FilePtr block) const {
    if (block < first_offset || (block - first_offset) % alignment != 0 || block > m_size - min_block_size)
        throw BlockFileError("invalid block file pointer: " + std::to_string(block));
    auto size = size_of(block);
    auto prev_size = prev_size_of(block);
    if (size < min_block_size || size % alignment != 0 || size > m_size - block ||
        prev_size % alignment != 0 || prev_size > block - first_offset)
        throw BlockFileError("corrupt block header at " + std::to_string(block));
    return block;
}

/////////////////////////////////////////////////////////////////////////////
/// Returns @p block if it is a valid free block, otherwise throws.
/////////////////////////////////////////////////////////////////////////////
template <size_t SizeBytes>
FilePtr BlockFile<SizeBytes>::check_free(FilePtr block) const {
    if (used(check_block(block)))
        throw BlockFileError("not a free block: " + std::to_string(block));
    return block;
}

template <size_t SizeBytes>
void BlockFile<SizeBytes>::corrupt(const char* what) const {
    throw BlockFileError(std::string{"corrupt "} + what + " (" + m_path.string() + ")");
}

/////////////////////////////////////////////////////////////////////////////
/// Checks the file header, and the blocks it points to directly, in
/// constant time.  This is done on @ref open.
/////////////////////////////////////////////////////////////////////////////
template <size_t SizeBytes>
void BlockFile<SizeBytes>::check_header() const {
    auto& hdr = header();
    if (hdr.magic != FileHeader::magic_value)
        throw BlockFileError("not a block file (" + m_path.string() + ")");
    if (hdr.version != FileHeader::current_version)
        throw BlockFileError("unsupported block file version " + std::to_string(hdr.version) +
                             " (" + m_path.string() + ")");
    if (hdr.size_bytes != SizeBytes)
        throw BlockFileError("block file has " + std::to_string(hdr.size_bytes) + "-byte sizes, expected " +
                             std::to_string(SizeBytes) + " (" + m_path.string() + ")");

    if (m_size < first_offset || (m_size - first_offset) % alignment != 0)
        throw BlockFileError("invalid block file size (" + m_path.string() + ")");

    if (m_size == first_offset) {
        if (hdr.last_block != null_fptr) corrupt("last block");
    } else {
        if (hdr.last_block == null_fptr || hdr.last_block + size_of(check_block(hdr.last_block)) != m_size)
            corrupt("last block");
        if (prev_size_of(check_block(first_offset)) != 0)
            corrupt("first block");
    }

    for (size_t k = 0; k < free_list_count; ++k) {
        if (auto head = hdr.free_heads[k]; head != null_fptr) {
            check_block(head);
            if (used(head) || class_of(size_of(head)) != k || links_at(head).prev != null_fptr)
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
template <size_t SizeBytes>
void BlockFile<SizeBytes>::validate() const {
    if (!is_open())
        throw BlockFileError("block file is not open");
    check_header();
    auto& hdr = header();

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
    if (hdr.last_block != last)
        corrupt("last block");

    uint64_t count = 0;
    for (size_t k = 0; k < free_list_count; ++k) {
        FilePtr prev = null_fptr;
        for (auto curr = hdr.free_heads[k]; curr != null_fptr; prev = curr, curr = links_at(curr).next) {
            check_block(curr);
            if (used(curr) || class_of(size_of(curr)) != k || links_at(curr).prev != prev || ++count > free_count)
                corrupt("free list");
        }
    }
    if (count != free_count)
        corrupt("free list");
}

template <size_t SizeBytes>
void BlockFile<SizeBytes>::set_header(FilePtr block, uint64_t size, uint64_t prev_size, bool used) {
    auto& bh = block_at(block);
    bh.set_block_size(size, used);
    bh.set_prev_block_size(prev_size);
}

/// Adds the free @p block to the head of the free list for its size.
template <size_t SizeBytes>
void BlockFile<SizeBytes>::link_free(FilePtr block) {
    auto k = class_of(size_of(block));
    auto& head = header().free_heads[k];
    auto& links = links_at(block);
    links.prev = null_fptr;
    links.next = head;
    if (head != null_fptr) links_at(head).prev = block;
    head = block;
}

/// Removes the free @p block from the free list for its size, which must not
/// have changed since it was linked.
template <size_t SizeBytes>
void BlockFile<SizeBytes>::unlink_free(FilePtr block) {
    auto k = class_of(size_of(block));
    auto& links = links_at(block);
    if (links.prev == null_fptr) header().free_heads[k] = links.next;
    else                         links_at(links.prev).next = links.next;
    if (links.next != null_fptr) links_at(links.next).prev = links.prev;
}

/////////////////////////////////////////////////////////////////////////////
/// Shrinks the unlinked free @p block to @p size bytes, if the remainder is
/// large enough to be a block, and links the remainder into the free lists.
/// - The remainder is not coalesced with the block that follows it.  That
///   block was not free, or was too large to coalesce with the whole of
///   @p block, and so with the remainder too.
/////////////////////////////////////////////////////////////////////////////
template <size_t SizeBytes>
void BlockFile<SizeBytes>::split(FilePtr block, uint64_t size) {
    auto block_size = size_of(block);
    if (block_size - size < min_block_size)
        return;

    FilePtr rest = block + size;
    uint64_t rest_size = block_size - size;
    set_header(rest, rest_size, size, false);
    block_at(block).set_block_size(size, used(block));

    if (auto after = rest + rest_size; after < m_size) block_at(after).set_prev_block_size(rest_size);
    else                                               header().last_block = rest;

    link_free(rest);
}

/////////////////////////////////////////////////////////////////////////////
/// Coalesces the unlinked free @p block with its free neighbors, where the
/// result is not too large, and links the result into the free lists.
/// @return The file pointer of the coalesced block.
/////////////////////////////////////////////////////////////////////////////
template <size_t SizeBytes>
FilePtr BlockFile<SizeBytes>::release(FilePtr block) {
    uint64_t size = size_of(block);

    if (auto after = block + size; after < m_size && !used(after) && can_merge(size, size_of(after))) {
        size += size_of(after);
        unlink_free(after);
    }

    if (auto prev_size = prev_size_of(block); prev_size != 0) {
        FilePtr before = block - prev_size;
        if (!used(before) && can_merge(size, prev_size)) {
            unlink_free(before);
            size += prev_size;
            block = before;
        }
    }

    block_at(block).set_block_size(size, false);
    if (auto after = block + size; after < m_size) block_at(after).set_prev_block_size(size);
    else                                           header().last_block = block;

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
template <size_t SizeBytes>
FilePtr BlockFile<SizeBytes>::grow(uint64_t size) {
    FilePtr last = header().last_block;
    uint64_t last_size = last == null_fptr? 0: size_of(last);
    uint64_t tail_size = (last == null_fptr || used(last))? 0: last_size;
    if (tail_size >= size)
        return last;

    uint64_t old_size = m_size;
    uint64_t increment = std::clamp(old_size, min_grow_size, max_grow_size);
    increment = round_up(std::max(size - tail_size, increment));

    // Since size <= max_block_size, the first piece is large enough, with the
    // tail.  A last piece too small to be a block is enlarged.
    uint64_t first_piece = std::min(increment, max_block_size - tail_size);
    if (auto rest = (increment - first_piece) % max_block_size; rest != 0 && rest < min_block_size)
        increment += min_block_size - rest;
    if (increment > std::numeric_limits<uint64_t>::max() - old_size)
        throw BlockFileError("block file too large");

    resize(old_size + increment);

    // The pieces are marked used until they are released in order, so that
    // each one is coalesced only with the blocks before it.
    auto piece_size = [&] (FilePtr piece) {
        return piece == old_size? first_piece: std::min(m_size - piece, max_block_size);
    };
    uint64_t prev_size = last_size;
    for (FilePtr piece = old_size; piece < m_size; piece += prev_size) {
        set_header(piece, piece_size(piece), prev_size, true);
        prev_size = piece_size(piece);
        header().last_block = piece;
    }

    FilePtr result = null_fptr;
    for (FilePtr piece = old_size; piece < m_size;) {
        auto next = piece + piece_size(piece);
        auto block = release(piece);
        if (result == null_fptr) result = block;
        piece = next;
    }
    return result;
}

/////////////////////////////////////////////////////////////////////////////
/// Sets the size of the file, and remaps it.
/// - If the file cannot be resized, it is remapped at its old size.
/////////////////////////////////////////////////////////////////////////////
template <size_t SizeBytes>
void BlockFile<SizeBytes>::resize(uint64_t new_size) {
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

template <size_t SizeBytes>
void BlockFile<SizeBytes>::map(uint64_t size) {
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

template <size_t SizeBytes>
void BlockFile<SizeBytes>::unmap() noexcept {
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

template <size_t SizeBytes>
void BlockFile<SizeBytes>::swap(BlockFile& other) noexcept {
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

template <size_t SizeBytes>
void BlockFile<SizeBytes>::raise_os_error(const char* what) const {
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
