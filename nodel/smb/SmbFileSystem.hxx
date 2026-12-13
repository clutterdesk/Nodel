/// @b License: @n Apache License v2.0
/// @copyright Robert Dunnagan
#pragma once

#include <nodel/net/common.hxx>
#include <nodel/filesystem/FileSystem.hxx>
#include <nodel/filesystem/RemoteStream.hxx>

#include <smb2/smb2.h>
#include <smb2/libsmb2.h>

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <memory>
#include <string>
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
inline
FileSystemError session_error(Session& session, int rc) {
    auto p_error = smb2_get_error(session.smb2);
    std::string error = (p_error != nullptr)? p_error: "";
    if (error.empty() && rc < 0) error = std::strerror(-rc);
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

/// An open SMB file.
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
    struct smb2dir* p_dir = smb2_opendir(s.smb2, dir_s.c_str());
    if (p_dir == nullptr) fail(-ENOENT);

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
    auto fpath = impl::share_path(p);
    struct smb2fh* fh = smb2_open(s.smb2, fpath.c_str(), O_RDONLY);
    if (fh == nullptr) fail(-EIO);
    auto p_file = std::make_unique<impl::SmbFile>(mp_session, fh);

    struct smb2_stat_64 st;
    std::memset(&st, 0, sizeof(st));
    int rc = smb2_fstat(s.smb2, fh, &st);
    if (rc < 0) fail(rc);
    if (st.smb2_type == SMB2_TYPE_DIRECTORY) throw FileSystemError("Is a directory");
    return std::make_unique<filesystem::RemoteInputFile>(std::move(p_file), st.smb2_size);
}

inline
std::unique_ptr<filesystem::OutputFile> SmbFileSystem::open_write(const path& p, bool) {
    auto& s = session();
    auto fpath = impl::share_path(p);
    struct smb2fh* fh = smb2_open(s.smb2, fpath.c_str(), O_WRONLY | O_CREAT | O_TRUNC);
    if (fh == nullptr) fail(-EIO);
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
    auto& s = session();
    rc = (st.smb2_type == SMB2_TYPE_DIRECTORY)? smb2_rmdir(s.smb2, fpath.c_str()): smb2_unlink(s.smb2, fpath.c_str());
    if (rc < 0) fail(rc);
}

inline
void SmbFileSystem::remove_tree(const std::string& fpath) {
    auto& s = session();
    struct smb2dir* p_dir = smb2_opendir(s.smb2, fpath.c_str());
    if (p_dir == nullptr) fail(-ENOENT);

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
