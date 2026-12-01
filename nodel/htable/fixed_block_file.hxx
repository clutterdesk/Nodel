/// @file
/// A constant time allocator of fixed size blocks from a memory mapped file.
///
/// @b Layout @n
/// The file is a @ref FixedFileHeader, followed by blocks of the size
/// recorded in the header, which tile the rest of the file with no gaps.
/// All fields are stored in native byte order.
///
/// @code
///   offset 0          FixedFileHeader (96 bytes)
///                       magic[8]       8 x 64-bit magic value
///                       version        format version
///                       block_size     size of every block, in bytes
///                       free_head      first free block, or null
///                       free_tail      last free block, or null
///                       root           application defined block, or null
///   offset 96         zero padding, to first_offset
///   first_offset      block              (first_offset = header size rounded
///                     block               up to a multiple of block_size)
///                     ...
///   file size         (end of the last block)
///
///   allocated block          free block
///   +-----------------+      +-----------------+
///   | data            |      | next            |  FilePtr of the next free
///   |  (block_size    |      | (unused)        |  block, or null
///   |   bytes)        |      |                 |
///   +-----------------+      +-----------------+
/// @endcode
///
/// - Blocks have no header, so the whole block is data.  A free block holds
///   the link to the next free block in its first 8 bytes.
/// - A file pointer (@ref FilePtr) is a byte offset from the start of the
///   file.  Every block starts at a multiple of @c block_size, and offset
///   zero is the file header, so it serves as the null pointer.
/// - The free blocks form a singly linked list, from @c free_head to
///   @c free_tail.  A block is allocated from the head, and a freed block is
///   appended at the tail, so freed blocks are reused in the order they
///   were freed.
///
/// @b License: @n Apache License v2.0
/// @copyright Robert Dunnagan
#pragma once

#include <nodel/htable/block.hxx>

#include <algorithm>
#include <array>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <string>
#include <utility>

namespace nodel::htable {

/////////////////////////////////////////////////////////////////////////////
/// The header at offset zero of a @ref FixedBlockFile.
/// - Fields are stored in native byte order.
/////////////////////////////////////////////////////////////////////////////
struct FixedFileHeader
{
    static constexpr std::array<uint64_t, 8> magic_value = {
        0x7352553af48494a9,
        0x4ccb1adc37d2350d,
        0x46f22e2a02cf88c8,
        0x6b05ae5efb1e6567,
        0x6fe0e7deb6fa8cf6,
        0x4a74094a7b0ad29e,
        0x559b0e9e15599284,
        0x50aa307309a80f75
    };

    static constexpr uint32_t current_version = 0;

    std::array<uint64_t, 8> magic;
    uint32_t version;
    uint32_t block_size;  ///< Size of every block, in bytes.
    FilePtr  free_head;   ///< First block of the free list, or null.
    FilePtr  free_tail;   ///< Last block of the free list, or null.
    FilePtr  root;        ///< Application defined block, or null.
};

static_assert(sizeof(FixedFileHeader) == 96);

/////////////////////////////////////////////////////////////////////////////
/// Allocates fixed size blocks from a memory mapped file, in constant time.
/// See the file comment for the layout.
/// - The block size is chosen when the file is created, and recorded in the
///   file header.  It must be a multiple of @ref alignment, so that block
///   data is aligned, and is at least large enough to hold a free list link.
/// - Allocation takes the block at the head of the free list.  When the list
///   is empty, the file grows by at least the larger of its current size and
///   @ref min_grow_size (capped at @ref max_grow_size), so growth is
///   amortized constant time, and the new blocks are linked into the list.
/// - Deallocation appends the block at the tail of the free list.
/// - Blocks have no header, so allocated and free blocks cannot be told
///   apart.  Freeing a block twice corrupts the free list, which is detected
///   only if the block is the head or tail of the list, or by @ref validate.
/// - The file header is kept in memory, and written to the file by
///   @ref sync and @ref close.
/// - Blocks are identified by their @ref FilePtr, rather than by address.
///   Pointers returned by @ref data are invalidated by @ref allocate, which
///   may grow and remap the file, but file pointers are not.
/// - The contents of a newly allocated block are unspecified.
/// - The class is not synchronized, and the file must not be opened by more
///   than one instance at a time.
/// - No attempt is made to keep the file consistent if the process exits
///   during an update.
/////////////////////////////////////////////////////////////////////////////
class FixedBlockFile
{
  public:
    static constexpr uint64_t alignment          = block_alignment;
    static constexpr uint64_t header_size        = sizeof(FixedFileHeader);
    static constexpr uint32_t default_block_size = 4096;
    static constexpr uint32_t min_block_size     = 16;
    static constexpr uint64_t min_grow_size      = 64 * 1024;
    static constexpr uint64_t max_grow_size      = uint64_t{1} << 30;

    static_assert(min_block_size % alignment == 0);
    static_assert(min_block_size >= sizeof(FilePtr));

    FixedBlockFile() = default;
    explicit FixedBlockFile(const std::filesystem::path& path, uint32_t block_size = 0) { open(path, block_size); }
    ~FixedBlockFile() { close(); }

    FixedBlockFile(const FixedBlockFile&) = delete;
    FixedBlockFile& operator = (const FixedBlockFile&) = delete;

    FixedBlockFile(FixedBlockFile&& other) noexcept { swap(other); }
    FixedBlockFile& operator = (FixedBlockFile&& other) noexcept { close(); swap(other); return *this; }

    void open(const std::filesystem::path& path, uint32_t block_size = 0);
    void close() noexcept;
    void sync();
    void validate() const;
    bool is_open() const { return m_storage.is_open(); }

    FilePtr allocate();
    void    deallocate(FilePtr block);

    void*       data(FilePtr block)       { return m_storage.data(check_block(block), m_hdr.block_size); }
    const void* data(FilePtr block) const { return m_storage.data(check_block(block), m_hdr.block_size); }
    uint64_t    capacity() const          { return m_hdr.block_size; }

    uint32_t block_size() const   { return m_hdr.block_size; }
    uint32_t version() const      { return m_hdr.version; }
    uint64_t file_size() const    { return m_storage.size(); }
    /// Offset of the first block, which is also the size of an empty file.
    uint64_t first_offset() const { return m_hdr.block_size == 0? 0: first_offset_for(m_hdr.block_size); }
    /// Number of blocks in the file, free or allocated.
    uint64_t block_count() const  { return is_open()? (file_size() - first_offset()) / m_hdr.block_size: 0; }

    /// Traversal of the free list, from head to tail.
    FilePtr free_head() const              { return m_hdr.free_head; }
    FilePtr free_tail() const              { return m_hdr.free_tail; }
    FilePtr next_free(FilePtr block) const { return read_next(check_block(block)); }

    /// An application defined block, such as the root of a data structure,
    /// so that it can be found when the file is reopened.
    /// - Deallocating the root block sets the root to null.
    FilePtr root() const            { return m_hdr.root; }
    void    set_root(FilePtr block) { header().root = block == null_fptr? block: check_block(block); }

    /// Returns true if @p p points into the mapped file.  Such pointers are
    /// invalidated by @ref allocate.
    bool contains(const void* p) const { return m_storage.contains(p); }

    /// True if @p size may be used as a block size.
    static bool valid_block_size(uint64_t size) {
        return size >= min_block_size && size % alignment == 0 && size <= std::numeric_limits<uint32_t>::max();
    }

  private:
    static uint64_t first_offset_for(uint64_t block_size) {
        return (header_size + block_size - 1) / block_size * block_size;
    }

    /// The file header, which is marked to be written back.
    FixedFileHeader& header() { m_hdr_dirty = true; return m_hdr; }
    void             flush_header();

    FilePtr read_next(FilePtr block) const          { FilePtr p; m_storage.read(block, &p, sizeof(p)); return p; }
    void    write_next(FilePtr block, FilePtr next) { m_storage.write(block, &next, sizeof(next)); }

    FilePtr check_block(FilePtr block) const;
    void    check_header() const;
    [[noreturn]] void corrupt(const char* what) const;
    void    grow();
    void    swap(FixedBlockFile& other) noexcept;

    MappedStorage   m_storage;
    FixedFileHeader m_hdr{};
    bool            m_hdr_dirty = false;
};

/////////////////////////////////////////////////////////////////////////////
/// Opens the block file at @p path, creating and initializing it if it does
/// not exist or is empty.
/// @param block_size The size of the blocks of a new file, or zero for
///   @ref default_block_size.  When opening an existing file, a nonzero
///   value must match the block size of the file.
/// - Only the file header, and the blocks it points to directly, are
///   checked, so opening takes constant time.  Call @ref validate to check
///   the whole file.
/// @throw BlockFileError if @p block_size is invalid, or differs from the
///   block size of an existing file.
/////////////////////////////////////////////////////////////////////////////
inline
void FixedBlockFile::open(const std::filesystem::path& path, uint32_t block_size) {
    if (is_open())
        throw BlockFileError("block file is already open");
    if (block_size != 0 && !valid_block_size(block_size))
        throw BlockFileError("invalid block size " + std::to_string(block_size));

    uint64_t size = m_storage.open(path);
    try {
        if (size == 0) {
            if (block_size == 0) block_size = default_block_size;
            m_storage.resize(first_offset_for(block_size));
            m_hdr = FixedFileHeader{};
            m_hdr.magic      = FixedFileHeader::magic_value;
            m_hdr.version    = FixedFileHeader::current_version;
            m_hdr.block_size = block_size;
            m_hdr_dirty = true;
            flush_header();
        } else {
            if (size < header_size)
                throw BlockFileError("invalid block file size (" + path.string() + ")");
            m_storage.read(0, &m_hdr, sizeof(m_hdr));
            m_hdr_dirty = false;
            check_header();
            if (block_size != 0 && block_size != m_hdr.block_size)
                throw BlockFileError("block file has " + std::to_string(m_hdr.block_size) + "-byte blocks, expected " +
                                     std::to_string(block_size) + " (" + path.string() + ")");
        }
    } catch (...) {
        m_hdr_dirty = false;
        m_hdr = FixedFileHeader{};
        m_storage.close();
        throw;
    }
}

/////////////////////////////////////////////////////////////////////////////
/// Writes the file header and closes the file.  Errors are ignored, so call
/// @ref sync first to detect them.
/////////////////////////////////////////////////////////////////////////////
inline
void FixedBlockFile::close() noexcept {
    if (!is_open()) return;
    try { flush_header(); } catch (...) {}
    m_hdr_dirty = false;
    m_storage.close();
}

/////////////////////////////////////////////////////////////////////////////
/// Writes the file header, and modified pages, to storage and waits for
/// them to complete.
/// - On macOS, the drive's cache is also flushed (see @ref full_fsync).
/////////////////////////////////////////////////////////////////////////////
inline
void FixedBlockFile::sync() {
    if (!is_open()) return;
    flush_header();
    m_storage.sync();
}

inline
void FixedBlockFile::flush_header() {
    if (!m_hdr_dirty) return;
    m_storage.write(0, &m_hdr, sizeof(m_hdr));
    m_hdr_dirty = false;
}

/////////////////////////////////////////////////////////////////////////////
/// Allocates a block from the head of the free list, growing the file if
/// the list is empty.
/// @return The file pointer of the new block.
/////////////////////////////////////////////////////////////////////////////
inline
FilePtr FixedBlockFile::allocate() {
    if (!is_open())
        throw BlockFileError("block file is not open");
    if (m_hdr.free_head == null_fptr)
        grow();

    FilePtr block = check_block(m_hdr.free_head);
    auto& hdr = header();
    hdr.free_head = read_next(block);
    if (hdr.free_head == null_fptr)
        hdr.free_tail = null_fptr;
    return block;
}

/////////////////////////////////////////////////////////////////////////////
/// Appends @p block to the tail of the free list.
/// @throw BlockFileError if @p block is not a block of the file, or is the
///   head or tail of the free list.  Other free blocks are not detected.
/////////////////////////////////////////////////////////////////////////////
inline
void FixedBlockFile::deallocate(FilePtr block) {
    if (!is_open())
        throw BlockFileError("block file is not open");
    check_block(block);
    if (block == m_hdr.free_head || block == m_hdr.free_tail)
        throw BlockFileError("block is already free: " + std::to_string(block));

    write_next(block, null_fptr);
    auto& hdr = header();
    if (hdr.free_tail == null_fptr) hdr.free_head = block;
    else                            write_next(hdr.free_tail, block);
    hdr.free_tail = block;
    if (hdr.root == block) hdr.root = null_fptr;
}

/////////////////////////////////////////////////////////////////////////////
/// Returns @p block if it is the start of a block in the file, otherwise
/// throws.
/////////////////////////////////////////////////////////////////////////////
inline
FilePtr FixedBlockFile::check_block(FilePtr block) const {
    uint64_t bs = m_hdr.block_size;
    uint64_t first = first_offset();
    if (block < first || (block - first) % bs != 0 || block > file_size() - bs)
        throw BlockFileError("invalid block file pointer: " + std::to_string(block));
    return block;
}

inline
void FixedBlockFile::corrupt(const char* what) const {
    throw BlockFileError(std::string{"corrupt "} + what + " (" + m_storage.path().string() + ")");
}

/////////////////////////////////////////////////////////////////////////////
/// Checks the file header, and the blocks it points to directly, in
/// constant time.  This is done on @ref open.
/////////////////////////////////////////////////////////////////////////////
inline
void FixedBlockFile::check_header() const {
    auto& hdr = m_hdr;
    auto path = m_storage.path().string();
    if (hdr.magic != FixedFileHeader::magic_value)
        throw BlockFileError("not a fixed block file (" + path + ")");
    if (hdr.version != FixedFileHeader::current_version)
        throw BlockFileError("unsupported fixed block file version " + std::to_string(hdr.version) + " (" + path + ")");
    if (!valid_block_size(hdr.block_size))
        throw BlockFileError("invalid block size " + std::to_string(hdr.block_size) + " (" + path + ")");

    auto fsize = file_size();
    auto first = first_offset();
    if (fsize < first || (fsize - first) % hdr.block_size != 0)
        throw BlockFileError("invalid block file size (" + path + ")");

    if ((hdr.free_head == null_fptr) != (hdr.free_tail == null_fptr))
        corrupt("free list");
    if (hdr.free_head != null_fptr) {
        check_block(hdr.free_head);
        if (read_next(check_block(hdr.free_tail)) != null_fptr)
            corrupt("free list");
    }

    if (hdr.root != null_fptr)
        check_block(hdr.root);
}

/////////////////////////////////////////////////////////////////////////////
/// Checks the structure of the whole file, in time proportional to the
/// number of free blocks:
/// - Every link in the free list is a block of the file.
/// - The list is acyclic, and ends at @c free_tail.
/// @throw BlockFileError describing the first inconsistency found.
/////////////////////////////////////////////////////////////////////////////
inline
void FixedBlockFile::validate() const {
    if (!is_open())
        throw BlockFileError("block file is not open");
    check_header();

    uint64_t limit = block_count();
    uint64_t count = 0;
    FilePtr last = null_fptr;
    for (FilePtr curr = m_hdr.free_head; curr != null_fptr; curr = read_next(curr)) {
        check_block(curr);
        if (++count > limit)
            corrupt("free list");
        last = curr;
    }
    if (last != m_hdr.free_tail)
        corrupt("free list");
}

/////////////////////////////////////////////////////////////////////////////
/// Grows the file by at least the larger of its current size and
/// @ref min_grow_size (capped at @ref max_grow_size), and at least one
/// block, and appends the new blocks to the free list in file order.
/////////////////////////////////////////////////////////////////////////////
inline
void FixedBlockFile::grow() {
    uint64_t bs = m_hdr.block_size;
    uint64_t old_size = file_size();
    uint64_t increment = std::clamp(old_size, min_grow_size, max_grow_size);
    uint64_t count = std::max<uint64_t>(1, increment / bs);
    if (count > (std::numeric_limits<uint64_t>::max() - old_size) / bs)
        throw BlockFileError("block file too large");

    m_storage.resize(old_size + count * bs);

    FilePtr first = old_size;
    FilePtr last = old_size + (count - 1) * bs;
    for (FilePtr block = first; block < last; block += bs)
        write_next(block, block + bs);
    write_next(last, null_fptr);

    auto& hdr = header();
    if (hdr.free_tail == null_fptr) hdr.free_head = first;
    else                            write_next(hdr.free_tail, first);
    hdr.free_tail = last;
}

inline
void FixedBlockFile::swap(FixedBlockFile& other) noexcept {
    m_storage.swap(other.m_storage);
    std::swap(m_hdr, other.m_hdr);
    std::swap(m_hdr_dirty, other.m_hdr_dirty);
}

} // namespace nodel::htable
