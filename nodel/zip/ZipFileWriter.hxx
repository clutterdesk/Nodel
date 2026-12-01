/// @file
/// @b License: @n Apache License v2.0
/// @copyright Robert Dunnagan
#pragma once

#include <nodel/zip/detail.hxx>

#include <filesystem>
#include <fstream>
#include <memory>
#include <ostream>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace nodel::zip {

/////////////////////////////////////////////////////////////////////////////
/// Writes a zip archive.
/// - Entries are written in the order they are added, and the central
///   directory is written by close().
/// - ZIP64 records are written only when they are needed.
/// - The output is never seeked, so it may be any ostream.  Offsets in the
///   archive are relative to where the writer started writing.
/// - If an add fails part way, the archive is not valid; discard it.
/////////////////////////////////////////////////////////////////////////////
class ZipFileWriter
{
  public:
    /// Creates (or truncates) the file at @p path.
    /// @throw ZipError if the file can't be created.
    explicit ZipFileWriter(const std::filesystem::path& path);

    /// Writes the archive to @p out, which must outlive the writer.
    explicit ZipFileWriter(std::ostream& out) : mp_out{&out} {}

    /// Calls close(), ignoring errors.  Call close() explicitly to see them.
    ~ZipFileWriter();

    ZipFileWriter(const ZipFileWriter&) = delete;
    ZipFileWriter& operator = (const ZipFileWriter&) = delete;

    /// Adds a file entry named @p name holding @p data.
    /// @param level The zlib compression level, for Method::DEFLATED.
    /// @throw ZipError if @p name is invalid or already added, the writer is
    ///   closed, or the output fails.
    void add(std::string_view name, std::string_view data,
             Method method = Method::DEFLATED, int level = Z_DEFAULT_COMPRESSION);

    /// Adds a file entry named @p name holding the rest of @p in.
    /// - Deflated data is streamed, followed by a data descriptor.  Stored
    ///   data is read into memory first.
    /// @throw ZipError as the other add(), or if reading @p in fails.
    void add(std::string_view name, std::istream& in,
             Method method = Method::DEFLATED, int level = Z_DEFAULT_COMPRESSION);

    /// Adds a directory entry.  A trailing '/' is appended to @p name if
    /// it's missing.
    void add_directory(std::string_view name);

    /// Writes the central directory and flushes (and closes) the output.
    /// Further calls do nothing.
    /// @throw ZipError if the output fails.
    void close();

    bool is_closed() const { return m_closed; }

  private:
    struct Record
    {
        std::string name;
        uint16_t flags = detail::flag_utf8;
        Method method = Method::STORED;
        uint16_t dos_time = 0;
        uint16_t dos_date = 0;
        uint32_t crc32 = 0;
        uint64_t compressed_size = 0;
        uint64_t size = 0;
        uint64_t offset = 0;
        bool zip64_local = false;
        bool directory = false;
    };

    Record new_record(std::string_view name, Method method);
    void write_local_header(const Record& rec);
    void write_central_header(const Record& rec);
    void write(std::string_view bytes);

    std::unique_ptr<std::ofstream> mp_file;
    std::ostream* mp_out = nullptr;
    uint64_t m_pos = 0;
    std::vector<Record> m_records;
    std::unordered_set<std::string> m_names;
    bool m_closed = false;
};


inline
ZipFileWriter::ZipFileWriter(const std::filesystem::path& path) {
    mp_file = std::make_unique<std::ofstream>(path, std::ios::out | std::ios::binary | std::ios::trunc);
    if (!mp_file->is_open())
        throw ZipError("unable to create zip archive: " + path.string());
    mp_out = mp_file.get();
}

inline
ZipFileWriter::~ZipFileWriter() {
    try { close(); } catch (...) {}
}

inline
ZipFileWriter::Record ZipFileWriter::new_record(std::string_view name, Method method) {
    if (m_closed) throw ZipError("zip archive is closed");
    if (name.empty()) throw ZipError("zip entry name is empty");
    if (name.size() > detail::max16) throw ZipError("zip entry name is too long");
    if (name.front() == '/') throw ZipError("zip entry name is absolute: " + std::string{name});
    if (method != Method::STORED && method != Method::DEFLATED)
        throw ZipError("unsupported zip compression method");
    if (m_names.count(std::string{name}) > 0)
        throw ZipError("duplicate zip entry name: " + std::string{name});

    Record rec;
    rec.name = name;
    rec.method = method;
    rec.offset = m_pos;
    detail::to_dos_time(std::time(nullptr), rec.dos_time, rec.dos_date);
    return rec;
}

inline
void ZipFileWriter::add(std::string_view name, std::string_view data, Method method, int level) {
    auto rec = new_record(name, method);
    rec.size = data.size();
    rec.crc32 = detail::crc32(0, data.data(), data.size());

    std::string compressed;
    std::string_view payload = data;
    if (method == Method::DEFLATED) {
        detail::Deflater deflater{level};
        detail::deflate_chunk(deflater.z, data, true, [&compressed] (std::string_view out) { compressed += out; });
        payload = compressed;
    }
    rec.compressed_size = payload.size();
    rec.zip64_local = rec.size >= detail::max32 || rec.compressed_size >= detail::max32;

    write_local_header(rec);
    write(payload);
    m_names.insert(rec.name);
    m_records.push_back(std::move(rec));
}

inline
void ZipFileWriter::add(std::string_view name, std::istream& in, Method method, int level) {
    if (method == Method::STORED) {
        new_record(name, method);  // validate before reading
        std::string data;
        char buf[detail::chunk_size];
        while (in.read(buf, sizeof(buf)) || in.gcount() > 0)
            data.append(buf, (size_t)in.gcount());
        if (in.bad()) throw ZipError("error reading zip entry data: " + std::string{name});
        add(name, data, method, level);
        return;
    }

    auto rec = new_record(name, method);
    rec.flags |= detail::flag_data_descriptor;
    rec.zip64_local = true;  // the size is unknown, so allow for a large one
    write_local_header(rec);

    detail::Deflater deflater{level};
    auto sink = [this, &rec] (std::string_view out) {
        write(out);
        rec.compressed_size += out.size();
    };
    char buf[detail::chunk_size];
    for (;;) {
        in.read(buf, sizeof(buf));
        auto n = (size_t)in.gcount();
        if (in.bad()) throw ZipError("error reading zip entry data: " + rec.name);
        rec.size += n;
        rec.crc32 = detail::crc32(rec.crc32, buf, n);
        bool last = !in;
        detail::deflate_chunk(deflater.z, std::string_view{buf, n}, last, sink);
        if (last) break;
    }

    std::string desc;
    detail::put32(desc, detail::sig_data_descriptor);
    detail::put32(desc, rec.crc32);
    detail::put64(desc, rec.compressed_size);
    detail::put64(desc, rec.size);
    write(desc);

    m_names.insert(rec.name);
    m_records.push_back(std::move(rec));
}

inline
void ZipFileWriter::add_directory(std::string_view name) {
    std::string dir_name{name};
    if (dir_name.empty() || dir_name.back() != '/') dir_name += '/';
    auto rec = new_record(dir_name, Method::STORED);
    rec.directory = true;
    write_local_header(rec);
    m_names.insert(rec.name);
    m_records.push_back(std::move(rec));
}

inline
void ZipFileWriter::write_local_header(const Record& rec) {
    using namespace detail;
    bool descriptor = (rec.flags & flag_data_descriptor) != 0;
    std::string hdr;
    hdr.reserve(local_header_size + rec.name.size() + 20);
    put32(hdr, sig_local_header);
    put16(hdr, rec.zip64_local? version_zip64: version_default);
    put16(hdr, rec.flags);
    put16(hdr, uint16_t(rec.method));
    put16(hdr, rec.dos_time);
    put16(hdr, rec.dos_date);
    put32(hdr, descriptor? 0: rec.crc32);
    put32(hdr, rec.zip64_local? max32: uint32_t(rec.compressed_size));
    put32(hdr, rec.zip64_local? max32: uint32_t(rec.size));
    put16(hdr, uint16_t(rec.name.size()));
    put16(hdr, rec.zip64_local? 20: 0);
    hdr += rec.name;
    if (rec.zip64_local) {
        put16(hdr, zip64_extra_id);
        put16(hdr, 16);
        put64(hdr, descriptor? 0: rec.size);
        put64(hdr, descriptor? 0: rec.compressed_size);
    }
    write(hdr);
}

inline
void ZipFileWriter::write_central_header(const Record& rec) {
    using namespace detail;
    std::string extra;
    if (rec.size >= max32) put64(extra, rec.size);
    if (rec.compressed_size >= max32) put64(extra, rec.compressed_size);
    if (rec.offset >= max32) put64(extra, rec.offset);
    bool zip64 = !extra.empty();
    if (zip64) {
        std::string field;
        put16(field, zip64_extra_id);
        put16(field, uint16_t(extra.size()));
        extra = field + extra;
    }

    uint16_t version = (zip64 || rec.zip64_local)? version_zip64: version_default;
    uint32_t mode = rec.directory? 040755: 0100644;
    uint32_t ext_attrs = (mode << 16) | (rec.directory? 0x10: 0);

    std::string hdr;
    hdr.reserve(central_header_size + rec.name.size() + extra.size());
    put32(hdr, sig_central_header);
    put16(hdr, made_by_unix | version_zip64);
    put16(hdr, version);
    put16(hdr, rec.flags);
    put16(hdr, uint16_t(rec.method));
    put16(hdr, rec.dos_time);
    put16(hdr, rec.dos_date);
    put32(hdr, rec.crc32);
    put32(hdr, rec.compressed_size >= max32? max32: uint32_t(rec.compressed_size));
    put32(hdr, rec.size >= max32? max32: uint32_t(rec.size));
    put16(hdr, uint16_t(rec.name.size()));
    put16(hdr, uint16_t(extra.size()));
    put16(hdr, 0);  // comment length
    put16(hdr, 0);  // disk number
    put16(hdr, 0);  // internal attributes
    put32(hdr, ext_attrs);
    put32(hdr, rec.offset >= max32? max32: uint32_t(rec.offset));
    hdr += rec.name;
    hdr += extra;
    write(hdr);
}

inline
void ZipFileWriter::close() {
    using namespace detail;
    if (m_closed) return;
    m_closed = true;

    uint64_t cd_offset = m_pos;
    for (const auto& rec : m_records)
        write_central_header(rec);
    uint64_t cd_size = m_pos - cd_offset;
    uint64_t count = m_records.size();

    bool zip64 = count >= max16 || cd_offset >= max32 || cd_size >= max32;
    std::string tail;
    if (zip64) {
        uint64_t zip64_eocd_offset = m_pos;
        put32(tail, sig_zip64_eocd);
        put64(tail, zip64_eocd_size - 12);
        put16(tail, made_by_unix | version_zip64);
        put16(tail, version_zip64);
        put32(tail, 0);  // this disk
        put32(tail, 0);  // central directory disk
        put64(tail, count);
        put64(tail, count);
        put64(tail, cd_size);
        put64(tail, cd_offset);

        put32(tail, sig_zip64_locator);
        put32(tail, 0);
        put64(tail, zip64_eocd_offset);
        put32(tail, 1);
    }

    put32(tail, sig_eocd);
    put16(tail, 0);
    put16(tail, 0);
    put16(tail, count >= max16? max16: uint16_t(count));
    put16(tail, count >= max16? max16: uint16_t(count));
    put32(tail, cd_size >= max32? max32: uint32_t(cd_size));
    put32(tail, cd_offset >= max32? max32: uint32_t(cd_offset));
    put16(tail, 0);  // comment length
    write(tail);

    mp_out->flush();
    if (mp_file) mp_file->close();
    if (mp_out->fail()) throw ZipError("error writing zip archive");
}

inline
void ZipFileWriter::write(std::string_view bytes) {
    mp_out->write(bytes.data(), (std::streamsize)bytes.size());
    if (!*mp_out) throw ZipError("error writing zip archive");
    m_pos += bytes.size();
}

} // namespace nodel::zip
