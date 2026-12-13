/// @b License: @n Apache License v2.0
/// @copyright Robert Dunnagan
#pragma once

#include <nodel/core/Object.hxx>
#include <nodel/support/exception.hxx>
#include <nodel/support/Ref.hxx>
#include <nodel/support/types.hxx>

#include <cerrno>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <istream>
#include <memory>
#include <ostream>
#include <string>
#include <system_error>
#include <vector>

namespace nodel::filesystem {

/////////////////////////////////////////////////////////////////////////////
/// Thrown by FileSystem implementations when an operation fails.
/// - The message does not include the path, which callers add (see
///   FileSystem::describe).
/////////////////////////////////////////////////////////////////////////////
struct FileSystemError : public NodelException
{
    FileSystemError(std::string&& msg) : NodelException{std::forward<std::string>(msg)} {}
};

/// An entry of a directory listing.
struct DirEntry
{
    std::string name;           ///< The file name, without the directory.
    bool is_directory = false;  ///< True for a directory, or a link to one.
};

/// The status of a path.
struct FileStatus
{
    bool exists = false;
    bool is_directory = false;
    uint64_t size = 0;          ///< The size of a regular file, otherwise 0.
};

/////////////////////////////////////////////////////////////////////////////
/// A file opened for reading by FileSystem::open_read.
/// - The stream is seekable.
/////////////////////////////////////////////////////////////////////////////
class InputFile : public std::istream
{
  public:
    InputFile() : std::istream{nullptr} {}

    /// Returns the size of the file when it was opened.
    uint64_t size() const { return m_size; }

    /// Returns a description of the error that made the stream bad.
    virtual std::string error_message() const = 0;

  protected:
    uint64_t m_size = 0;
};

/// Returns the error of @p p_in, if it is an InputFile whose stream is bad,
/// otherwise an empty string.  A reader of an archive reports the failures
/// that the error causes ("archive is truncated", a parse error), but the
/// error itself, such as a lost connection, says more.
inline
std::string input_file_error(const std::istream* p_in) {
    auto p_file = dynamic_cast<const InputFile*>(p_in);
    return (p_file != nullptr && p_file->bad())? p_file->error_message(): std::string{};
}

/////////////////////////////////////////////////////////////////////////////
/// A file opened for writing by FileSystem::open_write.
/// - Call close() to see errors: the destructor closes the file, but ignores
///   them.
/////////////////////////////////////////////////////////////////////////////
class OutputFile : public std::ostream
{
  public:
    OutputFile() : std::ostream{nullptr} {}

    /// Flushes and closes the file.
    /// @throw FileSystemError if any part of the file could not be written.
    virtual void close() = 0;
};

/////////////////////////////////////////////////////////////////////////////
/// The storage behind a filesystem Directory: the local filesystem, or a
/// remote one reached through a network protocol.
/// - Paths are those of the Directory and its descendants (see
///   nodel::filesystem::path).  Remote implementations use the generic
///   (forward slash) form of the path.
/// - Methods throw FileSystemError when an operation fails.
/// - Instances are not thread-safe, like the Objects that use them.
/////////////////////////////////////////////////////////////////////////////
class FileSystem
{
  public:
    using path = std::filesystem::path;

    virtual ~FileSystem() = default;

    /// Called when the Directory is configured from a URI.
    /// @param uri The parts of the URI.
    /// @param root The path of the Directory, taken from the URI, which the
    ///   implementation may change (for example, to remove an SMB share name).
    virtual void configure(const Object& /*uri*/, path& /*root*/) {}

    /// Returns the entries of a directory, excluding "." and "..".
    virtual std::vector<DirEntry> list_directory(const path&) = 0;

    /// Returns the status of a path.  A path that doesn't exist is not an error.
    virtual FileStatus status(const path&) = 0;

    /// Opens a file for reading.
    virtual std::unique_ptr<InputFile> open_read(const path&) = 0;

    /// Creates, or truncates, a file and opens it for writing.
    /// @param binary If false, the local filesystem translates line endings
    ///   on platforms where text and binary files differ.
    virtual std::unique_ptr<OutputFile> open_write(const path&, bool binary) = 0;

    /// Creates a directory.  Its parent must exist.
    virtual void create_directory(const path&) = 0;

    /// Removes a file, or an empty directory.  A path that doesn't exist is not an error.
    virtual void remove(const path&) = 0;

    /// Removes a file, or a directory and its contents.  A path that doesn't exist is not an error.
    virtual void remove_all(const path&) = 0;

    /// Renames a file, replacing @p to if it exists.
    virtual void rename(const path& from, const path& to) = 0;

    /// Returns a description of a path for error messages, such as a URL.
    virtual std::string describe(const path& p) const { return p.string(); }

  private:
    refcnt_t m_ref_count;

  template <typename> friend class ::nodel::Ref;
};


namespace impl {

class LocalInputFile : public InputFile
{
  public:
    LocalInputFile(const std::filesystem::path& path, uint64_t size) {
        m_size = size;
        if (m_buf.open(path, std::ios::in | std::ios::binary) == nullptr)
            throw FileSystemError(std::generic_category().message(errno));
        rdbuf(&m_buf);
    }

    std::string error_message() const override { return std::generic_category().message(errno); }

  private:
    std::filebuf m_buf;
};

class LocalOutputFile : public OutputFile
{
  public:
    LocalOutputFile(const std::filesystem::path& path, bool binary) {
        auto mode = std::ios::out | std::ios::trunc;
        if (binary) mode |= std::ios::binary;
        if (m_buf.open(path, mode) == nullptr)
            throw FileSystemError(std::generic_category().message(errno));
        rdbuf(&m_buf);
    }

    void close() override {
        flush();
        if (bad()) throw FileSystemError(std::generic_category().message(errno));
        if (fail()) throw FileSystemError("ostream::fail()");
        if (m_buf.close() == nullptr) throw FileSystemError(std::generic_category().message(errno));
    }

  private:
    std::filebuf m_buf;
};

inline
FileSystemError fs_error(const std::error_code& ec) {
    return FileSystemError(ec.message());
}

} // namespace impl


/////////////////////////////////////////////////////////////////////////////
/// The local filesystem.
/////////////////////////////////////////////////////////////////////////////
class LocalFileSystem : public FileSystem
{
  public:
    std::vector<DirEntry> list_directory(const path& dir) override {
        std::vector<DirEntry> entries;
        std::error_code ec;
        std::filesystem::directory_iterator it{dir, ec};
        if (ec) throw impl::fs_error(ec);
        for (; it != std::filesystem::directory_iterator{}; it.increment(ec)) {
            if (ec) throw impl::fs_error(ec);
            std::error_code type_ec;
            entries.push_back({it->path().filename().string(), it->is_directory(type_ec)});
        }
        if (ec) throw impl::fs_error(ec);
        return entries;
    }

    FileStatus status(const path& p) override {
        std::error_code ec;
        auto st = std::filesystem::status(p, ec);
        if (st.type() == std::filesystem::file_type::not_found) return {};
        if (ec) throw impl::fs_error(ec);

        FileStatus result{true, std::filesystem::is_directory(st), 0};
        if (std::filesystem::is_regular_file(st)) {
            auto size = std::filesystem::file_size(p, ec);
            if (!ec) result.size = size;
        }
        return result;
    }

    std::unique_ptr<InputFile> open_read(const path& p) override {
        std::error_code ec;
        auto size = std::filesystem::file_size(p, ec);
        if (ec) throw impl::fs_error(ec);
        return std::make_unique<impl::LocalInputFile>(p, size);
    }

    std::unique_ptr<OutputFile> open_write(const path& p, bool binary) override {
        return std::make_unique<impl::LocalOutputFile>(p, binary);
    }

    void create_directory(const path& p) override {
        std::error_code ec;
        std::filesystem::create_directory(p, ec);
        if (ec) throw impl::fs_error(ec);
    }

    void remove(const path& p) override {
        std::error_code ec;
        std::filesystem::remove(p, ec);
        if (ec) throw impl::fs_error(ec);
    }

    void remove_all(const path& p) override {
        std::error_code ec;
        std::filesystem::remove_all(p, ec);
        if (ec) throw impl::fs_error(ec);
    }

    void rename(const path& from, const path& to) override {
        std::error_code ec;
        std::filesystem::rename(from, to, ec);
        if (ec) throw impl::fs_error(ec);
    }
};

} // namespace nodel::filesystem
