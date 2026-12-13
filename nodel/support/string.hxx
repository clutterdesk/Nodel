/// @b License: @n Apache License v2.0
/// @copyright Robert Dunnagan
#pragma once

#include <assert.h>
#include <algorithm>
#include <string>
#include <sstream>
#include <charconv>
#include <cstdint>
#include <cstring>
#include <iomanip>

#include <nodel/support/types.hxx>
#include <nodel/support/exception.hxx>

namespace nodel {

// string quoting, in case std::quoted method is slow
inline
std::string quoted(const std::string& str) {
  std::stringstream ss;
  ss << std::quoted(str);
  return ss.str();
}

inline
std::string int_to_str(int32_t v) {
    char buf[12];
    auto len = std::snprintf(buf, 11, "%d", v);
    assert (len > 0);
    return {buf, (size_t)len};
}

inline
std::string int_to_str(int64_t v) {
    char buf[24];
    auto len = std::snprintf(buf, 23, "%lld", v);
    assert (len > 0);
    return {buf, (size_t)len};
}

inline
std::string int_to_str(uint32_t v) {
    char buf[12];
    auto len = std::snprintf(buf, 11, "%u", v);
    assert (len > 0);
    return {buf, (size_t)len};
}

inline
std::string int_to_str(uint64_t v) {
    char buf[24];
    auto len = std::snprintf(buf, 23, "%llu", v);
    assert (len > 0);
    return {buf, (size_t)len};
}

namespace detail::ryu {

// Shortest round-trip conversion of a double to decimal, ported from Ryu by Ulf Adams
// (https://github.com/ulfjack/ryu, Apache License v2.0), the algorithm that libc++ and the
// Microsoft STL use for std::to_chars. The power-of-5 tables use Ryu's compact form: every 26th
// power is stored and the rest are computed from it, with 2-bit corrections in the OFFSETS tables.

inline constexpr int MANTISSA_BITS = 52;
inline constexpr int EXPONENT_BIAS = 1023;
inline constexpr int POW5_BITCOUNT = 125;
inline constexpr int POW5_INV_BITCOUNT = 125;
inline constexpr uint32_t POW5_STEP = 26;

inline constexpr uint64_t POW5[26] = {
    1u, 5u, 25u, 125u,
    625u, 3125u, 15625u, 78125u,
    390625u, 1953125u, 9765625u, 48828125u,
    244140625u, 1220703125u, 6103515625u, 30517578125u,
    152587890625u, 762939453125u, 3814697265625u, 19073486328125u,
    95367431640625u, 476837158203125u, 2384185791015625u, 11920928955078125u,
    59604644775390625u, 298023223876953125u,
};

// 5^(26 * i), normalized to 125 bits
inline constexpr uint64_t POW5_SPLIT[13][2] = {
    { 0u, 1152921504606846976u },
    { 0u, 1490116119384765625u },
    { 1032610780636961552u, 1925929944387235853u },
    { 7910200175544436838u, 1244603055572228341u },
    { 16941905809032713930u, 1608611746708759036u },
    { 13024893955298202172u, 2079081953128979843u },
    { 6607496772837067824u, 1343575221513417750u },
    { 17332926989895652603u, 1736530273035216783u },
    { 13037379183483547984u, 2244412773384604712u },
    { 1605989338741628675u, 1450417759929778918u },
    { 9630225068416591280u, 1874621017369538693u },
    { 665883850346957067u, 1211445438634777304u },
    { 14931890668723713708u, 1565756531257009982u },
};

inline constexpr uint32_t POW5_OFFSETS[21] = {
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x40000000, 0x59695995,
    0x55545555, 0x56555515, 0x41150504, 0x40555410, 0x44555145, 0x44504540,
    0x45555550, 0x40004000, 0x96440440, 0x55565565, 0x54454045, 0x40154151,
    0x55559155, 0x51405555, 0x00000105,
};

// 2^(pow5bits(26 * i) - 1 + 125) / 5^(26 * i), rounded up
inline constexpr uint64_t POW5_INV_SPLIT[15][2] = {
    { 1u, 2305843009213693952u },
    { 5955668970331000884u, 1784059615882449851u },
    { 8982663654677661702u, 1380349269358112757u },
    { 7286864317269821294u, 2135987035920910082u },
    { 7005857020398200553u, 1652639921975621497u },
    { 17965325103354776697u, 1278668206209430417u },
    { 8928596168509315048u, 1978643211784836272u },
    { 10075671573058298858u, 1530901034580419511u },
    { 597001226353042382u, 1184477304306571148u },
    { 1527430471115325346u, 1832889850782397517u },
    { 12533209867169019542u, 1418129833677084982u },
    { 5577825024675947042u, 2194449627517475473u },
    { 11006974540203867551u, 1697873161311732311u },
    { 10313493231639821582u, 1313665730009899186u },
    { 12701016819766672773u, 2032799256770390445u },
};

inline constexpr uint32_t POW5_INV_OFFSETS[22] = {
    0x54544554, 0x04055545, 0x10041000, 0x00400414, 0x40010000, 0x41155555,
    0x00000454, 0x00010044, 0x40000000, 0x44000041, 0x50454450, 0x55550054,
    0x51655554, 0x40004000, 0x01000001, 0x00010500, 0x51515411, 0x05555554,
    0x50411500, 0x40040000, 0x05040110, 0x00000000,
};

// floor(log2(5^e)) + 1, which is the bit length of 5^e for 0 <= e <= 3528
constexpr int32_t pow5bits(int32_t e) { return (int32_t)(((uint32_t)e * 1217359) >> 19) + 1; }
// floor(log10(2^e)) for 0 <= e <= 1650
constexpr uint32_t log10_pow2(int32_t e) { return ((uint32_t)e * 78913) >> 18; }
// floor(log10(5^e)) for 0 <= e <= 2620
constexpr uint32_t log10_pow5(int32_t e) { return ((uint32_t)e * 732923) >> 20; }

// Returns the low 64 bits of a * b and stores the high 64 bits in *hi.
inline uint64_t umul128(uint64_t a, uint64_t b, uint64_t* hi) {
#if defined(__SIZEOF_INT128__)
    auto p = (unsigned __int128)a * b;
    *hi = (uint64_t)(p >> 64);
    return (uint64_t)p;
#else
    uint64_t a_lo = (uint32_t)a, a_hi = a >> 32;
    uint64_t b_lo = (uint32_t)b, b_hi = b >> 32;
    uint64_t b00 = a_lo * b_lo, b01 = a_lo * b_hi, b10 = a_hi * b_lo, b11 = a_hi * b_hi;
    uint64_t mid1 = b10 + (b00 >> 32);
    uint64_t mid2 = b01 + (uint32_t)mid1;
    *hi = b11 + (mid1 >> 32) + (mid2 >> 32);
    return (mid2 << 32) | (uint32_t)b00;
#endif
}

// (hi:lo) >> dist, for 0 < dist < 64
inline uint64_t shiftright128(uint64_t lo, uint64_t hi, uint32_t dist) {
    assert (dist > 0 && dist < 64);
    return (hi << (64 - dist)) | (lo >> dist);
}

// 5^i normalized to POW5_BITCOUNT bits, for 0 <= i < 338
inline void compute_pow5(uint32_t i, uint64_t* result) {
    uint32_t base = i / POW5_STEP;
    uint32_t base2 = base * POW5_STEP;
    const uint64_t* mul = POW5_SPLIT[base];
    if (i == base2) {
        result[0] = mul[0];
        result[1] = mul[1];
        return;
    }
    uint64_t m = POW5[i - base2];
    uint64_t high1;
    uint64_t low1 = umul128(m, mul[1], &high1);
    uint64_t high0;
    uint64_t low0 = umul128(m, mul[0], &high0);
    uint64_t sum = high0 + low1;
    if (sum < high0) ++high1;
    uint32_t delta = pow5bits(i) - pow5bits(base2);
    result[0] = shiftright128(low0, sum, delta) + ((POW5_OFFSETS[i / 16] >> ((i % 16) << 1)) & 3);
    result[1] = shiftright128(sum, high1, delta);
}

// 2^(pow5bits(i) - 1 + POW5_INV_BITCOUNT) / 5^i rounded up, for 0 <= i < 352
inline void compute_inv_pow5(uint32_t i, uint64_t* result) {
    uint32_t base = (i + POW5_STEP - 1) / POW5_STEP;
    uint32_t base2 = base * POW5_STEP;
    const uint64_t* mul = POW5_INV_SPLIT[base];
    if (i == base2) {
        result[0] = mul[0];
        result[1] = mul[1];
        return;
    }
    uint64_t m = POW5[base2 - i];
    uint64_t high1;
    uint64_t low1 = umul128(m, mul[1], &high1);
    uint64_t high0;
    uint64_t low0 = umul128(m, mul[0] - 1, &high0);
    uint64_t sum = high0 + low1;
    if (sum < high0) ++high1;
    uint32_t delta = pow5bits(base2) - pow5bits(i);
    result[0] = shiftright128(low0, sum, delta) + 1 + ((POW5_INV_OFFSETS[i / 16] >> ((i % 16) << 1)) & 3);
    result[1] = shiftright128(sum, high1, delta);
}

// (m * mul) >> j, for 64 < j < 128
inline uint64_t mul_shift(uint64_t m, const uint64_t* mul, int32_t j) {
    uint64_t high1;
    uint64_t low1 = umul128(m, mul[1], &high1);
    uint64_t high0;
    umul128(m, mul[0], &high0);
    uint64_t sum = high0 + low1;
    if (sum < high0) ++high1;
    return shiftright128(sum, high1, (uint32_t)(j - 64));
}

inline bool multiple_of_pow5(uint64_t value, uint32_t p) {
    uint32_t count = 0;
    for (; value % 5 == 0; value /= 5) ++count;
    return count >= p;
}

inline bool multiple_of_pow2(uint64_t value, uint32_t p) {
    assert (p < 64);
    return (value & ((1ull << p) - 1)) == 0;
}

inline uint32_t decimal_length(uint64_t v) {
    uint32_t len = 1;
    for (; v >= 10; v /= 10) ++len;
    return len;
}

struct Decimal {
    uint64_t mantissa;  // shortest decimal digits
    int32_t exponent;   // value is mantissa * 10^exponent
};

// The shortest decimal that rounds to the double with the given IEEE fields, choosing the one
// closest to the exact value when several have the same length. Requires a finite, non-zero value.
inline Decimal shortest(uint64_t ieee_mantissa, uint32_t ieee_exponent) {
    int32_t e2;
    uint64_t m2;
    if (ieee_exponent == 0) {
        e2 = 1 - EXPONENT_BIAS - MANTISSA_BITS - 2;
        m2 = ieee_mantissa;
    } else {
        e2 = (int32_t)ieee_exponent - EXPONENT_BIAS - MANTISSA_BITS - 2;
        m2 = (1ull << MANTISSA_BITS) | ieee_mantissa;
    }
    bool accept_bounds = (m2 & 1) == 0;

    // The interval of values that round to this double is (mm, mp) * 2^e2, or [mm, mp] * 2^e2
    // if accept_bounds; the lower gap is half as wide at a power of 2.
    uint64_t mv = 4 * m2;
    uint32_t mm_shift = ieee_mantissa != 0 || ieee_exponent <= 1;

    // Convert mv, mp and mm to a decimal power base.
    uint64_t vr, vp, vm;
    int32_t e10;
    bool vm_is_trailing_zeros = false;
    bool vr_is_trailing_zeros = false;
    uint64_t mul[2];
    if (e2 >= 0) {
        uint32_t q = log10_pow2(e2) - (e2 > 3);
        e10 = (int32_t)q;
        int32_t k = POW5_INV_BITCOUNT + pow5bits((int32_t)q) - 1;
        int32_t i = -e2 + (int32_t)q + k;
        compute_inv_pow5(q, mul);
        vr = mul_shift(4 * m2, mul, i);
        vp = mul_shift(4 * m2 + 2, mul, i);
        vm = mul_shift(4 * m2 - 1 - mm_shift, mul, i);
        if (q <= 21) {
            // At most one of mp, mv and mm is a multiple of 5.
            if (mv % 5 == 0) {
                vr_is_trailing_zeros = multiple_of_pow5(mv, q);
            } else if (accept_bounds) {
                vm_is_trailing_zeros = multiple_of_pow5(mv - 1 - mm_shift, q);
            } else {
                vp -= multiple_of_pow5(mv + 2, q);
            }
        }
    } else {
        uint32_t q = log10_pow5(-e2) - (-e2 > 1);
        e10 = (int32_t)q + e2;
        int32_t i = -e2 - (int32_t)q;
        int32_t k = pow5bits(i) - POW5_BITCOUNT;
        int32_t j = (int32_t)q - k;
        compute_pow5((uint32_t)i, mul);
        vr = mul_shift(4 * m2, mul, j);
        vp = mul_shift(4 * m2 + 2, mul, j);
        vm = mul_shift(4 * m2 - 1 - mm_shift, mul, j);
        if (q <= 1) {
            // mv = 4 * m2 always has at least two trailing 0 bits.
            vr_is_trailing_zeros = true;
            if (accept_bounds) {
                // mm = mv - 1 - mm_shift has 1 trailing 0 bit iff mm_shift == 1.
                vm_is_trailing_zeros = mm_shift == 1;
            } else {
                // mp = mv + 2 always has at least one trailing 0 bit.
                --vp;
            }
        } else if (q < 63) {
            vr_is_trailing_zeros = multiple_of_pow2(mv, q);
        }
    }

    // Find the shortest decimal in the interval.
    int32_t removed = 0;
    uint8_t last_removed_digit = 0;
    uint64_t output;
    if (vm_is_trailing_zeros || vr_is_trailing_zeros) {
        // general case, which is rare
        for (; vp / 10 > vm / 10; ++removed) {
            vm_is_trailing_zeros &= vm % 10 == 0;
            vr_is_trailing_zeros &= last_removed_digit == 0;
            last_removed_digit = (uint8_t)(vr % 10);
            vr /= 10;
            vp /= 10;
            vm /= 10;
        }
        if (vm_is_trailing_zeros) {
            for (; vm % 10 == 0; ++removed) {
                vr_is_trailing_zeros &= last_removed_digit == 0;
                last_removed_digit = (uint8_t)(vr % 10);
                vr /= 10;
                vp /= 10;
                vm /= 10;
            }
        }
        if (vr_is_trailing_zeros && last_removed_digit == 5 && vr % 2 == 0) {
            // round to even if the exact value is .....50..0
            last_removed_digit = 4;
        }
        // take vr + 1 if vr is outside the interval or must round up
        output = vr + ((vr == vm && (!accept_bounds || !vm_is_trailing_zeros)) || last_removed_digit >= 5);
    } else {
        // common case
        bool round_up = false;
        if (vp / 100 > vm / 100) {
            round_up = vr % 100 >= 50;
            vr /= 100;
            vp /= 100;
            vm /= 100;
            removed += 2;
        }
        for (; vp / 10 > vm / 10; ++removed) {
            round_up = vr % 10 >= 5;
            vr /= 10;
            vp /= 10;
            vm /= 10;
        }
        output = vr + (vr == vm || round_up);
    }
    return {output, e10 + removed};
}

// Writes the exact decimal digits of the integer-valued double m2 * 2^e2, where 0 <= e2 < 43.
inline char* write_integer(char* p, uint64_t m2, int32_t e2) {
    // little-endian 32-bit limbs of m2 << e2, which is below 2^96
    uint32_t limbs[3];
    uint64_t lo = e2 == 0 ? m2 : m2 << e2;
    uint64_t hi = e2 == 0 ? 0 : m2 >> (64 - e2);
    limbs[0] = (uint32_t)lo;
    limbs[1] = (uint32_t)(lo >> 32);
    limbs[2] = (uint32_t)hi;

    // base 10^9 chunks, least significant first
    uint32_t chunks[4];
    int n_chunks = 0;
    int top = 2;
    while (top > 0 && limbs[top] == 0) --top;
    while (top > 0 || limbs[0] >= 1000000000u) {
        uint64_t rem = 0;
        for (int i = top; i >= 0; --i) {
            uint64_t cur = (rem << 32) | limbs[i];
            limbs[i] = (uint32_t)(cur / 1000000000u);
            rem = cur % 1000000000u;
        }
        chunks[n_chunks++] = (uint32_t)rem;
        while (top > 0 && limbs[top] == 0) --top;
    }
    chunks[n_chunks++] = limbs[0];

    char tmp[12];
    int len = 0;
    for (uint32_t v = chunks[n_chunks - 1]; v > 0 || len == 0; v /= 10) tmp[len++] = (char)('0' + v % 10);
    while (len > 0) *p++ = tmp[--len];
    for (int c = n_chunks - 2; c >= 0; --c) {
        uint32_t v = chunks[c];
        for (int i = 8; i >= 0; --i, v /= 10) p[i] = (char)('0' + v % 10);
        p += 9;
    }
    return p;
}

} // namespace detail::ryu

/// @brief Writes the shortest decimal representation of a double that parses back to the same
/// value, with the same output as std::to_chars(first, last, value), except that NaN is always
/// written as "nan" or "-nan".
/// std::to_chars for floating point is unavailable before macOS 13.3.
/// @return As std::to_chars: {end of output, errc{}} or {last, errc::value_too_large}.
inline
std::to_chars_result to_chars(char* first, char* last, double value) {
    using namespace detail::ryu;

    // Long enough for any output, such as "-2.2250738585072014e-308".
    char buf[32];
    char* p = buf;

    uint64_t bits;
    std::memcpy(&bits, &value, sizeof(bits));
    uint64_t ieee_mantissa = bits & ((1ull << MANTISSA_BITS) - 1);
    uint32_t ieee_exponent = (uint32_t)((bits >> MANTISSA_BITS) & 0x7ff);
    if (bits >> 63) *p++ = '-';

    if (ieee_exponent == 0x7ff) {
        const char* s = ieee_mantissa == 0 ? "inf" : "nan";
        p = std::copy(s, s + 3, p);
    } else if (ieee_exponent == 0 && ieee_mantissa == 0) {
        *p++ = '0';
    } else {
        Decimal dec = shortest(ieee_mantissa, ieee_exponent);
        char digits[17];
        int32_t n_digits = (int32_t)decimal_length(dec.mantissa);
        uint64_t m = dec.mantissa;
        for (int32_t i = n_digits - 1; i >= 0; --i, m /= 10) digits[i] = (char)('0' + m % 10);

        // fixed or scientific notation, whichever is shorter, preferring fixed on a tie
        int32_t lower = n_digits == 1 ? -3 : -(n_digits + 3);
        int32_t upper = n_digits == 1 ? 4 : 5;
        int32_t exp = dec.exponent;
        if (exp >= 0 && exp <= upper) {
            // An integer. Ryu's digits padded with zeros may differ from the exact value when
            // it is 2^53 or more, so write the exact value as std::to_chars does.
            int32_t e2 = (ieee_exponent == 0 ? 1 : (int32_t)ieee_exponent) - EXPONENT_BIAS - MANTISSA_BITS;
            uint64_t m2 = ieee_exponent == 0 ? ieee_mantissa : (1ull << MANTISSA_BITS) | ieee_mantissa;
            if (e2 < 0) {
                p = write_integer(p, m2 >> -e2, 0);
            } else {
                p = write_integer(p, m2, e2);
            }
        } else if (exp < 0 && exp >= lower) {
            int32_t whole_digits = n_digits + exp;
            if (whole_digits > 0) {
                p = std::copy(digits, digits + whole_digits, p);
                *p++ = '.';
                p = std::copy(digits + whole_digits, digits + n_digits, p);
            } else {
                *p++ = '0';
                *p++ = '.';
                p = std::fill_n(p, -whole_digits, '0');
                p = std::copy(digits, digits + n_digits, p);
            }
        } else {
            int32_t sci_exp = exp + n_digits - 1;
            *p++ = digits[0];
            if (n_digits > 1) {
                *p++ = '.';
                p = std::copy(digits + 1, digits + n_digits, p);
            }
            *p++ = 'e';
            *p++ = sci_exp < 0 ? '-' : '+';
            uint32_t abs_exp = (uint32_t)(sci_exp < 0 ? -sci_exp : sci_exp);
            if (abs_exp >= 100) *p++ = (char)('0' + abs_exp / 100);
            *p++ = (char)('0' + abs_exp / 10 % 10);
            *p++ = (char)('0' + abs_exp % 10);
        }
    }

    auto len = p - buf;
    if (last - first < len) return {last, std::errc::value_too_large};
    return {std::copy(buf, p, first), std::errc{}};
}

inline
std::string float_to_str(double v) {
    // Shortest representation that parses back to the same value.
    char buf[32];
    auto [end, ec] = nodel::to_chars(buf, buf + sizeof(buf), v);
    assert (ec == std::errc{});
    return {buf, (size_t)(end - buf)};
}

inline
bool str_to_bool(const StringView& str) {
    return (str == "true" || str == "1");
}

struct InvalidNumber : public NodelException
{
    InvalidNumber(const StringView& str, const char* type)
      : NodelException(make_message(str, type)) {}

    static std::string make_message(const StringView& str, const char* type) {
        std::stringstream ss;
        ss << "Invalid " << type << ": " << std::quoted(std::string{str});
        return ss.str();
    }
};

namespace detail {

// Kept out of line so the throw does not bloat the inlined parse fast path.
[[noreturn]] NODEL_COLD NODEL_NOINLINE
inline void throw_invalid_number(const StringView& str, const char* type) {
    throw InvalidNumber(str, type);
}

// Parse the entire string as an integer, accepting an optional leading '+'.
// Throws InvalidNumber if the string is empty, contains anything other than
// the number, or is out of range for T.
template <typename T>
inline T str_to_integral(const StringView& str, const char* type) {
    const char* beg = str.data();
    const char* end = beg + str.size();
    if (beg != end && *beg == '+') {
        ++beg;
        if (beg != end && *beg == '-') throw_invalid_number(str, type);
    }
    T value;
    auto [ptr, ec] = std::from_chars(beg, end, value);
    if (ec != std::errc{} || ptr != end) [[unlikely]]
        throw_invalid_number(str, type);
    return value;
}

} // namespace detail

inline
Int str_to_int(const StringView& str) {
    return detail::str_to_integral<Int>(str, "integer");
}

inline
UInt str_to_uint(const StringView& str) {
    return detail::str_to_integral<UInt>(str, "unsigned integer");
}

inline
Float str_to_float(const StringView& str) {
    // TODO: throw errors?
    // strtold requires a null-terminated string, which a StringView may not be
    // (interned strings and substrings are not), so parse a terminated copy.
    char buf[64];
    if (str.size() < sizeof(buf)) {
        str.copy(buf, str.size());
        buf[str.size()] = 0;
        return std::strtold(buf, nullptr);
    }
    return std::strtold(String{str}.c_str(), nullptr);
}

inline
StringView substr(const StringView& str, int start) {
    if (start < 0) start += str.size();
    return str.substr(start);
}

inline
StringView substr(const StringView& str, int start, int end) {
    if (start < 0) start += str.size();
    if (end < 0) end += str.size();
    return str.substr(start, end);
}

inline
StringView ltrim(const StringView& str) {
    auto it = str.cbegin();
    auto end = str.cend();
    while (it != end && std::isspace(static_cast<unsigned char>(*it))) ++it;
    return str.substr(std::distance(str.cbegin(), it));
}

inline
StringView rtrim(const StringView& str) {
    auto it = str.crbegin();
    auto end = str.crend();
    while (it != end && std::isspace(static_cast<unsigned char>(*it))) ++it;
    return str.substr(0, str.size() - std::distance(str.crbegin(), it));
}

inline
StringView trim(const StringView& str) {
    return rtrim(ltrim(str));
}

} // nodel namespace

