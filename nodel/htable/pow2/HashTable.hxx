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
///                     Slot[slot_count]    growing up from the header
///                       hash, value, key_offset, key_size,
///                       value_exponent, key_type, external
///                     ...free space...
///                     key heap            growing down from the end of the page:
///                                         the key bytes, or for a key too large
///                                         to store in the page, the FilePtr of
///                                         its own block
/// @endcode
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
    static constexpr uint32_t current_version = 1;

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
/// One key of a page of a @ref HashTable.
/////////////////////////////////////////////////////////////////////////////
struct Slot
{
    uint64_t  hash;
    FilePtr   value;           ///< The value block, owned by the caller.
    uint32_t  key_offset;      ///< Offset of the key's heap bytes in the page.
    uint32_t  key_size;
    uint8_t   value_exponent;
    EntryType key_type;
    uint8_t   external;        ///< The heap holds the FilePtr of the key's own block.
    uint8_t   reserved[5];
};

static_assert(sizeof(PageHeader) == 24);
static_assert(sizeof(Slot) == 32);

/////////////////////////////////////////////////////////////////////////////
/// An extendible hash table stored in a @ref Pow2BlockFile, mapping key
/// entries to value block addresses (see the file description).
/// - Values are blocks owned by the caller.  The table stores their
///   addresses, and never allocates or deallocates them.
/// - Keys larger than a sixteenth of the page size are stored in their own
///   blocks, which the table owns.  Keys are limited to 4 GiB.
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
    static constexpr uint64_t max_key_size      = std::numeric_limits<uint32_t>::max();
    static constexpr unsigned max_depth         = 60;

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
    /// @throw BlockFileError if the key is larger than @ref max_key_size.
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

    static uint64_t heap_bytes(const Slot& s)   { return s.external? sizeof(FilePtr): s.key_size; }
    static uint64_t heap_bytes(const Record& r) { return r.external? sizeof(FilePtr): r.key_size; }
    static Pow2Addr key_block_addr(FilePtr ptr, uint32_t size) {
        return {ptr, (uint8_t)Pow2BlockFile::exponent_for(size)};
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
    if (s.key_offset < hdr.heap_start || n > page_size() - s.key_offset)
        throw BlockFileError("corrupt hash table slot: " + std::to_string(p));
    auto bytes = reinterpret_cast<const char*>(&hdr) + s.key_offset;
    if (!s.external)
        return {s.key_type, {bytes, s.key_size}};

    FilePtr key_block;
    std::memcpy(&key_block, bytes, sizeof(key_block));
    auto data = static_cast<const char*>(mp_file->data(key_block_addr(key_block, s.key_size)));
    return {s.key_type, {data, s.key_size}};
}

inline
Pow2Addr HashTable::value_of(FilePtr p, uint32_t slot) const {
    auto& s = slots(p)[slot];
    return {s.value, s.value_exponent};
}

inline
HashTable::Location HashTable::find(uint64_t h, const Entry& key) const {
    FilePtr prev = null_fptr;
    for (FilePtr p = directory()[h & (directory_size() - 1)]; p != null_fptr; prev = p, p = page(p).overflow) {
        auto  n = page(p).slot_count;
        auto* s = slots(p);
        for (uint32_t i = 0; i < n; ++i) {
            if (s[i].hash == h && s[i].key_type == key.type && s[i].key_size == key.data.size() &&
                key_of(p, i).data == key.data)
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

    auto h = mp_hash(key);
    auto loc = find(h, key);
    if (loc.page != null_fptr) {
        auto& s = slots(loc.page)[loc.slot];
        Pow2Addr old{s.value, s.value_exponent};
        s.value = value.ptr;
        s.value_exponent = value.exponent;
        return old;
    }

    // Copy the key, which may refer to the file, before allocation remaps it.
    Record r{h, value, key.type, (uint32_t)key.data.size(), false, null_fptr, std::string{key.data}};
    Pow2Block key_block;
    if (r.key_size > max_inline_key()) {
        key_block = mp_file->allocate(r.key_size);
        std::memcpy(key_block.data(), r.key_data.data(), r.key_size);
        r.external  = true;
        r.key_block = key_block.get().ptr;
        r.key_data.clear();
    }

    place(r);
    key_block.release();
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

    Pow2Addr key_block;
    if (s[loc.slot].external) {
        FilePtr ptr;
        std::memcpy(&ptr, reinterpret_cast<const char*>(&hdr) + s[loc.slot].key_offset, sizeof(ptr));
        key_block = key_block_addr(ptr, s[loc.slot].key_size);
    }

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
    if (!key_block.is_null()) free_block(key_block);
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
                if (!s.external) continue;
                FilePtr ptr;
                std::memcpy(&ptr, reinterpret_cast<const char*>(&hdr) + s.key_offset, sizeof(ptr));
                free_block(key_block_addr(ptr, s.key_size));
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
    if (r.external)            std::memcpy(bytes, &r.key_block, sizeof(FilePtr));
    else if (r.key_size > 0)   std::memcpy(bytes, r.key_data.data(), r.key_size);
    slots(p)[hdr.slot_count++] = Slot{r.hash, r.value.ptr, hdr.heap_start, r.key_size,
                                      r.value.exponent, r.key_type, (uint8_t)r.external, {}};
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
        std::memcpy(base + heap, copy.data() + s[i].key_offset, n);
        s[i].key_offset = (uint32_t)heap;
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
        auto bytes = reinterpret_cast<const char*>(&hdr) + s.key_offset;
        Record r{s.hash, {s.value, s.value_exponent}, s.key_type, s.key_size, s.external != 0, null_fptr, {}};
        if (r.external) std::memcpy(&r.key_block, bytes, sizeof(FilePtr));
        else            r.key_data.assign(bytes, s.key_size);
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
        auto  n = page(q).slot_count;
        auto* s = slots(q);
        for (uint32_t i = 0; i < n; ++i)
            diff |= s[i].hash ^ h;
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
