/// @file
/// @b License: @n Apache License v2.0
/// @copyright Robert Dunnagan
///
/// The Smb tests need an SMB server, and are skipped unless this environment
/// variable is set:
/// - NODEL_TEST_SMB_URI: the URI of a writable directory, without a query,
///   for example "smb://user@localhost/share/nodel".  The tests work in a new
///   subdirectory, which they remove.
/// The password is read from the file named by NTLM_USER_FILE, whose lines
/// have the form DOMAIN:USER:PASSWORD.
#include <gtest/gtest.h>
#include <fmt/format.h>
#include <nodel/core.hxx>
#include <nodel/smb.hxx>
#include <nodel/support/Finally.hxx>

#include <cstdlib>
#include <fstream>
#include <unistd.h>

using namespace nodel;

namespace {

const char* getenv_or_null(const char* name) {
    auto value = std::getenv(name);
    return (value != nullptr && *value != 0)? value: nullptr;
}

class Smb : public ::testing::Test
{
  protected:
    void SetUp() override {
        auto uri = getenv_or_null("NODEL_TEST_SMB_URI");
        if (uri == nullptr) GTEST_SKIP() << "NODEL_TEST_SMB_URI is not set";
        smb::configure();
        m_base = uri;
        m_dir = fmt::format("nodel_test_{}", getpid());
    }

    void TearDown() override {
        if (m_base.empty()) return;
        smb::configure();
        Object base = nodel::bind(m_base + "?perm=rw");
        if (base.get(m_dir) != nil) {
            base.del(m_dir);
            base.save();
        }
    }

    /// Returns the test directory, bound with @p perm, after creating it.
    Object test_dir(const char* perm) {
        Object base = nodel::bind(m_base + "?perm=rw");
        if (base.get(m_dir) == nil) {
            base.set(m_dir, Object{Object::OMAP});
            base.save();
        }
        return nodel::bind(fmt::format("{}/{}?perm={}", m_base, m_dir, perm));
    }

    std::string m_base;
    std::string m_dir;
};

} // namespace


TEST_F(Smb, RoundTrip) {
    Object dir = test_dir("rw");
    EXPECT_EQ(dir.size(), 0UL);
    dir.set("tea.json"_key, "{'teas': ['Assam', 'Oolong'], 'favorite': 'Assam'}"_json);
    dir.set("tea.txt"_key, "FTGFOP");
    dir.set("tea.csv"_key, "[['a', 'b'], [0, 1]]"_json);
    dir.set("sub"_key, "{'deeper': {'tea.txt': 'SFTGFOP'}}"_json);
    dir.set("tea.zip"_key, "{'in_zip.json': {'tea': 'Ceylon'}, 'd': {'in_dir.txt': 'Darjeeling'}}"_json);
    dir.set("tea.tgz"_key, "{'in_tar.json': {'tea': 'Keemun'}}"_json);
    dir.save();

    Object reread = test_dir("r");
    EXPECT_EQ(reread.size(), 6UL);
    EXPECT_EQ(reread.get("['tea.json'].teas[1]"_path), "Oolong");
    EXPECT_EQ(reread.get("tea.txt"_key), "FTGFOP");
    EXPECT_EQ(reread.get("['tea.csv']"_path).to_json(), R"([["a", "b"], [0, 1]])");
    EXPECT_EQ(reread.get("sub.deeper['tea.txt']"_path), "SFTGFOP");
    EXPECT_EQ(reread.get("['tea.zip']['in_zip.json'].tea"_path), "Ceylon");
    EXPECT_EQ(reread.get("['tea.zip'].d['in_dir.txt']"_path), "Darjeeling");
    EXPECT_EQ(reread.get("['tea.tgz']['in_tar.json'].tea"_path), "Keemun");
    EXPECT_TRUE(filesystem::is_dir(reread.get("sub"_key)));

    // update, and delete, while reread has the archives open
    dir.set("['tea.json'].favorite"_path, "Oolong");
    dir.set("['tea.zip']['in_zip.json']"_path, "{'tea': 'Lapsang'}"_json);
    dir.del("sub"_key);
    dir.del("tea.txt"_key);
    dir.save();

    reread = test_dir("r");
    EXPECT_EQ(reread.size(), 4UL);
    EXPECT_EQ(reread.get("['tea.json'].favorite"_path), "Oolong");
    EXPECT_EQ(reread.get("['tea.zip']['in_zip.json'].tea"_path), "Lapsang");
    EXPECT_EQ(reread.get("['tea.zip'].d['in_dir.txt']"_path), "Darjeeling");
    EXPECT_TRUE(reread.get("sub"_key) == nil);
    EXPECT_TRUE(reread.get("tea.txt"_key) == nil);
}

TEST_F(Smb, LargeFile) {
    std::string text;
    for (int i = 0; text.size() < 3'000'000; ++i) text += fmt::format("line {}\n", i);

    Object dir = test_dir("rw");
    dir.set("large.txt"_key, text);
    dir.save();

    Object reread = test_dir("r");
    EXPECT_EQ(reread.get("large.txt"_key).as<String>(), text);
}

TEST_F(Smb, ReadOnlyByDefault) {
    test_dir("rw");
    Object dir = nodel::bind(fmt::format("{}/{}", m_base, m_dir));
    EXPECT_THROW(dir.set("tea.txt"_key, "Assam"), WriteProtect);
}

TEST_F(Smb, MissingDirectory) {
    Object dir = nodel::bind(m_base + "/nodel_test_does_not_exist");
    try {
        dir.size();
        FAIL();
    } catch (const NodelException& exc) {
        EXPECT_TRUE(exception_message(exc).find("No such file") != std::string::npos) << exception_message(exc);
    }
}

namespace {

/// Returns the contents of an archive whose entry "b.json" is at its start,
/// beyond the read buffer that holds the end of the archive (the zip central
/// directory, or the last tar header), so that reading it reads the file
/// again.  "a.json" is at the end.  "filler.txt" is random text, which keeps
/// a zip archive large, because it doesn't compress much.
Object archive() {
    std::string filler(256 * 1024, ' ');
    uint32_t x = 12345;
    for (auto& c : filler) {
        x = x * 1664525u + 1013904223u;
        c = char('a' + (x >> 24) % 26);
    }
    Object obj{Object::OMAP};
    obj.set("b.json"_key, "{'tea': 'Bancha'}"_json);
    obj.set("filler.txt"_key, filler);
    obj.set("a.json"_key, "{'tea': 'Assam'}"_json);
    return obj;
}

/// Expects reading @p path from @p root to fail with an error containing @p error.
void expect_read_error(const Object& root, const OPath& path, const std::string& error) {
    try {
        root.get(path);
        FAIL() << "no error reading " << path.to_str();
    } catch (const NodelException& exc) {
        EXPECT_NE(exception_message(exc).find(error), std::string::npos) << exception_message(exc);
    }
}

} // namespace

TEST_F(Smb, ReplacedArchive) {
    Object dir = test_dir("rw");
    dir.set("tea.zip"_key, archive());
    dir.set("tea.tar"_key, archive());
    dir.save();

    // another root reads an entry of each archive, and keeps them open
    Object other = test_dir("r");
    EXPECT_EQ(other.get("['tea.zip']['a.json'].tea"_path), "Assam");
    EXPECT_EQ(other.get("['tea.tar']['a.json'].tea"_path), "Assam");

    // which doesn't stop them from being replaced
    dir.set("['tea.zip']['a.json']"_path, "{'tea': 'Darjeeling'}"_json);
    dir.set("['tea.tar']['a.json']"_path, "{'tea': 'Darjeeling'}"_json);
    dir.save();

    Object reread = test_dir("r");
    EXPECT_EQ(reread.get("['tea.zip']['a.json'].tea"_path), "Darjeeling");
    EXPECT_EQ(reread.get("['tea.zip']['b.json'].tea"_path), "Bancha");
    EXPECT_EQ(reread.get("['tea.tar']['a.json'].tea"_path), "Darjeeling");
    EXPECT_EQ(reread.get("['tea.tar']['b.json'].tea"_path), "Bancha");

    // the other root keeps what it read, but can't read the rest
    EXPECT_EQ(other.get("['tea.zip']['a.json'].tea"_path), "Assam");
    EXPECT_EQ(other.get("['tea.tar']['a.json'].tea"_path), "Assam");
    expect_read_error(other, "['tea.zip']['b.json'].tea"_path, "File changed since it was opened");
    expect_read_error(other, "['tea.tar']['b.json'].tea"_path, "File changed since it was opened");
}

TEST_F(Smb, DeletedArchive) {
    Object dir = test_dir("rw");
    dir.set("tea.zip"_key, archive());
    dir.save();

    // another root reads an entry of the archive, and keeps it open
    Object other = test_dir("r");
    EXPECT_EQ(other.get("['tea.zip']['a.json'].tea"_path), "Assam");

    // which doesn't stop it from being deleted
    dir.del("tea.zip"_key);
    dir.save();
    EXPECT_TRUE(test_dir("r").get("tea.zip"_key) == nil);

    expect_read_error(other, "['tea.zip']['b.json'].tea"_path, "File was deleted since it was opened");
}

//////////////////////////////////////////////////////////////////////////////
// URI handling, which needs no server
//////////////////////////////////////////////////////////////////////////////

TEST(SmbUri, Describe) {
    smb::SmbFileSystem fs{"smb://WORK;tea@example.com:1445/share/a"_uri};
    std::filesystem::path root = "/share/a";
    fs.configure("smb://example.com/share/a"_uri, root);
    EXPECT_EQ(fs.share(), "share");
    EXPECT_EQ(root.generic_string(), "a");
    EXPECT_EQ(fs.describe("a/b.json"), "smb://WORK;tea@example.com:1445/share/a/b.json");
    EXPECT_EQ(fs.describe(""), "smb://WORK;tea@example.com:1445/share");
}

TEST(SmbUri, SharePath) {
    EXPECT_EQ(smb::impl::share_path("a/b/c.json"), "a\\b\\c.json");
    EXPECT_EQ(smb::impl::share_path(""), "");
    EXPECT_EQ(smb::impl::share_path("/a"), "a");
}

TEST(SmbUri, Paths) {
    smb::configure();
    Object dir = nodel::bind("smb://example.com/share/a/b"_uri);
    EXPECT_EQ(filesystem::path(dir).generic_string(), "a/b");

    Object query = nodel::bind("smb://example.com?path=share/a/b"_uri);
    EXPECT_EQ(filesystem::path(query).generic_string(), "a/b");

    Object share = nodel::bind("smb://example.com/share"_uri);
    EXPECT_EQ(filesystem::path(share).generic_string(), "");
}

TEST(SmbUri, NoShare) {
    smb::configure();
    EXPECT_THROW(nodel::bind("smb://example.com"_uri), NodelException);
    EXPECT_THROW(nodel::bind("smb://example.com/"_uri), NodelException);
}

TEST(SmbUri, NoHost) {
    smb::configure();
    EXPECT_THROW(nodel::bind("smb:///share/a"_uri), NodelException);
}

TEST(SmbUri, PasswordRejected) {
    smb::configure();
    EXPECT_THROW(nodel::bind("smb://tea:secret@example.com/share"_uri), NodelException);
}
