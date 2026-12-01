/// @file
/// A constant time allocator of power-of-two sized blocks from a memory
/// mapped file.
///
/// @b Layout @n
/// The file is a @ref Pow2FileHeader, followed by blocks which tile the rest
/// of the file with no gaps.  Every block is 2^e bytes, for a size exponent
/// @c e from @ref Pow2BlockFile::min_exponent (4) to
/// @ref Pow2BlockFile::max_exponent (63), and starts at a multiple of its
/// size.  There is one free list for each exponent.  All fields are stored
/// in native byte order.
///
/// @code
///   offset 0          Pow2FileHeader (2000 bytes)
///                       magic[8]          8 x 64-bit magic value
///                       version           format version
///                       root_exponent     size exponent of the root, or 0
///                       flags             see Pow2FileHeader::flags
///                       reserved[2]       zero
///                       root              application defined block, or null
///                       free_heads[60]    first free block of each size, or null
///                       free_tails[60]    last free block of each size, or null
///                       block_counts[60]  number of blocks of each size
///                       free_counts[60]   number of free blocks of each size
///   offset 2000       blocks, each 2^e bytes and starting at a multiple of 2^e
///                     ...
///   file size         (end of the last block)
///
///   allocated block          free block
///   +-----------------+      +-----------------+
///   | data            |      | next            |  FilePtr of the next free
///   |  (2^e bytes)    |      | (unused)        |  block of the same size,
///   |                 |      |                 |  or null
///   +-----------------+      +-----------------+
/// @endcode
///
/// - Entry @c i of the per-size arrays is for blocks of 2^(i + 4) bytes.
/// - Blocks have no header, so the whole block is data, and the size of a
///   block cannot be found from the file.  The caller keeps it, as the size
///   exponent of the block's @ref Pow2Addr.
///   A free block holds the link to the next free block in its first 8 bytes.
/// - A file pointer (@ref FilePtr) is a byte offset from the start of the
///   file.  Offset zero is the file header, so it serves as the null pointer.
/// - Every block starts at a multiple of its size, so blocks of a page or
///   more are page aligned, and all data is 16-byte aligned.
/// - Each free list is singly linked, from its head to its tail.  A block is
///   allocated from the head, and a freed block is appended at the tail, so
///   freed blocks are reused in the order they were freed.
/// - Blocks are never split or coalesced.  When the free list for a size is
///   empty, the file is extended with a run of new blocks of that size.  The
///   gap needed to align the run is itself carved into smaller aligned
///   blocks, which are put on their free lists, so no space is lost.
/// - Every byte after the header belongs to exactly one block, so the block
///   counts, times the block sizes, sum to the file size less the header.
/// - The free count of each size is the length of its free list, so the
///   free space is known without walking the lists.
///
/// @b License: @n Apache License v2.0
/// @copyright Robert Dunnagan
#pragma once

#include <nodel/htbl/MappedStorage.hxx>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace nodel::htbl {

/// A byte offset from the start of a block file.
/// - Offset zero is the file header, so it is never a block, and is used as
///   the null file pointer.
using FilePtr = uint64_t;

constexpr FilePtr null_fptr = 0;

/// Alignment of block data.
constexpr uint64_t block_alignment = 16;

/////////////////////////////////////////////////////////////////////////////
/// The header at offset zero of a @ref Pow2BlockFile.
/// - Fields are stored in native byte order.
/// - Entry @c i of the per-size arrays is for blocks of 2^(i + 4) bytes.
/////////////////////////////////////////////////////////////////////////////
struct Pow2FileHeader
{
    static constexpr std::array<uint64_t, 8> magic_value = {
        0x2efb562a64a9822d,
        0xf222fbe5295bfa74,
        0xef0cdf0d814f86ae,
        0xc4fd5d2ff70e244c,
        0xea8416445e3fb9fb,
        0x4dd422590f2627ca,
        0x4c5b7fa41645c9bb,
        0x378f06086cf423db
    };

    static constexpr uint32_t current_version = 1;
    static constexpr size_t   list_count      = 60;

    /// Set in @ref flags if the file has not been modified since it was
    /// created or defragmented (see Pow2BlockFile::is_defragmented).
    static constexpr uint8_t defragmented_flag = 0x01;

    std::array<uint64_t, 8>          magic;
    uint32_t                         version;
    uint8_t                          root_exponent;  ///< Size exponent of the root block, or 0.
    /// Bit flags.  Files written before the flags were added have none
    /// set.
    uint8_t                          flags;
    uint8_t                          reserved[2];
    FilePtr                          root;           ///< Application defined block, or null.
    std::array<FilePtr, list_count>  free_heads;     ///< First free block of each size, or null.
    std::array<FilePtr, list_count>  free_tails;     ///< Last free block of each size, or null.
    std::array<uint64_t, list_count> block_counts;   ///< Number of blocks of each size, free or allocated.
    std::array<uint64_t, list_count> free_counts;    ///< Number of free blocks of each size.
};

static_assert(sizeof(Pow2FileHeader) == 2000);
static_assert(sizeof(Pow2FileHeader) % block_alignment == 0);

/////////////////////////////////////////////////////////////////////////////
/// The address of a block of a @ref Pow2BlockFile: its file pointer, and its
/// size exponent, so that the block is 2^exponent bytes.
/// - This is a plain value, which does not own the block, like a raw
///   pointer.  It is what is stored in the file to refer to a block.  An
///   allocated block is owned by a @ref Pow2Block.
/////////////////////////////////////////////////////////////////////////////
struct Pow2Addr
{
  public:
    uint64_t size() const    { return uint64_t{1} << exponent; }
    bool     is_null() const { return ptr == null_fptr; }

  public:
    friend bool operator == (const Pow2Addr&, const Pow2Addr&) = default;

  public:
    FilePtr ptr      = null_fptr;
    uint8_t exponent = 0;
};

/////////////////////////////////////////////////////////////////////////////
/// The block sizes of a @ref Pow2BlockFile, and its growth parameters.
/////////////////////////////////////////////////////////////////////////////
struct Pow2Sizes
{
  public:
    static constexpr unsigned min_exponent  = 4;
    static constexpr unsigned max_exponent  = 63;
    static constexpr size_t   list_count    = Pow2FileHeader::list_count;
    static constexpr uint64_t min_size      = uint64_t{1} << min_exponent;
    static constexpr uint64_t max_size      = uint64_t{1} << max_exponent;
    static constexpr uint64_t header_size   = sizeof(Pow2FileHeader);
    static constexpr uint64_t min_grow_size = 64 * 1024;
    static constexpr uint64_t max_grow_size = uint64_t{1} << 30;

    static_assert(max_exponent - min_exponent + 1 == list_count);
    static_assert(min_size >= sizeof(FilePtr));
    static_assert(min_size % block_alignment == 0);

    /// The size exponent of the smallest block that holds @p size bytes.
    /// @throw BlockFileError if @p size is larger than @ref max_size.
    static unsigned exponent_for(uint64_t size) {
        if (size > max_size)
            throw BlockFileError("block size too large: " + std::to_string(size));
        return std::max<unsigned>(min_exponent, (unsigned)std::bit_width(size == 0? 0: size - 1));
    }

    static bool valid_exponent(unsigned exponent) {
        return exponent >= min_exponent && exponent <= max_exponent;
    }

  protected:
    static size_t index_of(unsigned exponent) {
        if (!valid_exponent(exponent))
            throw BlockFileError("invalid block size exponent " + std::to_string(exponent));
        return exponent - min_exponent;
    }
};

class Pow2Block;
class Pow2BlockFile;

namespace detail {

/////////////////////////////////////////////////////////////////////////////
/// The state of an open @ref Pow2BlockFile: the storage, the file header,
/// and the allocator.  It is allocated on the heap, and shared by the file
/// and the @ref Pow2Block handles that own its blocks, so that handles are
/// unaffected by moving the file, and outlive it safely.
/// - It is deleted when the file has closed it, and no handles refer to it.
/// - Closing the file closes the storage at once, so that the file can be
///   opened again without two instances sharing it.  Handles that still
///   refer to the state are detached: their blocks cannot be reached, and
///   stay allocated.
/// - The reference counts are not synchronized, as the file is not.
/////////////////////////////////////////////////////////////////////////////
class Pow2FileState : public Pow2Sizes
{
  public:
    Pow2FileState() = default;
    ~Pow2FileState() { close(); }

    Pow2FileState(const Pow2FileState&) = delete;
    Pow2FileState& operator = (const Pow2FileState&) = delete;

    /// Closes the storage of @p state, which the file no longer refers to,
    /// and deletes it if no handles refer to it.
    static void detach_file(Pow2FileState* state) noexcept;
    /// Drops a handle's reference to @p state, deleting it if it is the last.
    static void release_block(Pow2FileState* state) noexcept;

    void open(const std::filesystem::path& path);
    void close() noexcept;
    void sync(bool durable = true);
    void validate() const;
    void defragment();
    double fragmentation() const;
    bool is_open() const { return m_storage.is_open(); }
    bool is_defragmented() const { return (m_hdr.flags & Pow2FileHeader::defragmented_flag) != 0; }

    Pow2Addr allocate(uint64_t size);
    void     deallocate(Pow2Addr block);

    void*       data(Pow2Addr block)       { return m_storage.data(check_block(block), block.size()); }
    const void* data(Pow2Addr block) const { return m_storage.data(check_block(block), block.size()); }

    uint64_t block_count(unsigned exponent) const { return m_hdr.block_counts[index_of(exponent)]; }
    uint64_t free_count(unsigned exponent) const  { return m_hdr.free_counts[index_of(exponent)]; }

    Pow2Addr free_head(unsigned exponent) const { return list_block(m_hdr.free_heads[index_of(exponent)], exponent); }
    Pow2Addr free_tail(unsigned exponent) const { return list_block(m_hdr.free_tails[index_of(exponent)], exponent); }
    Pow2Addr next_free(Pow2Addr block) const    { return list_block(read_next(check_block(block)), block.exponent); }

    Pow2Addr root() const { return {m_hdr.root, m_hdr.root_exponent}; }
    void     set_root(Pow2Addr block);

    FilePtr check_block(Pow2Addr block) const;

  private:
    friend class nodel::htbl::Pow2Block;
    friend class nodel::htbl::Pow2BlockFile;

    static Pow2Addr list_block(FilePtr ptr, unsigned exponent) {
        return ptr == null_fptr? Pow2Addr{}: Pow2Addr{ptr, (uint8_t)exponent};
    }

    /// The file header, which is marked to be written back.
    /// - Every modification of the header is made through this, so it
    ///   clears the defragmented flag, which @ref defragment then sets.
    Pow2FileHeader& header() {
        m_hdr_dirty = true;
        m_hdr.flags &= uint8_t(~Pow2FileHeader::defragmented_flag);
        return m_hdr;
    }
    void            flush_header();

    FilePtr read_next(FilePtr block) const          { FilePtr p; m_storage.read(block, &p, sizeof(p)); return p; }
    void    write_next(FilePtr block, FilePtr next) { m_storage.write(block, &next, sizeof(next)); }

    void push_free(FilePtr first, FilePtr last, uint64_t count, unsigned exponent);
    void check_header() const;
    [[noreturn]] void corrupt(const char* what) const;
    void grow(unsigned exponent);

    MappedStorage  m_storage;
    Pow2FileHeader m_hdr{};
    bool           m_hdr_dirty   = false;
    bool           m_attached    = true;   ///< Referred to by a file.
    uint64_t       m_live_blocks = 0;      ///< Handles that refer to this.
};

} // namespace detail

/////////////////////////////////////////////////////////////////////////////
/// Owns an allocated block of a @ref Pow2BlockFile, and deallocates it when
/// destroyed or reset, like @c std::unique_ptr.
/// - Ownership is moved, never copied, so a block is deallocated once.
/// - @ref release gives up ownership and returns the address, which is how a
///   block outlives its handle, for example when its address is stored in
///   another block.  Constructing a handle from an address takes ownership
///   again, for example to deallocate a block found in the file.
/// - Taking ownership of an address twice, and releasing a block whose
///   address is not kept, are the remaining ways to free a block twice, or
///   to leak it.
/// - The handle refers to the file's heap allocated state, rather than to
///   the @ref Pow2BlockFile object, so the file may be moved.  If the file is
///   closed or destroyed first, the handle is detached: @ref data and
///   @ref reset throw, and the block stays allocated in the file.  The
///   destructor ignores this, so the block is leaked.
/////////////////////////////////////////////////////////////////////////////
class Pow2Block
{
  public:
    Pow2Block() = default;
    /// Takes ownership of the block at @p addr of @p file, or makes a null
    /// handle if @p addr is null.
    /// @throw BlockFileError if @p file is not open, or @p addr is not
    ///   aligned to its size within the file.  Whether the block is
    ///   allocated cannot be checked.
    Pow2Block(Pow2BlockFile& file, Pow2Addr addr);
    ~Pow2Block() { try { reset(); } catch (...) {} }

    Pow2Block(const Pow2Block&) = delete;
    Pow2Block& operator = (const Pow2Block&) = delete;

    Pow2Block(Pow2Block&& other) noexcept
      : mp_state{std::exchange(other.mp_state, nullptr)}
      , m_addr{std::exchange(other.m_addr, Pow2Addr{})}
    {}

    /// Deallocates the block owned before, if any, ignoring errors, as the
    /// destructor does, and takes ownership of the block of @p other.
    Pow2Block& operator = (Pow2Block&& other) noexcept {
        Pow2Block{std::move(other)}.swap(*this);
        return *this;
    }

    /// Deallocates the block, if any, and leaves the handle null.
    /// @throw BlockFileError if the file is closed, or the block is the head
    ///   or tail of its free list, so already free.  The handle is null, and
    ///   the file unchanged.
    void reset();
    /// Gives up ownership of the block, and returns its address.
    Pow2Addr release() noexcept;
    void swap(Pow2Block& other) noexcept {
        std::swap(mp_state, other.mp_state);
        std::swap(m_addr, other.m_addr);
    }

    Pow2Addr get() const      { return m_addr; }
    FilePtr  ptr() const      { return m_addr.ptr; }
    uint8_t  exponent() const { return m_addr.exponent; }
    uint64_t size() const     { return m_addr.size(); }
    bool     is_null() const  { return m_addr.is_null(); }
    explicit operator bool () const { return !is_null(); }

    /// True if the block belongs to @p file, which must be open.
    bool belongs_to(const Pow2BlockFile& file) const;
    /// True if the handle is not null, and its file has been closed.
    bool is_detached() const { return mp_state != nullptr && !mp_state->is_open(); }

    /// The block's data.  The pointer is invalidated by
    /// @ref Pow2BlockFile::allocate.
    /// @throw BlockFileError if the handle is null or detached.
    void* data() const;

  private:
    friend class Pow2BlockFile;

    /// Takes ownership of @p addr, which is a valid block of @p state.
    Pow2Block(detail::Pow2FileState& state, Pow2Addr addr)
      : mp_state{&state}
      , m_addr{addr}
    {
        ++state.m_live_blocks;
    }

    detail::Pow2FileState* mp_state = nullptr;  ///< Non-null exactly when @c m_addr is.
    Pow2Addr               m_addr;
};

/////////////////////////////////////////////////////////////////////////////
/// Allocates power-of-two sized blocks from a memory mapped file, in
/// amortized constant time.  See the file comment for the layout.
/// - A request is rounded up to the next power of two, and at least
///   2^@ref min_exponent bytes.
/// - Allocation takes the block at the head of the free list for its size.
///   When the list is empty, the file grows by a run of blocks of that size,
///   totalling at least the larger of the space already in blocks of that
///   size and @ref min_grow_size (capped at @ref max_grow_size), so growth of
///   each size is amortized constant time.
/// - An allocated block is owned by the @ref Pow2Block that @ref allocate
///   returns, which deallocates it when destroyed or reset, unless it is
///   released.  Deallocation appends the block at the tail of the free list
///   for its size.
/// - Blocks have no header, so allocated and free blocks cannot be told
///   apart, nor can the size of a block be checked beyond its alignment.
///   Freeing a block twice, which needs ownership of its address to be taken
///   twice, corrupts the free lists.  It is detected only if the block is the
///   head or tail of its list, or by @ref validate.
/// - The state of an open file is on the heap (see
///   @ref detail::Pow2FileState), and shared with the handles that own its
///   blocks.  So the file may be moved while it has live blocks, and closing
///   or destroying it detaches them (see @ref Pow2Block).
/// - The file header is kept in memory, and written to the file by
///   @ref sync and @ref close.
/// - Blocks are identified by their @ref Pow2Addr, rather than by memory
///   address.  Pointers returned by @ref data are invalidated by
///   @ref allocate, which may grow and remap the file, but file pointers are
///   not.
/// - The contents of a newly allocated block are unspecified.
/// - The class is not synchronized, and the file must not be opened by more
///   than one instance at a time.
/// - No attempt is made to keep the file consistent if the process exits
///   during an update, unless the update is made by @ref swap_save.
/////////////////////////////////////////////////////////////////////////////
class Pow2BlockFile : public Pow2Sizes
{
  public:
    Pow2BlockFile() = default;
    explicit Pow2BlockFile(const std::filesystem::path& path) { open(path); }
    ~Pow2BlockFile() { close(); }

    Pow2BlockFile(const Pow2BlockFile&) = delete;
    Pow2BlockFile& operator = (const Pow2BlockFile&) = delete;

    Pow2BlockFile(Pow2BlockFile&& other) noexcept
      : mp_state{std::exchange(other.mp_state, nullptr)}
    {}

    Pow2BlockFile& operator = (Pow2BlockFile&& other) noexcept {
        close();
        std::swap(mp_state, other.mp_state);
        return *this;
    }

    void open(const std::filesystem::path& path);
    void close() noexcept;
    /// Writes the header and modified pages to storage, and waits for them.
    /// If @p durable is false, they are only ordered before later writes
    /// (see @ref barrier_fsync).
    void sync(bool durable = true) { if (mp_state) mp_state->sync(durable); }
    void validate() const { st().validate(); }
    bool is_open() const  { return mp_state != nullptr; }

    /// Estimates the fragmentation of the file, as the fraction of the space
    /// in blocks that is in free blocks, from 0 (none free) to 1 (all free).
    /// See @ref detail::Pow2FileState::fragmentation.
    double fragmentation() const { return st().fragmentation(); }

    /// True if the file has not been modified since it was created or
    /// defragmented, so that defragmenting it would reclaim nothing.
    /// - The flag is kept in the file header.  It is set in a new file, and
    ///   by @ref defragment, and cleared by any change to the header:
    ///   allocating or freeing a block, or setting the root.  The cleared
    ///   flag reaches the file when the header is written, by @ref sync or
    ///   @ref close.
    /// - Writing to the data of a block does not clear it, as that cannot
    ///   change the fragmentation.
    /// - Files written before the flag was added read as not defragmented.
    bool is_defragmented() const { return st().is_defragmented(); }

    /// Defragments the closed block file at @p path.  See the definition.
    void defragment(const std::filesystem::path& path);

    /// The path of the swap file used by @ref swap_save for @p path.
    static std::filesystem::path swap_path(const std::filesystem::path& path) {
        auto swap = path;
        swap += ".swap";
        return swap;
    }

    /// Atomically replaces the block file at @p path with a modified
    /// version.  See the definition.
    template <class Func>
    static void swap_save(const std::filesystem::path& path, bool copy, bool durable, Func&& func);

    [[nodiscard]] Pow2Block allocate(uint64_t size);

    void*       data(Pow2Addr block)       { return st().data(block); }
    const void* data(Pow2Addr block) const { return st().data(block); }

    /// Number of @ref Pow2Block handles that own blocks of this file.
    uint64_t live_blocks() const { return mp_state? mp_state->m_live_blocks: 0; }
    uint32_t version() const     { return mp_state? mp_state->m_hdr.version: 0; }
    uint64_t file_size() const   { return mp_state? mp_state->m_storage.size(): 0; }
    /// Number of blocks of 2^@p exponent bytes in the file, free or allocated.
    uint64_t block_count(unsigned exponent) const { return st().block_count(exponent); }
    /// Number of free blocks of 2^@p exponent bytes, the length of their
    /// free list.
    uint64_t free_count(unsigned exponent) const  { return st().free_count(exponent); }

    /// Traversal of the free list for 2^@p exponent byte blocks, from head
    /// to tail.  The end of the list is a null block.
    Pow2Addr free_head(unsigned exponent) const { return st().free_head(exponent); }
    Pow2Addr free_tail(unsigned exponent) const { return st().free_tail(exponent); }
    Pow2Addr next_free(Pow2Addr block) const    { return st().next_free(block); }

    /// An application defined block, such as the root of a data structure,
    /// so that it can be found when the file is reopened.
    /// - Deallocating the root block sets the root to null.
    Pow2Addr root() const             { return st().root(); }
    void     set_root(Pow2Addr block) { st().set_root(block); }

    /// Returns true if @p p points into the mapped file.  Such pointers are
    /// invalidated by @ref allocate.
    bool contains(const void* p) const { return mp_state && mp_state->m_storage.contains(p); }

  private:
    friend class Pow2Block;
    detail::Pow2FileState& st() const {
        if (mp_state == nullptr)
            throw BlockFileError("block file is not open");
        return *mp_state;
    }

    detail::Pow2FileState* mp_state = nullptr;  ///< Null exactly when the file is closed.
};

/////////////////////////////////////////////////////////////////////////////
// Pow2Block
/////////////////////////////////////////////////////////////////////////////

inline
Pow2Block::Pow2Block(Pow2BlockFile& file, Pow2Addr addr) {
    if (addr.is_null()) return;
    auto& state = file.st();
    state.check_block(addr);
    mp_state = &state;
    m_addr = addr;
    ++state.m_live_blocks;
}

inline
void Pow2Block::reset() {
    auto state = std::exchange(mp_state, nullptr);
    auto addr  = std::exchange(m_addr, Pow2Addr{});
    if (state == nullptr) return;

    // Drop the reference even if deallocation throws.
    struct Release {
        detail::Pow2FileState* p;
        ~Release() { detail::Pow2FileState::release_block(p); }
    } release{state};

    state->deallocate(addr);
}

inline
Pow2Addr Pow2Block::release() noexcept {
    if (auto state = std::exchange(mp_state, nullptr))
        detail::Pow2FileState::release_block(state);
    return std::exchange(m_addr, Pow2Addr{});
}

inline
bool Pow2Block::belongs_to(const Pow2BlockFile& file) const {
    return mp_state != nullptr && mp_state == file.mp_state;
}

inline
void* Pow2Block::data() const {
    if (mp_state == nullptr)
        throw BlockFileError("null block");
    return mp_state->data(m_addr);
}

/////////////////////////////////////////////////////////////////////////////
// Pow2BlockFile
/////////////////////////////////////////////////////////////////////////////

/////////////////////////////////////////////////////////////////////////////
/// Opens the block file at @p path, creating and initializing it if it does
/// not exist or is empty.
/// - Only the file header, and the blocks it points to directly, are
///   checked, so opening takes constant time.  Call @ref validate to check
///   the whole file.
/////////////////////////////////////////////////////////////////////////////
inline
void Pow2BlockFile::open(const std::filesystem::path& path) {
    if (is_open())
        throw BlockFileError("block file is already open");
    auto state = std::make_unique<detail::Pow2FileState>();
    state->open(path);
    mp_state = state.release();
}

/////////////////////////////////////////////////////////////////////////////
/// Writes the file header and closes the file.  Errors are ignored, so call
/// @ref sync first to detect them.
/// - Handles that own blocks of the file are detached (see @ref Pow2Block).
/////////////////////////////////////////////////////////////////////////////
inline
void Pow2BlockFile::close() noexcept {
    if (mp_state == nullptr) return;
    detail::Pow2FileState::detach_file(std::exchange(mp_state, nullptr));
}

/////////////////////////////////////////////////////////////////////////////
/// Allocates a block of at least @p size bytes, rounded up to a power of
/// two, from the head of the free list for that size, growing the file if
/// the list is empty.
/// @return The owner of the new block.
/// @throw BlockFileError if @p size is larger than @ref max_size, or the
///   file cannot grow.
/////////////////////////////////////////////////////////////////////////////
inline
Pow2Block Pow2BlockFile::allocate(uint64_t size) {
    auto& state = st();
    return Pow2Block{state, state.allocate(size)};
}

/////////////////////////////////////////////////////////////////////////////
/// Defragments the block file at @p path, which this object must not have
/// open, and which no other object may have open.
/// - Allocated blocks are not moved, as their addresses are stored by the
///   application, so only free space is reclaimed: the free blocks at the
///   end of the file are removed, and the file truncated.
/// - Each free list is rebuilt in file order, so that allocation takes the
///   lowest free blocks first, which leaves the end of the file free to be
///   reclaimed by a later defragmentation.
/// - The file is defragmented atomically and durably, using a swap file
///   (see @ref swap_save): a copy is defragmented and then replaces the
///   file, so a crash at any point leaves the file either unchanged or fully
///   defragmented.  The replacement has reached storage when this returns.
/// - The whole file is validated first, and left unchanged if it is
///   invalid.  It takes time proportional to n log n, for n free blocks,
///   and memory proportional to n.
/// @throw BlockFileError if this object has a file open, or the file cannot
///   be copied, opened, resized or replaced, or is invalid.
/////////////////////////////////////////////////////////////////////////////
inline
void Pow2BlockFile::defragment(const std::filesystem::path& path) {
    if (is_open())
        throw BlockFileError("block file is open");
    swap_save(path, true, true, [] (Pow2BlockFile& swap_file) {
        swap_file.st().defragment();
    });
}

/////////////////////////////////////////////////////////////////////////////
/// Atomically replaces the block file at @p path with a modified version,
/// using a swap file (see @ref swap_path).
/// - The swap file is a copy of the file if @p copy is true (cloned, rather
///   than copied, where the filesystem supports it), and otherwise a new
///   block file.  @p func is called with the open swap file, which is then
///   renamed over the file.
/// - The file must be closed, or synced, if @p copy is true, so that the
///   copy includes all modifications, and must be closed on Windows, which
///   cannot copy or replace an open file.
/// - The swap file is always flushed to storage before the rename, so the
///   rename cannot reach storage before the data it names, and a crash at
///   any point leaves the file either unchanged or fully replaced.  A swap
///   file may be left behind, and is discarded by the next call.
/// - If @p durable is true, the swap file is fully flushed (see
///   @ref full_fsync), and the rename is flushed before returning.
///   Otherwise the flush only orders the writes (see @ref barrier_fsync),
///   and a crash may lose the replacement, but never corrupt the file.
/// - If an exception is thrown, the file is unchanged, unless it was thrown
///   while making the replaced file durable.
/// @throw BlockFileError if the file cannot be copied, opened, flushed or
///   replaced, or anything thrown by @p func.
/////////////////////////////////////////////////////////////////////////////
template <class Func>
void Pow2BlockFile::swap_save(const std::filesystem::path& path, bool copy, bool durable, Func&& func) {
    auto swap = swap_path(path);
    std::error_code ec;
    std::filesystem::remove(swap, ec);
    try {
        if (copy) clone_file(path, swap);
        {
            Pow2BlockFile swap_file{swap};
            func(swap_file);
            swap_file.sync(durable);
        }
        replace_file(swap, path, durable);
    } catch (...) {
        std::filesystem::remove(swap, ec);
        throw;
    }
    if (durable) sync_directory(path.parent_path());
}

/////////////////////////////////////////////////////////////////////////////
// detail::Pow2FileState
/////////////////////////////////////////////////////////////////////////////

namespace detail {

inline
void Pow2FileState::detach_file(Pow2FileState* state) noexcept {
    state->close();
    state->m_attached = false;
    if (state->m_live_blocks == 0) delete state;
}

inline
void Pow2FileState::release_block(Pow2FileState* state) noexcept {
    if (--state->m_live_blocks == 0 && !state->m_attached) delete state;
}

inline
void Pow2FileState::open(const std::filesystem::path& path) {
    uint64_t size = m_storage.open(path);
    try {
        if (size == 0) {
            m_storage.resize(header_size);
            m_hdr = Pow2FileHeader{};
            m_hdr.magic   = Pow2FileHeader::magic_value;
            m_hdr.version = Pow2FileHeader::current_version;
            m_hdr.flags   = Pow2FileHeader::defragmented_flag;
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

inline
void Pow2FileState::close() noexcept {
    if (!is_open()) return;
    try { flush_header(); } catch (...) {}
    m_hdr_dirty = false;
    m_storage.close();
}

/////////////////////////////////////////////////////////////////////////////
/// Writes the file header, and modified pages, to storage and waits for
/// them to complete.
/// - On macOS, the drive's cache is also flushed (see @ref full_fsync),
///   unless @p durable is false (see @ref barrier_fsync).
/////////////////////////////////////////////////////////////////////////////
inline
void Pow2FileState::sync(bool durable) {
    if (!is_open()) return;
    flush_header();
    m_storage.sync(durable);
}

/////////////////////////////////////////////////////////////////////////////
/// Checks the structure of the whole file, in time proportional to the
/// number of free blocks:
/// - Every link in each free list is a block of that size in the file.
/// - Each list is acyclic, its length is the free count of its size, and
///   it ends at its tail.
/// @throw BlockFileError describing the first inconsistency found.
/////////////////////////////////////////////////////////////////////////////
inline
void Pow2FileState::validate() const {
    if (!is_open())
        throw BlockFileError("block file is not open");
    check_header();

    for (size_t i = 0; i < list_count; ++i) {
        auto exponent = uint8_t(i + min_exponent);
        uint64_t limit = m_hdr.free_counts[i];
        uint64_t count = 0;
        FilePtr last = null_fptr;
        for (FilePtr curr = m_hdr.free_heads[i]; curr != null_fptr; curr = read_next(curr)) {
            check_block({curr, exponent});
            if (++count > limit)
                corrupt("free list");
            last = curr;
        }
        if (count != limit || last != m_hdr.free_tails[i])
            corrupt("free list");
    }
}

/////////////////////////////////////////////////////////////////////////////
/// Estimates the fragmentation of the file, as the fraction of the space in
/// blocks that is in free blocks: 0 if every block is allocated, or there
/// are no blocks, and 1 if every block is free.
/// - Blocks are never split or coalesced, so a free block can only be reused
///   by an allocation of its own size, and free space is the measure of
///   fragmentation.
/// - It is an estimate, because the free space includes blocks from the
///   last growth of each size, and from carved alignment gaps, which have
///   not yet been allocated, so a small or young file may read as
///   fragmented.  The space lost to rounding requests up to a power of two
///   is not counted, as requested sizes are not stored.
/// - It takes constant time, as the free count of each size is kept.
/// @throw BlockFileError if the file is closed.
/////////////////////////////////////////////////////////////////////////////
inline
double Pow2FileState::fragmentation() const {
    if (!is_open())
        throw BlockFileError("block file is not open");

    uint64_t block_bytes = m_storage.size() - header_size;
    if (block_bytes == 0) return 0.0;

    // The free counts are at most the block counts (see check_header), and
    // the blocks tile the file, so this cannot overflow.
    uint64_t free_bytes = 0;
    for (size_t i = 0; i < list_count; ++i)
        free_bytes += m_hdr.free_counts[i] << (i + min_exponent);
    return double(free_bytes) / double(block_bytes);
}

/////////////////////////////////////////////////////////////////////////////
/// Removes the free blocks at the end of the file, truncating it, and
/// rebuilds each free list in file order.  See
/// @ref Pow2BlockFile::defragment.
/// - The free blocks are sorted by file pointer.  The last block of the file
///   is free exactly when the highest free block ends at the end of the
///   file, as the blocks tile the file.
/////////////////////////////////////////////////////////////////////////////
inline
void Pow2FileState::defragment() {
    validate();

    std::vector<Pow2Addr> free;
    for (size_t i = 0; i < list_count; ++i) {
        auto exponent = uint8_t(i + min_exponent);
        free.reserve(free.size() + m_hdr.free_counts[i]);
        for (FilePtr curr = m_hdr.free_heads[i]; curr != null_fptr; curr = read_next(curr))
            free.push_back({curr, exponent});
    }
    std::sort(free.begin(), free.end(), [] (auto& a, auto& b) { return a.ptr < b.ptr; });

    // Find the free blocks at the end, and truncate them before changing
    // the header, so that the file is unchanged if resizing fails.
    uint64_t end = m_storage.size();
    size_t   keep = free.size();
    while (keep > 0 && free[keep - 1].ptr + free[keep - 1].size() == end)
        end = free[--keep].ptr;
    if (end != m_storage.size())
        m_storage.resize(end);

    auto& hdr = header();
    for (size_t k = keep; k < free.size(); ++k)
        --hdr.block_counts[index_of(free[k].exponent)];
    free.resize(keep);

    hdr.free_heads.fill(null_fptr);
    hdr.free_tails.fill(null_fptr);
    hdr.free_counts.fill(0);
    for (auto block : free)
        push_free(block.ptr, block.ptr, 1, block.exponent);

    hdr.flags |= Pow2FileHeader::defragmented_flag;
}

inline
Pow2Addr Pow2FileState::allocate(uint64_t size) {
    if (!is_open())
        throw BlockFileError("block file is not open");
    unsigned exponent = exponent_for(size);
    size_t i = index_of(exponent);
    if (m_hdr.free_heads[i] == null_fptr)
        grow(exponent);

    Pow2Addr block{m_hdr.free_heads[i], (uint8_t)exponent};
    check_block(block);
    if (m_hdr.free_counts[i] == 0)
        corrupt("free list");
    auto& hdr = header();
    hdr.free_heads[i] = read_next(block.ptr);
    if (hdr.free_heads[i] == null_fptr)
        hdr.free_tails[i] = null_fptr;
    --hdr.free_counts[i];
    return block;
}

/////////////////////////////////////////////////////////////////////////////
/// Appends @p block to the tail of the free list for its size.  This is
/// called by @ref Pow2Block, which owns the block.
/// @throw BlockFileError if the file is closed, @p block is not aligned to
///   its size within the file, or is the head or tail of its free list.
///   Other free blocks, and blocks passed with the wrong size, are not
///   detected.
/////////////////////////////////////////////////////////////////////////////
inline
void Pow2FileState::deallocate(Pow2Addr block) {
    if (!is_open())
        throw BlockFileError("block file is closed");
    check_block(block);
    size_t i = index_of(block.exponent);
    if (block.ptr == m_hdr.free_heads[i] || block.ptr == m_hdr.free_tails[i])
        throw BlockFileError("block is already free: " + std::to_string(block.ptr));

    push_free(block.ptr, block.ptr, 1, block.exponent);
    if (m_hdr.root == block.ptr) {
        auto& hdr = header();
        hdr.root = null_fptr;
        hdr.root_exponent = 0;
    }
}

inline
void Pow2FileState::set_root(Pow2Addr block) {
    if (!block.is_null()) check_block(block);
    auto& hdr = header();
    hdr.root = block.ptr;
    hdr.root_exponent = block.is_null()? 0: block.exponent;
}

/////////////////////////////////////////////////////////////////////////////
/// Returns the file pointer of @p block if it is aligned to its size, and
/// lies within the file after the header, otherwise throws.
/////////////////////////////////////////////////////////////////////////////
inline
FilePtr Pow2FileState::check_block(Pow2Addr block) const {
    if (!is_open())
        throw BlockFileError("block file is closed");
    if (!valid_exponent(block.exponent))
        throw BlockFileError("invalid block size exponent " + std::to_string(block.exponent));
    uint64_t size = block.size();
    uint64_t fsize = m_storage.size();
    if (block.ptr < header_size || (block.ptr & (size - 1)) != 0 || size > fsize || block.ptr > fsize - size)
        throw BlockFileError("invalid block file pointer: " + std::to_string(block.ptr) +
                             " (size " + std::to_string(size) + ")");
    return block.ptr;
}

inline
void Pow2FileState::flush_header() {
    if (!m_hdr_dirty) return;
    m_storage.write(0, &m_hdr, sizeof(m_hdr));
    m_hdr_dirty = false;
}

/////////////////////////////////////////////////////////////////////////////
/// Appends the chain of @p count free blocks from @p first to @p last, whose
/// links before @p last must already be written, to the tail of the free
/// list for 2^@p exponent byte blocks.
/////////////////////////////////////////////////////////////////////////////
inline
void Pow2FileState::push_free(FilePtr first, FilePtr last, uint64_t count, unsigned exponent) {
    size_t i = index_of(exponent);
    write_next(last, null_fptr);
    auto& hdr = header();
    if (hdr.free_tails[i] == null_fptr) hdr.free_heads[i] = first;
    else                                write_next(hdr.free_tails[i], first);
    hdr.free_tails[i] = last;
    hdr.free_counts[i] += count;
}

/////////////////////////////////////////////////////////////////////////////
/// Checks the file header, and the blocks it points to directly, in
/// constant time.  This is done on @ref open.
/////////////////////////////////////////////////////////////////////////////
inline
void Pow2FileState::check_header() const {
    auto& hdr = m_hdr;
    auto path = m_storage.path().string();
    if (hdr.magic != Pow2FileHeader::magic_value)
        throw BlockFileError("not a power-of-two block file (" + path + ")");
    if (hdr.version != Pow2FileHeader::current_version)
        throw BlockFileError("unsupported power-of-two block file version " + std::to_string(hdr.version) +
                             " (" + path + ")");

    // The blocks tile the file after the header, so their sizes sum to the
    // rest of the file.
    auto fsize = m_storage.size();
    if (fsize < header_size)
        throw BlockFileError("invalid block file size (" + path + ")");
    uint64_t remaining = fsize - header_size;
    for (size_t i = 0; i < list_count; ++i) {
        unsigned exponent = unsigned(i + min_exponent);
        if (hdr.block_counts[i] > (remaining >> exponent))
            throw BlockFileError("invalid block file size (" + path + ")");
        remaining -= hdr.block_counts[i] << exponent;
    }
    if (remaining != 0)
        throw BlockFileError("invalid block file size (" + path + ")");

    for (size_t i = 0; i < list_count; ++i) {
        unsigned exponent = unsigned(i + min_exponent);
        FilePtr head = hdr.free_heads[i];
        FilePtr tail = hdr.free_tails[i];
        if ((head == null_fptr) != (tail == null_fptr) ||
            (head == null_fptr) != (hdr.free_counts[i] == 0) ||
            hdr.free_counts[i] > hdr.block_counts[i] ||
            (hdr.free_counts[i] == 1 && head != tail))
            corrupt("free list");
        if (head != null_fptr) {
            check_block({head, (uint8_t)exponent});
            if (read_next(check_block({tail, (uint8_t)exponent})) != null_fptr)
                corrupt("free list");
        }
    }

    if (hdr.root == null_fptr) {
        if (hdr.root_exponent != 0)
            corrupt("root");
    } else {
        check_block(root());
    }
}

inline
void Pow2FileState::corrupt(const char* what) const {
    throw BlockFileError(std::string{"corrupt "} + what + " (" + m_storage.path().string() + ")");
}

/////////////////////////////////////////////////////////////////////////////
/// Extends the file with a run of 2^@p exponent byte blocks, appended to
/// their free list in file order.
/// - The run totals at least the larger of the space already in blocks of
///   that size and @ref min_grow_size (capped at @ref max_grow_size), and at
///   least one block.
/// - The run starts at the next multiple of the block size.  The gap before
///   it is carved into blocks at the largest size each offset is aligned to,
///   which are smaller than the block size, and appended to their own free
///   lists.
/////////////////////////////////////////////////////////////////////////////
inline
void Pow2FileState::grow(unsigned exponent) {
    constexpr uint64_t max = std::numeric_limits<uint64_t>::max();
    size_t   i        = index_of(exponent);
    uint64_t bs       = uint64_t{1} << exponent;
    uint64_t old_size = m_storage.size();
    if (old_size > max - (bs - 1))
        throw BlockFileError("block file too large");
    uint64_t start = (old_size + bs - 1) & ~(bs - 1);

    uint64_t existing  = m_hdr.block_counts[i] > (max >> exponent)? max: m_hdr.block_counts[i] << exponent;
    uint64_t increment = std::clamp(existing, min_grow_size, max_grow_size);
    uint64_t count     = std::max<uint64_t>(1, increment >> exponent);
    if (count > (max - start) >> exponent)
        throw BlockFileError("block file too large");

    m_storage.resize(start + (count << exponent));

    // Carve the alignment gap into smaller blocks.
    auto& hdr = header();
    for (FilePtr off = old_size; off < start;) {
        auto e = (unsigned)std::countr_zero(off);
        push_free(off, off, 1, e);
        ++hdr.block_counts[index_of(e)];
        off += uint64_t{1} << e;
    }

    // Link the run in file order.
    FilePtr last = start + ((count - 1) << exponent);
    for (FilePtr block = start; block < last; block += bs)
        write_next(block, block + bs);
    push_free(start, last, count, exponent);
    hdr.block_counts[i] += count;
}

} // namespace detail
} // namespace nodel::htbl
