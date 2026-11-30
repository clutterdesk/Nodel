/// @b License: @n Apache License v2.0
/// @copyright Robert Dunnagan
#pragma once

#include <nodel/htable/block.hxx>
#include <nodel/htable/codec.hxx>

#include <algorithm>
#include <bit>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace nodel::htable {

/////////////////////////////////////////////////////////////////////////////
/// Encoding of an entry, which is a header followed by the entry data.
/// - Byte 0 is the type.
/// - Bytes 1-3 are a little-endian 24-bit word.  If its low bit is clear,
///   the remaining 23 bits are the size, and the header is 4 bytes.
/// - If the low bit is set, bytes 1-7 are a little-endian 56-bit word, whose
///   upper 55 bits are the size, and the header is 8 bytes.
/// - Entries are packed, so they are not aligned.
/////////////////////////////////////////////////////////////////////////////
namespace entry {

constexpr uint64_t max_short_size    = (uint64_t{1} << 23) - 1;
constexpr uint64_t max_size          = (uint64_t{1} << 55) - 1;
constexpr size_t   short_header_size = 4;
constexpr size_t   long_header_size  = 8;

constexpr size_t   header_size(uint64_t size)  { return size <= max_short_size? short_header_size: long_header_size; }
inline    uint64_t encoded_size(const Entry& e) { return header_size(e.data.size()) + e.data.size(); }

/// Writes the header of an entry, and returns its size.
inline
size_t write_header(char* p, EntryType type, uint64_t size) {
    auto n = header_size(size);
    uint64_t word = (size << 1) | (n == long_header_size? 1: 0);
    p[0] = (char)type;
    for (size_t i = 1; i < n; ++i, word >>= 8)
        p[i] = (char)(word & 0xff);
    return n;
}

/// Writes an entry, and returns its encoded size.
inline
uint64_t write(char* p, const Entry& e) {
    auto n = write_header(p, e.type, e.data.size());
    if (!e.data.empty()) std::memcpy(p + n, e.data.data(), e.data.size());
    return n + e.data.size();
}

/// Reads the entry at @p p, which is followed by at least @p avail bytes of
/// the containing buffer, and sets @p length to its encoded size.
/// @throw BlockFileError if the entry extends beyond the buffer.
inline
Entry read(const char* p, uint64_t avail, uint64_t& length) {
    auto b = reinterpret_cast<const uint8_t*>(p);
    if (avail < short_header_size)
        throw BlockFileError("corrupt hash table entry");
    size_t n = (b[1] & 1)? long_header_size: short_header_size;
    if (avail < n)
        throw BlockFileError("corrupt hash table entry");

    uint64_t word = 0;
    for (size_t i = n - 1; i >= 1; --i)
        word = (word << 8) | b[i];
    uint64_t size = word >> 1;
    if (size > avail - n)
        throw BlockFileError("corrupt hash table entry");

    length = n + size;
    return {b[0], {p + n, (size_t)size}};
}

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

} // namespace entry

/////////////////////////////////////////////////////////////////////////////
/// The root block of a hash table.
/////////////////////////////////////////////////////////////////////////////
struct TableHeader
{
    static constexpr uint32_t magic_value     = 0x4c425448;  // "HTBL" little-endian
    static constexpr uint32_t current_version = 1;

    uint32_t magic;
    uint32_t version;
    uint64_t count;         ///< Number of keys.
    uint64_t bucket_count;  ///< Number of buckets, a power of two.
    FilePtr  buckets;       ///< Block holding @c bucket_count bucket file pointers.
};

/////////////////////////////////////////////////////////////////////////////
/// The start of a bucket block, which is followed by @c used bytes of
/// packed key and value entries.
/////////////////////////////////////////////////////////////////////////////
struct BucketHeader
{
    uint64_t used;
};

/////////////////////////////////////////////////////////////////////////////
/// A hash table stored in a @ref BlockFile, mapping key entries to value
/// entries.
/// - The table is identified by the file pointer of its root block, which
///   holds a @ref TableHeader.  The root block points to the bucket array,
///   a block of file pointers, one per bucket.
/// - Each non-empty bucket is a block holding a @ref BucketHeader followed
///   by the bucket's key / value entry pairs, packed back to back.  An empty
///   bucket has a null file pointer, and has no block.
/// - A bucket that runs out of space is moved to a block of twice the
///   capacity.  A bucket whose last pair is removed is deallocated.
/// - When the number of keys exceeds @ref max_load times the number of
///   buckets, the number of buckets is doubled and every pair is rehashed.
/// - The class is not synchronized.
/// @tparam SizeBytes The block size width of the @ref BlockFile: 2, 4 or 8.
///   Every block of the table must fit in BlockFile::max_alloc_size, which
///   limits the size of a bucket, and so of a key / value pair, and the
///   number of buckets.  With 2-byte sizes, a bucket is less than 512 KiB,
///   and there are at most 32,768 buckets, so a table holds about 65,536
///   keys before a rehash fails.  Exceeding a limit throws BlockFileError.
/////////////////////////////////////////////////////////////////////////////
template <size_t SizeBytes = 8>
class HashTable
{
  public:
    static constexpr uint64_t min_bucket_count    = 16;
    static constexpr uint64_t max_load            = 2;   ///< Average pairs per bucket.
    static constexpr uint64_t min_bucket_capacity = 64;

    /////////////////////////////////////////////////////////////////////////
    /// Forward iterator over the key / value pairs, in bucket order.
    /// - The iterator, and the entries it returns, are invalidated by any
    ///   modification of the file.
    /////////////////////////////////////////////////////////////////////////
    class Iterator
    {
      public:
        using iterator_category = std::forward_iterator_tag;
        using value_type        = std::pair<Entry, Entry>;
        using difference_type   = std::ptrdiff_t;
        using pointer           = const value_type*;
        using reference         = value_type;

        Iterator() = default;
        Iterator(const HashTable* p_table, uint64_t slot) : mp_table{p_table}, m_slot{slot} { settle(); }

        value_type operator * () const;
        Iterator&  operator ++ ();
        Iterator   operator ++ (int) { auto prev = *this; ++(*this); return prev; }
        bool operator == (const Iterator& other) const { return m_slot == other.m_slot && m_offset == other.m_offset; }

      private:
        void settle();

        const HashTable* mp_table = nullptr;
        uint64_t m_slot   = 0;
        uint64_t m_offset = 0;
    };

    /// Creates an empty hash table in @p file, with at least @p bucket_count
    /// buckets, and returns the file pointer of its root block.
    static FilePtr create(BlockFile<SizeBytes>& file, uint64_t bucket_count = min_bucket_count);

    /// Opens the hash table whose root block is @p root.
    HashTable(BlockFile<SizeBytes>& file, FilePtr root);

    FilePtr  root() const         { return m_root; }
    uint64_t size() const         { return table().count; }
    bool     empty() const        { return size() == 0; }
    uint64_t bucket_count() const { return table().bucket_count; }

    std::optional<Entry> get(const Entry& key) const;
    bool contains(const Entry& key) const { return get(key).has_value(); }

    /// Inserts or replaces the value of @p key.
    /// - @p key and @p value may refer to the mapped file.
    /// @return True if the key was inserted, false if it was replaced.
    bool put(const Entry& key, const Entry& value);

    /// Removes @p key.
    /// @return True if the key was removed, false if it was not present.
    bool remove(const Entry& key);

    /// Removes every key, and deallocates every bucket block.
    void clear();

    /// Deallocates every block of the table, including the root block, after
    /// which the object must not be used.
    void destroy();

    Iterator begin() const { return {this, 0}; }
    Iterator end() const   { return {this, bucket_count()}; }

  private:
    struct Match
    {
        uint64_t offset;  ///< Offset of the pair from the start of the bucket entries.
        uint64_t length;  ///< Encoded size of the pair.
        Entry    value;
    };

    TableHeader& table() const              { return *static_cast<TableHeader*>(mp_file->data(m_root)); }
    FilePtr*     slots(FilePtr array) const { return static_cast<FilePtr*>(mp_file->data(array)); }
    FilePtr      bucket_at(uint64_t slot) const { return slots(table().buckets)[slot]; }

    BucketHeader& bucket_header(FilePtr bucket) const { return *static_cast<BucketHeader*>(mp_file->data(bucket)); }
    char*         entries(FilePtr bucket) const       { return static_cast<char*>(mp_file->data(bucket)) + sizeof(BucketHeader); }
    uint64_t      used(FilePtr bucket) const;

    uint64_t slot_of(uint64_t hash) const { return hash & (bucket_count() - 1); }

    std::optional<Match> find(FilePtr bucket, const Entry& key) const;
    void append(FilePtr array, uint64_t slot, const Entry& key, const Entry& value);
    void erase(FilePtr bucket, const Match& match);
    void rehash(uint64_t new_bucket_count);
    FilePtr allocate_array(uint64_t count);

    static uint64_t round_bucket_count(uint64_t n) { return std::bit_ceil(std::max(n, min_bucket_count)); }

    BlockFile<SizeBytes>* mp_file;
    FilePtr    m_root;
};

template <size_t SizeBytes>
FilePtr HashTable<SizeBytes>::create(BlockFile<SizeBytes>& file, uint64_t bucket_count) {
    if (bucket_count > (uint64_t{1} << 56))
        throw BlockFileError("too many hash table buckets");
    bucket_count = round_bucket_count(bucket_count);

    FilePtr root = file.allocate(sizeof(TableHeader));
    FilePtr array = file.allocate(bucket_count * sizeof(FilePtr));
    std::memset(file.data(array), 0, bucket_count * sizeof(FilePtr));

    auto& hdr = *static_cast<TableHeader*>(file.data(root));
    hdr.magic        = TableHeader::magic_value;
    hdr.version      = TableHeader::current_version;
    hdr.count        = 0;
    hdr.bucket_count = bucket_count;
    hdr.buckets      = array;
    return root;
}

template <size_t SizeBytes>
HashTable<SizeBytes>::HashTable(BlockFile<SizeBytes>& file, FilePtr root) : mp_file{&file}, m_root{root} {
    if (!file.is_used(root) || file.capacity(root) < sizeof(TableHeader))
        throw BlockFileError("not a hash table: " + std::to_string(root));
    auto& hdr = table();
    if (hdr.magic != TableHeader::magic_value)
        throw BlockFileError("not a hash table: " + std::to_string(root));
    if (hdr.version != TableHeader::current_version)
        throw BlockFileError("unsupported hash table version " + std::to_string(hdr.version));
    if (!std::has_single_bit(hdr.bucket_count) || hdr.bucket_count > (uint64_t{1} << 56) ||
        !file.is_used(hdr.buckets) || file.capacity(hdr.buckets) / sizeof(FilePtr) < hdr.bucket_count)
        throw BlockFileError("corrupt hash table header: " + std::to_string(root));
}

template <size_t SizeBytes>
std::optional<Entry> HashTable<SizeBytes>::get(const Entry& key) const {
    if (auto match = find(bucket_at(slot_of(entry::hash(key))), key))
        return match->value;
    return std::nullopt;
}

template <size_t SizeBytes>
bool HashTable<SizeBytes>::put(const Entry& key, const Entry& value) {
    if (key.data.size() > entry::max_size || value.data.size() > entry::max_size)
        throw BlockFileError("hash table entry too large");

    // Allocation remaps the file, so copy arguments that refer to it.
    std::string key_copy, value_copy;
    Entry k = key, v = value;
    if (mp_file->contains(k.data.data())) { key_copy = k.data; k.data = key_copy; }
    if (mp_file->contains(v.data.data())) { value_copy = v.data; v.data = value_copy; }

    auto hash = entry::hash(k);
    auto slot = slot_of(hash);
    FilePtr bucket = bucket_at(slot);

    bool inserted = true;
    if (auto match = find(bucket, k)) {
        if (match->value.data.size() == v.data.size()) {
            entry::write(entries(bucket) + match->offset + entry::encoded_size(k), v);
            return false;
        }
        erase(bucket, *match);
        inserted = false;
    }

    if (inserted && table().count >= max_load * table().bucket_count) {
        rehash(table().bucket_count * 2);
        slot = slot_of(hash);
    }

    append(table().buckets, slot, k, v);
    if (inserted) ++table().count;
    return inserted;
}

template <size_t SizeBytes>
bool HashTable<SizeBytes>::remove(const Entry& key) {
    auto slot = slot_of(entry::hash(key));
    FilePtr bucket = bucket_at(slot);
    auto match = find(bucket, key);
    if (!match)
        return false;

    erase(bucket, *match);
    if (used(bucket) == 0) {
        mp_file->deallocate(bucket);
        slots(table().buckets)[slot] = null_fptr;
    }
    --table().count;
    return true;
}

template <size_t SizeBytes>
void HashTable<SizeBytes>::clear() {
    auto n = bucket_count();
    for (uint64_t slot = 0; slot < n; ++slot) {
        if (auto bucket = bucket_at(slot); bucket != null_fptr) {
            mp_file->deallocate(bucket);
            slots(table().buckets)[slot] = null_fptr;
        }
    }
    table().count = 0;
}

template <size_t SizeBytes>
void HashTable<SizeBytes>::destroy() {
    clear();
    mp_file->deallocate(table().buckets);
    mp_file->deallocate(m_root);
    m_root = null_fptr;
}

/// Returns the number of bytes of entries in @p bucket, checked against the
/// capacity of its block.
template <size_t SizeBytes>
uint64_t HashTable<SizeBytes>::used(FilePtr bucket) const {
    auto n = bucket_header(bucket).used;
    if (n > mp_file->capacity(bucket) - sizeof(BucketHeader))
        throw BlockFileError("corrupt hash table bucket: " + std::to_string(bucket));
    return n;
}

template <size_t SizeBytes>
std::optional<typename HashTable<SizeBytes>::Match> HashTable<SizeBytes>::find(FilePtr bucket, const Entry& key) const {
    if (bucket == null_fptr)
        return std::nullopt;

    auto p = entries(bucket);
    auto n = used(bucket);
    for (uint64_t offset = 0; offset < n; ) {
        uint64_t key_len, value_len;
        auto k = entry::read(p + offset, n - offset, key_len);
        auto v = entry::read(p + offset + key_len, n - offset - key_len, value_len);
        if (k == key)
            return Match{offset, key_len + value_len, v};
        offset += key_len + value_len;
    }
    return std::nullopt;
}

/////////////////////////////////////////////////////////////////////////////
/// Appends a pair to bucket @p slot of the bucket array @p array, moving the
/// bucket to a larger block if it is full.
/// - @p key and @p value must not refer to the mapped file.
/////////////////////////////////////////////////////////////////////////////
template <size_t SizeBytes>
void HashTable<SizeBytes>::append(FilePtr array, uint64_t slot, const Entry& key, const Entry& value) {
    uint64_t length = entry::encoded_size(key) + entry::encoded_size(value);
    FilePtr bucket = slots(array)[slot];
    uint64_t n = bucket == null_fptr? 0: used(bucket);
    uint64_t capacity = bucket == null_fptr? 0: mp_file->capacity(bucket) - sizeof(BucketHeader);

    if (length > capacity - n) {
        uint64_t new_capacity = std::max({min_bucket_capacity, capacity * 2, n + length});
        FilePtr new_bucket = mp_file->allocate(sizeof(BucketHeader) + new_capacity);
        if (bucket != null_fptr) {
            std::memcpy(mp_file->data(new_bucket), mp_file->data(bucket), sizeof(BucketHeader) + n);
            mp_file->deallocate(bucket);
        } else {
            bucket_header(new_bucket).used = 0;
        }
        slots(array)[slot] = new_bucket;
        bucket = new_bucket;
    }

    auto p = entries(bucket) + n;
    p += entry::write(p, key);
    entry::write(p, value);
    bucket_header(bucket).used = n + length;
}

template <size_t SizeBytes>
void HashTable<SizeBytes>::erase(FilePtr bucket, const Match& match) {
    auto p = entries(bucket);
    auto n = used(bucket);
    auto end = match.offset + match.length;
    std::memmove(p + match.offset, p + end, n - end);
    bucket_header(bucket).used = n - match.length;
}

template <size_t SizeBytes>
FilePtr HashTable<SizeBytes>::allocate_array(uint64_t count) {
    FilePtr array = mp_file->allocate(count * sizeof(FilePtr));
    std::memset(mp_file->data(array), 0, count * sizeof(FilePtr));
    return array;
}

/////////////////////////////////////////////////////////////////////////////
/// Moves every pair into a new bucket array of @p new_bucket_count buckets.
/// - Each old bucket is copied out of the file before its pairs are
///   appended, since appending remaps the file.
/////////////////////////////////////////////////////////////////////////////
template <size_t SizeBytes>
void HashTable<SizeBytes>::rehash(uint64_t new_bucket_count) {
    FilePtr new_array = allocate_array(new_bucket_count);
    FilePtr old_array = table().buckets;
    uint64_t old_bucket_count = table().bucket_count;
    uint64_t mask = new_bucket_count - 1;

    std::string buffer;
    for (uint64_t slot = 0; slot < old_bucket_count; ++slot) {
        FilePtr bucket = slots(old_array)[slot];
        if (bucket == null_fptr)
            continue;

        buffer.assign(entries(bucket), used(bucket));
        mp_file->deallocate(bucket);
        slots(old_array)[slot] = null_fptr;

        for (uint64_t offset = 0; offset < buffer.size(); ) {
            uint64_t key_len, value_len;
            auto k = entry::read(buffer.data() + offset, buffer.size() - offset, key_len);
            auto v = entry::read(buffer.data() + offset + key_len, buffer.size() - offset - key_len, value_len);
            append(new_array, entry::hash(k) & mask, k, v);
            offset += key_len + value_len;
        }
    }

    mp_file->deallocate(old_array);
    auto& hdr = table();
    hdr.buckets = new_array;
    hdr.bucket_count = new_bucket_count;
}

template <size_t SizeBytes>
typename HashTable<SizeBytes>::Iterator::value_type HashTable<SizeBytes>::Iterator::operator * () const {
    FilePtr bucket = mp_table->bucket_at(m_slot);
    auto p = mp_table->entries(bucket);
    auto n = mp_table->used(bucket);
    uint64_t key_len, value_len;
    auto k = entry::read(p + m_offset, n - m_offset, key_len);
    auto v = entry::read(p + m_offset + key_len, n - m_offset - key_len, value_len);
    return {k, v};
}

template <size_t SizeBytes>
typename HashTable<SizeBytes>::Iterator& HashTable<SizeBytes>::Iterator::operator ++ () {
    FilePtr bucket = mp_table->bucket_at(m_slot);
    auto p = mp_table->entries(bucket);
    auto n = mp_table->used(bucket);
    uint64_t key_len, value_len;
    entry::read(p + m_offset, n - m_offset, key_len);
    entry::read(p + m_offset + key_len, n - m_offset - key_len, value_len);
    m_offset += key_len + value_len;
    if (m_offset >= n) {
        m_offset = 0;
        ++m_slot;
        settle();
    }
    return *this;
}

/// Advances to the first pair at or after the current slot.
template <size_t SizeBytes>
void HashTable<SizeBytes>::Iterator::settle() {
    auto n = mp_table->bucket_count();
    while (m_slot < n) {
        FilePtr bucket = mp_table->bucket_at(m_slot);
        if (bucket != null_fptr && mp_table->used(bucket) > 0)
            break;
        ++m_slot;
    }
}

/////////////////////////////////////////////////////////////////////////////
/// A typed view of a @ref HashTable, whose keys and values are converted
/// with @ref encode and @ref decode (see codec.hxx).
/// - Keys are compared by their encoding, so @c HashMap<int32_t, V> and
///   @c HashMap<int64_t, V> views of the same table see the same keys.
/// - Iteration requires that @p K is @ref Decodable.
/// - If @p V is a view type, such as @c std::string_view, decoded values
///   refer to the mapped file, and are invalidated by any modification.
/// @tparam SizeBytes The block size width of the @ref BlockFile (see
///   @ref HashTable).
/////////////////////////////////////////////////////////////////////////////
template <Encodable K, class V, size_t SizeBytes = 8>
requires Encodable<V> && Decodable<V>
class HashMap
{
  public:
    using key_type    = K;
    using mapped_type = V;
    using value_type  = std::pair<K, V>;

    class Iterator
    {
      public:
        using iterator_category = std::forward_iterator_tag;
        using value_type        = HashMap::value_type;
        using difference_type   = std::ptrdiff_t;
        using pointer           = const value_type*;
        using reference         = value_type;

        Iterator() = default;
        explicit Iterator(typename HashTable<SizeBytes>::Iterator it) : m_it{it} {}

        value_type operator * () const requires Decodable<K> {
            auto [key, value] = *m_it;
            return {decode<K>(key), decode<V>(value)};
        }

        Iterator& operator ++ ()   { ++m_it; return *this; }
        Iterator  operator ++ (int) { auto prev = *this; ++m_it; return prev; }
        bool operator == (const Iterator& other) const = default;

      private:
        typename HashTable<SizeBytes>::Iterator m_it;
    };

    /// Creates an empty table in @p file, and returns its root block.
    static FilePtr create(BlockFile<SizeBytes>& file, uint64_t bucket_count = HashTable<SizeBytes>::min_bucket_count) {
        return HashTable<SizeBytes>::create(file, bucket_count);
    }

    HashMap(BlockFile<SizeBytes>& file, FilePtr root) : m_table{file, root} {}
    explicit HashMap(const HashTable<SizeBytes>& table) : m_table{table} {}

    HashTable<SizeBytes>&       table()       { return m_table; }
    const HashTable<SizeBytes>& table() const { return m_table; }
    FilePtr          root() const  { return m_table.root(); }
    uint64_t         size() const  { return m_table.size(); }
    bool             empty() const { return m_table.empty(); }

    /// @return The decoded value of @p key, if present.
    /// @throw EntryTypeError if the stored value is not a @p V.
    std::optional<V> get(const K& key) const {
        std::string buffer;
        if (auto value = m_table.get(encode(key, buffer)))
            return decode<V>(*value);
        return std::nullopt;
    }

    bool contains(const K& key) const {
        std::string buffer;
        return m_table.contains(encode(key, buffer));
    }

    /// Inserts or replaces the value of @p key.
    /// @return True if the key was inserted, false if it was replaced.
    bool put(const K& key, const V& value) {
        std::string key_buffer, value_buffer;
        return m_table.put(encode(key, key_buffer), encode(value, value_buffer));
    }

    bool remove(const K& key) {
        std::string buffer;
        return m_table.remove(encode(key, buffer));
    }

    void clear() { m_table.clear(); }

    Iterator begin() const requires Decodable<K> { return Iterator{m_table.begin()}; }
    Iterator end() const requires Decodable<K>   { return Iterator{m_table.end()}; }

  private:
    HashTable<SizeBytes> m_table;
};

} // namespace nodel::htable
