/// @b License: @n Apache License v2.0
/// @copyright Robert Dunnagan
#pragma once

#include <nodel/support/exception.hxx>

#include <bit>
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
constexpr EntryType list        = 6;    ///< nodel::Object list (see nodel/core/Object.hxx).
constexpr EntryType sorted_map  = 7;    ///< nodel::Object sorted map (see nodel/core/Object.hxx).
constexpr EntryType ordered_map = 8;    ///< nodel::Object ordered map (see nodel/core/Object.hxx).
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
