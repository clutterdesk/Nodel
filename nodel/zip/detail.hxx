/// @file
/// @b License: @n Apache License v2.0
/// @copyright Robert Dunnagan
#pragma once

#include <ZipLib/extlibs/zlib/zlib.h>

#include <algorithm>
#include <cstdint>
#include <ctime>
#include <istream>
#include <stdexcept>
#include <streambuf>
#include <string>
#include <string_view>
#include <vector>

namespace nodel::zip {

/// Thrown for a malformed, truncated or unsupported zip archive, a CRC or
/// size mismatch, or misuse of a ZipFileReader or ZipFileWriter.
class ZipError : public std::runtime_error
{
  public:
    using std::runtime_error::runtime_error;
};

/// Compression methods supported by ZipFileReader and ZipFileWriter.
enum class Method : uint16_t
{
    STORED   = 0,
    DEFLATED = 8
};

/// Description of one entry of a zip archive, from its central directory.
struct ZipEntry
{
    std::string name;                 ///< UTF-8, '/'-separated; directories end in '/'.
    Method      method = Method::STORED;
    uint32_t    crc32 = 0;
    uint64_t    compressed_size = 0;
    uint64_t    size = 0;             ///< Uncompressed size.
    uint64_t    local_header_offset = 0;
    uint16_t    flags = 0;
    uint16_t    dos_time = 0;
    uint16_t    dos_date = 0;

    bool is_directory() const { return !name.empty() && name.back() == '/'; }
    bool is_encrypted() const { return (flags & 0x0001) != 0; }

    /// Returns the modification time, which zip stores as local time to
    /// a resolution of two seconds.
    std::time_t mtime() const {
        std::tm tm{};
        tm.tm_year = ((dos_date >> 9) & 0x7f) + 80;
        tm.tm_mon  = ((dos_date >> 5) & 0x0f) - 1;
        tm.tm_mday = dos_date & 0x1f;
        tm.tm_hour = (dos_time >> 11) & 0x1f;
        tm.tm_min  = (dos_time >> 5) & 0x3f;
        tm.tm_sec  = (dos_time & 0x1f) * 2;
        tm.tm_isdst = -1;
        return std::mktime(&tm);
    }
};

namespace detail {

constexpr uint32_t sig_local_header      = 0x04034b50;
constexpr uint32_t sig_central_header    = 0x02014b50;
constexpr uint32_t sig_data_descriptor   = 0x08074b50;
constexpr uint32_t sig_eocd              = 0x06054b50;
constexpr uint32_t sig_zip64_eocd        = 0x06064b50;
constexpr uint32_t sig_zip64_locator     = 0x07064b50;

constexpr uint16_t zip64_extra_id        = 0x0001;

constexpr size_t   local_header_size     = 30;
constexpr size_t   central_header_size   = 46;
constexpr size_t   eocd_size             = 22;
constexpr size_t   zip64_eocd_size       = 56;
constexpr size_t   zip64_locator_size    = 20;
constexpr size_t   max_comment_size      = 0xffff;

constexpr uint16_t flag_encrypted        = 0x0001;
constexpr uint16_t flag_data_descriptor  = 0x0008;
constexpr uint16_t flag_utf8             = 0x0800;

constexpr uint16_t version_default       = 20;
constexpr uint16_t version_zip64         = 45;
constexpr uint16_t made_by_unix          = 3 << 8;

constexpr uint32_t max32                 = 0xffffffff;
constexpr uint16_t max16                 = 0xffff;

constexpr size_t   chunk_size            = 64 * 1024;

inline uint16_t get16(const char* p) {
    auto b = reinterpret_cast<const unsigned char*>(p);
    return uint16_t(b[0] | (b[1] << 8));
}

inline uint32_t get32(const char* p) {
    return uint32_t(get16(p)) | (uint32_t(get16(p + 2)) << 16);
}

inline uint64_t get64(const char* p) {
    return uint64_t(get32(p)) | (uint64_t(get32(p + 4)) << 32);
}

inline void put16(std::string& out, uint16_t v) {
    out += char(v & 0xff);
    out += char(v >> 8);
}

inline void put32(std::string& out, uint32_t v) {
    put16(out, uint16_t(v & 0xffff));
    put16(out, uint16_t(v >> 16));
}

inline void put64(std::string& out, uint64_t v) {
    put32(out, uint32_t(v & 0xffffffff));
    put32(out, uint32_t(v >> 32));
}

/// Returns the CRC-32 of @p data, continuing from @p crc.
inline uint32_t crc32(uint32_t crc, const char* data, uint64_t size) {
    while (size > 0) {
        auto n = (uInt)std::min<uint64_t>(size, 1u << 30);
        crc = (uint32_t)::crc32(crc, reinterpret_cast<const Bytef*>(data), n);
        data += n;
        size -= n;
    }
    return crc;
}

/// Converts @p t to MS-DOS time and date, in local time.  Times before
/// 1980, which zip can't represent, become 1980-01-01 00:00:00.
inline void to_dos_time(std::time_t t, uint16_t& dos_time, uint16_t& dos_date) {
    std::tm tm{};
#ifdef _WIN32
    localtime_s(&tm, &t);
#else
    localtime_r(&t, &tm);
#endif
    if (tm.tm_year < 80) {
        dos_time = 0;
        dos_date = (1 << 5) | 1;
        return;
    }
    dos_time = uint16_t((tm.tm_hour << 11) | (tm.tm_min << 5) | (tm.tm_sec / 2));
    dos_date = uint16_t(((tm.tm_year - 80) << 9) | ((tm.tm_mon + 1) << 5) | tm.tm_mday);
}

/// A read-only stream buffer over the data of one entry of an archive.
/// - The data is inflated, if necessary, and its CRC-32 and size are
///   checked when the end is reached; a mismatch throws ZipError.
/// - The buffer seeks the source before each read, so several entries of
///   the same source can be read at once, but not from several threads.
class EntryStreambuf : public std::streambuf
{
  public:
    EntryStreambuf(std::istream& src, uint64_t offset, const ZipEntry& entry)
      : m_src{src}, m_src_pos{offset}, m_src_end{offset + entry.compressed_size},
        m_method{entry.method}, m_expect_crc{entry.crc32}, m_expect_size{entry.size},
        m_out(chunk_size)
    {
        if (m_method == Method::DEFLATED) {
            m_in.resize(chunk_size);
            if (inflateInit2(&m_z, -MAX_WBITS) != Z_OK)
                throw ZipError("zlib inflateInit2 failed");
            m_inflating = true;
        } else if (m_method == Method::STORED) {
            if (entry.compressed_size != entry.size)
                throw ZipError("stored entry sizes differ: " + entry.name);
        }
    }

    ~EntryStreambuf() override {
        if (m_inflating) inflateEnd(&m_z);
    }

    EntryStreambuf(const EntryStreambuf&) = delete;
    EntryStreambuf& operator = (const EntryStreambuf&) = delete;

  protected:
    int_type underflow() override {
        if (gptr() < egptr()) return traits_type::to_int_type(*gptr());
        if (m_done) return traits_type::eof();

        size_t produced = (m_method == Method::STORED)? read_stored(): read_deflated();
        if (produced == 0) return finish();

        m_out_count += produced;
        if (m_out_count > m_expect_size) throw ZipError("zip entry is larger than its recorded size");
        m_crc = crc32(m_crc, m_out.data(), produced);
        setg(m_out.data(), m_out.data(), m_out.data() + produced);
        return traits_type::to_int_type(*gptr());
    }

  private:
    size_t read_source(char* buf, size_t max) {
        auto n = (size_t)std::min<uint64_t>(max, m_src_end - m_src_pos);
        if (n == 0) return 0;
        m_src.clear();
        m_src.seekg((std::streamoff)m_src_pos);
        m_src.read(buf, (std::streamsize)n);
        if ((size_t)m_src.gcount() != n) throw ZipError("zip archive is truncated");
        m_src_pos += n;
        return n;
    }

    size_t read_stored() {
        return read_source(m_out.data(), m_out.size());
    }

    size_t read_deflated() {
        if (m_stream_end) return 0;
        for (;;) {
            if (m_z.avail_in == 0) {
                auto n = read_source(m_in.data(), m_in.size());
                m_z.next_in = reinterpret_cast<Bytef*>(m_in.data());
                m_z.avail_in = (uInt)n;
            }
            bool src_empty = m_z.avail_in == 0;

            m_z.next_out = reinterpret_cast<Bytef*>(m_out.data());
            m_z.avail_out = (uInt)m_out.size();
            int ret = inflate(&m_z, Z_NO_FLUSH);
            size_t produced = m_out.size() - m_z.avail_out;

            if (ret == Z_STREAM_END) {
                m_stream_end = true;
                return produced;
            }
            if (ret == Z_BUF_ERROR && src_empty) throw ZipError("zip entry data is truncated");
            if (ret != Z_OK && ret != Z_BUF_ERROR) {
                std::string msg = "zip entry data is corrupt";
                if (m_z.msg) { msg += ": "; msg += m_z.msg; }
                throw ZipError(msg);
            }
            if (produced > 0) return produced;
        }
    }

    int_type finish() {
        m_done = true;
        if (m_out_count != m_expect_size) throw ZipError("zip entry size mismatch");
        if (m_crc != m_expect_crc) throw ZipError("zip entry CRC mismatch");
        return traits_type::eof();
    }

    std::istream& m_src;
    uint64_t m_src_pos;
    uint64_t m_src_end;
    Method m_method;
    uint32_t m_expect_crc;
    uint64_t m_expect_size;
    uint32_t m_crc = 0;
    uint64_t m_out_count = 0;
    z_stream m_z{};
    bool m_inflating = false;
    bool m_stream_end = false;
    bool m_done = false;
    std::vector<char> m_in;
    std::vector<char> m_out;
};

/// An istream that owns an EntryStreambuf.  Errors from the buffer, such
/// as a CRC mismatch, are rethrown as ZipError rather than only setting
/// badbit.
class EntryIStream : public std::istream
{
  public:
    EntryIStream(std::istream& src, uint64_t offset, const ZipEntry& entry)
      : std::istream{nullptr}, m_buf{src, offset, entry}
    {
        rdbuf(&m_buf);
        exceptions(std::ios::badbit);
    }

  private:
    EntryStreambuf m_buf;
};

/// Feeds @p input to the deflate stream @p z and passes each chunk of output to
/// @p sink; with @p finish the stream is finished.
template <typename Sink>
void deflate_chunk(z_stream& z, std::string_view input, bool finish, Sink&& sink) {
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
            if (ret == Z_STREAM_ERROR) throw ZipError("zlib deflate failed");
            size_t produced = sizeof(out) - z.avail_out;
            if (produced > 0) sink(std::string_view{out, produced});
        } while (z.avail_out == 0 || (flush == Z_FINISH && ret != Z_STREAM_END));
        pos += n;
        if (last) break;
    }
}

/// RAII wrapper of a raw deflate stream.
class Deflater
{
  public:
    explicit Deflater(int level) {
        if (deflateInit2(&z, level, Z_DEFLATED, -MAX_WBITS, 8, Z_DEFAULT_STRATEGY) != Z_OK)
            throw ZipError("zlib deflateInit2 failed");
    }
    ~Deflater() { deflateEnd(&z); }
    Deflater(const Deflater&) = delete;
    Deflater& operator = (const Deflater&) = delete;

    z_stream z{};
};

} // namespace detail
} // namespace nodel::zip
