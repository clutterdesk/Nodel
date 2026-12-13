/// @file
/// @b License: @n Apache License v2.0
/// @copyright Robert Dunnagan
#pragma once

#include <nodel/tar/detail.hxx>

#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace nodel::tar {

/////////////////////////////////////////////////////////////////////////////
/// Reads a tar archive.
/// - ustar, POSIX (PAX) and GNU archives are supported, including long
///   names, long link names, large sizes, and base-256 numbers.  PAX global
///   headers are ignored.
/// - A gzip-compressed archive is detected and decompressed into memory
///   when the reader is created.
/// - Each header's checksum is checked.  Tar has no checksum of the data.
/// - If an archive holds several entries with the same name, entries()
///   holds them all and find() returns the last, as extraction would.
/// - The streams returned by open() refer to the reader, which must outlive
///   them.  A reader may not be used from more than one thread at once.
/////////////////////////////////////////////////////////////////////////////
class TarFileReader
{
  public:
    /// Opens the archive at @p path and reads its headers.
    /// @throw TarError if the file can't be opened or isn't a valid archive.
    explicit TarFileReader(const std::filesystem::path& path);

    /// Reads the archive from @p p_in, which must be seekable, and which
    /// holds the archive from position 0.
    /// @throw TarError if @p p_in isn't a valid archive.
    explicit TarFileReader(std::unique_ptr<std::istream> p_in);

    TarFileReader(const TarFileReader&) = delete;
    TarFileReader& operator = (const TarFileReader&) = delete;

    /// Returns the entries, in archive order.
    const std::vector<TarEntry>& entries() const { return m_entries; }

    /// Returns the last entry named @p name, or nullptr.  A directory's name
    /// ends in '/'.
    const TarEntry* find(std::string_view name) const;

    /// Returns a stream that reads the data of @p entry.
    /// @throw TarError if the entry isn't a regular file, or the reader is
    ///   closed.
    std::unique_ptr<std::istream> open(const TarEntry& entry);

    /// Returns all the data of @p entry.
    /// @throw TarError as open().
    std::string read(const TarEntry& entry);

    /// Returns the compression of the archive.
    Compression compression() const { return m_compression; }

    /// Closes the underlying file.  The entries remain available, but their
    /// data can no longer be read.
    void close() { mp_in.reset(); }

    bool is_open() const { return mp_in != nullptr; }

    /// Returns the stream that the archive is read from, or nullptr if the
    /// reader is closed.
    const std::istream* input() const { return mp_in.get(); }

  private:
    void init();
    void read_headers();
    void read_at(uint64_t offset, char* buf, size_t size);

    std::unique_ptr<std::istream> mp_in;
    uint64_t m_size = 0;
    Compression m_compression = Compression::NONE;
    std::vector<TarEntry> m_entries;
    std::unordered_map<std::string_view, size_t> m_index;
};


inline
TarFileReader::TarFileReader(const std::filesystem::path& path) {
    auto p_in = std::make_unique<std::ifstream>(path, std::ios::in | std::ios::binary);
    if (!p_in->is_open())
        throw TarError("unable to open tar archive: " + path.string());
    mp_in = std::move(p_in);
    init();
}

inline
TarFileReader::TarFileReader(std::unique_ptr<std::istream> p_in) : mp_in{std::move(p_in)} {
    if (!mp_in) throw TarError("null input stream");
    init();
}

inline
void TarFileReader::init() {
    char magic[2] = {0, 0};
    mp_in->read(magic, 2);
    bool gzip = mp_in->gcount() == 2 && (unsigned char)magic[0] == 0x1f && (unsigned char)magic[1] == 0x8b;
    mp_in->clear();
    mp_in->seekg(0);
    if (gzip) {
        m_compression = Compression::GZIP;
        mp_in = std::make_unique<std::istringstream>(detail::gunzip(*mp_in));
    }
    read_headers();
}

inline
const TarEntry* TarFileReader::find(std::string_view name) const {
    auto it = m_index.find(name);
    return (it == m_index.end())? nullptr: &m_entries[it->second];
}

inline
std::unique_ptr<std::istream> TarFileReader::open(const TarEntry& entry) {
    if (!mp_in) throw TarError("tar archive is closed");
    if (!entry.is_file()) throw TarError("tar entry is not a regular file: " + entry.name);
    if (entry.data_offset > m_size || entry.size > m_size - entry.data_offset)
        throw TarError("tar archive is truncated: " + entry.name);
    return std::make_unique<detail::EntryIStream>(*mp_in, entry.data_offset, entry.size);
}

inline
std::string TarFileReader::read(const TarEntry& entry) {
    auto p_in = open(entry);
    std::string data;
    data.reserve((size_t)std::min<uint64_t>(entry.size, uint64_t(1) << 30));
    char buf[detail::chunk_size];
    while (p_in->read(buf, sizeof(buf)) || p_in->gcount() > 0)
        data.append(buf, (size_t)p_in->gcount());
    return data;
}

inline
void TarFileReader::read_at(uint64_t offset, char* buf, size_t size) {
    if (offset > m_size || size > m_size - offset) throw TarError("tar archive is truncated");
    mp_in->clear();
    mp_in->seekg((std::streamoff)offset);
    mp_in->read(buf, (std::streamsize)size);
    if ((size_t)mp_in->gcount() != size) throw TarError("tar archive is truncated");
}

inline
void TarFileReader::read_headers() {
    using namespace detail;

    mp_in->seekg(0, std::ios::end);
    auto end = mp_in->tellg();
    if (end < 0) throw TarError("tar input is not seekable");
    m_size = (uint64_t)end;

    std::string long_name, long_link;
    std::map<std::string, std::string> pax;
    bool pending = false;  // extended headers waiting for their entry

    char hdr[block_size];
    uint64_t pos = 0;
    for (;;) {
        if (pos == m_size) {
            if (pending) throw TarError("tar archive is truncated");
            break;  // no end-of-archive blocks, which some writers omit
        }
        if (m_size - pos < block_size) {
            if (pos == 0) throw TarError("not a tar archive");
            throw TarError("tar archive is truncated");
        }
        read_at(pos, hdr, block_size);
        if (is_zero_block(hdr)) {
            if (pending) throw TarError("tar archive is truncated");
            break;
        }
        if (!check_checksum(hdr))
            throw TarError(pos == 0? "not a tar archive": "bad tar header checksum");

        char type = hdr[off_type];
        uint64_t size = get_number(hdr + off_size, len_size);
        uint64_t data = pos + block_size;

        auto read_data = [&] () {
            if (size > m_size - data) throw TarError("tar archive is truncated");
            if (size > (uint64_t(1) << 24)) throw TarError("tar extended header is too large");
            std::string s((size_t)size, '\0');
            read_at(data, s.data(), s.size());
            return s;
        };

        if (type == type_gnu_long_name || type == type_gnu_long_link) {
            auto s = read_data();
            s.resize(strnlen(s.data(), s.size()));
            (type == type_gnu_long_name? long_name: long_link) = std::move(s);
            pending = true;
        } else if (type == type_pax_entry) {
            for (auto& [key, value] : parse_pax(read_data()))
                pax[key] = value;
            pending = true;
        } else if (type == type_pax_global) {
            // ignored
        } else {
            TarEntry entry;
            entry.type = Type(type);
            entry.mode = (uint32_t)get_number(hdr + off_mode, len_mode);
            entry.mtime = (std::time_t)get_number(hdr + off_mtime, len_mtime);
            entry.size = size;
            entry.link_name = get_string(hdr + off_link, len_link);
            entry.data_offset = data;

            if (auto it = pax.find("path"); it != pax.end()) {
                entry.name = it->second;
            } else if (!long_name.empty()) {
                entry.name = long_name;
            } else {
                entry.name = get_string(hdr + off_name, len_name);
                bool posix = std::memcmp(hdr + off_magic, "ustar\0", 6) == 0;
                if (posix && hdr[off_prefix] != 0)
                    entry.name = get_string(hdr + off_prefix, len_prefix) + '/' + entry.name;
            }
            if (auto it = pax.find("linkpath"); it != pax.end()) entry.link_name = it->second;
            else if (!long_link.empty()) entry.link_name = long_link;
            if (auto it = pax.find("size"); it != pax.end()) entry.size = size = pax_number(it->second, "size");
            if (auto it = pax.find("mtime"); it != pax.end()) entry.mtime = (std::time_t)pax_number(it->second, "mtime");

            // old archives mark directories with a trailing '/' only
            if (!entry.name.empty() && entry.name.back() == '/' &&
                (entry.type == Type::FILE || entry.type == Type(0)))
                entry.type = Type::DIRECTORY;
            if (entry.is_directory() && !entry.name.empty() && entry.name.back() != '/')
                entry.name += '/';

            // links have no data, whatever their size field holds
            if (entry.type == Type::HARD_LINK || entry.type == Type::SYMLINK) size = 0;
            if (entry.name.empty()) throw TarError("tar entry name is empty");

            m_entries.push_back(std::move(entry));
            long_name.clear();
            long_link.clear();
            pax.clear();
            pending = false;
        }

        if (size > m_size - data) throw TarError("tar archive is truncated");
        pos = data + round_up(size);
        if (pos > m_size) pos = m_size;  // the last entry's padding may be missing
    }

    for (size_t i = 0; i < m_entries.size(); ++i)
        m_index[m_entries[i].name] = i;
}

} // namespace nodel::tar
