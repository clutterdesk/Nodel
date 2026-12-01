/// @file
/// @b License: @n Apache License v2.0
/// @copyright Robert Dunnagan
#pragma once

#include <nodel/tar/detail.hxx>

#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <unordered_set>

namespace nodel::tar {

/////////////////////////////////////////////////////////////////////////////
/// Writes a tar archive, optionally compressed with gzip.
/// - Entries are written in the order they are added, as POSIX ustar
///   headers.  A PAX extended header is added for a name that doesn't fit
///   ustar, or a size of 8 GiB or more.
/// - close() writes the end-of-archive blocks, and pads the archive to a
///   multiple of 10240 bytes.
/// - The output is never seeked, so it may be any ostream.
/// - If an add fails part way, the archive is not valid; discard it.
/////////////////////////////////////////////////////////////////////////////
class TarFileWriter
{
  public:
    /// Creates (or truncates) the file at @p path.
    /// @param level The zlib compression level, for Compression::GZIP.
    /// @throw TarError if the file can't be created.
    explicit TarFileWriter(const std::filesystem::path& path,
                           Compression compression = Compression::NONE,
                           int level = Z_DEFAULT_COMPRESSION);

    /// Writes the archive to @p out, which must outlive the writer.
    explicit TarFileWriter(std::ostream& out,
                           Compression compression = Compression::NONE,
                           int level = Z_DEFAULT_COMPRESSION);

    /// Calls close(), ignoring errors.  Call close() explicitly to see them.
    ~TarFileWriter();

    TarFileWriter(const TarFileWriter&) = delete;
    TarFileWriter& operator = (const TarFileWriter&) = delete;

    /// Adds a file entry named @p name holding @p data.
    /// @throw TarError if @p name is invalid or already added, the writer is
    ///   closed, or the output fails.
    void add(std::string_view name, std::string_view data, uint32_t mode = 0644);

    /// Adds a file entry named @p name holding the rest of @p in.
    /// - If @p in is seekable, its data is streamed; otherwise it's read
    ///   into memory first, since the header holds the size.
    /// @throw TarError as the other add(), or if reading @p in fails.
    void add(std::string_view name, std::istream& in, uint32_t mode = 0644);

    /// Adds a directory entry.  A trailing '/' is appended to @p name if
    /// it's missing.
    void add_directory(std::string_view name, uint32_t mode = 0755);

    /// Writes the end of the archive and flushes (and closes) the output.
    /// Further calls do nothing.
    /// @throw TarError if the output fails.
    void close();

    bool is_closed() const { return m_closed; }

  private:
    void check_name(const std::string& name);
    void write_header(const std::string& name, Type type, uint64_t size, uint32_t mode);
    void write_padding(uint64_t size);
    void write(std::string_view bytes);
    void write_out(std::string_view bytes);

    std::unique_ptr<std::ofstream> mp_file;
    std::ostream* mp_out = nullptr;
    std::optional<detail::GzipDeflater> m_gzip;
    uint64_t m_pos = 0;  ///< position in the uncompressed archive
    std::time_t m_mtime = std::time(nullptr);
    std::unordered_set<std::string> m_names;
    bool m_closed = false;
};


inline
TarFileWriter::TarFileWriter(const std::filesystem::path& path, Compression compression, int level) {
    mp_file = std::make_unique<std::ofstream>(path, std::ios::out | std::ios::binary | std::ios::trunc);
    if (!mp_file->is_open())
        throw TarError("unable to create tar archive: " + path.string());
    mp_out = mp_file.get();
    if (compression == Compression::GZIP) m_gzip.emplace(level);
}

inline
TarFileWriter::TarFileWriter(std::ostream& out, Compression compression, int level) : mp_out{&out} {
    if (compression == Compression::GZIP) m_gzip.emplace(level);
}

inline
TarFileWriter::~TarFileWriter() {
    try { close(); } catch (...) {}
}

inline
void TarFileWriter::check_name(const std::string& name) {
    if (m_closed) throw TarError("tar archive is closed");
    if (name.empty() || name == "/") throw TarError("tar entry name is empty");
    if (name.front() == '/') throw TarError("tar entry name is absolute: " + name);
    if (name.find('\0') != std::string::npos) throw TarError("tar entry name contains NUL");
    if (m_names.count(name) > 0) throw TarError("duplicate tar entry name: " + name);
}

inline
void TarFileWriter::add(std::string_view name, std::string_view data, uint32_t mode) {
    std::string entry_name{name};
    check_name(entry_name);
    write_header(entry_name, Type::FILE, data.size(), mode);
    write(data);
    write_padding(data.size());
    m_names.insert(std::move(entry_name));
}

inline
void TarFileWriter::add(std::string_view name, std::istream& in, uint32_t mode) {
    std::string entry_name{name};
    check_name(entry_name);

    std::streamoff size = -1;
    auto start = in.tellg();
    if (start >= 0) {
        in.seekg(0, std::ios::end);
        auto end = in.tellg();
        in.seekg(start);
        if (end >= start && in) size = end - start;
        in.clear();
    }

    if (size < 0) {
        std::string data;
        char buf[detail::chunk_size];
        while (in.read(buf, sizeof(buf)) || in.gcount() > 0)
            data.append(buf, (size_t)in.gcount());
        if (in.bad()) throw TarError("error reading tar entry data: " + entry_name);
        add(name, data, mode);
        return;
    }

    write_header(entry_name, Type::FILE, (uint64_t)size, mode);
    uint64_t remain = (uint64_t)size;
    char buf[detail::chunk_size];
    while (remain > 0) {
        in.read(buf, (std::streamsize)std::min<uint64_t>(remain, sizeof(buf)));
        auto n = (size_t)in.gcount();
        if (n == 0 || in.bad()) throw TarError("error reading tar entry data: " + entry_name);
        write(std::string_view{buf, n});
        remain -= n;
    }
    write_padding((uint64_t)size);
    m_names.insert(std::move(entry_name));
}

inline
void TarFileWriter::add_directory(std::string_view name, uint32_t mode) {
    std::string dir_name{name};
    if (dir_name.empty() || dir_name.back() != '/') dir_name += '/';
    check_name(dir_name);
    write_header(dir_name, Type::DIRECTORY, 0, mode);
    m_names.insert(std::move(dir_name));
}

inline
void TarFileWriter::write_header(const std::string& name, Type type, uint64_t size, uint32_t mode) {
    using namespace detail;

    // fit the name into the name and prefix fields, if possible
    std::string_view short_name = name, prefix;
    bool fits = name.size() <= name_size;
    if (!fits) {
        // split at a '/' so the prefix and the rest fit (a trailing '/' isn't a split)
        auto limit = std::min(name.size() - 1, prefix_size);
        for (auto slash = name.rfind('/', limit); slash != std::string::npos && slash > 0; slash = name.rfind('/', slash - 1)) {
            if (name.size() - slash - 1 > name_size) break;
            if (slash < name.size() - 1) {
                prefix = std::string_view{name}.substr(0, slash);
                short_name = std::string_view{name}.substr(slash + 1);
                fits = true;
                break;
            }
        }
    }
    bool big = size > max_octal_size;

    if (!fits || big) {
        std::string records;
        if (!fits) records += pax_record("path", name);
        if (big) records += pax_record("size", std::to_string(size));
        std::string pax_name = "PaxHeaders/" + std::string{name.substr(0, 80)};
        if (pax_name.back() == '/') pax_name.pop_back();
        write_header(pax_name, Type(type_pax_entry), records.size(), 0644);
        write(records);
        write_padding(records.size());
        if (!fits) {
            short_name = std::string_view{name}.substr(0, name_size);
            prefix = {};
        }
    }

    char hdr[block_size] = {};
    std::memcpy(hdr + off_name, short_name.data(), short_name.size());
    put_octal(hdr + off_mode, len_mode, mode & 07777);
    put_octal(hdr + off_uid, len_uid, 0);
    put_octal(hdr + off_gid, len_gid, 0);
    put_octal(hdr + off_size, len_size, big? 0: size);
    put_octal(hdr + off_mtime, len_mtime, m_mtime < 0? 0: (uint64_t)m_mtime);
    hdr[off_type] = char(type);
    std::memcpy(hdr + off_magic, "ustar\0", 6);
    std::memcpy(hdr + off_version, "00", 2);
    std::memcpy(hdr + off_prefix, prefix.data(), prefix.size());
    put_checksum(hdr);
    write(std::string_view{hdr, block_size});
}

inline
void TarFileWriter::write_padding(uint64_t size) {
    static const char zeros[detail::block_size] = {};
    auto pad = detail::round_up(size) - size;
    if (pad > 0) write(std::string_view{zeros, (size_t)pad});
}

inline
void TarFileWriter::close() {
    if (m_closed) return;
    m_closed = true;

    // two zero blocks, then pad to a whole record
    std::string tail(2 * detail::block_size, '\0');
    auto end = m_pos + tail.size();
    tail.resize(tail.size() + (detail::record_size - end % detail::record_size) % detail::record_size, '\0');
    write(tail);

    if (m_gzip) m_gzip->write({}, true, [this] (std::string_view out) { write_out(out); });

    mp_out->flush();
    if (mp_file) mp_file->close();
    if (mp_out->fail()) throw TarError("error writing tar archive");
}

inline
void TarFileWriter::write(std::string_view bytes) {
    if (m_gzip) {
        m_gzip->write(bytes, false, [this] (std::string_view out) { write_out(out); });
    } else {
        write_out(bytes);
    }
    m_pos += bytes.size();
}

inline
void TarFileWriter::write_out(std::string_view bytes) {
    mp_out->write(bytes.data(), (std::streamsize)bytes.size());
    if (!*mp_out) throw TarError("error writing tar archive");
}

} // namespace nodel::tar
