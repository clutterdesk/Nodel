/// @b License: @n Apache License v2.0
/// @copyright Robert Dunnagan
#pragma once

#include <nodel/core/Object.hxx>
#include <nodel/support/exception.hxx>

#include <bit>
#include <cmath>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

/////////////////////////////////////////////////////////////////////////////
/// @file
/// Conversion of C++ types to and from hash table entries.
///
/// A type @c T is made storable by declaring two functions in the namespace
/// of @c T, where argument-dependent lookup will find them:
/// @code
/// namespace app {
///   struct Point { int32_t x, y; };
///   constexpr nodel::htable::EntryType point_type = nodel::htable::entry_type::user;
///
///   inline nodel::htable::Entry
///   to_entry(nodel::htable::type_tag<Point>, const Point& p, std::string& buffer) {
///       buffer.resize(8);
///       std::memcpy(buffer.data(), &p.x, 4);
///       std::memcpy(buffer.data() + 4, &p.y, 4);
///       return {point_type, buffer};
///   }
///
///   inline Point
///   from_entry(nodel::htable::type_tag<Point>, const nodel::htable::Entry& e) {
///       if (e.type != point_type || e.data.size() != 8)
///           throw nodel::htable::EntryTypeError("Point", e.type);
///       Point p;
///       std::memcpy(&p.x, e.data.data(), 4);
///       std::memcpy(&p.y, e.data.data() + 4, 4);
///       return p;
///   }
/// }
/// @endcode
/// - @c to_entry returns an Entry whose data may refer to the value itself,
///   or to @p buffer, which the caller keeps alive while the Entry is used.
/// - @c from_entry throws @ref EntryTypeError if the entry is not a @c T.
/// - The first argument is a @ref type_tag, which is in this namespace, so
///   lookup also searches this namespace.  That is how the overloads for
///   built-in and standard library types below are found, and it lets a
///   specialization of a template, such as @c std::vector<app::Point>, be
///   made storable from the namespace of its template arguments.
/// - Application types should use type codes at or above
///   @ref entry_type::user.  Codes below it are reserved for this library.
/// - Two values are the same key when they have the same type code and the
///   same bytes, so a type must encode equal values identically.
/// - nodel::Key and nodel::Object are storable, using the encodings
///   defined at the end of this file.
/////////////////////////////////////////////////////////////////////////////

namespace nodel::htable {

/// The type field of an entry.
using EntryType = uint8_t;

/////////////////////////////////////////////////////////////////////////////
/// A typed byte string, used for both keys and values.
/// - An Entry returned by @ref HashTable refers to the mapped file, and is
///   invalidated by any modification of the file.
/////////////////////////////////////////////////////////////////////////////
struct Entry
{
    EntryType        type = 0;
    std::string_view data;

    bool operator == (const Entry& other) const = default;
};

/// Type codes of the built-in encodings.
namespace entry_type {
constexpr EntryType nil     = 0;    ///< std::nullptr_t, no data.
constexpr EntryType boolean = 1;    ///< bool, one byte, 0 or 1.
constexpr EntryType int64   = 2;    ///< Signed integers, 8 bytes little-endian.
constexpr EntryType uint64  = 3;    ///< Unsigned integers, 8 bytes little-endian.
constexpr EntryType float64 = 4;    ///< float and double, IEEE 754 binary64, 8 bytes little-endian.
constexpr EntryType string  = 5;    ///< std::string and std::string_view, the bytes of the string.
constexpr EntryType list        = 6;    ///< nodel::Object list (see below).
constexpr EntryType sorted_map  = 7;    ///< nodel::Object sorted map (see below).
constexpr EntryType ordered_map = 8;    ///< nodel::Object ordered map (see below).
constexpr EntryType user    = 128;  ///< First type code for application types.
} // namespace entry_type

/// Selects the overload of @c to_entry and @c from_entry for @p T.
template <class T>
struct type_tag { using type = T; };

/// Thrown when an entry cannot be decoded as the requested type.
struct EntryTypeError : public NodelException
{
    EntryTypeError(std::string_view expected, EntryType actual)
    : NodelException("cannot decode entry of type " + std::to_string(actual) + " as " + std::string{expected}) {}

    EntryTypeError(std::string&& msg) : NodelException(std::move(msg)) {}
};

/// True for the standard signed and unsigned integer types, excluding bool
/// and the character types, which are not treated as numbers.
template <class T>
concept StandardInteger = std::integral<T> &&
    !std::same_as<T, bool> && !std::same_as<T, char> && !std::same_as<T, wchar_t> &&
    !std::same_as<T, char8_t> && !std::same_as<T, char16_t> && !std::same_as<T, char32_t>;

namespace impl {

inline
Entry put_u64(EntryType type, uint64_t value, std::string& buffer) {
    buffer.resize(8);
    for (size_t i = 0; i < 8; ++i, value >>= 8)
        buffer[i] = (char)(value & 0xff);
    return {type, buffer};
}

inline
uint64_t get_u64(const Entry& e, std::string_view expected) {
    if (e.data.size() != 8)
        throw EntryTypeError("malformed " + std::string{expected} + " entry of size " + std::to_string(e.data.size()));
    uint64_t value = 0;
    for (size_t i = 8; i-- > 0; )
        value = (value << 8) | (uint8_t)e.data[i];
    return value;
}

} // namespace impl

/////////////////////////////////////////////////////////////////////////////
// Built-in encodings
/////////////////////////////////////////////////////////////////////////////

/// An Entry is stored as is.
inline Entry to_entry(type_tag<Entry>, const Entry& e, std::string&) { return e; }
inline Entry from_entry(type_tag<Entry>, const Entry& e)             { return e; }

inline
Entry to_entry(type_tag<std::nullptr_t>, std::nullptr_t, std::string&) { return {entry_type::nil, {}}; }

inline
std::nullptr_t from_entry(type_tag<std::nullptr_t>, const Entry& e) {
    if (e.type != entry_type::nil || !e.data.empty())
        throw EntryTypeError("nil", e.type);
    return nullptr;
}

inline
Entry to_entry(type_tag<bool>, bool value, std::string& buffer) {
    buffer.assign(1, value? '\1': '\0');
    return {entry_type::boolean, buffer};
}

inline
bool from_entry(type_tag<bool>, const Entry& e) {
    if (e.type != entry_type::boolean || e.data.size() != 1 || (uint8_t)e.data[0] > 1)
        throw EntryTypeError("bool", e.type);
    return e.data[0] != 0;
}

/// Integers are widened to 64 bits, so that equal values of different
/// widths are the same key.  Signed and unsigned values are different keys.
template <StandardInteger T>
Entry to_entry(type_tag<T>, T value, std::string& buffer) {
    if constexpr (std::is_signed_v<T>) return impl::put_u64(entry_type::int64, (uint64_t)(int64_t)value, buffer);
    else                               return impl::put_u64(entry_type::uint64, (uint64_t)value, buffer);
}

/// Either integer encoding is decoded, if the value is in the range of @p T.
template <StandardInteger T>
T from_entry(type_tag<T>, const Entry& e) {
    if (e.type == entry_type::int64) {
        auto value = (int64_t)impl::get_u64(e, "int64");
        if (!std::in_range<T>(value)) throw EntryTypeError("integer out of range: " + std::to_string(value));
        return (T)value;
    }
    if (e.type == entry_type::uint64) {
        auto value = impl::get_u64(e, "uint64");
        if (!std::in_range<T>(value)) throw EntryTypeError("integer out of range: " + std::to_string(value));
        return (T)value;
    }
    throw EntryTypeError("integer", e.type);
}

/// Floats are widened to double.  As keys, values are compared by their
/// bits, so 0.0 and -0.0 are different keys, and a NaN matches only a NaN
/// with the same bits.
template <class T> requires std::same_as<T, float> || std::same_as<T, double>
Entry to_entry(type_tag<T>, T value, std::string& buffer) {
    return impl::put_u64(entry_type::float64, std::bit_cast<uint64_t>((double)value), buffer);
}

template <class T> requires std::same_as<T, float> || std::same_as<T, double>
T from_entry(type_tag<T>, const Entry& e) {
    if (e.type != entry_type::float64)
        throw EntryTypeError("float", e.type);
    return (T)std::bit_cast<double>(impl::get_u64(e, "float64"));
}

inline Entry to_entry(type_tag<std::string>, const std::string& s, std::string&)  { return {entry_type::string, s}; }
inline Entry to_entry(type_tag<std::string_view>, std::string_view s, std::string&) { return {entry_type::string, s}; }

inline
std::string from_entry(type_tag<std::string>, const Entry& e) {
    if (e.type != entry_type::string) throw EntryTypeError("string", e.type);
    return std::string{e.data};
}

/// The decoded view refers to the entry data, which for an entry in a hash
/// table is invalidated by any modification of the file.
inline
std::string_view from_entry(type_tag<std::string_view>, const Entry& e) {
    if (e.type != entry_type::string) throw EntryTypeError("string", e.type);
    return e.data;
}

/////////////////////////////////////////////////////////////////////////////
// Customization point
/////////////////////////////////////////////////////////////////////////////

/// True if @p T has a @c to_entry overload.
template <class T>
concept Encodable = requires (const T& value, std::string& buffer) {
    { to_entry(type_tag<T>{}, value, buffer) } -> std::convertible_to<Entry>;
};

/// True if @p T has a @c from_entry overload.
template <class T>
concept Decodable = requires (const Entry& e) {
    { from_entry(type_tag<T>{}, e) } -> std::convertible_to<T>;
};

/// Encodes @p value, using @p buffer for storage if needed.
/// - The result may refer to @p value or @p buffer.
template <Encodable T>
Entry encode(const T& value, std::string& buffer) {
    return to_entry(type_tag<T>{}, value, buffer);
}

/// Decodes @p e as a @p T.
/// @throw EntryTypeError if @p e is not a @p T.
template <Decodable T>
T decode(const Entry& e) {
    return from_entry(type_tag<T>{}, e);
}

} // namespace nodel::htable


/////////////////////////////////////////////////////////////////////////////
// Encodings of nodel::Key and nodel::Object
// - These are in namespace nodel, where argument-dependent lookup finds them.
/////////////////////////////////////////////////////////////////////////////

namespace nodel {

/////////////////////////////////////////////////////////////////////////////
/// Hash table encoding of a Key.
/// - Keys that compare equal have the same encoding, so they are the same
///   key in a hash table, as they are in a Nodel map.  To that end, bool
///   and numeric keys are encoded in a canonical form, using the built-in
///   encodings:
///     - An integral value in the range of Int is an int64 entry.  This
///       includes bool, and floats such as 2.0 and -0.0.
///     - Any other integral value in the range of UInt is a uint64 entry.
///     - Any other float is a float64 entry, and all NaNs have the same bits.
/// - Consequently, a decoded Key may have a different type than the Key
///   that was encoded: both Key(true) and Key(1.0) decode as Key(1).
/// - String keys are string entries, which refer to the interned string.
/// - Any nil, boolean, int64, uint64, float64 or string entry decodes as a
///   Key, so a table written with built-in key types can be read with Key.
/////////////////////////////////////////////////////////////////////////////
inline
htable::Entry to_entry(htable::type_tag<Key>, const Key& key, std::string& buffer) {
    constexpr Float two_63 = 9223372036854775808.0;   // 2^63
    constexpr Float two_64 = 18446744073709551616.0;  // 2^64
    constexpr UInt  canonical_nan = 0x7ff8000000000000ull;

    switch (key.type()) {
        case Key::NIL:  return htable::encode(nullptr, buffer);
        case Key::BOOL: return htable::encode((Int)key.as<bool>(), buffer);
        case Key::INT:  return htable::encode(key.as<Int>(), buffer);
        case Key::UINT: {
            auto u = key.as<UInt>();
            return std::in_range<Int>(u)? htable::encode((Int)u, buffer): htable::encode(u, buffer);
        }
        case Key::FLOAT: {
            auto f = key.as<Float>();
            if (std::isnan(f)) return htable::encode(std::bit_cast<Float>(canonical_nan), buffer);
            if (std::trunc(f) == f) {
                if (f >= -two_63 && f < two_63) return htable::encode((Int)f, buffer);
                if (f >= 0 && f < two_64)       return htable::encode((UInt)f, buffer);
            }
            return htable::encode(f, buffer);
        }
        case Key::STR: return {htable::entry_type::string, key.as<StringView>()};
        default:       throw Key::wrong_type(key.type());
    }
}

/// @throw htable::EntryTypeError if @p e is not one of the scalar types.
inline
Key from_entry(htable::type_tag<Key>, const htable::Entry& e) {
    namespace et = htable::entry_type;
    switch (e.type) {
        case et::nil:     htable::decode<std::nullptr_t>(e); return nil;
        case et::boolean: return htable::decode<bool>(e);
        case et::int64:   return htable::decode<Int>(e);
        case et::uint64:  return htable::decode<UInt>(e);
        case et::float64: return htable::decode<Float>(e);
        case et::string:  return htable::decode<std::string_view>(e);
        default:          throw htable::EntryTypeError("Key", e.type);
    }
}

/////////////////////////////////////////////////////////////////////////////
/// Hash table encoding of an Object.
/// - Scalars use the built-in encodings, and keep their type: unlike Key,
///   Object(true), Object(1) and Object(1.0) have different encodings.  Use
///   Key, rather than Object, as the key type of a table whose numeric keys
///   should match by value.
/// - A list, sorted map or ordered map is a @c list, @c sorted_map or
///   @c ordered_map entry, whose data is a varint (unsigned LEB128) count,
///   followed by the count elements, or count key / value element pairs.
/// - Each element is a type byte followed by its payload:
///     - nil: nothing
///     - boolean: one byte, 0 or 1
///     - int64, uint64, float64: 8 bytes little-endian
///     - string: a varint size followed by the bytes
///     - list, sorted_map, ordered_map: as the data of the top level entry
/// - Map keys keep their type, as the keys of a Nodel map do.
/// - An Object bound to a DataSource is encoded by its data.  Empty objects,
///   and objects of type ANY, DSRC, DEL and ERROR cannot be encoded.
/// - A decoded Object is a new tree with no parent.
/////////////////////////////////////////////////////////////////////////////
namespace impl::object_codec {

namespace et = htable::entry_type;

inline void put_varint(std::string& out, uint64_t value) {
    for (; value >= 0x80; value >>= 7)
        out += (char)((value & 0x7f) | 0x80);
    out += (char)value;
}

inline void put_u64(std::string& out, uint64_t value) {
    for (size_t i = 0; i < 8; ++i, value >>= 8)
        out += (char)(value & 0xff);
}

inline void put_string(std::string& out, std::string_view s) {
    put_varint(out, s.size());
    out += s;
}

inline
void put_key(std::string& out, const Key& key) {
    switch (key.type()) {
        case Key::NIL:   out += (char)et::nil; break;
        case Key::BOOL:  out += (char)et::boolean; out += key.as<bool>()? '\1': '\0'; break;
        case Key::INT:   out += (char)et::int64; put_u64(out, (uint64_t)key.as<Int>()); break;
        case Key::UINT:  out += (char)et::uint64; put_u64(out, key.as<UInt>()); break;
        case Key::FLOAT: out += (char)et::float64; put_u64(out, std::bit_cast<uint64_t>(key.as<Float>())); break;
        case Key::STR:   out += (char)et::string; put_string(out, key.as<StringView>()); break;
        default:         throw Key::wrong_type(key.type());
    }
}

inline void put_element(std::string& out, const Object& obj);

/// Writes the count and elements of a container.
inline
void put_container(std::string& out, const Object& obj, Object::ReprIX type) {
    put_varint(out, obj.size());
    if (type == Object::LIST) {
        for (const auto& value : obj.iter_values())
            put_element(out, value);
    } else {
        for (const auto& [key, value] : obj.iter_items()) {
            put_key(out, key);
            put_element(out, value);
        }
    }
}

inline
void put_element(std::string& out, const Object& obj) {
    if (obj.is_empty()) throw Object::empty_reference();
    auto type = obj.type();
    switch (type) {
        case Object::NIL:   out += (char)et::nil; break;
        case Object::BOOL:  out += (char)et::boolean; out += obj.as<bool>()? '\1': '\0'; break;
        case Object::INT:   out += (char)et::int64; put_u64(out, (uint64_t)obj.as<Int>()); break;
        case Object::UINT:  out += (char)et::uint64; put_u64(out, obj.as<UInt>()); break;
        case Object::FLOAT: out += (char)et::float64; put_u64(out, std::bit_cast<uint64_t>(obj.as<Float>())); break;
        case Object::STR:   out += (char)et::string; put_string(out, obj.as<String>()); break;
        case Object::LIST:  out += (char)et::list; put_container(out, obj, type); break;
        case Object::SMAP:  out += (char)et::sorted_map; put_container(out, obj, type); break;
        case Object::OMAP:  out += (char)et::ordered_map; put_container(out, obj, type); break;
        default:            throw Object::wrong_type(type);
    }
}

/// Reads the elements of a container entry.
class Reader
{
  public:
    explicit Reader(std::string_view data) : m_data{data} {}

    /// Reads a container payload, and checks that it is the whole entry.
    Object read_entry(htable::EntryType type) {
        auto obj = read_container(type);
        if (m_pos != m_data.size()) malformed();
        return obj;
    }

  private:
    [[noreturn]] static void malformed() {
        throw htable::EntryTypeError("malformed Object entry"s);
    }

    std::string_view take(uint64_t n) {
        if (n > m_data.size() - m_pos) malformed();
        auto s = m_data.substr(m_pos, (size_t)n);
        m_pos += (size_t)n;
        return s;
    }

    uint8_t byte() { return (uint8_t)take(1)[0]; }

    uint64_t varint() {
        uint64_t value = 0;
        for (unsigned shift = 0; shift < 64; shift += 7) {
            uint8_t b = byte();
            if (shift == 63 && b > 1) malformed();
            value |= (uint64_t)(b & 0x7f) << shift;
            if (!(b & 0x80)) return value;
        }
        malformed();
    }

    uint64_t u64() {
        auto s = take(8);
        uint64_t value = 0;
        for (size_t i = 8; i-- > 0; )
            value = (value << 8) | (uint8_t)s[i];
        return value;
    }

    bool boolean() {
        auto b = byte();
        if (b > 1) malformed();
        return b != 0;
    }

    Key read_key() {
        switch (byte()) {
            case et::nil:     return nil;
            case et::boolean: return boolean();
            case et::int64:   return (Int)u64();
            case et::uint64:  return u64();
            case et::float64: return std::bit_cast<Float>(u64());
            case et::string:  return take(varint());
            default:          malformed();
        }
    }

    Object read_element() {
        auto type = byte();
        switch (type) {
            case et::nil:     return nil;
            case et::boolean: return boolean();
            case et::int64:   return (Int)u64();
            case et::uint64:  return u64();
            case et::float64: return std::bit_cast<Float>(u64());
            case et::string:  return take(varint());
            case et::list:        [[fallthrough]];
            case et::sorted_map:  [[fallthrough]];
            case et::ordered_map: return read_container(type);
            default:          malformed();
        }
    }

    /// Every element is at least one byte, so a corrupt count runs out of
    /// data rather than looping indefinitely.
    Object read_container(htable::EntryType type) {
        auto count = varint();
        if (type == et::list) {
            Object list = Object::LIST;
            for (uint64_t i = 0; i < count; ++i)
                list.append(read_element());
            return list;
        }
        Object map = (type == et::sorted_map)? Object::SMAP: Object::OMAP;
        for (uint64_t i = 0; i < count; ++i) {
            auto key = read_key();
            map.set(key, read_element());
        }
        return map;
    }

  private:
    std::string_view m_data;
    size_t           m_pos = 0;
};

} // namespace impl::object_codec

inline
htable::Entry to_entry(htable::type_tag<Object>, const Object& obj, std::string& buffer) {
    namespace et = htable::entry_type;
    if (obj.is_empty()) throw Object::empty_reference();
    auto type = obj.type();
    auto container = [&] (htable::EntryType entry_type) -> htable::Entry {
        buffer.clear();
        impl::object_codec::put_container(buffer, obj, type);
        return {entry_type, buffer};
    };
    switch (type) {
        case Object::NIL:   return htable::encode(nullptr, buffer);
        case Object::BOOL:  return htable::encode(obj.as<bool>(), buffer);
        case Object::INT:   return htable::encode(obj.as<Int>(), buffer);
        case Object::UINT:  return htable::encode(obj.as<UInt>(), buffer);
        case Object::FLOAT: return htable::encode(obj.as<Float>(), buffer);
        case Object::STR:   return {et::string, obj.as<String>()};
        case Object::LIST:  return container(et::list);
        case Object::SMAP:  return container(et::sorted_map);
        case Object::OMAP:  return container(et::ordered_map);
        default:            throw Object::wrong_type(type);
    }
}

/// @throw htable::EntryTypeError if @p e is not an Object, or is malformed.
inline
Object from_entry(htable::type_tag<Object>, const htable::Entry& e) {
    namespace et = htable::entry_type;
    switch (e.type) {
        case et::nil:         htable::decode<std::nullptr_t>(e); return nil;
        case et::boolean:     return htable::decode<bool>(e);
        case et::int64:       return htable::decode<Int>(e);
        case et::uint64:      return htable::decode<UInt>(e);
        case et::float64:     return htable::decode<Float>(e);
        case et::string:      return htable::decode<std::string_view>(e);
        case et::list:        [[fallthrough]];
        case et::sorted_map:  [[fallthrough]];
        case et::ordered_map: return impl::object_codec::Reader{e.data}.read_entry(e.type);
        default:              throw htable::EntryTypeError("Object", e.type);
    }
}

} // namespace nodel
