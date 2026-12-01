/// @file
/// Random access to a file through a memory mapping, used as the storage of
/// the htbl block files.
///
/// @b License: @n Apache License v2.0
/// @copyright Robert Dunnagan
#pragma once

#include <nodel/support/exception.hxx>

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <string>
#include <utility>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOGDI
#define NOGDI  // wingdi.h defines ERROR, which clashes with nodel::log::Level::ERROR
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <sys/clonefile.h>
#elif defined(__linux__)
#include <linux/fs.h>
#include <sys/ioctl.h>
#endif
#endif

namespace nodel::htbl {

struct BlockFileError : public NodelException
{
    BlockFileError(std::string&& msg) : NodelException(std::move(msg)) {}
};

#ifndef _WIN32
/////////////////////////////////////////////////////////////////////////////
/// Waits for the data and metadata of the open file @p fd to reach storage.
/// - On macOS, fsync only hands the data to the drive, which may hold it in
///   a volatile cache, so F_FULLFSYNC is used to flush the drive's cache as
///   well.  It falls back to fsync on filesystems that do not support
///   F_FULLFSYNC, such as SMB volumes.
/// @return Zero on success, otherwise -1 with errno set.
/////////////////////////////////////////////////////////////////////////////
inline
int full_fsync(int fd) {
#ifdef __APPLE__
    if (::fcntl(fd, F_FULLFSYNC) == 0)
        return 0;
#endif
    return ::fsync(fd);
}

/////////////////////////////////////////////////////////////////////////////
/// Waits for the data and metadata of the open file @p fd to reach the
/// drive, and orders them before any later write, such as a rename, without
/// necessarily flushing the drive's cache.
/// - This is enough to keep a later rename from reaching storage before the
///   data, so a crash leaves either the old or the new file, though the
///   rename itself may be lost.
/// - On macOS this is F_BARRIERFSYNC, which is much cheaper than
///   F_FULLFSYNC.  It falls back to @ref full_fsync where unsupported.
///   Elsewhere it is fsync.
/// @return Zero on success, otherwise -1 with errno set.
/////////////////////////////////////////////////////////////////////////////
inline
int barrier_fsync(int fd) {
#if defined(__APPLE__) && defined(F_BARRIERFSYNC)
    if (::fcntl(fd, F_BARRIERFSYNC) == 0)
        return 0;
    return full_fsync(fd);
#else
    return ::fsync(fd);
#endif
}
#endif

/////////////////////////////////////////////////////////////////////////////
/// Storage for a block file that maps the file into memory.
/// - A storage policy provides random access to the bytes of the file:
///   @c read and @c write copy bytes in and out, and @c data returns a
///   pointer to the data of an allocated block, through which it is read
///   and modified in place.
/// - Here @c data points into the mapping, so modifications are written back
///   by the operating system.  Pointers are invalidated when the file is
///   resized, which remaps it.
/////////////////////////////////////////////////////////////////////////////
class MappedStorage
{
  public:
    MappedStorage() = default;
    ~MappedStorage() { close(); }

    MappedStorage(const MappedStorage&) = delete;
    MappedStorage& operator = (const MappedStorage&) = delete;

    /// Opens, or creates, the file at @p path.
    /// @return The size of the file.
    uint64_t open(const std::filesystem::path& path);
    void     close() noexcept;
    bool     is_open() const;
    uint64_t size() const { return m_size; }
    void     resize(uint64_t new_size);
    void     sync(bool durable = true);

    void  read(uint64_t offset, void* p, size_t n) const  { std::memcpy(p, mp_map + offset, n); }
    void  write(uint64_t offset, const void* p, size_t n) { std::memcpy(mp_map + offset, p, n); }
    char* data(uint64_t offset, uint64_t) const           { return mp_map + offset; }
    void  discard(uint64_t) {}
    void  trim() {}

    bool contains(const void* p) const {
        auto addr = reinterpret_cast<uintptr_t>(p);
        auto base = reinterpret_cast<uintptr_t>(mp_map);
        return mp_map != nullptr && addr >= base && addr - base < m_size;
    }

    const std::filesystem::path& path() const { return m_path; }
    void swap(MappedStorage& other) noexcept;

  private:
    void map(uint64_t size);
    void unmap() noexcept;
    [[noreturn]] void raise_os_error(const char* what) const;

    std::filesystem::path m_path;
    char*    mp_map = nullptr;
    uint64_t m_size = 0;
#ifdef _WIN32
    HANDLE m_file    = INVALID_HANDLE_VALUE;
    HANDLE m_mapping = nullptr;
#else
    int m_fd = -1;
#endif
};

inline
uint64_t MappedStorage::open(const std::filesystem::path& path) {
    m_path = path;
#ifdef _WIN32
    m_file = ::CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                           OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (m_file == INVALID_HANDLE_VALUE)
        raise_os_error("open");
    LARGE_INTEGER li;
    if (!::GetFileSizeEx(m_file, &li)) {
        auto err = ::GetLastError();
        close();
        ::SetLastError(err);
        raise_os_error("stat");
    }
    uint64_t size = (uint64_t)li.QuadPart;
#else
    m_fd = ::open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (m_fd < 0)
        raise_os_error("open");
    struct stat st;
    if (::fstat(m_fd, &st) != 0) {
        auto err = errno;
        close();
        errno = err;
        raise_os_error("stat");
    }
    uint64_t size = (uint64_t)st.st_size;
#endif
    if (size > 0) {
        try {
            map(size);
        } catch (...) {
            close();
            throw;
        }
    }
    return size;
}

inline
void MappedStorage::close() noexcept {
    unmap();
#ifdef _WIN32
    if (m_file != INVALID_HANDLE_VALUE) {
        ::CloseHandle(m_file);
        m_file = INVALID_HANDLE_VALUE;
    }
#else
    if (m_fd >= 0) {
        ::close(m_fd);
        m_fd = -1;
    }
#endif
    m_size = 0;
}

inline
bool MappedStorage::is_open() const {
#ifdef _WIN32
    return m_file != INVALID_HANDLE_VALUE;
#else
    return m_fd >= 0;
#endif
}

/// Sets the size of the file, and remaps it.
/// - If the file cannot be resized, it is remapped at its old size.
inline
void MappedStorage::resize(uint64_t new_size) {
    uint64_t old_size = m_size;
    unmap();
#ifdef _WIN32
    LARGE_INTEGER li;
    li.QuadPart = (LONGLONG)new_size;
    bool ok = ::SetFilePointerEx(m_file, li, nullptr, FILE_BEGIN) && ::SetEndOfFile(m_file);
    auto err = ::GetLastError();
#else
    bool ok = ::ftruncate(m_fd, (off_t)new_size) == 0;
    auto err = errno;
#endif
    if (!ok) {
        if (old_size > 0) map(old_size);
#ifdef _WIN32
        ::SetLastError(err);
#else
        errno = err;
#endif
        raise_os_error("resize");
    }
    if (new_size > 0) map(new_size);
    else              m_size = 0;
}

/// Writes modified pages, and the file metadata, to storage and waits for
/// them to complete.
/// - If @p durable is false, the writes are only ordered before later
///   writes, and may remain in the drive's cache (see @ref barrier_fsync).
///   This differs only on macOS.
inline
void MappedStorage::sync(bool durable) {
    if (mp_map == nullptr) return;
#ifdef _WIN32
    (void)durable;
    if (!::FlushViewOfFile(mp_map, 0) || !::FlushFileBuffers(m_file))
        raise_os_error("sync");
#else
    if (::msync(mp_map, m_size, MS_SYNC) != 0 || (durable? full_fsync(m_fd): barrier_fsync(m_fd)) != 0)
        raise_os_error("sync");
#endif
}

inline
void MappedStorage::map(uint64_t size) {
#ifdef _WIN32
    m_mapping = ::CreateFileMappingW(m_file, nullptr, PAGE_READWRITE,
                                     (DWORD)(size >> 32), (DWORD)(size & 0xffffffff), nullptr);
    if (m_mapping == nullptr)
        raise_os_error("map");
    void* p = ::MapViewOfFile(m_mapping, FILE_MAP_ALL_ACCESS, 0, 0, (SIZE_T)size);
    if (p == nullptr) {
        auto err = ::GetLastError();
        ::CloseHandle(m_mapping);
        m_mapping = nullptr;
        ::SetLastError(err);
        raise_os_error("map");
    }
#else
    void* p = ::mmap(nullptr, (size_t)size, PROT_READ | PROT_WRITE, MAP_SHARED, m_fd, 0);
    if (p == MAP_FAILED)
        raise_os_error("map");
#endif
    mp_map = static_cast<char*>(p);
    m_size = size;
}

inline
void MappedStorage::unmap() noexcept {
    if (mp_map == nullptr) return;
#ifdef _WIN32
    ::UnmapViewOfFile(mp_map);
    ::CloseHandle(m_mapping);
    m_mapping = nullptr;
#else
    ::munmap(mp_map, (size_t)m_size);
#endif
    mp_map = nullptr;
}

inline
void MappedStorage::swap(MappedStorage& other) noexcept {
    std::swap(m_path, other.m_path);
    std::swap(mp_map, other.mp_map);
    std::swap(m_size, other.m_size);
#ifdef _WIN32
    std::swap(m_file, other.m_file);
    std::swap(m_mapping, other.m_mapping);
#else
    std::swap(m_fd, other.m_fd);
#endif
}

inline
void MappedStorage::raise_os_error(const char* what) const {
#ifdef _WIN32
    auto err = std::to_string(::GetLastError());
#else
    std::string err = std::strerror(errno);
#endif
    throw BlockFileError(std::string{what} + " failed: " + err + " (" + m_path.string() + ")");
}

/////////////////////////////////////////////////////////////////////////////
/// Copies the file at @p src to @p dst, which must not exist.
/// - Where the filesystem supports it (APFS, Btrfs, XFS), the copy is a
///   copy-on-write clone, which takes time independent of the file size.
///   Otherwise the data is copied.
/// - The file at @p src should be closed, or synced, so that the copy
///   includes all modifications.
/// @throw BlockFileError on failure.
/////////////////////////////////////////////////////////////////////////////
inline
void clone_file(const std::filesystem::path& src, const std::filesystem::path& dst) {
#if defined(__APPLE__)
    if (::clonefile(src.c_str(), dst.c_str(), 0) == 0)
        return;
#elif defined(__linux__)
    if (int src_fd = ::open(src.c_str(), O_RDONLY | O_CLOEXEC); src_fd >= 0) {
        int dst_fd = ::open(dst.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
        bool cloned = dst_fd >= 0 && ::ioctl(dst_fd, FICLONE, src_fd) == 0;
        if (dst_fd >= 0) ::close(dst_fd);
        ::close(src_fd);
        if (cloned) return;
        if (dst_fd >= 0) ::unlink(dst.c_str());
    }
#endif
    std::error_code ec;
    if (!std::filesystem::copy_file(src, dst, ec))
        throw BlockFileError("copy failed: " + ec.message() + " (" + src.string() + ")");
}

/////////////////////////////////////////////////////////////////////////////
/// Atomically replaces the file at @p dst with the file at @p src.
/// - A process or operating system crash leaves @p dst either unchanged or
///   replaced, provided @p src was flushed first (see @ref MappedStorage::sync).
/// - On Windows, if @p durable is true, the call returns after the rename
///   has reached storage.  Elsewhere, durability requires
///   @ref sync_directory afterwards.
/// @throw BlockFileError on failure.
/////////////////////////////////////////////////////////////////////////////
inline
void replace_file(const std::filesystem::path& src, const std::filesystem::path& dst, bool durable) {
#ifdef _WIN32
    DWORD flags = MOVEFILE_REPLACE_EXISTING | (durable? MOVEFILE_WRITE_THROUGH: 0);
    if (!::MoveFileExW(src.c_str(), dst.c_str(), flags))
        throw BlockFileError("rename failed: " + std::to_string(::GetLastError()) + " (" + dst.string() + ")");
#else
    (void)durable;
    if (::rename(src.c_str(), dst.c_str()) != 0)
        throw BlockFileError(std::string{"rename failed: "} + std::strerror(errno) + " (" + dst.string() + ")");
#endif
}

/////////////////////////////////////////////////////////////////////////////
/// Waits for changes to the entries of directory @p dir, such as a rename,
/// to reach storage.  This does nothing on Windows.
/// - On macOS, the drive's cache is also flushed (see @ref full_fsync).
/// @throw BlockFileError on failure.
/////////////////////////////////////////////////////////////////////////////
inline
void sync_directory(const std::filesystem::path& dir) {
#ifndef _WIN32
    auto path = dir.empty()? std::filesystem::path{"."}: dir;
    int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        throw BlockFileError(std::string{"open failed: "} + std::strerror(errno) + " (" + path.string() + ")");
    int rc = full_fsync(fd);
    int err = errno;
    ::close(fd);
    if (rc != 0)
        throw BlockFileError(std::string{"sync failed: "} + std::strerror(err) + " (" + path.string() + ")");
#endif
}

} // namespace nodel::htbl
