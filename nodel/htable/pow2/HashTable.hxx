/// @file
/// An extendible hash table stored in a @ref nodel::htable::Pow2BlockFile:
/// a directory of 2^depth page addresses, indexed by the low bits of the
/// key hash, where each page is a block holding many keys.  The directory
/// doubles, and full pages split, as keys are added, so that a lookup reads
/// the directory and, almost always, one page.
///
/// @b Layout @n
/// @code
///   root block        TableHeader       (fixed, so the root never moves)
///                       magic, version
///                       global_depth      the directory has 2^global_depth entries
///                       page_exponent     pages are 2^page_exponent bytes
///                       directory_exponent
///                       count             number of keys
///                       page_count        number of primary pages
///                       directory         FilePtr of the directory block
///
///   directory block   FilePtr[2^global_depth]
///                       entry i is the page of the keys whose hash ends in i.
///                       A page of local depth d is shared by the 2^(depth-d)
///                       entries that agree in the low d bits.
///
///   page block        PageHeader
///                       overflow          next overflow page, or null
///                       slot_count
///                       heap_start        offset of the lowest key byte
///                       garbage           heap bytes of removed keys
///                       local_depth
///                     Slot[slot_count]    growing up from the header, 16 bytes each
///                       value             the value block's FilePtr, with
///                                         bit (exponent - 1) set
///                       key               key_offset (25 bits), key_size
///                                         (24 bits), key_type (8 bits),
///                                         tag (7 bits)
///                     ...free space...
///                     key heap            growing down from the end of the page:
///                                         the key bytes, or for a key too large
///                                         to store in the page, the FilePtr
///                                         of its own block
/// @endcode
///
/// - Slots hold no hash: it is recomputed from the key when a page splits.
///   Instead, a slot's tag holds the top 7 bits of the hash, so a lookup
///   compares the key bytes of only about 1 in 128 non-matching slots.
/// - A block starts at a multiple of its size, so the low bits of its
///   FilePtr are zero, and the lowest set bit of a slot's value word gives
///   the exponent.
/// - A key is stored in its own block exactly when it is larger than a
///   sixteenth of the page size, so the slot needs no flag for it.
///
/// - A full page is split on its next local depth bit, doubling the
///   directory first if the page's local depth is the global depth.
/// - Keys whose hashes cannot be told apart by splitting (equal hashes, or
///   hashes that agree in so many low bits that the directory would grow far
///   out of proportion to the table) are stored in a chain of overflow pages
///   instead.  With a good hash this only happens for adversarial keys.
/// - Pages never merge, and the directory never shrinks.
///
/// @b License: @n Apache License v2.0
/// @copyright Robert Dunnagan
#pragma once

#include <nodel/htable/Pow2BlockFile.hxx>
#include <nodel/htable/codec.hxx>

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <limits>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace nodel::htable::pow2 {

/// Hashes an entry with 64-bit FNV-1a, which is stable across platforms and
/// processes, as an on-disk hash must be, followed by the MurmurHash3
/// finalizer, so that the low bits, which select the page, depend on every
/// byte of the entry.
inline
uint64_t hash(const Entry& e) {
    uint64_t h = 0xcbf29ce484222325ull;
    auto mix = [&h] (uint8_t c) { h = (h ^ c) * 0x100000001b3ull; };
    mix(e.type);
    for (auto c : e.data) mix((uint8_t)c);
    h ^= h >> 33;
    h *= 0xff51afd7ed558ccdull;
    h ^= h >> 33;
    h *= 0xc4ceb9fe1a85ec53ull;
    h ^= h >> 33;
    return h;
}

/// The signature of the hash function of a @ref HashTable.
using HashFunction = uint64_t (*)(const Entry&);

/////////////////////////////////////////////////////////////////////////////
/// The root block of a @ref HashTable.
/////////////////////////////////////////////////////////////////////////////
struct TableHeader
{
    static constexpr uint32_t magic_value     = 0x32504854;  // "THP2" little-endian
    static constexpr uint32_t current_version = 3;

    uint32_t magic;
    uint32_t version;
    uint8_t  global_depth;        ///< The directory has 2^global_depth entries.
    uint8_t  page_exponent;       ///< Pages are 2^page_exponent bytes.
    uint8_t  directory_exponent;  ///< Size exponent of the directory block.
    uint8_t  reserved[5];
    uint64_t count;               ///< Number of keys.
    uint64_t page_count;          ///< Number of primary (not overflow) pages.
    FilePtr  directory;           ///< The directory block.
};

/////////////////////////////////////////////////////////////////////////////
/// The start of a page of a @ref HashTable, which is followed by its slots.
/////////////////////////////////////////////////////////////////////////////
struct PageHeader
{
    FilePtr  overflow;     ///< The next overflow page, or null.
    uint32_t slot_count;
    uint32_t heap_start;   ///< Offset of the lowest key heap byte in the page.
    uint32_t garbage;      ///< Bytes of the key heap no longer referenced.
    uint8_t  local_depth;  ///< Keys of the page agree in this many low hash bits.
    uint8_t  reserved[3];
};

/////////////////////////////////////////////////////////////////////////////
/// One key of a page of a @ref HashTable, packed into two words (see the
/// file description).
/////////////////////////////////////////////////////////////////////////////
struct Slot
{
    static constexpr unsigned offset_bits   = 25;
    static constexpr unsigned size_bits     = 24;
    static constexpr unsigned type_shift    = offset_bits + size_bits;
    static constexpr unsigned tag_shift     = type_shift + 8;

    uint64_t value;  ///< The value block, owned by the caller (see @ref encode).
    uint64_t key;    ///< key_offset, key_size, key_type and tag.

    static Slot make(Pow2Addr value, uint32_t key_offset, uint32_t key_size, EntryType key_type, uint64_t hash) {
        return {encode(value), key_offset | uint64_t{key_size} << offset_bits | uint64_t{key_type} << type_shift |
                               tag_of(hash) << tag_shift};
    }

    /// The tag of a key with hash @p hash: its top 7 bits.
    static uint64_t tag_of(uint64_t hash) { return hash >> tag_shift; }

    /// The key word bits that must match for a key of @p type, @p size and
    /// hash @p hash (all but key_offset), and the mask that selects them.
    static uint64_t identity(EntryType type, uint64_t size, uint64_t hash) {
        return size << offset_bits | uint64_t{type} << type_shift | tag_of(hash) << tag_shift;
    }
    static constexpr uint64_t identity_mask = ~uint64_t{0} << offset_bits;

    /// The value word of a valid, non-null block address.
    static uint64_t encode(Pow2Addr a) { return a.ptr | (a.size() >> 1); }

    /// The value address, whose exponent is 65 if the slot is corrupt.
    Pow2Addr value_addr() const {
        auto e = (unsigned)std::countr_zero(value) + 1;
        return {value & ~(value & -value), (uint8_t)e};
    }
    void set_value(Pow2Addr a) { value = encode(a); }

    uint32_t  key_offset() const { return (uint32_t)(key & mask(offset_bits)); }
    uint32_t  key_size() const   { return (uint32_t)((key >> offset_bits) & mask(size_bits)); }
    EntryType key_type() const   { return (EntryType)((key >> type_shift) & mask(8)); }

    void set_key_offset(uint32_t offset) { key = (key & ~mask(offset_bits)) | offset; }

  private:
    static constexpr uint64_t mask(unsigned bits) { return (uint64_t{1} << bits) - 1; }
};

static_assert(sizeof(PageHeader) == 24);
static_assert(sizeof(Slot) == 16);

/////////////////////////////////////////////////////////////////////////////
/// An extendible hash table stored in a @ref Pow2BlockFile, mapping key
/// entries to value block addresses (see the file description).
/// - Values are blocks owned by the caller.  The table stores their
///   addresses, and never allocates or deallocates them.
/// - Keys larger than a sixteenth of the page size are stored in their own
///   blocks, which the table owns.  Keys are limited to 8 MiB.
/// - The root block never moves, but every other block may move when keys
///   are added.
/// - Pointers into the file are invalidated by allocation, so they are not
///   held across it.
/// - A failed allocation leaves the table consistent, without the key.
/// - The class is not synchronized.
/////////////////////////////////////////////////////////////////////////////
class HashTable
{
  public:
    static constexpr uint64_t default_page_size = 4096;
    static constexpr uint64_t min_page_size     = 256;
    static constexpr uint64_t max_page_size     = uint64_t{1} << 24;
    static constexpr uint64_t max_key_size      = uint64_t{1} << 23;
    static constexpr unsigned max_depth         = 60;

    static_assert(max_page_size < (uint64_t{1} << Slot::offset_bits));
    static_assert(max_key_size < (uint64_t{1} << Slot::size_bits));

    /// True if @p page_size is a power of two from @ref min_page_size to
    /// @ref max_page_size.
    static bool valid_page_size(uint64_t page_size) {
        return page_size >= min_page_size && page_size <= max_page_size && std::has_single_bit(page_size);
    }

    /////////////////////////////////////////////////////////////////////////
    /// Forward iterator over the (key, value) pairs, in page order.
    /// - The iterator is invalidated by @ref put of a new key, and by
    ///   @ref remove.  The keys it returns refer to the mapped file, and are
    ///   invalidated by any allocation.
    /////////////////////////////////////////////////////////////////////////
    class Iterator
    {
      public:
        using iterator_category = std::forward_iterator_tag;
        using value_type        = std::pair<Entry, Pow2Addr>;
        using difference_type   = std::ptrdiff_t;
        using pointer           = const value_type*;
        using reference         = value_type;

        Iterator() = default;
        Iterator(const HashTable* p_table, uint64_t index) : mp_table{p_table}, m_index{index} { settle(); }

        value_type operator * () const { return {mp_table->key_of(m_page, m_slot), mp_table->value_of(m_page, m_slot)}; }
        Iterator&  operator ++ ()      { ++m_slot; settle(); return *this; }
        Iterator   operator ++ (int)   { auto prev = *this; ++(*this); return prev; }
        bool operator == (const Iterator& other) const {
            return m_index == other.m_index && m_page == other.m_page && m_slot == other.m_slot;
        }

      private:
        /// Moves to the next slot at or after the current position.  Each
        /// page is visited from the lowest directory entry that refers to it.
        void settle();

        const HashTable* mp_table = nullptr;
        uint64_t m_index = 0;
        FilePtr  m_page  = null_fptr;
        uint32_t m_slot  = 0;
    };

    /// Creates an empty hash table in @p file with pages of @p page_size
    /// bytes, and returns the address of its root block.
    /// @throw BlockFileError if @p page_size is not valid (see
    ///   @ref valid_page_size).
    static Pow2Addr create(Pow2BlockFile& file, uint64_t page_size = default_page_size);

    /// Opens the hash table whose root block is @p root.
    /// @param hash_fn The hash function, which must be the one the table was
    ///   filled with.  Other than @ref pow2::hash, this is for testing.
    /// @throw BlockFileError if @p root is not a hash table.
    HashTable(Pow2BlockFile& file, Pow2Addr root, HashFunction hash_fn = &pow2::hash);

    Pow2Addr root() const       { return m_root; }
    uint64_t size() const       { return table().count; }
    bool     empty() const      { return size() == 0; }
    uint64_t page_size() const  { return uint64_t{1} << table().page_exponent; }
    unsigned depth() const      { return table().global_depth; }
    uint64_t page_count() const { return table().page_count; }

    /// The value of @p key, or nullopt if it is not present.
    std::optional<Pow2Addr> get(const Entry& key) const;
    bool contains(const Entry& key) const { return get(key).has_value(); }

    /// Inserts or replaces the value of @p key.  @p key may refer to the
    /// file's block data.
    /// @return The replaced value, or nullopt if the key was inserted.
    /// @throw BlockFileError if the key is larger than @ref max_key_size,
    ///   or @p value is not a valid block address.
    std::optional<Pow2Addr> put(const Entry& key, Pow2Addr value);

    /// Removes @p key.
    /// @return The removed value, or nullopt if the key was not present.
    std::optional<Pow2Addr> remove(const Entry& key);

    /// Deallocates every page, key block, and the directory and root
    /// blocks, after which the object must not be used.  Value blocks are
    /// not deallocated.
    void destroy();

    Iterator begin() const { return {this, 0}; }
    Iterator end() const   { return {this, directory_size()}; }

  private:
    /// A key and value, copied out of the file while pages are rebuilt.
    struct Record
    {
        uint64_t    hash;
        Pow2Addr    value;
        EntryType   key_type;
        uint32_t    key_size;
        bool        external;
        FilePtr     key_block;  ///< The key's own block, if external.
        std::string key_data;   ///< The key bytes, if not external.
    };

    /// The position of a key: its page, the page before it in the overflow
    /// chain (null for a primary page), and its slot.  @c page is null if
    /// the key is not present.
    struct Location
    {
        FilePtr  prev = null_fptr;
        FilePtr  page = null_fptr;
        uint32_t slot = 0;
    };

    TableHeader& table() const       { return *static_cast<TableHeader*>(mp_file->data(m_root)); }
    FilePtr*     directory() const;
    uint64_t     directory_size() const { return uint64_t{1} << table().global_depth; }
    Pow2Addr     page_addr(FilePtr p) const { return {p, table().page_exponent}; }
    PageHeader&  page(FilePtr p) const;
    Slot*        slots(FilePtr p) const { return reinterpret_cast<Slot*>(&page(p) + 1); }
    uint64_t     max_inline_key() const { return page_size() / 16; }
    bool         external(const Slot& s) const { return s.key_size() > max_inline_key(); }

    uint64_t        heap_bytes(const Slot& s) const { return external(s)? sizeof(FilePtr): s.key_size(); }
    static uint64_t heap_bytes(const Record& r)     { return r.external? sizeof(FilePtr): r.key_size; }

    /// The block of a key of @p size bytes stored in its own block, read
    /// from its heap bytes.
    static Pow2Addr key_block(const char* bytes, uint32_t size) {
        FilePtr ptr;
        std::memcpy(&ptr, bytes, sizeof(ptr));
        return {ptr, (uint8_t)Pow2BlockFile::exponent_for(size)};
    }
    const char* heap_of(FilePtr p, const Slot& s) const {
        return reinterpret_cast<const char*>(&page(p)) + s.key_offset();
    }

    Entry    key_of(FilePtr p, uint32_t slot) const;
    Pow2Addr value_of(FilePtr p, uint32_t slot) const;
    Location find(uint64_t h, const Entry& key) const;

    void init_page(FilePtr p, uint8_t local_depth);
    bool append(FilePtr p, const Record& r);
    void compact(FilePtr p);
    void collect(FilePtr p, std::vector<Record>& records) const;

    void place(const Record& r);
    bool can_split(FilePtr p, uint64_t h) const;
    void split(uint64_t index);
    void double_directory();

    void free_block(Pow2Addr addr) { Pow2Block{*mp_file, addr}.reset(); }

    Pow2BlockFile* mp_file;
    Pow2Addr       m_root;
    HashFunction   mp_hash;
};

/////////////////////////////////////////////////////////////////////////////
// HashTable
/////////////////////////////////////////////////////////////////////////////

inline
Pow2Addr HashTable::create(Pow2BlockFile& file, uint64_t page_size) {
    if (!valid_page_size(page_size))
        throw BlockFileError("invalid hash table page size: " + std::to_string(page_size));

    auto root = file.allocate(sizeof(TableHeader));
    auto dir  = file.allocate(sizeof(FilePtr));
    auto page = file.allocate(page_size);

    // No more allocation, so the pointers stay valid.
    auto p_page = static_cast<PageHeader*>(page.data());
    *p_page = PageHeader{null_fptr, 0, (uint32_t)page_size, 0, 0, {}};
    *static_cast<FilePtr*>(dir.data()) = page.get().ptr;

    auto p_hdr = static_cast<TableHeader*>(root.data());
    *p_hdr = TableHeader{TableHeader::magic_value, TableHeader::current_version,
                         0, (uint8_t)std::countr_zero(page_size), dir.get().exponent, {},
                         0, 1, dir.get().ptr};
    page.release();
    dir.release();
    return root.release();
}

inline
HashTable::HashTable(Pow2BlockFile& file, Pow2Addr root, HashFunction hash_fn)
  : mp_file{&file}
  , m_root{root}
  , mp_hash{hash_fn}
{
    if (root.is_null() || root.size() < sizeof(TableHeader))
        throw BlockFileError("not a hash table: " + std::to_string(root.ptr));
    auto& hdr = table();
    if (hdr.magic != TableHeader::magic_value)
        throw BlockFileError("not a hash table: " + std::to_string(root.ptr));
    if (hdr.version != TableHeader::current_version)
        throw BlockFileError("unsupported hash table version " + std::to_string(hdr.version));
    if (hdr.page_exponent >= 64 || !valid_page_size(uint64_t{1} << hdr.page_exponent) ||
        hdr.global_depth > max_depth || hdr.directory_exponent >= 64 ||
        (uint64_t{1} << hdr.directory_exponent) / sizeof(FilePtr) < (uint64_t{1} << hdr.global_depth))
        throw BlockFileError("corrupt hash table header: " + std::to_string(root.ptr));
}

inline
FilePtr* HashTable::directory() const {
    auto& hdr = table();
    return static_cast<FilePtr*>(mp_file->data({hdr.directory, hdr.directory_exponent}));
}

inline
PageHeader& HashTable::page(FilePtr p) const {
    auto& hdr = *static_cast<PageHeader*>(mp_file->data(page_addr(p)));
    auto size = page_size();
    if (hdr.heap_start > size || sizeof(PageHeader) + uint64_t{hdr.slot_count} * sizeof(Slot) > hdr.heap_start)
        throw BlockFileError("corrupt hash table page: " + std::to_string(p));
    return hdr;
}

inline
Entry HashTable::key_of(FilePtr p, uint32_t slot) const {
    auto& hdr = page(p);
    auto& s = slots(p)[slot];
    auto n = heap_bytes(s);
    auto offset = s.key_offset();
    if (offset < hdr.heap_start || offset > page_size() || n > page_size() - offset)
        throw BlockFileError("corrupt hash table slot: " + std::to_string(p));
    auto bytes = reinterpret_cast<const char*>(&hdr) + offset;
    if (!external(s))
        return {s.key_type(), {bytes, s.key_size()}};

    auto data = static_cast<const char*>(mp_file->data(key_block(bytes, s.key_size())));
    return {s.key_type(), {data, s.key_size()}};
}

inline
Pow2Addr HashTable::value_of(FilePtr p, uint32_t slot) const {
    auto addr = slots(p)[slot].value_addr();
    if (!Pow2BlockFile::valid_exponent(addr.exponent))
        throw BlockFileError("corrupt hash table slot: " + std::to_string(p));
    return addr;
}

inline
HashTable::Location HashTable::find(uint64_t h, const Entry& key) const {
    if (key.data.size() > max_key_size) return {};
    auto id = Slot::identity(key.type, key.data.size(), h);
    FilePtr prev = null_fptr;
    for (FilePtr p = directory()[h & (directory_size() - 1)]; p != null_fptr; prev = p, p = page(p).overflow) {
        auto  n = page(p).slot_count;
        auto* s = slots(p);
        for (uint32_t i = 0; i < n; ++i) {
            if ((s[i].key & Slot::identity_mask) == id && key_of(p, i).data == key.data)
                return {prev, p, i};
        }
    }
    return {};
}

inline
std::optional<Pow2Addr> HashTable::get(const Entry& key) const {
    auto loc = find(mp_hash(key), key);
    if (loc.page == null_fptr) return std::nullopt;
    return value_of(loc.page, loc.slot);
}

inline
std::optional<Pow2Addr> HashTable::put(const Entry& key, Pow2Addr value) {
    if (key.data.size() > max_key_size)
        throw BlockFileError("hash table key too large: " + std::to_string(key.data.size()));
    if (value.is_null() || !Pow2BlockFile::valid_exponent(value.exponent) || value.ptr % value.size() != 0)
        throw BlockFileError("invalid hash table value: " + std::to_string(value.ptr));

    auto h = mp_hash(key);
    auto loc = find(h, key);
    if (loc.page != null_fptr) {
        auto old = value_of(loc.page, loc.slot);
        slots(loc.page)[loc.slot].set_value(value);
        return old;
    }

    // Copy the key, which may refer to the file, before allocation remaps it.
    Record r{h, value, key.type, (uint32_t)key.data.size(), false, null_fptr, std::string{key.data}};
    Pow2Block block;
    if (r.key_size > max_inline_key()) {
        block = mp_file->allocate(r.key_size);
        std::memcpy(block.data(), r.key_data.data(), r.key_size);
        r.external  = true;
        r.key_block = block.get().ptr;
        r.key_data.clear();
    }

    place(r);
    block.release();
    ++table().count;
    return std::nullopt;
}

inline
std::optional<Pow2Addr> HashTable::remove(const Entry& key) {
    auto loc = find(mp_hash(key), key);
    if (loc.page == null_fptr) return std::nullopt;

    auto  p     = loc.page;
    auto& hdr   = page(p);
    auto* s     = slots(p);
    auto  value = value_of(p, loc.slot);

    Pow2Addr old_block;
    if (external(s[loc.slot]))
        old_block = key_block(heap_of(p, s[loc.slot]), s[loc.slot].key_size());

    hdr.garbage += (uint32_t)heap_bytes(s[loc.slot]);
    s[loc.slot] = s[--hdr.slot_count];
    if (hdr.slot_count == 0) {
        hdr.heap_start = (uint32_t)page_size();
        hdr.garbage = 0;
        if (loc.prev != null_fptr) {  // unlink an empty overflow page
            page(loc.prev).overflow = hdr.overflow;
            free_block(page_addr(p));
        }
    }

    --table().count;
    if (!old_block.is_null()) free_block(old_block);
    return value;
}

inline
void HashTable::destroy() {
    // Find the primary pages before freeing any, since freeing overwrites
    // the start of a block.
    std::vector<FilePtr> primaries;
    auto n = directory_size();
    for (uint64_t i = 0; i < n; ++i) {
        auto p = directory()[i];
        if ((i >> page(p).local_depth) == 0)
            primaries.push_back(p);
    }

    for (auto p : primaries) {
        while (p != null_fptr) {
            auto& hdr = page(p);
            auto  next = hdr.overflow;
            for (uint32_t i = 0; i < hdr.slot_count; ++i) {
                auto& s = slots(p)[i];
                if (external(s))
                    free_block(key_block(heap_of(p, s), s.key_size()));
            }
            free_block(page_addr(p));
            p = next;
        }
    }

    auto& hdr = table();
    free_block({hdr.directory, hdr.directory_exponent});
    free_block(std::exchange(m_root, Pow2Addr{}));
}

/// Makes @p p an empty page.
inline
void HashTable::init_page(FilePtr p, uint8_t local_depth) {
    auto& hdr = *static_cast<PageHeader*>(mp_file->data(page_addr(p)));
    hdr = PageHeader{null_fptr, 0, (uint32_t)page_size(), 0, local_depth, {}};
}

/// Adds @p r to page @p p, compacting its key heap if that makes room.
/// @return False if it does not fit.
inline
bool HashTable::append(FilePtr p, const Record& r) {
    auto need = sizeof(Slot) + heap_bytes(r);
    {
        auto& hdr = page(p);
        auto slots_end = sizeof(PageHeader) + uint64_t{hdr.slot_count} * sizeof(Slot);
        if (slots_end + need > hdr.heap_start) {
            if (slots_end + need > uint64_t{hdr.heap_start} + hdr.garbage) return false;
            compact(p);
        }
    }

    auto& hdr = page(p);
    hdr.heap_start -= (uint32_t)heap_bytes(r);
    auto bytes = reinterpret_cast<char*>(&hdr) + hdr.heap_start;
    if (r.external)          std::memcpy(bytes, &r.key_block, sizeof(FilePtr));
    else if (r.key_size > 0) std::memcpy(bytes, r.key_data.data(), r.key_size);
    slots(p)[hdr.slot_count++] = Slot::make(r.value, hdr.heap_start, r.key_size, r.key_type, r.hash);
    return true;
}

/// Packs the live key heap bytes of page @p p against the end of the page.
inline
void HashTable::compact(FilePtr p) {
    auto size = page_size();
    auto base = reinterpret_cast<char*>(&page(p));
    std::vector<char> copy(base, base + size);

    auto& hdr  = page(p);
    auto* s    = slots(p);
    uint64_t heap = size;
    for (uint32_t i = 0; i < hdr.slot_count; ++i) {
        auto n = heap_bytes(s[i]);
        heap -= n;
        std::memcpy(base + heap, copy.data() + s[i].key_offset(), n);
        s[i].set_key_offset((uint32_t)heap);
    }
    hdr.heap_start = (uint32_t)heap;
    hdr.garbage = 0;
}

/// Appends the records of page @p p to @p records.
inline
void HashTable::collect(FilePtr p, std::vector<Record>& records) const {
    auto& hdr = page(p);
    for (uint32_t i = 0; i < hdr.slot_count; ++i) {
        auto& s = slots(p)[i];
        auto key = key_of(p, i);
        Record r{mp_hash(key), value_of(p, i), s.key_type(), s.key_size(), external(s), null_fptr, {}};
        if (r.external) r.key_block = key_block(heap_of(p, s), s.key_size()).ptr;
        else            r.key_data.assign(key.data);
        records.push_back(std::move(r));
    }
}

/// Stores @p r in its page, splitting pages, or adding an overflow page,
/// until it fits.
inline
void HashTable::place(const Record& r) {
    for (;;) {
        auto index = r.hash & (directory_size() - 1);
        auto p = directory()[index];
        if (append(p, r)) return;
        if (can_split(p, r.hash)) {
            split(index);
            continue;
        }

        auto last = p;
        for (auto q = page(p).overflow; q != null_fptr; q = page(q).overflow) {
            if (append(q, r)) return;
            last = q;
        }
        auto block = mp_file->allocate(page_size());
        auto q = block.release().ptr;
        init_page(q, page(p).local_depth);
        page(last).overflow = q;
        append(q, r);
        return;
    }
}

/// True if splitting the full page @p p, perhaps repeatedly, would separate
/// some of its keys from a new key with hash @p h, without the directory
/// growing beyond @ref max_depth, or far beyond the number of pages.
inline
bool HashTable::can_split(FilePtr p, uint64_t h) const {
    unsigned local = page(p).local_depth;
    uint64_t diff = 0;
    for (auto q = p; q != null_fptr; q = page(q).overflow) {
        auto n = page(q).slot_count;
        for (uint32_t i = 0; i < n; ++i)
            diff |= mp_hash(key_of(q, i)) ^ h;
    }
    diff >>= local;
    if (diff == 0) return false;

    // The depth at which the keys first differ.
    unsigned target = local + (unsigned)std::countr_zero(diff) + 1;
    if (target > max_depth) return false;
    if (target > depth()) {
        constexpr uint64_t free_entries = 4096;  // directory entries allowed regardless of size
        constexpr uint64_t max_ratio    = 64;    // directory entries per page allowed beyond that
        auto pages = page_count();
        auto limit = pages > std::numeric_limits<uint64_t>::max() / max_ratio?
                     std::numeric_limits<uint64_t>::max(): std::max(free_entries, pages * max_ratio);
        if ((uint64_t{1} << target) > limit) return false;
    }
    return true;
}

/// Splits the page of directory entry @p index, with its overflow pages,
/// on its next local depth bit.
/// - Every allocation happens before the table is modified, so failure
///   leaves it unchanged, but perhaps with its directory doubled.
inline
void HashTable::split(uint64_t index) {
    auto p = directory()[index];
    unsigned local = page(p).local_depth;
    if (local == depth()) double_directory();

    std::vector<Record>  records;
    std::vector<FilePtr> spare;  // overflow pages, reused for either half
    for (auto q = p; q != null_fptr; q = page(q).overflow) {
        collect(q, records);
        if (q != p) spare.push_back(q);
    }

    // Count the pages each half needs, filling them in order.
    auto     size = page_size();
    uint64_t pages_needed[2] = {1, 1};
    uint64_t used[2] = {sizeof(PageHeader), sizeof(PageHeader)};
    for (auto& r : records) {
        auto side = (r.hash >> local) & 1;
        auto n = sizeof(Slot) + heap_bytes(r);
        if (used[side] + n > size) {
            ++pages_needed[side];
            used[side] = sizeof(PageHeader);
        }
        used[side] += n;
    }
    auto overflow_needed = pages_needed[0] + pages_needed[1] - 2;

    std::vector<Pow2Block> fresh;
    fresh.push_back(mp_file->allocate(size));
    while (spare.size() + fresh.size() - 1 < overflow_needed)
        fresh.push_back(mp_file->allocate(size));

    // Nothing allocates from here on.
    auto sibling = fresh[0].release().ptr;
    for (size_t i = 1; i < fresh.size(); ++i)
        spare.push_back(fresh[i].release().ptr);

    auto new_depth = (uint8_t)(local + 1);
    init_page(p, new_depth);
    init_page(sibling, new_depth);

    auto* dir  = directory();
    auto  n    = directory_size();
    auto  step = uint64_t{1} << new_depth;
    for (auto j = (index & ((uint64_t{1} << local) - 1)) | (uint64_t{1} << local); j < n; j += step)
        dir[j] = sibling;
    ++table().page_count;

    FilePtr tail[2] = {p, sibling};
    for (auto& r : records) {
        auto side = (r.hash >> local) & 1;
        if (append(tail[side], r)) continue;
        auto q = spare.back();
        spare.pop_back();
        init_page(q, new_depth);
        page(tail[side]).overflow = q;
        tail[side] = q;
        append(q, r);
    }

    for (auto q : spare)
        free_block(page_addr(q));
}

/// Doubles the directory, so that each page is referred to by twice as many
/// entries.
inline
void HashTable::double_directory() {
    auto n = directory_size();
    auto block = mp_file->allocate(2 * n * sizeof(FilePtr));
    auto p_new = static_cast<FilePtr*>(block.data());
    auto p_old = directory();
    std::memcpy(p_new, p_old, n * sizeof(FilePtr));
    std::memcpy(p_new + n, p_old, n * sizeof(FilePtr));

    auto& hdr = table();
    Pow2Addr old{hdr.directory, hdr.directory_exponent};
    auto addr = block.release();
    hdr.directory = addr.ptr;
    hdr.directory_exponent = addr.exponent;
    ++hdr.global_depth;
    free_block(old);
}

/////////////////////////////////////////////////////////////////////////////
// HashTable::Iterator
/////////////////////////////////////////////////////////////////////////////

inline
void HashTable::Iterator::settle() {
    auto n = mp_table->directory_size();
    while (m_index < n) {
        if (m_page == null_fptr) {
            auto p = mp_table->directory()[m_index];
            if ((m_index >> mp_table->page(p).local_depth) != 0) {  // visited at a lower index
                ++m_index;
                continue;
            }
            m_page = p;
            m_slot = 0;
        }
        if (m_slot < mp_table->page(m_page).slot_count) return;
        m_page = mp_table->page(m_page).overflow;
        m_slot = 0;
        if (m_page == null_fptr) ++m_index;
    }
}

} // namespace nodel::htable::pow2
