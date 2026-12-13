/// @b License: @n Apache License v2.0
/// @copyright Robert Dunnagan
#pragma once

#include <nodel/filesystem/FileSystem.hxx>

#include <algorithm>
#include <cstdint>
#include <memory>
#include <streambuf>
#include <string>
#include <vector>

namespace nodel::filesystem {

/////////////////////////////////////////////////////////////////////////////
/// An open file of a remote FileSystem, with positioned I/O.
/// - Implementations close the file in their destructor, if close() was not
///   called, ignoring errors.
/// - Implementations should keep their connection alive (for example, with a
///   std::shared_ptr) so the file stays usable after the FileSystem is gone.
/////////////////////////////////////////////////////////////////////////////
class RemoteFile
{
  public:
    virtual ~RemoteFile() = default;

    /// Reads up to @p size bytes at @p offset.
    /// @return Returns the number of bytes read, which is 0 at the end of the file.
    /// @throw FileSystemError
    virtual size_t pread(uint64_t offset, char* buf, size_t size) = 0;

    /// Writes up to @p size bytes at @p offset.
    /// @return Returns the number of bytes written, which is greater than 0.
    /// @throw FileSystemError
    virtual size_t pwrite(uint64_t offset, const char* buf, size_t size) = 0;

    /// Closes the file.
    /// @throw FileSystemError
    virtual void close() = 0;
};


namespace impl {

/// A seekable input stream buffer over RemoteFile::pread.
class RemoteReadBuf : public std::streambuf
{
  public:
    RemoteReadBuf(std::unique_ptr<RemoteFile> p_file, uint64_t size, size_t buf_size)
      : mp_file{std::move(p_file)}, m_size{size}, m_buf(std::max<size_t>(buf_size, 1)) {
        setg(m_buf.data(), m_buf.data(), m_buf.data());
    }

    const std::string& error_message() const { return m_error; }

  protected:
    int_type underflow() override {
        if (gptr() < egptr()) return traits_type::to_int_type(*gptr());
        uint64_t offset = m_buf_pos + uint64_t(egptr() - eback());
        size_t count = 0;
        try {
            count = mp_file->pread(offset, m_buf.data(), m_buf.size());
        } catch (const std::exception& exc) {
            m_error = exception_message(exc);
            throw;  // the istream catches this, and sets badbit
        }
        m_buf_pos = offset;
        setg(m_buf.data(), m_buf.data(), m_buf.data() + count);
        if (count == 0) return traits_type::eof();
        return traits_type::to_int_type(*gptr());
    }

    std::streamsize showmanyc() override {
        uint64_t pos = m_buf_pos + uint64_t(gptr() - eback());
        return (pos < m_size)? std::streamsize(m_size - pos): -1;
    }

    pos_type seekoff(off_type off, std::ios_base::seekdir dir, std::ios_base::openmode which) override {
        if (!(which & std::ios_base::in)) return pos_type(off_type(-1));
        int64_t base = 0;
        switch (dir) {
            case std::ios_base::beg: base = 0; break;
            case std::ios_base::cur: base = int64_t(m_buf_pos + uint64_t(gptr() - eback())); break;
            case std::ios_base::end: base = int64_t(m_size); break;
            default: return pos_type(off_type(-1));
        }
        int64_t pos = base + int64_t(off);
        if (pos < 0) return pos_type(off_type(-1));
        return seekpos(pos_type(off_type(pos)), which);
    }

    pos_type seekpos(pos_type sp, std::ios_base::openmode which) override {
        if (!(which & std::ios_base::in)) return pos_type(off_type(-1));
        off_type off = off_type(sp);
        if (off < 0) return pos_type(off_type(-1));
        uint64_t pos = uint64_t(off);
        uint64_t buf_end = m_buf_pos + uint64_t(egptr() - eback());
        if (pos >= m_buf_pos && pos <= buf_end) {
            setg(eback(), eback() + (pos - m_buf_pos), egptr());
        } else {
            m_buf_pos = pos;
            setg(m_buf.data(), m_buf.data(), m_buf.data());
        }
        return sp;
    }

  private:
    std::unique_ptr<RemoteFile> mp_file;
    uint64_t m_size;
    std::vector<char> m_buf;
    uint64_t m_buf_pos = 0;  ///< The file offset of the start of the buffer.
    std::string m_error;
};

/// An output stream buffer over RemoteFile::pwrite, writing sequentially from offset 0.
class RemoteWriteBuf : public std::streambuf
{
  public:
    RemoteWriteBuf(std::unique_ptr<RemoteFile> p_file, size_t buf_size)
      : mp_file{std::move(p_file)}, m_buf(std::max<size_t>(buf_size, 1)) {
        setp(m_buf.data(), m_buf.data() + m_buf.size());
    }

    const std::string& error_message() const { return m_error; }

    /// Writes the buffer, and closes the file.
    /// @throw FileSystemError
    void close() {
        if (!m_error.empty()) throw FileSystemError(std::string{m_error});
        flush_buffer();
        auto p_file = std::move(mp_file);
        if (p_file) p_file->close();
    }

  protected:
    int_type overflow(int_type ch) override {
        flush_buffer();
        if (!traits_type::eq_int_type(ch, traits_type::eof())) {
            *pptr() = traits_type::to_char_type(ch);
            pbump(1);
        }
        return traits_type::not_eof(ch);
    }

    int sync() override {
        flush_buffer();
        return 0;
    }

  private:
    void flush_buffer() {
        if (!mp_file) throw FileSystemError("file is closed");
        const char* p = pbase();
        size_t remain = size_t(pptr() - pbase());
        try {
            while (remain > 0) {
                auto count = mp_file->pwrite(m_offset, p, remain);
                if (count == 0) throw FileSystemError("write failed");
                p += count;
                remain -= count;
                m_offset += count;
            }
        } catch (const std::exception& exc) {
            if (m_error.empty()) m_error = exception_message(exc);
            throw;  // the ostream catches this, and sets badbit
        }
        setp(m_buf.data(), m_buf.data() + m_buf.size());
    }

    std::unique_ptr<RemoteFile> mp_file;
    std::vector<char> m_buf;
    uint64_t m_offset = 0;
    std::string m_error;
};

} // namespace impl


/////////////////////////////////////////////////////////////////////////////
/// A seekable InputFile that reads a RemoteFile through a buffer.
/////////////////////////////////////////////////////////////////////////////
class RemoteInputFile : public InputFile
{
  public:
    static constexpr size_t default_buf_size = 64 * 1024;

    RemoteInputFile(std::unique_ptr<RemoteFile> p_file, uint64_t size, size_t buf_size = default_buf_size)
      : m_buf{std::move(p_file), size, buf_size} {
        m_size = size;
        rdbuf(&m_buf);
    }

    std::string error_message() const override {
        auto& error = m_buf.error_message();
        return error.empty()? std::string{"read failed"}: error;
    }

  private:
    impl::RemoteReadBuf m_buf;
};

/////////////////////////////////////////////////////////////////////////////
/// An OutputFile that writes a RemoteFile through a buffer.
/////////////////////////////////////////////////////////////////////////////
class RemoteOutputFile : public OutputFile
{
  public:
    static constexpr size_t default_buf_size = 64 * 1024;

    RemoteOutputFile(std::unique_ptr<RemoteFile> p_file, size_t buf_size = default_buf_size)
      : m_buf{std::move(p_file), buf_size} {
        rdbuf(&m_buf);
    }

    void close() override {
        flush();
        if (bad()) {
            auto& error = m_buf.error_message();
            throw FileSystemError(error.empty()? std::string{"write failed"}: std::string{error});
        }
        m_buf.close();
    }

  private:
    impl::RemoteWriteBuf m_buf;
};

} // namespace nodel::filesystem
