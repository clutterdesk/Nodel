/// @file
/// @b License: @n Apache License v2.0
/// @copyright Robert Dunnagan
#pragma once

#include <nodel/zip/detail.hxx>

#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace nodel::zip {

/////////////////////////////////////////////////////////////////////////////
/// Reads a zip archive.
/// - Entries may be stored or deflated.  ZIP64 archives are supported, and
///   so are entries written with data descriptors.
/// - Encrypted entries, other compression methods and multi-disk archives
///   are not supported.
/// - Entry data is checked against its CRC-32 and size when the end of the
///   entry is read.
/// - The streams returned by open() refer to the reader, which must outlive
///   them.  A reader may not be used from more than one thread at once.
/////////////////////////////////////////////////////////////////////////////
class ZipFileReader
{
  public:
    /// Opens the archive at @p path and reads its central directory.
    /// @throw ZipError if the file can't be opened or isn't a valid archive.
    explicit ZipFileReader(const std::filesystem::path& path);

    /// Reads the archive from @p p_in, which must be seekable, and which
    /// holds the archive from position 0.
    /// @throw ZipError if @p p_in isn't a valid archive.
    explicit ZipFileReader(std::unique_ptr<std::istream> p_in);

    ZipFileReader(const ZipFileReader&) = delete;
    ZipFileReader& operator = (const ZipFileReader&) = delete;

    /// Returns the entries, in central directory order.
    const std::vector<ZipEntry>& entries() const { return m_entries; }

    /// Returns the entry named @p name, or nullptr.
    const ZipEntry* find(std::string_view name) const;

    /// Returns a stream that reads the (uncompressed) data of @p entry.
    /// - The stream throws ZipError if the data is corrupt, or doesn't match
    ///   the entry's CRC-32 and size when its end is read.
    /// @throw ZipError if the entry is encrypted, uses an unsupported method,
    ///   or the reader is closed.
    std::unique_ptr<std::istream> open(const ZipEntry& entry);

    /// Returns all the (uncompressed) data of @p entry.
    /// @throw ZipError as open(), or if the data doesn't match the entry's
    ///   CRC-32 and size.
    std::string read(const ZipEntry& entry);

    /// Closes the underlying file.  The entries remain available, but their
    /// data can no longer be read.
    void close() { mp_in.reset(); }

    bool is_open() const { return mp_in != nullptr; }

    /// Returns the stream that the archive is read from, or nullptr if the
    /// reader is closed.
    const std::istream* input() const { return mp_in.get(); }

  private:
    void read_directory();
    void read_at(uint64_t offset, char* buf, size_t size);
    uint64_t data_offset(const ZipEntry& entry);

    std::unique_ptr<std::istream> mp_in;
    uint64_t m_size = 0;
    std::vector<ZipEntry> m_entries;
    std::unordered_map<std::string_view, size_t> m_index;
};


inline
ZipFileReader::ZipFileReader(const std::filesystem::path& path) {
    auto p_in = std::make_unique<std::ifstream>(path, std::ios::in | std::ios::binary);
    if (!p_in->is_open())
        throw ZipError("unable to open zip archive: " + path.string());
    mp_in = std::move(p_in);
    read_directory();
}

inline
ZipFileReader::ZipFileReader(std::unique_ptr<std::istream> p_in) : mp_in{std::move(p_in)} {
    if (!mp_in) throw ZipError("null input stream");
    read_directory();
}

inline
const ZipEntry* ZipFileReader::find(std::string_view name) const {
    auto it = m_index.find(name);
    return (it == m_index.end())? nullptr: &m_entries[it->second];
}

inline
std::unique_ptr<std::istream> ZipFileReader::open(const ZipEntry& entry) {
    if (!mp_in) throw ZipError("zip archive is closed");
    if (entry.is_encrypted()) throw ZipError("encrypted zip entries are not supported: " + entry.name);
    if (entry.method != Method::STORED && entry.method != Method::DEFLATED)
        throw ZipError("unsupported zip compression method " + std::to_string(uint16_t(entry.method)) +
                       ": " + entry.name);
    auto offset = data_offset(entry);
    return std::make_unique<detail::EntryIStream>(*mp_in, offset, entry);
}

inline
std::string ZipFileReader::read(const ZipEntry& entry) {
    auto p_in = open(entry);
    std::string data;
    data.reserve((size_t)std::min<uint64_t>(entry.size, uint64_t(1) << 30));
    char buf[detail::chunk_size];
    while (p_in->read(buf, sizeof(buf)) || p_in->gcount() > 0)
        data.append(buf, (size_t)p_in->gcount());
    return data;
}

inline
void ZipFileReader::read_at(uint64_t offset, char* buf, size_t size) {
    if (offset > m_size || size > m_size - offset) throw ZipError("zip archive is truncated");
    mp_in->clear();
    mp_in->seekg((std::streamoff)offset);
    mp_in->read(buf, (std::streamsize)size);
    if ((size_t)mp_in->gcount() != size) throw ZipError("zip archive is truncated");
}

inline
uint64_t ZipFileReader::data_offset(const ZipEntry& entry) {
    char hdr[detail::local_header_size];
    read_at(entry.local_header_offset, hdr, sizeof(hdr));
    if (detail::get32(hdr) != detail::sig_local_header)
        throw ZipError("bad zip local header: " + entry.name);
    uint64_t offset = entry.local_header_offset + sizeof(hdr) + detail::get16(hdr + 26) + detail::get16(hdr + 28);
    if (offset > m_size || entry.compressed_size > m_size - offset)
        throw ZipError("zip archive is truncated: " + entry.name);
    return offset;
}

inline
void ZipFileReader::read_directory() {
    using namespace detail;

    mp_in->seekg(0, std::ios::end);
    auto end = mp_in->tellg();
    if (end < 0) throw ZipError("zip input is not seekable");
    m_size = (uint64_t)end;
    if (m_size < eocd_size) throw ZipError("not a zip archive");

    // find the end of central directory record
    size_t tail_size = (size_t)std::min<uint64_t>(m_size, eocd_size + max_comment_size);
    uint64_t tail_offset = m_size - tail_size;
    std::string tail(tail_size, '\0');
    read_at(tail_offset, tail.data(), tail_size);

    size_t eocd_pos = std::string::npos;
    for (size_t pos = tail_size - eocd_size + 1; pos-- > 0; ) {
        if (get32(tail.data() + pos) == sig_eocd &&
            pos + eocd_size + get16(tail.data() + pos + 20) <= tail_size) {
            eocd_pos = pos;
            break;
        }
    }
    if (eocd_pos == std::string::npos) throw ZipError("not a zip archive");

    const char* eocd = tail.data() + eocd_pos;
    uint64_t eocd_offset = tail_offset + eocd_pos;
    uint32_t disk = get16(eocd + 4);
    uint32_t cd_disk = get16(eocd + 6);
    uint64_t count = get16(eocd + 10);
    uint64_t cd_size = get32(eocd + 12);
    uint64_t cd_offset = get32(eocd + 16);

    // ZIP64 end of central directory
    if (eocd_offset >= zip64_locator_size) {
        char loc[zip64_locator_size];
        read_at(eocd_offset - zip64_locator_size, loc, sizeof(loc));
        if (get32(loc) == sig_zip64_locator) {
            if (get32(loc + 16) > 1) throw ZipError("multi-disk zip archives are not supported");
            char rec[zip64_eocd_size];
            read_at(get64(loc + 8), rec, sizeof(rec));
            if (get32(rec) != sig_zip64_eocd) throw ZipError("bad ZIP64 end of central directory");
            disk = get32(rec + 16);
            cd_disk = get32(rec + 20);
            count = get64(rec + 32);
            cd_size = get64(rec + 40);
            cd_offset = get64(rec + 48);
        }
    }

    if (disk != 0 || cd_disk != 0) throw ZipError("multi-disk zip archives are not supported");
    if (cd_offset > m_size || cd_size > m_size - cd_offset) throw ZipError("zip archive is truncated");
    if (count > cd_size / central_header_size) throw ZipError("bad zip central directory");

    std::string cd((size_t)cd_size, '\0');
    read_at(cd_offset, cd.data(), cd.size());

    m_entries.reserve((size_t)count);
    size_t pos = 0;
    for (uint64_t i = 0; i < count; ++i) {
        if (cd.size() - pos < central_header_size || get32(cd.data() + pos) != sig_central_header)
            throw ZipError("bad zip central directory");
        const char* h = cd.data() + pos;
        size_t name_len = get16(h + 28);
        size_t extra_len = get16(h + 30);
        size_t comment_len = get16(h + 32);
        if (cd.size() - pos - central_header_size < name_len + extra_len + comment_len)
            throw ZipError("bad zip central directory");

        ZipEntry entry;
        entry.flags = get16(h + 8);
        entry.method = Method(get16(h + 10));
        entry.dos_time = get16(h + 12);
        entry.dos_date = get16(h + 14);
        entry.crc32 = get32(h + 16);
        entry.compressed_size = get32(h + 20);
        entry.size = get32(h + 24);
        uint32_t entry_disk = get16(h + 34);
        entry.local_header_offset = get32(h + 42);
        entry.name.assign(h + central_header_size, name_len);

        // ZIP64 extended information
        const char* extra = h + central_header_size + name_len;
        for (size_t x = 0; x + 4 <= extra_len; ) {
            uint16_t id = get16(extra + x);
            size_t len = get16(extra + x + 2);
            if (x + 4 + len > extra_len) break;
            if (id == zip64_extra_id) {
                const char* f = extra + x + 4;
                const char* f_end = f + len;
                auto take64 = [&] (uint64_t& field) {
                    if (f + 8 > f_end) throw ZipError("bad ZIP64 extra field: " + entry.name);
                    field = get64(f);
                    f += 8;
                };
                if (entry.size == max32) take64(entry.size);
                if (entry.compressed_size == max32) take64(entry.compressed_size);
                if (entry.local_header_offset == max32) take64(entry.local_header_offset);
                if (entry_disk == max16) {
                    if (f + 4 > f_end) throw ZipError("bad ZIP64 extra field: " + entry.name);
                    entry_disk = get32(f);
                }
            }
            x += 4 + len;
        }
        if (entry_disk != 0) throw ZipError("multi-disk zip archives are not supported");

        m_entries.push_back(std::move(entry));
        pos += central_header_size + name_len + extra_len + comment_len;
    }

    for (size_t i = 0; i < m_entries.size(); ++i)
        m_index.emplace(m_entries[i].name, i);
}

} // namespace nodel::zip
