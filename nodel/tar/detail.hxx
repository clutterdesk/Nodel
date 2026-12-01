/// @file
/// @b License: @n Apache License v2.0
/// @copyright Robert Dunnagan
#pragma once

#include <zlib.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <ctime>
#include <istream>
#include <map>
#include <stdexcept>
#include <streambuf>
#include <string>
#include <string_view>
#include <vector>

namespace nodel::tar {

/// Thrown for a malformed, truncated or unsupported tar archive, or misuse
/// of a TarFileReader or TarFileWriter.
class TarError : public std::runtime_error
{
  public:
    using std::runtime_error::runtime_error;
};

/// Compression of a whole tar archive.
enum class Compression
{
    NONE,
    GZIP
};

/// Entry types (the ustar typeflag).
enum class Type : char
{
    FILE         = '0',
    HARD_LINK    = '1',
    SYMLINK      = '2',
    CHAR_DEVICE  = '3',
    BLOCK_DEVICE = '4',
    DIRECTORY    = '5',
    FIFO         = '6',
    CONTIGUOUS   = '7'
};

/// Description of one entry of a tar archive.
struct TarEntry
{
    std::string name;                 ///< '/'-separated; directories end in '/'.
    Type        type = Type::FILE;
    uint64_t    size = 0;
    uint32_t    mode = 0;
    std::time_t mtime = 0;            ///< Seconds since the epoch (UTC).
    std::string link_name;            ///< Target of a link.
    uint64_t    data_offset = 0;      ///< Offset of the data in the uncompressed archive.

    bool is_directory() const { return type == Type::DIRECTORY; }

    /// Returns true for a regular file, whose data can be read.
    bool is_file() const {
        return (type == Type::FILE || type == Type(0) || type == Type::CONTIGUOUS) && !is_directory();
    }
};

namespace detail {

constexpr size_t   block_size        = 512;
constexpr size_t   record_size       = 20 * block_size;
constexpr size_t   chunk_size        = 64 * 1024;

constexpr size_t   name_size         = 100;
constexpr size_t   prefix_size       = 155;

// header field offsets and lengths
constexpr size_t   off_name = 0,       len_name = 100;
constexpr size_t   off_mode = 100,     len_mode = 8;
constexpr size_t   off_uid = 108,      len_uid = 8;
constexpr size_t   off_gid = 116,      len_gid = 8;
constexpr size_t   off_size = 124,     len_size = 12;
constexpr size_t   off_mtime = 136,    len_mtime = 12;
constexpr size_t   off_chksum = 148,   len_chksum = 8;
constexpr size_t   off_type = 156;
constexpr size_t   off_link = 157,     len_link = 100;
constexpr size_t   off_magic = 257;
constexpr size_t   off_version = 263;
constexpr size_t   off_prefix = 345,   len_prefix = 155;

constexpr char     type_gnu_long_name = 'L';
constexpr char     type_gnu_long_link = 'K';
constexpr char     type_pax_entry     = 'x';
constexpr char     type_pax_global    = 'g';

constexpr uint64_t max_octal_size     = 077777777777ULL;  ///< Largest size in 11 octal digits.

inline uint64_t round_up(uint64_t n) {
    return (n + block_size - 1) / block_size * block_size;
}

inline bool is_zero_block(const char* p) {
    return std::all_of(p, p + block_size, [] (char c) { return c == 0; });
}

/// Returns the string in a NUL-padded header field.
inline std::string get_string(const char* p, size_t len) {
    return std::string{p, strnlen(p, len)};
}

/// Parses a numeric header field: octal, or GNU base-256 when the high bit
/// of the first byte is set.
inline uint64_t get_number(const char* p, size_t len) {
    auto b = reinterpret_cast<const unsigned char*>(p);
    if (b[0] & 0x80) {
        if (b[0] & 0x40) throw TarError("negative number in tar header");
        uint64_t v = b[0] & 0x3f;
        for (size_t i = 1; i < len; ++i) {
            if (v >> 56) throw TarError("number in tar header is too large");
            v = (v << 8) | b[i];
        }
        return v;
    }

    size_t i = 0;
    while (i < len && (p[i] == ' ' || p[i] == 0)) ++i;
    uint64_t v = 0;
    for (; i < len && p[i] != ' ' && p[i] != 0; ++i) {
        if (p[i] < '0' || p[i] > '7') throw TarError("bad number in tar header");
        if (v >> 61) throw TarError("number in tar header is too large");
        v = (v << 3) | uint64_t(p[i] - '0');
    }
    return v;
}

/// Returns true if @p hdr has a valid checksum.  Both the unsigned sum
/// (POSIX) and the signed sum (some old tars) are accepted.
inline bool check_checksum(const char* hdr) {
    uint64_t expect;
    try { expect = get_number(hdr + off_chksum, len_chksum); } catch (TarError&) { return false; }
    int64_t usum = 0, ssum = 0;
    for (size_t i = 0; i < block_size; ++i) {
        bool in_field = i >= off_chksum && i < off_chksum + len_chksum;
        usum += in_field? ' ': (unsigned char)hdr[i];
        ssum += in_field? ' ': (signed char)hdr[i];
    }
    return int64_t(expect) == usum || int64_t(expect) == ssum;
}

/// Writes @p v as zero-padded octal, followed by a NUL, in a field of
/// @p len bytes.  Returns false if it doesn't fit.
inline bool put_octal(char* p, size_t len, uint64_t v) {
    p[len - 1] = 0;
    for (size_t i = len - 1; i-- > 0; ) {
        p[i] = char('0' + (v & 7));
        v >>= 3;
    }
    return v == 0;
}

/// Writes the checksum of @p hdr into it.
inline void put_checksum(char* hdr) {
    std::memset(hdr + off_chksum, ' ', len_chksum);
    uint64_t sum = 0;
    for (size_t i = 0; i < block_size; ++i) sum += (unsigned char)hdr[i];
    put_octal(hdr + off_chksum, 7, sum);  // six digits, NUL, and the space already there
}

/// Parses the records of a PAX extended header, "<len> <key>=<value>\n".
inline std::map<std::string, std::string> parse_pax(std::string_view data) {
    std::map<std::string, std::string> records;
    size_t pos = 0;
    while (pos < data.size()) {
        if (data[pos] == 0) break;  // NUL padding
        size_t len = 0, i = pos;
        for (; i < data.size() && data[i] >= '0' && data[i] <= '9'; ++i) {
            len = len * 10 + size_t(data[i] - '0');
            if (len > data.size()) throw TarError("bad PAX header");
        }
        if (i == pos || i >= data.size() || data[i] != ' ' || len < i - pos + 3 || len > data.size() - pos)
            throw TarError("bad PAX header");
        std::string_view rec = data.substr(i + 1, pos + len - i - 1);
        if (rec.back() != '\n') throw TarError("bad PAX header");
        rec.remove_suffix(1);
        auto eq = rec.find('=');
        if (eq == std::string_view::npos) throw TarError("bad PAX header");
        records[std::string{rec.substr(0, eq)}] = std::string{rec.substr(eq + 1)};
        pos += len;
    }
    return records;
}

/// Returns the PAX record "<len> <key>=<value>\n".
inline std::string pax_record(std::string_view key, std::string_view value) {
    size_t body = key.size() + value.size() + 3;  // ' ', '=' and '\n'
    size_t len = body + 1;
    while (std::to_string(len).size() + body != len) len = std::to_string(len).size() + body;
    std::string rec = std::to_string(len);
    rec += ' ';
    rec += key;
    rec += '=';
    rec += value;
    rec += '\n';
    return rec;
}

/// Parses a decimal PAX value, ignoring any fractional part.
inline uint64_t pax_number(const std::string& value, const char* key) {
    uint64_t v = 0;
    size_t i = 0;
    for (; i < value.size() && value[i] >= '0' && value[i] <= '9'; ++i) {
        if (v > (UINT64_MAX - 9) / 10) throw TarError(std::string{"bad PAX "} + key);
        v = v * 10 + uint64_t(value[i] - '0');
    }
    if (i == 0 || (i < value.size() && value[i] != '.')) throw TarError(std::string{"bad PAX "} + key);
    return v;
}

/// Returns the decompressed contents of the gzip stream @p in, which may
/// hold several concatenated members.
inline std::string gunzip(std::istream& in) {
    z_stream z{};
    if (inflateInit2(&z, MAX_WBITS + 16) != Z_OK) throw TarError("zlib inflateInit2 failed");
    struct End { z_stream& z; ~End() { inflateEnd(&z); } } end{z};

    std::vector<char> ibuf(chunk_size);
    std::string out;
    char obuf[chunk_size];
    bool member_end = false;
    for (;;) {
        if (z.avail_in == 0) {
            in.read(ibuf.data(), (std::streamsize)ibuf.size());
            if (in.bad()) throw TarError("error reading gzip stream");
            z.next_in = reinterpret_cast<Bytef*>(ibuf.data());
            z.avail_in = (uInt)in.gcount();
            if (z.avail_in == 0) {
                if (member_end) return out;
                throw TarError("gzip stream is truncated");
            }
        }
        if (member_end) {
            // another member follows; ignore trailing NUL padding
            if (std::all_of(z.next_in, z.next_in + z.avail_in, [] (Bytef b) { return b == 0; })) {
                z.avail_in = 0;
                continue;
            }
            inflateReset(&z);
            member_end = false;
        }
        z.next_out = reinterpret_cast<Bytef*>(obuf);
        z.avail_out = (uInt)sizeof(obuf);
        int ret = inflate(&z, Z_NO_FLUSH);
        out.append(obuf, sizeof(obuf) - z.avail_out);
        if (ret == Z_STREAM_END) {
            member_end = true;
        } else if (ret != Z_OK && ret != Z_BUF_ERROR) {
            std::string msg = "gzip stream is corrupt";
            if (z.msg) { msg += ": "; msg += z.msg; }
            throw TarError(msg);
        }
    }
}

/// RAII wrapper of a gzip deflate stream.
class GzipDeflater
{
  public:
    explicit GzipDeflater(int level) {
        if (deflateInit2(&z, level, Z_DEFLATED, MAX_WBITS + 16, 8, Z_DEFAULT_STRATEGY) != Z_OK)
            throw TarError("zlib deflateInit2 failed");
    }
    ~GzipDeflater() { deflateEnd(&z); }
    GzipDeflater(const GzipDeflater&) = delete;
    GzipDeflater& operator = (const GzipDeflater&) = delete;

    /// Compresses @p input and passes each chunk of output to @p sink; with
    /// @p finish the stream is finished.
    template <typename Sink>
    void write(std::string_view input, bool finish, Sink&& sink) {
        char out[chunk_size];
        size_t pos = 0;
        for (;;) {
            auto n = std::min<size_t>(input.size() - pos, 1u << 30);
            z.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(input.data() + pos));
            z.avail_in = (uInt)n;
            bool last = (pos + n == input.size());
            int flush = (finish && last)? Z_FINISH: Z_NO_FLUSH;
            int ret;
            do {
                z.next_out = reinterpret_cast<Bytef*>(out);
                z.avail_out = (uInt)sizeof(out);
                ret = deflate(&z, flush);
                if (ret == Z_STREAM_ERROR) throw TarError("zlib deflate failed");
                size_t produced = sizeof(out) - z.avail_out;
                if (produced > 0) sink(std::string_view{out, produced});
            } while (z.avail_out == 0 || (flush == Z_FINISH && ret != Z_STREAM_END));
            pos += n;
            if (last) break;
        }
    }

  private:
    z_stream z{};
};

/// A read-only stream buffer over a range of a source stream.
/// - The buffer seeks the source before each read, so several entries of
///   the same source can be read at once, but not from several threads.
class RangeStreambuf : public std::streambuf
{
  public:
    RangeStreambuf(std::istream& src, uint64_t offset, uint64_t size)
      : m_src{src}, m_pos{offset}, m_end{offset + size}, m_buf(std::min<uint64_t>(size, chunk_size) + 1) {}

  protected:
    int_type underflow() override {
        if (gptr() < egptr()) return traits_type::to_int_type(*gptr());
        auto n = (size_t)std::min<uint64_t>(m_buf.size(), m_end - m_pos);
        if (n == 0) return traits_type::eof();
        m_src.clear();
        m_src.seekg((std::streamoff)m_pos);
        m_src.read(m_buf.data(), (std::streamsize)n);
        if ((size_t)m_src.gcount() != n) throw TarError("tar archive is truncated");
        m_pos += n;
        setg(m_buf.data(), m_buf.data(), m_buf.data() + n);
        return traits_type::to_int_type(*gptr());
    }

  private:
    std::istream& m_src;
    uint64_t m_pos;
    uint64_t m_end;
    std::vector<char> m_buf;
};

/// An istream that owns a RangeStreambuf.  Errors from the buffer are
/// rethrown as TarError rather than only setting badbit.
class EntryIStream : public std::istream
{
  public:
    EntryIStream(std::istream& src, uint64_t offset, uint64_t size)
      : std::istream{nullptr}, m_buf{src, offset, size}
    {
        rdbuf(&m_buf);
        exceptions(std::ios::badbit);
    }

  private:
    RangeStreambuf m_buf;
};

} // namespace detail
} // namespace nodel::tar
