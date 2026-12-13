/// @b License: @n Apache License v2.0
/// @copyright Robert Dunnagan
#pragma once

#include <nodel/net/common.hxx>
#include <nodel/filesystem/FileSystem.hxx>
#include <nodel/filesystem/RemoteStream.hxx>
#include <nodel/support/Finally.hxx>

#include <smb2/smb2.h>
#include <smb2/libsmb2.h>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <memory>
#include <poll.h>
#include <string>
#include <string_view>
#include <vector>

namespace nodel::smb {

/// Options of the "smb" URI scheme (see nodel::smb::configure).
struct Options
{
    /// Options of the DataSource bound to the URI.  The "perm" and "throw"
    /// query parameters of the URI override them.
    DataSource::Options base;

    /// Provides a password, and optionally the user and domain.  If there is
    /// none, libsmb2 reads the password from the file named by the
    /// NTLM_USER_FILE environment variable, whose lines have the form
    /// DOMAIN:USER:PASSWORD.
    net::CredentialProvider credentials;

    /// The timeout of each request, in seconds, or 0 for the libsmb2 default.
    /// The "timeout" query parameter of the URI overrides it.
    long timeout = 0;

    /// Require encryption.  A "seal" query parameter of "1" or "true" also
    /// requires it.
    bool seal = false;
};

namespace impl {

using filesystem::FileSystemError;
using filesystem::RemoteFile;

/// An SMB connection to a share.
struct Session
{
    Session() = default;
    Session(const Session&) = delete;
    Session& operator = (const Session&) = delete;

    ~Session() {
        if (smb2 != nullptr) {
            if (connected) smb2_disconnect_share(smb2);
            smb2_destroy_context(smb2);
        }
    }

    struct smb2_context* smb2 = nullptr;
    bool connected = false;
};

/// Returns true if @p rc means the connection is unusable.
inline
bool is_connection_error(int rc) {
    switch (-rc) {
        case ECONNRESET:
        case ECONNABORTED:
        case ENOTCONN:
        case EPIPE:
        case ETIMEDOUT:
        case ESHUTDOWN:
            return true;
        default:
            return false;
    }
}

/// Returns the error of the last operation of @p session, which returned @p rc.
/// The message starts with the text of the errno, which libsmb2 maps from the
/// NT status, so it reads like the other backends ("No such file or
/// directory"), followed by libsmb2's message, which names the NT status.
inline
FileSystemError session_error(Session& session, int rc) {
    auto p_detail = smb2_get_error(session.smb2);
    std::string detail = (p_detail != nullptr)? p_detail: "";
    while (!detail.empty() && (detail.back() == '.' || detail.back() == ' ')) detail.pop_back();

    std::string error;
    if (rc < 0) {
        // libsmb2 maps STATUS_SHARING_VIOLATION to ETXTBSY, "Text file busy"
        error = (-rc == ETXTBSY)? "File is in use": std::strerror(-rc);
    }
    if (!detail.empty()) error = error.empty()? detail: error + " (" + detail + ")";
    if (error.empty()) error = "SMB request failed";
    if (is_connection_error(rc)) session.connected = false;
    return FileSystemError(std::move(error));
}

/// Converts a path to the form sent to the server: relative to the share,
/// with '\' separators.
inline
std::string share_path(const std::filesystem::path& p) {
    auto path_s = p.generic_string();
    size_t start = 0;
    while (start < path_s.size() && path_s[start] == '/') ++start;
    path_s.erase(0, start);
    if (path_s == ".") path_s.clear();
    std::replace(path_s.begin(), path_s.end(), '/', '\\');
    return path_s;
}

/// Opens the directory @p path, like smb2_opendir, which, in libsmb2 6.0.0,
/// reads its callback data after freeing it when the directory can't be opened.
/// This calls smb2_opendir_async with no callback data, which is safe whether
/// or not libsmb2 frees it, and passes the result through the context's opaque
/// pointer instead.
/// @param rc Set to 0, or a negative errno if the directory can't be opened.
/// @return The directory, or null if it can't be opened.
inline
struct smb2dir* opendir(struct smb2_context* smb2, const char* path, int& rc) {
    struct Result
    {
        bool finished = false;
        int status = 0;
        struct smb2dir* p_dir = nullptr;
    };

    auto callback = [] (struct smb2_context* smb2, int status, void* command_data, void*) {
        auto p_dir = static_cast<struct smb2dir*>(command_data);
        auto p_result = static_cast<Result*>(smb2_get_opaque(smb2));
        if (p_result == nullptr) {  // the wait was abandoned
            if (status == 0 && p_dir != nullptr) smb2_closedir(smb2, p_dir);
            return;
        }
        p_result->finished = true;
        p_result->status = status;
        p_result->p_dir = (status == 0)? p_dir: nullptr;
    };

    Result result;
    smb2_set_opaque(smb2, &result);
    Finally finally{ [smb2] () { smb2_set_opaque(smb2, nullptr); } };

    rc = smb2_opendir_async(smb2, path, callback, nullptr);
    if (rc < 0) return nullptr;

    while (!result.finished) {
        struct pollfd pfd = {};
        pfd.fd = smb2_get_fd(smb2);
        pfd.events = (short)smb2_which_events(smb2);
        if (pfd.fd < 0) {
            rc = -ENOTCONN;
            return nullptr;
        }
        if (poll(&pfd, 1, 1000) < 0) {
            if (errno == EINTR) continue;
            rc = -errno;
            return nullptr;
        }
        // also called when nothing is ready, so that libsmb2 times out requests
        if (smb2_service(smb2, pfd.revents) < 0) {
            rc = -ECONNRESET;
            return nullptr;
        }
    }

    rc = (result.p_dir == nullptr && result.status == 0)? -EIO: result.status;
    return result.p_dir;
}

/// Opens @p fpath, like smb2_open, which returns no error code.
/// @param rc Set to 0, or a negative errno if the file can't be opened.
/// @return The file, or null if it can't be opened.
inline
struct smb2fh* open_file(Session& session, const std::string& fpath, int flags, int& rc) {
    smb2_set_error(session.smb2, "");  // clears the NT status of an earlier error
    struct smb2fh* fh = smb2_open(session.smb2, fpath.c_str(), flags);
    if (fh != nullptr) {
        rc = 0;
    } else {
        int status = smb2_get_nterror(session.smb2);
        rc = (status != 0)? -nterror_to_errno((uint32_t)status): -EIO;
    }
    return fh;
}

/// An SMB file opened for reading, which can be released: closed while it is
/// not being read, because an SMB server refuses to replace or remove a file
/// that is open.  The file is opened again when it is next read, and the read
/// fails if the file has changed since it was first opened.
struct ReadHandle
{
    std::shared_ptr<Session> p_session;
    std::string share;
    std::string fpath;            ///< The path in the share, as sent to the server.
    struct smb2fh* fh = nullptr;  ///< Null while the file is released.

    // the file when it was first opened
    uint64_t ino = 0;
    uint64_t size = 0;
    uint64_t mtime = 0;
    uint64_t mtime_nsec = 0;
};

/// Closes the file of @p handle, if it is open, ignoring errors.
inline
void release(ReadHandle& handle) {
    auto fh = handle.fh;
    handle.fh = nullptr;
    auto& s = *handle.p_session;
    if (fh == nullptr || !s.connected) return;
    if (int rc = smb2_close(s.smb2, fh); is_connection_error(rc)) s.connected = false;
}

/// Opens the file of @p handle again, after it was released.
/// @throw FileSystemError if the file can't be opened, or was deleted or
///   changed since it was first opened.
inline
void reopen(ReadHandle& handle) {
    auto& s = *handle.p_session;
    if (!s.connected) throw session_error(s, -ENOTCONN);

    int rc = 0;
    struct smb2fh* fh = open_file(s, handle.fpath, O_RDONLY, rc);
    if (fh == nullptr) {
        if (rc == -ENOENT) throw FileSystemError("File was deleted since it was opened");
        throw session_error(s, rc);
    }

    struct smb2_stat_64 st;
    std::memset(&st, 0, sizeof(st));
    rc = smb2_fstat(s.smb2, fh, &st);
    if (rc < 0) {
        auto error = session_error(s, rc);
        if (s.connected) smb2_close(s.smb2, fh);
        throw error;
    }
    if (st.smb2_ino != handle.ino || st.smb2_size != handle.size ||
        st.smb2_mtime != handle.mtime || st.smb2_mtime_nsec != handle.mtime_nsec) {
        smb2_close(s.smb2, fh);
        throw FileSystemError("File changed since it was opened");
    }
    handle.fh = fh;
}

/// Returns the files opened for reading by this thread, some expired.
/// libsmb2 contexts are not thread-safe, so a thread may only release the
/// files that it opened.
inline
std::vector<std::weak_ptr<ReadHandle>>& read_handles() {
    thread_local std::vector<std::weak_ptr<ReadHandle>> handles;
    return handles;
}

inline
void register_read_handle(const std::shared_ptr<ReadHandle>& p_handle) {
    auto& handles = read_handles();
    std::erase_if(handles, [] (const auto& wp_handle) { return wp_handle.expired(); });
    handles.push_back(p_handle);
}

/// Returns true if @p a and @p b are equal, ignoring ASCII case, as SMB
/// servers usually do.
inline
bool iequal(std::string_view a, std::string_view b) {
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [] (char x, char y) {
        return std::tolower((unsigned char)x) == std::tolower((unsigned char)y);
    });
}

/// Releases the files opened for reading by this thread, on the share
/// @p share, whose path is @p fpath or, if @p tree, under it.  The files are
/// matched without regard to the server, or the case of their names, because
/// releasing a file that didn't need it costs only an open when it is next
/// read.
inline
void release_read_handles(std::string_view share, std::string_view fpath, bool tree) {
    auto& handles = read_handles();
    std::erase_if(handles, [] (const auto& wp_handle) { return wp_handle.expired(); });
    for (auto& wp_handle : handles) {
        auto p_handle = wp_handle.lock();
        if (!p_handle || p_handle->fh == nullptr || !iequal(p_handle->share, share)) continue;
        std::string_view path = p_handle->fpath;
        bool match = iequal(path, fpath) ||
            (tree && (fpath.empty() ||
                      (path.size() > fpath.size() && path[fpath.size()] == '\\' &&
                       iequal(path.substr(0, fpath.size()), fpath))));
        if (match) release(*p_handle);
    }
}

/// An SMB file opened for reading, which is released by the SmbFileSystem
/// before it removes or replaces the file (see ReadHandle).
class SmbReadFile : public RemoteFile
{
  public:
    explicit SmbReadFile(std::shared_ptr<ReadHandle> p_handle) : mp_handle{std::move(p_handle)} {}
    ~SmbReadFile() override { release(*mp_handle); }

    size_t pread(uint64_t offset, char* buf, size_t size) override {
        auto& handle = *mp_handle;
        if (handle.fh == nullptr) reopen(handle);
        auto& s = *handle.p_session;
        auto max = std::max<uint32_t>(smb2_get_max_read_size(s.smb2), 4096);
        auto count = (uint32_t)std::min<size_t>(size, max);
        int rc = smb2_pread(s.smb2, handle.fh, (uint8_t*)buf, count, offset);
        if (rc < 0) throw session_error(s, rc);
        return size_t(rc);
    }

    size_t pwrite(uint64_t, const char*, size_t) override {
        throw FileSystemError("File is open for reading");
    }

    void close() override { release(*mp_handle); }

  private:
    std::shared_ptr<ReadHandle> mp_handle;
};

/// An SMB file opened for writing.
class SmbFile : public RemoteFile
{
  public:
    SmbFile(const std::shared_ptr<Session>& p_session, struct smb2fh* fh) : mp_session{p_session}, m_fh{fh} {}

    ~SmbFile() override {
        if (m_fh != nullptr && mp_session->connected) smb2_close(mp_session->smb2, m_fh);
    }

    size_t pread(uint64_t offset, char* buf, size_t size) override {
        auto max = std::max<uint32_t>(smb2_get_max_read_size(mp_session->smb2), 4096);
        auto count = (uint32_t)std::min<size_t>(size, max);
        int rc = smb2_pread(mp_session->smb2, m_fh, (uint8_t*)buf, count, offset);
        if (rc < 0) throw session_error(*mp_session, rc);
        return size_t(rc);
    }

    size_t pwrite(uint64_t offset, const char* buf, size_t size) override {
        auto max = std::max<uint32_t>(smb2_get_max_write_size(mp_session->smb2), 4096);
        auto count = (uint32_t)std::min<size_t>(size, max);
        int rc = smb2_pwrite(mp_session->smb2, m_fh, (const uint8_t*)buf, count, offset);
        if (rc <= 0) throw session_error(*mp_session, rc);
        return size_t(rc);
    }

    void close() override {
        auto fh = m_fh;
        m_fh = nullptr;
        if (fh == nullptr) return;
        int rc = smb2_close(mp_session->smb2, fh);
        if (rc < 0) throw session_error(*mp_session, rc);
    }

  private:
    std::shared_ptr<Session> mp_session;
    struct smb2fh* m_fh;
};

} // namespace impl


/////////////////////////////////////////////////////////////////////////////
/// A FileSystem on an SMB2/3 share, using libsmb2.
/// - It connects when it is first used, and again after the connection is
///   lost.
/// - The share is the first element of the URI path; paths of the
///   FileSystem are relative to the share.
/// - The user may be given in the URI as "user" or "DOMAIN;user".  The
///   password comes from Options::credentials or, without one, from the file
///   named by the NTLM_USER_FILE environment variable.  It is never taken
///   from the URI.
/// - Message signing is enabled; encryption is used if the "seal" option is.
/// - An SMB server refuses to replace or remove a file that is open, and an
///   archive (.zip, .tar) keeps its file open while its Object exists.  So
///   before a file is replaced, removed, or written, the files opened for
///   reading by this thread at that path are closed, and are opened again
///   when they are next read.  If the file changed or was deleted meanwhile,
///   the read fails.
/////////////////////////////////////////////////////////////////////////////
class SmbFileSystem : public filesystem::FileSystem
{
  public:
    using DirEntry = filesystem::DirEntry;
    using FileStatus = filesystem::FileStatus;
    using FileSystemError = filesystem::FileSystemError;
    using InputFile = filesystem::InputFile;
    using OutputFile = filesystem::OutputFile;

    /// @param uri The parts of the URI: "user", "host" and "port", and the
    ///   "timeout" and "seal" query parameters, are used.
    /// @throw NodelException if the URI has no host, or has a password.
    SmbFileSystem(const Object& uri, const Options& options = {})
      : m_options{options}
      , m_uri{uri}
      , m_host{net::impl::uri_host(uri, "smb")}
      , m_port{net::impl::uri_port(uri)}
      , m_timeout{net::impl::uri_timeout(uri, options.timeout)}
      , m_seal{options.seal || net::impl::uri_flag(uri, "seal"_key)}
    {
        auto user = net::impl::uri_user(uri, "smb");
        if (auto pos = user.find(';'); pos != std::string::npos) {
            m_domain = user.substr(0, pos);
            m_user = user.substr(pos + 1);
        } else {
            m_user = user;
        }
    }

    /// Takes the share from the start of @p root.
    /// @throw NodelException if @p root has no share.
    void configure(const Object&, path& root) override {
        auto it = root.begin();
        while (it != root.end() && (it->empty() || *it == "/" || *it == "\\" || *it == ".")) ++it;
        if (it == root.end()) throw NodelException("smb URI has no share: use smb://host/share[/path]");
        m_share = it->string();
        path rest;
        for (++it; it != root.end(); ++it) rest /= *it;
        root = rest;
    }

    /// Returns the share.
    const std::string& share() const { return m_share; }

    std::vector<DirEntry> list_directory(const path& dir) override;
    FileStatus status(const path& p) override;
    std::unique_ptr<InputFile> open_read(const path& p) override;
    std::unique_ptr<OutputFile> open_write(const path& p, bool binary) override;
    void create_directory(const path& p) override;
    void remove(const path& p) override;
    void remove_all(const path& p) override;
    void rename(const path& from, const path& to) override;

    std::string describe(const path& p) const override {
        auto user = m_domain.empty()? m_user: m_domain + ';' + m_user;
        auto fpath = p.generic_string();
        if (!fpath.empty() && fpath.front() != '/') fpath = '/' + fpath;
        return "smb://" + net::impl::authority(user, m_host, m_port) + '/' + m_share + fpath;
    }

  private:
    impl::Session& session();
    std::shared_ptr<impl::Session> connect();
    [[noreturn]] void fail(int rc);
    int stat(const std::string& fpath, struct smb2_stat_64& st);
    void remove_tree(const std::string& fpath);

    Options m_options;
    Object m_uri;
    std::string m_domain;
    std::string m_user;
    std::string m_host;
    unsigned m_port;
    long m_timeout;
    bool m_seal;
    std::string m_share;
    std::shared_ptr<impl::Session> mp_session;
};


inline
impl::Session& SmbFileSystem::session() {
    if (!mp_session || !mp_session->connected)
        mp_session = connect();
    return *mp_session;
}

inline
std::shared_ptr<impl::Session> SmbFileSystem::connect() {
    mp_session.reset();
    if (m_share.empty()) throw FileSystemError("no SMB share is configured");

    auto p_session = std::make_shared<impl::Session>();
    auto smb2 = p_session->smb2 = smb2_init_context();
    if (smb2 == nullptr) throw FileSystemError("unable to create SMB context");

    smb2_set_security_mode(smb2, SMB2_NEGOTIATE_SIGNING_ENABLED);
    if (m_seal) smb2_set_seal(smb2, 1);
    if (m_timeout > 0) smb2_set_timeout(smb2, (int)m_timeout);

    std::optional<net::Credentials> creds;
    if (m_options.credentials) creds = m_options.credentials(m_uri);
    auto domain = (creds && !creds->domain.empty())? creds->domain: m_domain;
    auto user = (creds && !creds->user.empty())? creds->user: m_user;

    // Setting the user reads the password from NTLM_USER_FILE, replacing the
    // current one, so the password is set last.
    if (!domain.empty()) smb2_set_domain(smb2, domain.c_str());
    if (!user.empty()) smb2_set_user(smb2, user.c_str());
    if (creds && !creds->password.empty()) smb2_set_password(smb2, creds->password.c_str());

    auto server = m_host;
    if (m_port > 0) {
        bool ipv6 = server.find(':') != std::string::npos && server.front() != '[';
        server = (ipv6? '[' + server + ']': server) + ':' + std::to_string(m_port);
    }

    // a null user keeps the user and password set above
    int rc = smb2_connect_share(smb2, server.c_str(), m_share.c_str(), nullptr);
    if (rc < 0) {
        auto p_error = smb2_get_error(smb2);
        std::string error = (p_error != nullptr && *p_error != 0)? p_error: std::strerror(-rc);
        throw FileSystemError("unable to connect to " + describe({}) + ": " + error);
    }
    p_session->connected = true;
    return p_session;
}

inline
void SmbFileSystem::fail(int rc) {
    throw impl::session_error(*mp_session, rc);
}

inline
int SmbFileSystem::stat(const std::string& fpath, struct smb2_stat_64& st) {
    auto& s = session();
    std::memset(&st, 0, sizeof(st));
    return smb2_stat(s.smb2, fpath.c_str(), &st);
}

inline
std::vector<filesystem::DirEntry> SmbFileSystem::list_directory(const path& dir) {
    auto& s = session();
    auto dir_s = impl::share_path(dir);
    int rc = 0;
    struct smb2dir* p_dir = impl::opendir(s.smb2, dir_s.c_str(), rc);
    if (p_dir == nullptr) fail(rc);

    std::vector<DirEntry> entries;
    while (struct smb2dirent* ent = smb2_readdir(s.smb2, p_dir)) {
        std::string name = ent->name;
        if (name == "." || name == "..") continue;
        entries.push_back({std::move(name), ent->st.smb2_type == SMB2_TYPE_DIRECTORY});
    }
    smb2_closedir(s.smb2, p_dir);
    return entries;
}

inline
filesystem::FileStatus SmbFileSystem::status(const path& p) {
    struct smb2_stat_64 st;
    int rc = stat(impl::share_path(p), st);
    if (rc == -ENOENT || rc == -ENOTDIR) return {};
    if (rc < 0) fail(rc);
    bool is_dir = st.smb2_type == SMB2_TYPE_DIRECTORY;
    return {true, is_dir, is_dir? 0: st.smb2_size};
}

inline
std::unique_ptr<filesystem::InputFile> SmbFileSystem::open_read(const path& p) {
    auto& s = session();
    auto p_handle = std::make_shared<impl::ReadHandle>();
    p_handle->p_session = mp_session;
    p_handle->share = m_share;
    p_handle->fpath = impl::share_path(p);
    int rc = 0;
    p_handle->fh = impl::open_file(s, p_handle->fpath, O_RDONLY, rc);
    if (p_handle->fh == nullptr) fail(rc);
    auto p_file = std::make_unique<impl::SmbReadFile>(p_handle);  // closes the file if this throws

    struct smb2_stat_64 st;
    std::memset(&st, 0, sizeof(st));
    rc = smb2_fstat(s.smb2, p_handle->fh, &st);
    if (rc < 0) fail(rc);
    if (st.smb2_type == SMB2_TYPE_DIRECTORY) throw FileSystemError("Is a directory");
    p_handle->ino = st.smb2_ino;
    p_handle->size = st.smb2_size;
    p_handle->mtime = st.smb2_mtime;
    p_handle->mtime_nsec = st.smb2_mtime_nsec;

    impl::register_read_handle(p_handle);
    return std::make_unique<filesystem::RemoteInputFile>(std::move(p_file), st.smb2_size);
}

inline
std::unique_ptr<filesystem::OutputFile> SmbFileSystem::open_write(const path& p, bool) {
    auto& s = session();
    auto fpath = impl::share_path(p);

    // a reader of the file would read the new contents at the offsets of the old
    impl::release_read_handles(m_share, fpath, false);

    int rc = 0;
    struct smb2fh* fh = impl::open_file(s, fpath, O_WRONLY | O_CREAT | O_TRUNC, rc);
    if (fh == nullptr) fail(rc);
    return std::make_unique<filesystem::RemoteOutputFile>(std::make_unique<impl::SmbFile>(mp_session, fh));
}

inline
void SmbFileSystem::create_directory(const path& p) {
    auto& s = session();
    auto fpath = impl::share_path(p);
    int rc = smb2_mkdir(s.smb2, fpath.c_str());
    if (rc == 0) return;

    // like std::filesystem::create_directory, an existing directory is not an error
    auto error = impl::session_error(s, rc);
    if (!s.connected) throw error;
    struct smb2_stat_64 st;
    if (stat(fpath, st) == 0 && st.smb2_type == SMB2_TYPE_DIRECTORY) return;
    throw error;
}

inline
void SmbFileSystem::remove(const path& p) {
    auto fpath = impl::share_path(p);
    struct smb2_stat_64 st;
    int rc = stat(fpath, st);
    if (rc == -ENOENT || rc == -ENOTDIR) return;
    if (rc < 0) fail(rc);
    impl::release_read_handles(m_share, fpath, false);
    auto& s = session();
    rc = (st.smb2_type == SMB2_TYPE_DIRECTORY)? smb2_rmdir(s.smb2, fpath.c_str()): smb2_unlink(s.smb2, fpath.c_str());
    if (rc < 0) fail(rc);
}

inline
void SmbFileSystem::remove_tree(const std::string& fpath) {
    auto& s = session();
    int rc = 0;
    struct smb2dir* p_dir = impl::opendir(s.smb2, fpath.c_str(), rc);
    if (p_dir == nullptr) fail(rc);

    // read the whole directory before changing it
    std::vector<std::pair<std::string, bool>> children;
    while (struct smb2dirent* ent = smb2_readdir(s.smb2, p_dir)) {
        std::string name = ent->name;
        if (name == "." || name == "..") continue;
        auto child = fpath.empty()? name: fpath + '\\' + name;
        children.emplace_back(std::move(child), ent->st.smb2_type == SMB2_TYPE_DIRECTORY);
    }
    smb2_closedir(s.smb2, p_dir);

    for (auto& [child, is_dir] : children) {
        if (is_dir) {
            remove_tree(child);
        } else if (int rc = smb2_unlink(session().smb2, child.c_str()); rc < 0) {
            fail(rc);
        }
    }

    if (int rc = smb2_rmdir(session().smb2, fpath.c_str()); rc < 0) fail(rc);
}

inline
void SmbFileSystem::remove_all(const path& p) {
    auto fpath = impl::share_path(p);
    struct smb2_stat_64 st;
    int rc = stat(fpath, st);
    if (rc == -ENOENT || rc == -ENOTDIR) return;
    if (rc < 0) fail(rc);
    impl::release_read_handles(m_share, fpath, true);
    if (st.smb2_type == SMB2_TYPE_DIRECTORY) {
        remove_tree(fpath);
    } else if (rc = smb2_unlink(session().smb2, fpath.c_str()); rc < 0) {
        fail(rc);
    }
}

inline
void SmbFileSystem::rename(const path& from, const path& to) {
    auto& s = session();
    auto from_s = impl::share_path(from);
    auto to_s = impl::share_path(to);
    impl::release_read_handles(m_share, from_s, true);
    impl::release_read_handles(m_share, to_s, true);
    int rc = smb2_rename(s.smb2, from_s.c_str(), to_s.c_str());
    if (rc == 0) return;

    // libsmb2 does not ask the server to replace an existing file, so remove
    // it first.  The replacement is not atomic.
    auto rename_error = impl::session_error(s, rc);
    if (!s.connected) throw rename_error;
    struct smb2_stat_64 st;
    if (stat(to_s, st) != 0 || st.smb2_type == SMB2_TYPE_DIRECTORY) throw rename_error;
    if (rc = smb2_unlink(session().smb2, to_s.c_str()); rc < 0) fail(rc);
    if (rc = smb2_rename(session().smb2, from_s.c_str(), to_s.c_str()); rc < 0) fail(rc);
}

} // namespace nodel::smb
