/// @file
/// A hash table stored in a @ref nodel::htable::Pow2BlockFile, with a fixed
/// number of hash entries, each the head of a singly-linked list of buckets.
///
/// @b Layout @n
/// @code
///   root block      TableHeader
///                     magic, version
///                     entry_count       number of hash entries
///                     count             number of keys
///                   heads[entry_count]  Pow2Addr of the first bucket, or null
///
///   bucket block    BucketHeader
///                     next              Pow2Addr of the next bucket, or null
///                     value             Pow2Addr of the caller's value block
///                     key_size
///                     key_type
///                   key bytes
///
///   heads[i] -> (k1, v1) -> (k2, v2) -> ... -> null
/// @endcode
///
/// @b License: @n Apache License v2.0
/// @copyright Robert Dunnagan
#pragma once

#include <nodel/htable/Pow2BlockFile.hxx>
#include <nodel/htable/codec.hxx>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <optional>
#include <string>
#include <utility>

namespace nodel::htable::pow2 {

/// Hashes an entry with 64-bit FNV-1a, which is stable across platforms and
/// processes, as an on-disk hash must be.
inline
uint64_t hash(const Entry& e) {
    uint64_t h = 0xcbf29ce484222325ull;
    auto mix = [&h] (uint8_t c) { h = (h ^ c) * 0x100000001b3ull; };
    mix(e.type);
    for (auto c : e.data) mix((uint8_t)c);
    return h;
}

/////////////////////////////////////////////////////////////////////////////
/// The start of the root block of a @ref HashTable, which is followed by
/// @c entry_count bucket list heads.
/////////////////////////////////////////////////////////////////////////////
struct TableHeader
{
    static constexpr uint32_t magic_value     = 0x32504854;  // "THP2" little-endian
    static constexpr uint32_t current_version = 0;

    uint32_t magic;
    uint32_t version;
    uint64_t entry_count;  ///< Number of hash entries.
    uint64_t count;        ///< Number of keys.
};

/////////////////////////////////////////////////////////////////////////////
/// The start of a bucket block, which is followed by @c key_size key bytes.
/////////////////////////////////////////////////////////////////////////////
struct BucketHeader
{
    Pow2Addr  next;      ///< Next bucket of the same hash entry, or null.
    Pow2Addr  value;     ///< The value, a block owned by the caller.
    uint64_t  key_size;
    EntryType key_type;
};

/////////////////////////////////////////////////////////////////////////////
/// A hash table stored in a @ref Pow2BlockFile, mapping key entries to
/// value block addresses.
/// - The number of hash entries is fixed when the table is created.  Each
///   is the head of a singly-linked list of buckets, each bucket a block
///   holding one key and its value address.  New keys are inserted at the
///   head of their list.
/// - Values are blocks owned by the caller.  The table stores their
///   addresses, and never allocates or deallocates them.
/// - Pointers into the file are invalidated by allocation, so they are not
///   held across it.
/// - The class is not synchronized.
/////////////////////////////////////////////////////////////////////////////
class HashTable
{
  public:
    /////////////////////////////////////////////////////////////////////////
    /// Forward iterator over the (key, value) pairs, in hash entry order.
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

        value_type operator * () const { return {mp_table->key_of(m_curr), mp_table->bucket(m_curr).value}; }
        Iterator&  operator ++ ();
        Iterator   operator ++ (int) { auto prev = *this; ++(*this); return prev; }
        bool operator == (const Iterator& other) const { return m_index == other.m_index && m_curr == other.m_curr; }

      private:
        /// Moves to the first bucket at or after hash entry @c m_index, if
        /// @c m_curr is null.
        void settle();

        const HashTable* mp_table = nullptr;
        uint64_t m_index = 0;
        Pow2Addr m_curr;
    };

    /// Creates an empty hash table in @p file with @p entry_count hash
    /// entries, and returns the address of its root block.
    /// @throw BlockFileError if @p entry_count is zero or too large.
    static Pow2Addr create(Pow2BlockFile& file, uint64_t entry_count);

    /// Opens the hash table whose root block is @p root.
    /// @throw BlockFileError if @p root is not a hash table.
    HashTable(Pow2BlockFile& file, Pow2Addr root);

    Pow2Addr root() const        { return m_root; }
    uint64_t size() const        { return table().count; }
    bool     empty() const       { return size() == 0; }
    uint64_t entry_count() const { return table().entry_count; }

    /// The value of @p key, or nullopt if it is not present.
    std::optional<Pow2Addr> get(const Entry& key) const;
    bool contains(const Entry& key) const { return get(key).has_value(); }

    /// Inserts or replaces the value of @p key.  @p key may refer to the
    /// file's block data.
    /// @return The replaced value, or nullopt if the key was inserted.
    std::optional<Pow2Addr> put(const Entry& key, Pow2Addr value);

    /// Removes @p key.
    /// @return The removed value, or nullopt if the key was not present.
    std::optional<Pow2Addr> remove(const Entry& key);

    /// Deallocates every bucket, and the root block, after which the object
    /// must not be used.  Value blocks are not deallocated.
    void destroy();

    Iterator begin() const { return {this, 0}; }
    Iterator end() const   { return {this, entry_count()}; }

  private:
    /// A position in a bucket list: @c curr is the bucket, or null at the
    /// end, and @c prev is the bucket before it, or null at the head.
    struct Cursor
    {
        Pow2Addr prev;
        Pow2Addr curr;
    };

    TableHeader&  table() const              { return *static_cast<TableHeader*>(mp_file->data(m_root)); }
    Pow2Addr*     heads() const              { return reinterpret_cast<Pow2Addr*>(&table() + 1); }
    BucketHeader& bucket(Pow2Addr b) const   { return *static_cast<BucketHeader*>(mp_file->data(b)); }
    Entry         key_of(Pow2Addr b) const;
    uint64_t      index_of(const Entry& key) const { return hash(key) % entry_count(); }

    Cursor find(uint64_t index, const Entry& key) const;

    Pow2BlockFile* mp_file;
    Pow2Addr       m_root;
};

/////////////////////////////////////////////////////////////////////////////
// HashTable
/////////////////////////////////////////////////////////////////////////////

inline
Pow2Addr HashTable::create(Pow2BlockFile& file, uint64_t entry_count) {
    if (entry_count == 0 || entry_count > (Pow2BlockFile::max_size - sizeof(TableHeader)) / sizeof(Pow2Addr))
        throw BlockFileError("invalid hash table entry count: " + std::to_string(entry_count));

    auto block = file.allocate(sizeof(TableHeader) + entry_count * sizeof(Pow2Addr));
    auto p_hdr = static_cast<TableHeader*>(block.data());
    *p_hdr = TableHeader{TableHeader::magic_value, TableHeader::current_version, entry_count, 0};
    auto p_heads = reinterpret_cast<Pow2Addr*>(p_hdr + 1);
    for (uint64_t i = 0; i < entry_count; ++i)
        p_heads[i] = Pow2Addr{};
    return block.release();
}

inline
HashTable::HashTable(Pow2BlockFile& file, Pow2Addr root)
  : mp_file{&file}
  , m_root{root}
{
    if (root.is_null() || root.size() < sizeof(TableHeader))
        throw BlockFileError("not a hash table: " + std::to_string(root.ptr));
    auto& hdr = table();
    if (hdr.magic != TableHeader::magic_value)
        throw BlockFileError("not a hash table: " + std::to_string(root.ptr));
    if (hdr.version != TableHeader::current_version)
        throw BlockFileError("unsupported hash table version " + std::to_string(hdr.version));
    if (hdr.entry_count == 0 || hdr.entry_count > (root.size() - sizeof(TableHeader)) / sizeof(Pow2Addr))
        throw BlockFileError("corrupt hash table header: " + std::to_string(root.ptr));
}

inline
Entry HashTable::key_of(Pow2Addr b) const {
    auto& hdr = bucket(b);
    if (hdr.key_size > b.size() - sizeof(BucketHeader))
        throw BlockFileError("corrupt hash table bucket: " + std::to_string(b.ptr));
    return {hdr.key_type, {reinterpret_cast<const char*>(&hdr + 1), (size_t)hdr.key_size}};
}

inline
HashTable::Cursor HashTable::find(uint64_t index, const Entry& key) const {
    Cursor c{Pow2Addr{}, heads()[index]};
    while (!c.curr.is_null() && key_of(c.curr) != key) {
        c.prev = c.curr;
        c.curr = bucket(c.curr).next;
    }
    return c;
}

inline
std::optional<Pow2Addr> HashTable::get(const Entry& key) const {
    auto c = find(index_of(key), key);
    if (c.curr.is_null()) return std::nullopt;
    return bucket(c.curr).value;
}

inline
std::optional<Pow2Addr> HashTable::put(const Entry& key, Pow2Addr value) {
    auto index = index_of(key);
    auto c = find(index, key);
    if (!c.curr.is_null()) {
        auto& b = bucket(c.curr);
        return std::exchange(b.value, value);
    }

    // Copy the key, which may refer to the file, before allocation remaps it.
    EntryType   key_type = key.type;
    std::string key_data{key.data};

    auto block = mp_file->allocate(sizeof(BucketHeader) + key_data.size());
    auto p_hdr = static_cast<BucketHeader*>(block.data());
    *p_hdr = BucketHeader{heads()[index], value, key_data.size(), key_type};
    if (!key_data.empty())
        std::memcpy(p_hdr + 1, key_data.data(), key_data.size());

    heads()[index] = block.release();
    ++table().count;
    return std::nullopt;
}

inline
std::optional<Pow2Addr> HashTable::remove(const Entry& key) {
    auto index = index_of(key);
    auto c = find(index, key);
    if (c.curr.is_null()) return std::nullopt;

    auto& b = bucket(c.curr);
    auto value = b.value;
    if (c.prev.is_null()) heads()[index] = b.next;
    else                  bucket(c.prev).next = b.next;

    Pow2Block{*mp_file, c.curr}.reset();
    --table().count;
    return value;
}

inline
void HashTable::destroy() {
    auto n = entry_count();
    for (uint64_t i = 0; i < n; ++i) {
        auto curr = heads()[i];
        while (!curr.is_null()) {
            auto next = bucket(curr).next;
            Pow2Block{*mp_file, curr}.reset();
            curr = next;
        }
    }
    Pow2Block{*mp_file, std::exchange(m_root, Pow2Addr{})}.reset();
}

/////////////////////////////////////////////////////////////////////////////
// HashTable::Iterator
/////////////////////////////////////////////////////////////////////////////

inline
HashTable::Iterator& HashTable::Iterator::operator ++ () {
    m_curr = mp_table->bucket(m_curr).next;
    if (m_curr.is_null()) {
        ++m_index;
        settle();
    }
    return *this;
}

inline
void HashTable::Iterator::settle() {
    if (!m_curr.is_null()) return;
    auto n = mp_table->entry_count();
    for (; m_index < n; ++m_index) {
        m_curr = mp_table->heads()[m_index];
        if (!m_curr.is_null()) return;
    }
}

} // namespace nodel::htable::pow2
