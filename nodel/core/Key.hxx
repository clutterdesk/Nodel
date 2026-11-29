/// @b License: @n Apache License v2.0
/// @copyright Robert Dunnagan
/** @file */
#pragma once

#include <algorithm>
#include <cmath>
#include <cstring>
#include <iomanip>
#include <ctime>

#include <nodel/support/logging.hxx>
#include <nodel/support/string.hxx>
#include <nodel/support/integer.hxx>
#include <nodel/support/intern.hxx>
#include <nodel/support/exception.hxx>
#include <nodel/support/types.hxx>
#include <nodel/htable/codec.hxx>

using namespace std::literals::string_literals;
using namespace std::literals::string_view_literals;

/// Nodel namespace
namespace nodel {

/////////////////////////////////////////////////////////////////////////////
/// A class to represent keys in a dictionary or list.
/// - The Key class is a dynamic type like the Object class. However, it only
///   supports the following data types:
///     - nil
///     - boolean
///     - integer          (64-bit, as defined in nodel/support/types.h)
///     - unsigned integer (64-bit, as defined in nodel/support/types.h)
///     - floating point   (64-bit, as defined in nodel/support/types.h)
///     - string           (may represent either text, or binary data)
/// - String keys are interned (see nodel/support/intern.hxx).
/// - A literal operator `""_key` is provided.
/// - String interning has several benefits including:
///     - String keys interned in the same table can be compared by comparing
///       pointers.  String keys interned in different tables are compared
///       by content.
///     - A string key is hashed once, when it is interned
///     - A string key copy only has to assign a pointer
/// - When creating Key instances from non-literal strings, the string must
///   first be interned at the cost of a hash table lookup and comparison.
/// - By default, each thread interns strings in its own table.  A thread
///   may instead use a single, synchronized, global table by calling
///   @ref use_global_interns (or with a @ref GlobalInternScope), which
///   avoids duplicating keys across threads, and lets models be passed
///   between threads while keeping pointer comparison.
/////////////////////////////////////////////////////////////////////////////
class Key
{
  public:
    enum ReprIX {
        NIL,   // json null
        BOOL,
        INT,
        UINT,
        FLOAT,
        STR
    };

  private:
    union Repr {
        Repr()           : z{(void*)0} {}
        Repr(bool v)     : b{v} {}
        Repr(Int v)      : i{v} {}
        Repr(UInt v)     : u{v} {}
        Repr(Float v)    : f{v} {}
        Repr(intern_t s) : s{s} {}
        ~Repr() {}

        void* z;
        bool  b;
        Int   i;
        UInt  u;
        Float f;
        intern_t s;
    };

  public:
    static std::string_view type_name(ReprIX repr_ix) {
        switch (repr_ix) {
            case NIL:   return "nil";
            case BOOL:  return "bool";
            case INT:   return "int";
            case UINT:  return "uint";
            case FLOAT: return "float";
            case STR:   return "string";
            default:    throw std::logic_error("invalid repr_ix");
        }
    }

  public:
    Key()                     : m_repr{}, m_repr_ix{NIL} {}
    Key(nil_t)                : m_repr{}, m_repr_ix{NIL} {}
    Key(const String& s)      : m_repr{intern_string(s)}, m_repr_ix{STR} {}
    Key(const StringView& s)  : m_repr{intern_string(s)}, m_repr_ix{STR} {}
    Key(const char* s)        : m_repr{intern_string(s)}, m_repr_ix{STR} {}
    Key(is_bool auto v)       : m_repr{v}, m_repr_ix{BOOL} {}
    Key(is_like_Float auto v) : m_repr{v}, m_repr_ix{FLOAT} {}
    Key(is_like_Int auto v)   : m_repr{(Int)v}, m_repr_ix{INT} {}
    Key(is_like_UInt auto v)  : m_repr{(UInt)v}, m_repr_ix{UINT} {}
    Key(intern_t s)           : m_repr{s}, m_repr_ix{STR} {}

    ~Key() { release(); }

    Key(const Key& key) {
        m_repr_ix = key.m_repr_ix;
        switch (m_repr_ix) {
            case NIL:   m_repr.z = key.m_repr.z; break;
            case BOOL:  m_repr.b = key.m_repr.b; break;
            case INT:   m_repr.i = key.m_repr.i; break;
            case UINT:  m_repr.u = key.m_repr.u; break;
            case FLOAT: m_repr.f = key.m_repr.f; break;
            case STR:   m_repr.s = key.m_repr.s; break;
        }
    }

    Key& operator = (const Key& key) {
        if (this == &key) return *this;
        release();
        m_repr_ix = key.m_repr_ix;
        switch (m_repr_ix) {
            case NIL:   m_repr.z = key.m_repr.z; break;
            case BOOL:  m_repr.b = key.m_repr.b; break;
            case INT:   m_repr.i = key.m_repr.i; break;
            case UINT:  m_repr.u = key.m_repr.u; break;
            case FLOAT: m_repr.f = key.m_repr.f; break;
            case STR:   m_repr.s = key.m_repr.s; break;
        }
        return *this;
    }

    Key& operator = (nil_t)                { release(); m_repr.z = nullptr; m_repr_ix = NIL; return *this; }
    Key& operator = (is_bool auto v)       { release(); m_repr.b = v; m_repr_ix = BOOL; return *this; }
    Key& operator = (is_like_Int auto v)   { release(); m_repr.i = v; m_repr_ix = INT; return *this; }
    Key& operator = (is_like_UInt auto v)  { release(); m_repr.u = v; m_repr_ix = UINT; return *this; }
    Key& operator = (Float v)              { release(); m_repr.f = v; m_repr_ix = FLOAT; return *this; }

    Key& operator = (const String& s) {
        release();
        m_repr.s = intern_string(s);
        m_repr_ix = STR;
        return *this;
    }

    Key& operator = (const char* s) {
        release();
        m_repr.s = intern_string(s);
        m_repr_ix = STR;
        return *this;
    }

    Key& operator = (intern_t s) {
        release();
        m_repr.s = s;
        m_repr_ix = STR;
        return *this;
    }

    bool operator == (nil_t) const {
        return m_repr_ix == NIL;
    }

    bool operator == (intern_t s) const {
        if (m_repr_ix == STR) return s == m_repr.s;
        else return false;
    }

    bool operator == (is_like_string auto&& other) const {
        return (m_repr_ix == STR)? (m_repr.s.data() == other): false;
    }

    bool operator == (is_bool auto other) const {
        switch (m_repr_ix) {
            case BOOL:  return m_repr.b == other;
            case INT:   return m_repr.i == (Int)other;
            case UINT:  return m_repr.u == (UInt)other;
            case FLOAT: return m_repr.f == (Float)other;
            default:    return false;
        }
    }

    bool operator == (is_like_Int auto other) const {
        switch (m_repr_ix) {
            case BOOL:  return (Int)m_repr.b == other;
            case INT:   return m_repr.i == other;
            case UINT:  return equal(m_repr.u, (Int)other);
            case FLOAT: return equal((Int)other, m_repr.f);
            default:    return false;
        }
    }

    bool operator == (is_like_UInt auto other) const {
        switch (m_repr_ix) {
            case BOOL:  return (UInt)m_repr.b == other;
            case INT:   return equal((UInt)other, m_repr.i);
            case UINT:  return m_repr.u == other;
            case FLOAT: return equal((UInt)other, m_repr.f);
            default:    return false;
        }
    }

    bool operator == (Float other) const {
        switch (m_repr_ix) {
            case BOOL:  return (Float)m_repr.b == other;
            case INT:   return equal(m_repr.i, other);
            case UINT:  return equal(m_repr.u, other);
            case FLOAT: return m_repr.f == other || (std::isnan(m_repr.f) && std::isnan(other));
            default:    return false;
        }
    }

    bool operator == (const Key& other) const {
        switch (m_repr_ix) {
            case NIL:   return other == nil;
            case BOOL:  return other == m_repr.b;
            case INT:   return other == m_repr.i;
            case UINT:  return other == m_repr.u;
            case FLOAT: return other == m_repr.f;
            case STR:   return other == m_repr.s;
            default:    break;
        }
        return false;
    }

    std::partial_ordering operator <=> (const Key& other) const {
        // NaN is equal to NaN and greater than every other number, so that
        // NaN keys work in sorted maps.
        if (is_nan() || other.is_nan()) {
            auto rank = [] (const Key& k) { return k.is_nan()? 2: (k.m_repr_ix == NIL)? 0: (k.m_repr_ix == STR)? 3: 1; };
            return rank(*this) <=> rank(other);
        }

        switch (m_repr_ix) {
            case NIL: {
                return (other.m_repr_ix == NIL)? std::partial_ordering::equivalent: std::partial_ordering::less;
            }
            case BOOL: {
                switch (other.m_repr_ix) {
                    case NIL:   return std::partial_ordering::greater;
                    case BOOL:  return m_repr.b <=> other.m_repr.b;
                    case INT:   return (Int)m_repr.b <=> other.m_repr.i;
                    case UINT:  return (UInt)m_repr.b <=> other.m_repr.u;
                    case FLOAT: return (Float)m_repr.b <=> other.m_repr.f;
                    case STR:   return std::partial_ordering::less;
                    default:    return std::partial_ordering::unordered;
                }
            }
            case INT: {
                switch (other.m_repr_ix) {
                    case NIL:   return std::partial_ordering::greater;
                    case BOOL:  return m_repr.i <=> other.to_int();
                    case INT:   return m_repr.i <=> other.m_repr.i;
                    case UINT:  return compare(m_repr.i, other.m_repr.u);
                    case FLOAT: return compare(m_repr.i, other.m_repr.f);
                    case STR:   return std::partial_ordering::less;
                    default:    return std::partial_ordering::unordered;
                }
            }
            case UINT: {
                switch (other.m_repr_ix) {
                    case NIL:   return std::partial_ordering::greater;
                    case BOOL:  return m_repr.u <=> other.to_uint();
                    case INT:   return compare(m_repr.u, other.m_repr.i);
                    case UINT:  return m_repr.u <=> other.m_repr.u;
                    case FLOAT: return compare(m_repr.u, other.m_repr.f);
                    case STR:   return std::partial_ordering::less;
                    default:    return std::partial_ordering::unordered;
                }
            }
            case FLOAT: {
                switch (other.m_repr_ix) {
                    case NIL:   return std::partial_ordering::greater;
                    case BOOL:  return m_repr.f <=> other.to_float();
                    case INT:   return compare(m_repr.f, other.m_repr.i);
                    case UINT:  return compare(m_repr.f, other.m_repr.u);
                    case FLOAT: return m_repr.f <=> other.m_repr.f;
                    case STR:   return std::partial_ordering::less;
                    default:    return std::partial_ordering::unordered;
                }
            }
            case STR: {
                switch (other.m_repr_ix) {
                    case NIL:   return std::partial_ordering::greater;
                    case BOOL:  return std::partial_ordering::greater;
                    case INT:   return std::partial_ordering::greater;
                    case UINT:  return std::partial_ordering::greater;
                    case FLOAT: return std::partial_ordering::greater;
                    case STR:   return m_repr.s.data() <=> other.m_repr.s.data();
                    default:    return std::partial_ordering::unordered;
                }
            }
            default: {
                return std::partial_ordering::unordered;
            }
        }
    }

    ReprIX type() const   { return m_repr_ix; }
    auto type_name() const { return type_name(m_repr_ix); }

    /// Returns true if the Key contains the data type, T
    /// @tparam T One of the data types defined in the Repr union.
    template <typename T>
    bool is_type() const { return m_repr_ix == get_repr_ix<T>(); }

    /// Returns true if the Key is an INT or UINT
    bool is_any_int() const { return m_repr_ix == INT || m_repr_ix == UINT; }

    /// Returns true if the Key is a INT, UINT, or FLOAT
    bool is_num() const     { return m_repr_ix >= INT && m_repr_ix <= FLOAT; }

    /// Unchecked access to the the backing data
    /// @tparam T One of the data types defined in the Repr union.
    template <typename T> T as() const requires is_byvalue<T> && std::is_same<T, bool>::value  { return m_repr.b; }
    template <typename T> T as() const requires is_byvalue<T> && std::is_same<T, Int>::value   { return m_repr.i; }
    template <typename T> T as() const requires is_byvalue<T> && std::is_same<T, UInt>::value  { return m_repr.u; }
    template <typename T> T as() const requires is_byvalue<T> && std::is_same<T, Float>::value { return m_repr.f; }

    template <typename T> T as() const requires std::is_same<T, StringView>::value {
        if (m_repr_ix != STR) throw wrong_type(m_repr_ix);
        return m_repr.s.data();
    }

    /// Convert the backing data to a boolean.
    /// Nil converts to false.
    /// Numeric types are converted via C++ cast to bool.
    /// String data is converted by calling `nodel::str_to_bool` (see nodel/support/string.h).
    bool to_bool() const {
        switch (m_repr_ix) {
            case BOOL:  return m_repr.b;
            case INT:   return (bool)m_repr.i;
            case UINT:  return (bool)m_repr.u;
            case FLOAT: return (bool)m_repr.f;
            case STR:   return str_to_bool(m_repr.s.data());
            default:    return false;
        }
    }

    /// Convert the backing data to a signed integer.
    /// Numeric types are converted via C++ cast to Int.
    /// String data is converted by calling `nodel::str_to_int` (see nodel/support/string.h).
    Int to_int() const {
        switch (m_repr_ix) {
            case BOOL:  return (Int)m_repr.b;
            case INT:   return m_repr.i;
            case UINT:  return (Int)m_repr.u;
            case FLOAT: return (Int)m_repr.f;
            case STR:   return str_to_int(m_repr.s.data());
            default: // TODO
                return std::numeric_limits<Int>::max();
        }
    }

    /// Convert the backing data to an unsigned integer.
    /// Numeric types are converted via C++ cast to UInt.
    /// String data is converted by calling `nodel::str_to_uint` (see nodel/support/string.h).
    UInt to_uint() const {
        switch (m_repr_ix) {
            case BOOL:  return (UInt)m_repr.b;
            case INT:   return (UInt)m_repr.i;
            case UINT:  return m_repr.u;
            case FLOAT: return (UInt)m_repr.f;
            case STR:   return str_to_uint(m_repr.s.data());
            default:  // TODO
                return std::numeric_limits<UInt>::max();
        }
    }

    /// Convert the backing data to floating point.
    /// Numeric types are converted via C++ cast to Float.
    /// String data is converted by calling `nodel::str_to_float` (see nodel/support/string.h).
    Float to_float() const {
        switch (m_repr_ix) {
            case BOOL:  return (Float)m_repr.b;
            case INT:   return (Float)m_repr.i;
            case UINT:  return (Float)m_repr.u;
            case FLOAT: return m_repr.f;
            case STR:   return str_to_float(m_repr.s.data());
            default:  // TODO
                return std::numeric_limits<Float>::max();
        }
    }

    /// Convert a Key to a string representation of a nodel::OPath step.
    /// @param stream The output stream where the string is written.
    /// @param is_first Should be true for the first step in a path.
    /// - A path step converted with this function can be deserialize by the
    ///   OPath class.
    /// - A boolean Key is converted to `[0]` or `[1]`.
    /// - An integer Key is converted to a string of the form, `[<integer>]`.
    /// - A float key is converted to a string of the form, `[<float>]`.
    /// - If `is_first` is true, a non-empty string key made only of ASCII
    ///   letters, digits and underscores is converted to a string of the form,
    ///   `<string>`.
    /// - If `is_first` is false, such a string key is converted to a string
    ///   of the form, `.<string>`.
    /// - Any other string key is converted to a string of the form,
    ///   `["<string>"]`, with `"` and `\` escaped by a backslash.
    void to_step(std::ostream& stream, bool is_first = false) const {
        switch (m_repr_ix) {
            case BOOL:  stream << (m_repr.b? "[1]": "[0]"); break;
            case INT:   stream << '[' << nodel::int_to_str(m_repr.i) << ']'; break;
            case UINT:  stream << '[' << nodel::int_to_str(m_repr.u) << ']'; break;
            case FLOAT: stream << '[' << nodel::float_to_str(m_repr.f) << ']'; break;
            case STR: {
                auto str = m_repr.s.data();
                auto is_dot_char = [] (char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; };
                if (str.empty() || !std::all_of(str.begin(), str.end(), is_dot_char)) {
                    stream << '[' << quoted(m_repr.s.data()) << ']';
                } else {
                    if (!is_first) stream << '.';
                    stream << m_repr.s.data();
                }
                break;
            }
            default:
                throw wrong_type(m_repr_ix);
        }
    }

    /// Convert the Key data to a string and write to an output stream.
    /// @param stream The output stream where the string will be written.
    void to_str(std::ostream& stream) const {
        switch (m_repr_ix) {
            case NIL:   stream << "nil"; break;
            case BOOL:  stream << (m_repr.b? "true": "false"); break;
            case INT:   stream << nodel::int_to_str(m_repr.i); break;
            case UINT:  stream << nodel::int_to_str(m_repr.u); break;
            case FLOAT: stream << nodel::float_to_str(m_repr.f); break;
            case STR:   stream << m_repr.s.data(); break;
            default:    throw wrong_type(m_repr_ix);
        }
    }

    /// Convert the Key data to a string.
    String to_str() const {
        switch (m_repr_ix) {
            case NIL:   return "nil";
            case BOOL:  return (m_repr.b? "true": "false");
            case INT:   return nodel::int_to_str(m_repr.i);
            case UINT:  return nodel::int_to_str(m_repr.u);
            case FLOAT: return nodel::float_to_str(m_repr.f);
            case STR: {
                auto str = m_repr.s.data();
                return {str.data(), str.size()};
            }
            default:
                throw wrong_type(m_repr_ix);
        }
    }

    /// Convert the Key data to a JSON string.
    String to_json() const {
        switch (m_repr_ix) {
            case NIL:   return "null";
            case BOOL:  return m_repr.b? "true": "false";
            case INT:   return nodel::int_to_str(m_repr.i);
            case UINT:  return nodel::int_to_str(m_repr.u);
            case FLOAT: return nodel::float_to_str(m_repr.f);
            case STR: {
                StringStream ss;
                ss << std::quoted(m_repr.s.data());
                return ss.str();
            }
            default:
                throw wrong_type(m_repr_ix);
        }
    }

    /// Return the hash value of the Key.
    /// - Numeric keys that compare equal have the same hash, so a FLOAT with
    ///   an integral value hashes like the equal INT or UINT.
    /// - All NaN keys have the same hash.
    size_t hash() const {
        switch (m_repr_ix) {
            case NIL:   return 0;
            case BOOL:  return (size_t)m_repr.b;
            case INT:   return (size_t)m_repr.i;
            case UINT:  return (size_t)m_repr.u;
            case FLOAT: return float_hash(m_repr.f);
            case STR:   return m_repr.s.hash();
            default:    throw wrong_type(m_repr_ix);
        }
    }

    /// Return the hash of a float, matching the hash of an equal INT or UINT.
    /// - All NaN values have the same hash.
    static size_t float_hash(Float f) {
        constexpr Float two_63 = 9223372036854775808.0;   // 2^63
        constexpr Float two_64 = 18446744073709551616.0;  // 2^64
        if (std::trunc(f) == f) {
            if (f >= -two_63 && f < two_63) return (size_t)(Int)f;
            if (f >= 0 && f < two_64)       return (size_t)(UInt)f;
        }
        if (std::isnan(f)) return std::hash<Float>{}(std::numeric_limits<Float>::quiet_NaN());
        return std::hash<Float>{}(f);
    }

    static WrongType wrong_type(ReprIX actual)                  { return type_name(actual); };
    static WrongType wrong_type(ReprIX actual, ReprIX expected) { return {type_name(actual), type_name(expected)}; };

  private:
    bool is_nan() const { return m_repr_ix == FLOAT && std::isnan(m_repr.f); }

    void release() {
        m_repr.z = nullptr;
        m_repr_ix = NIL;
    }

    template <typename T> ReprIX get_repr_ix() const {
        if constexpr (std::is_same<T, bool>::value)          return BOOL;
        else if constexpr (std::is_same<T, Int>::value)      return INT;
        else if constexpr (std::is_same<T, UInt>::value)     return UINT;
        else if constexpr (std::is_same<T, Float>::value)    return FLOAT;
        else if constexpr (std::is_same<T, intern_t>::value) return STR;
        else if constexpr (std::is_same<T, String>::value)   return STR;
        throw wrong_type(m_repr_ix);
    }

  private:
    Repr m_repr;
    ReprIX m_repr_ix;

  friend std::ostream& operator<< (std::ostream& ostream, const Key& key);
  friend struct python::Support;
};


inline
Key operator ""_key (const char* str, size_t size) {
    return intern_string_literal(StringView{str, size});
}

inline
std::ostream& operator<< (std::ostream& ostream, const Key& key) {
    key.to_str(ostream);
    return ostream;
}

struct KeyHash
{
    size_t operator () (const Key& key) const {
        return key.hash();
    }
};

} // namespace nodel


namespace std {

//////////////////////////////////////////////////////////////////////////////
/// Key hash function support
//////////////////////////////////////////////////////////////////////////////
template<>
struct hash<nodel::Key>
{
    std::size_t operator () (const nodel::Key& key) const noexcept {
      return key.hash();
    }
};

} // namespace std


namespace nodel {

/////////////////////////////////////////////////////////////////////////////
/// Hash table encoding of a Key (see nodel/htable/codec.hxx).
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

} // namespace nodel
