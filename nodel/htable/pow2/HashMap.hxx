/// @file
/// A typed map over a @ref nodel::htable::pow2::HashTable, which stores each
/// value as an encoded entry in its own block.
///
/// @b Layout of a value block @n
/// @code
///   ValueHeader
///     size        number of data bytes
///     type        EntryType of the value
///   data bytes
/// @endcode
///
/// @b License: @n Apache License v2.0
/// @copyright Robert Dunnagan
#pragma once

#include <nodel/htable/pow2/HashTable.hxx>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <optional>
#include <string>
#include <utility>

namespace nodel::htable::pow2 {

/////////////////////////////////////////////////////////////////////////////
/// The start of a value block of a @ref HashMap, which is followed by
/// @c size data bytes.
/////////////////////////////////////////////////////////////////////////////
struct ValueHeader
{
    uint64_t  size;
    EntryType type;
};

/////////////////////////////////////////////////////////////////////////////
/// A typed view of a @ref HashTable, whose keys and values are converted
/// with @ref encode and @ref decode (see codec.hxx).
/// - Each value is stored in its own block, which the map owns: it is
///   deallocated when the value is replaced or removed.
/// - Keys are compared by their encoding.
/// - Iteration requires that @p K is @ref Decodable.
/// - If @p V is a view type, such as @c std::string_view, decoded values
///   refer to the file's block data, and are invalidated by any
///   modification.
/////////////////////////////////////////////////////////////////////////////
template <Encodable K, class V>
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
        Iterator(const HashMap* p_map, HashTable::Iterator it) : mp_map{p_map}, m_it{it} {}

        value_type operator * () const requires Decodable<K> {
            auto [key, value] = *m_it;
            return {decode<K>(key), decode<V>(mp_map->value_of(value))};
        }

        Iterator& operator ++ ()    { ++m_it; return *this; }
        Iterator  operator ++ (int) { auto prev = *this; ++m_it; return prev; }
        bool operator == (const Iterator& other) const { return m_it == other.m_it; }

      private:
        const HashMap*      mp_map = nullptr;
        HashTable::Iterator m_it;
    };

    /// Creates an empty map in @p file with pages of @p page_size bytes,
    /// and returns the address of its root block.
    static Pow2Addr create(Pow2BlockFile& file, uint64_t page_size = HashTable::default_page_size) {
        return HashTable::create(file, page_size);
    }

    HashMap(Pow2BlockFile& file, Pow2Addr root) : mp_file{&file}, m_table{file, root} {}

    HashTable&       table()       { return m_table; }
    const HashTable& table() const { return m_table; }
    Pow2Addr         root() const  { return m_table.root(); }
    uint64_t         size() const  { return m_table.size(); }
    bool             empty() const { return m_table.empty(); }

    /// @return The decoded value of @p key, if present.
    /// @throw EntryTypeError if the stored value is not a @p V.
    std::optional<V> get(const K& key) const {
        std::string buffer;
        if (auto value = m_table.get(encode(key, buffer)))
            return decode<V>(value_of(*value));
        return std::nullopt;
    }

    bool contains(const K& key) const {
        std::string buffer;
        return m_table.contains(encode(key, buffer));
    }

    /// Inserts or replaces the value of @p key.
    /// @return True if the key was inserted, false if it was replaced.
    bool put(const K& key, const V& value);

    /// @return True if the key was removed, false if it was not present.
    bool remove(const K& key) {
        std::string buffer;
        auto value = m_table.remove(encode(key, buffer));
        if (!value) return false;
        Pow2Block{*mp_file, *value}.reset();
        return true;
    }

    Iterator begin() const requires Decodable<K> { return {this, m_table.begin()}; }
    Iterator end() const requires Decodable<K>   { return {this, m_table.end()}; }

  private:
    /// The entry stored in the value block @p addr.
    Entry value_of(Pow2Addr addr) const;

    Pow2BlockFile* mp_file;
    HashTable      m_table;
};

template <Encodable K, class V>
requires Encodable<V> && Decodable<V>
bool HashMap<K, V>::put(const K& key, const V& value) {
    std::string key_buffer, value_buffer;
    auto key_entry = encode(key, key_buffer);
    auto value_entry = encode(value, value_buffer);

    // Copy the key and value, which may refer to the file, before allocation
    // remaps it.
    std::string key_data{key_entry.data};
    key_entry.data = key_data;
    EntryType   type = value_entry.type;
    std::string data{value_entry.data};

    auto block = mp_file->allocate(sizeof(ValueHeader) + data.size());
    auto p_hdr = static_cast<ValueHeader*>(block.data());
    *p_hdr = ValueHeader{data.size(), type};
    if (!data.empty())
        std::memcpy(p_hdr + 1, data.data(), data.size());

    auto old = m_table.put(key_entry, block.get());
    block.release();
    if (!old) return true;
    Pow2Block{*mp_file, *old}.reset();
    return false;
}

template <Encodable K, class V>
requires Encodable<V> && Decodable<V>
Entry HashMap<K, V>::value_of(Pow2Addr addr) const {
    auto p_hdr = static_cast<const ValueHeader*>(mp_file->data(addr));
    if (addr.size() < sizeof(ValueHeader) || p_hdr->size > addr.size() - sizeof(ValueHeader))
        throw BlockFileError("corrupt hash table value: " + std::to_string(addr.ptr));
    return {p_hdr->type, {reinterpret_cast<const char*>(p_hdr + 1), (size_t)p_hdr->size}};
}

} // namespace nodel::htable::pow2
