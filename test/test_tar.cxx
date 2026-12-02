/// @file
/// @b License: @n Apache License v2.0
/// @copyright Robert Dunnagan
#include <gtest/gtest.h>

#include <nodel/fmt_support.hxx>
#include <nodel/core.hxx>
#include <nodel/filesystem.hxx>
#include <nodel/support/Finally.hxx>
#include <nodel/support/logging.hxx>

#include <filesystem>

using namespace nodel;
using namespace nodel::filesystem;


TEST(Tar, Read) {
    auto wd = std::filesystem::current_path() / "test_data";
    Object test_data = new Directory(new Registry{default_registry()}, wd, DataSource::Origin::SOURCE);
    for (auto name : {"example.tar", "example.tgz"}) {
        auto tar = test_data.get(Key{name});
        ASSERT_TRUE(tar != nil) << name;
        ASSERT_EQ(tar.size(), 4UL) << name;

        EXPECT_EQ(tar.get("['example.csv'][0][0]"_path), "G46VLEQFV6ZYO9GV") << name;
        EXPECT_EQ(tar.get("['example.json']['teas'][0]"_path), "Assam") << name;
        EXPECT_EQ(tar.get("more['example.csv'][0][0]"_path), "ONVKX941PP5IYUYN") << name;
    }
}

TEST(Tar, WriteFile) {
    auto wd = std::filesystem::current_path() / "test_data";
    Object test_data = new Directory(new Registry{default_registry()}, wd, DataSource::Origin::SOURCE);
    Finally finally{ [&test_data] () { test_data.del("tmp.tar"_key); test_data.save(); } };

    Object content{Object::OMAP};
    content.set("some.json"_key, "tea!");
    test_data.set("tmp.tar"_key, content);
    test_data.save();

    test_data.reset();
    EXPECT_EQ(test_data["['tmp.tar']['some.json']"_path], "tea!");
}

TEST(Tar, WriteFileInDirectory) {
    auto wd = std::filesystem::current_path() / "test_data";
    Object test_data = new Directory(new Registry{default_registry()}, wd, DataSource::Origin::SOURCE);
    Finally finally{ [&test_data] () { test_data.del("tmp.tgz"_key); test_data.save(); } };

    Object content{Object::OMAP};
    content.set("tmp['some.json']"_path, "{'tea': 'Assam'}"_json);
    test_data.set("tmp.tgz"_key, content);
    test_data.save();

    // saved compressed, because of the extension
    EXPECT_EQ(tar::TarFileReader{wd / "tmp.tgz"}.compression(), tar::Compression::GZIP);

    test_data.reset();
    EXPECT_EQ(test_data["['tmp.tgz'].tmp['some.json'].tea"_path], "Assam");
}

TEST(Tar, SaveTwiceAndReload) {
    auto wd = std::filesystem::current_path() / "test_data";
    Object test_data = new Directory(new Registry{default_registry()}, wd, DataSource::Origin::SOURCE);
    Finally finally{ [&test_data] () { test_data.del("tmp.tar"_key); test_data.save(); } };

    Object content{Object::OMAP};
    content.set("a.json"_key, "{'tea': 'Assam'}"_json);
    content.set("b.json"_key, "{'tea': 'Darjeeling'}"_json);
    test_data.set("tmp.tar"_key, content);
    test_data.save();

    // modify one entry of the saved archive, leaving the other unloaded
    test_data.reset();
    test_data.set("['tmp.tar']['a.json']"_path, "{'tea': 'Oolong'}"_json);
    test_data.save();

    test_data.reset();
    EXPECT_EQ(test_data["['tmp.tar']['a.json'].tea"_path], "Oolong");
    EXPECT_EQ(test_data["['tmp.tar']['b.json'].tea"_path], "Darjeeling");
    EXPECT_FALSE(std::filesystem::exists(wd / "tmp.tar.tmp"));
}


//////////////////////////////////////////////////////////////////////////////
// URI binding
//////////////////////////////////////////////////////////////////////////////

TEST(Tar, BindRead) {
    Object test_data = bind("file://?path=test_data"_uri);
    for (auto name : {"example.tar", "example.tgz"}) {
        auto tar = test_data.get(Key{name});
        ASSERT_TRUE(tar != nil) << name;
        EXPECT_TRUE(is_fs(tar)) << name;
        EXPECT_FALSE(is_dir(tar)) << name;
        EXPECT_EQ(filesystem::path(tar).filename(), name);
        ASSERT_EQ(tar.size(), 4UL) << name;
        EXPECT_EQ(tar.get("['example.json']['teas'][0]"_path), "Assam") << name;
        EXPECT_EQ(tar.get("more['example.csv'][0][0]"_path), "ONVKX941PP5IYUYN") << name;
    }
}

TEST(Tar, BindReadPathInURIPath) {
    Object wd = bind("file://?path=."_uri);
    EXPECT_EQ(wd.get("test_data['example.tgz']['example.csv'][0][0]"_path), "G46VLEQFV6ZYO9GV");
}

TEST(Tar, BindReadOnlyByDefault) {
    Object test_data = bind("file://?path=test_data"_uri);
    auto tar = test_data.get("example.tar"_key);
    ASSERT_TRUE(tar != nil);
    EXPECT_THROW(tar.set("new.txt"_key, "tea"), WriteProtect);
    EXPECT_THROW(tar.del("example.json"_key), WriteProtect);
    EXPECT_THROW(test_data.set("tmp.tar"_key, Object{Object::OMAP}), WriteProtect);
    EXPECT_FALSE(std::filesystem::exists(filesystem::path(test_data) / "tmp.tar"));
}

TEST(Tar, BindWrite) {
    Object test_data = bind("file://?perm=rw&path=test_data"_uri);
    auto wd = filesystem::path(test_data);
    Finally finally{ [&test_data] () { test_data.del("tmp.tgz"_key); test_data.save(); } };

    Object content{Object::OMAP};
    content.set("a.json"_key, "{'tea': 'Assam'}"_json);
    content.set("dir['b.txt']"_path, "Darjeeling");
    test_data.set("tmp.tgz"_key, content);
    test_data.save();

    EXPECT_EQ(tar::TarFileReader{wd / "tmp.tgz"}.compression(), tar::Compression::GZIP);

    // read back through a new binding
    Object rebound = bind("file://?path=test_data"_uri);
    EXPECT_EQ(rebound["['tmp.tgz']['a.json'].tea"_path], "Assam");
    EXPECT_EQ(rebound["['tmp.tgz'].dir['b.txt']"_path], "Darjeeling");
}

TEST(Tar, BindModify) {
    auto wd = std::filesystem::current_path() / "test_data";
    std::filesystem::copy_file(wd / "example.tgz", wd / "tmp.tgz", std::filesystem::copy_options::overwrite_existing);
    Finally finally{ [&wd] () { std::filesystem::remove(wd / "tmp.tgz"); } };

    Object test_data = bind("file://?perm=rw&path=test_data"_uri);
    test_data.set("['tmp.tgz']['example.json'].teas[0]"_path, "Oolong");
    test_data.del("['tmp.tgz']['example.txt']"_path);
    test_data.save();

    Object rebound = bind("file://?path=test_data"_uri);
    auto tar = rebound.get("tmp.tgz"_key);
    EXPECT_EQ(tar.size(), 3UL);
    EXPECT_EQ(tar.get("['example.json'].teas[0]"_path), "Oolong");
    EXPECT_EQ(tar.get("['example.txt']"_path), nil);
    EXPECT_EQ(tar.get("more['example.csv'][0][0]"_path), "ONVKX941PP5IYUYN");
    EXPECT_EQ(tar::TarFileReader{wd / "tmp.tgz"}.compression(), tar::Compression::GZIP);
}

TEST(Tar, BindObject) {
    auto wd = std::filesystem::current_path() / "test_data" / "tmp_bind";
    Finally finally{ [&wd] () { std::filesystem::remove_all(wd); } };

    Object data{Object::OMAP};
    data.set("['x.tar']['some.json']"_path, "{'tea': 'Assam'}"_json);
    Object bound = bind("file://?perm=rw&path=test_data/tmp_bind"_uri, data);
    bound.save();
    EXPECT_TRUE(std::filesystem::exists(wd / "x.tar"));
    EXPECT_EQ(tar::TarFileReader{wd / "x.tar"}.compression(), tar::Compression::NONE);

    Object rebound = bind("file://?path=test_data/tmp_bind"_uri);
    EXPECT_EQ(rebound["['x.tar']['some.json'].tea"_path], "Assam");
}


//////////////////////////////////////////////////////////////////////////////
// TarFileReader / TarFileWriter
//////////////////////////////////////////////////////////////////////////////

#include <nodel/tar.hxx>
#include <random>
#include <sstream>

namespace {

using tar::Compression;
using tar::TarError;
using tar::TarFileReader;
using tar::TarFileWriter;
using tar::Type;

std::string mixed_data(size_t size) {
    std::mt19937 rng{42};
    std::string data;
    data.reserve(size);
    while (data.size() < size) {
        if (rng() % 2) {
            data += "the quick brown fox jumps over the lazy dog ";
        } else {
            for (int i = 0; i < 64; ++i) data += char(rng());
        }
    }
    data.resize(size);
    return data;
}

std::unique_ptr<TarFileReader> reader_of(const std::string& bytes) {
    return std::make_unique<TarFileReader>(std::make_unique<std::istringstream>(bytes));
}

/// A streambuf that can't seek, to test the writer's buffering of input.
class UnseekableBuf : public std::stringbuf
{
  public:
    using std::stringbuf::stringbuf;
  protected:
    pos_type seekoff(off_type, std::ios::seekdir, std::ios::openmode) override { return pos_type(-1); }
    pos_type seekpos(pos_type, std::ios::openmode) override { return pos_type(-1); }
};

/// Returns a raw header block with a valid checksum.
std::string raw_header(const std::string& name, char type, uint64_t size) {
    using namespace tar::detail;
    char hdr[block_size] = {};
    std::memcpy(hdr, name.data(), std::min(name.size(), name_size));
    put_octal(hdr + off_mode, len_mode, 0644);
    put_octal(hdr + off_size, len_size, size);
    put_octal(hdr + off_mtime, len_mtime, 0);
    hdr[off_type] = type;
    std::memcpy(hdr + off_magic, "ustar  ", 8);  // GNU magic
    put_checksum(hdr);
    return std::string{hdr, block_size};
}

std::string padded(std::string data) {
    data.resize(tar::detail::round_up(data.size()), '\0');
    return data;
}

} // namespace

TEST(TarRW, RoundTrip) {
    std::vector<std::pair<std::string, std::string>> contents = {
        {"empty.txt", ""},
        {"small.txt", "tea!"},
        {"block.bin", mixed_data(512)},
        {"big.bin", mixed_data(1 << 20)},
    };

    for (auto compression : {Compression::NONE, Compression::GZIP}) {
        for (int how : {0, 1, 2}) {  // string, seekable stream, unseekable stream
            std::ostringstream out;
            {
                TarFileWriter writer{out, compression};
                for (auto& [name, data] : contents) {
                    if (how == 0) {
                        writer.add(name, data);
                    } else if (how == 1) {
                        std::istringstream in{data};
                        writer.add(name, in);
                    } else {
                        UnseekableBuf buf{data};
                        std::istream in{&buf};
                        writer.add(name, in);
                    }
                }
                writer.close();
            }
            if (compression == Compression::NONE)
                EXPECT_EQ(out.str().size() % tar::detail::record_size, 0UL);

            auto r_reader = reader_of(out.str());
            EXPECT_EQ(r_reader->compression(), compression);
            ASSERT_EQ(r_reader->entries().size(), contents.size());
            for (size_t i = 0; i < contents.size(); ++i) {
                auto& entry = r_reader->entries()[i];
                EXPECT_EQ(entry.name, contents[i].first);
                EXPECT_EQ(entry.type, Type::FILE);
                EXPECT_EQ(entry.mode, 0644U);
                EXPECT_EQ(entry.size, contents[i].second.size());
                EXPECT_TRUE(entry.is_file());
                EXPECT_FALSE(entry.is_directory());
                EXPECT_EQ(r_reader->read(entry), contents[i].second);
            }

            auto p_entry = r_reader->find("small.txt");
            ASSERT_NE(p_entry, nullptr);
            auto p_in = r_reader->open(*p_entry);
            std::string text;
            *p_in >> text;
            EXPECT_EQ(text, "tea!");
            EXPECT_EQ(r_reader->find("missing.txt"), nullptr);
        }
    }
}

TEST(TarRW, GzipCompresses) {
    std::string data(100000, 'x');
    std::ostringstream out;
    TarFileWriter writer{out, Compression::GZIP};
    writer.add("x.txt", data);
    writer.close();
    EXPECT_LT(out.str().size(), 1000UL);
    auto r_reader = reader_of(out.str());
    EXPECT_EQ(r_reader->read(r_reader->entries()[0]), data);
}

TEST(TarRW, Directories) {
    std::ostringstream out;
    TarFileWriter writer{out};
    writer.add_directory("a");
    writer.add_directory("a/b/");
    writer.add("a/b/c.txt", "c");
    writer.close();

    auto r_reader = reader_of(out.str());
    ASSERT_EQ(r_reader->entries().size(), 3UL);
    EXPECT_EQ(r_reader->entries()[0].name, "a/");
    EXPECT_TRUE(r_reader->entries()[0].is_directory());
    EXPECT_EQ(r_reader->entries()[0].mode, 0755U);
    EXPECT_EQ(r_reader->entries()[1].name, "a/b/");
    EXPECT_TRUE(r_reader->entries()[1].is_directory());
    EXPECT_FALSE(r_reader->entries()[2].is_directory());
    EXPECT_EQ(r_reader->read(*r_reader->find("a/b/c.txt")), "c");
    EXPECT_THROW(r_reader->open(r_reader->entries()[0]), TarError);
}

TEST(TarRW, LongNames) {
    std::string dir(120, 'd');
    std::string file(90, 'f');
    std::vector<std::string> names = {
        std::string(100, 'n'),                   // fits the name field exactly
        dir + "/" + file,                        // needs the prefix field
        std::string(150, 'p') + "/" + std::string(150, 'q'),  // needs PAX
        std::string(300, 'r'),                   // needs PAX, no '/'
    };

    std::ostringstream out;
    TarFileWriter writer{out};
    for (auto& name : names) writer.add(name, name.substr(0, 10));
    writer.add_directory(std::string(200, 's'));
    writer.close();

    auto r_reader = reader_of(out.str());
    ASSERT_EQ(r_reader->entries().size(), names.size() + 1);
    for (size_t i = 0; i < names.size(); ++i) {
        EXPECT_EQ(r_reader->entries()[i].name, names[i]);
        EXPECT_EQ(r_reader->read(r_reader->entries()[i]), names[i].substr(0, 10));
    }
    EXPECT_EQ(r_reader->entries().back().name, std::string(200, 's') + "/");
    EXPECT_TRUE(r_reader->entries().back().is_directory());
}

TEST(TarRW, GnuLongNameAndLinks) {
    std::string long_name(200, 'g');
    std::string bytes;
    bytes += raw_header("././@LongLink", 'L', long_name.size() + 1);
    bytes += padded(long_name + '\0');
    bytes += raw_header("truncated", '0', 3);
    bytes += padded("abc");
    bytes += raw_header("link", '2', 0);
    bytes += raw_header("old/", '0', 0);  // v7 directory
    bytes += raw_header("dup.txt", '0', 1);
    bytes += padded("1");
    bytes += raw_header("dup.txt", '0', 1);
    bytes += padded("2");
    // no end-of-archive blocks

    auto r_reader = reader_of(bytes);
    ASSERT_EQ(r_reader->entries().size(), 5UL);
    EXPECT_EQ(r_reader->entries()[0].name, long_name);
    EXPECT_EQ(r_reader->read(r_reader->entries()[0]), "abc");
    EXPECT_EQ(r_reader->entries()[1].type, Type::SYMLINK);
    EXPECT_FALSE(r_reader->entries()[1].is_file());
    EXPECT_TRUE(r_reader->entries()[2].is_directory());
    EXPECT_EQ(r_reader->read(*r_reader->find("dup.txt")), "2");
}

TEST(TarRW, ReadExternalArchive) {
    for (auto name : {"example.tar", "example.tgz"}) {
        TarFileReader reader{std::filesystem::current_path() / "test_data" / name};
        size_t files = 0;
        for (auto& entry : reader.entries()) {
            if (!entry.is_file()) continue;
            ++files;
            EXPECT_EQ(reader.read(entry).size(), entry.size);
            EXPECT_GT(entry.mtime, 0);
        }
        EXPECT_EQ(files, 4UL) << name;

        auto p_entry = reader.find("example.json");
        ASSERT_NE(p_entry, nullptr);
        EXPECT_NE(reader.read(*p_entry).find("Assam"), std::string::npos);
    }
}

TEST(TarRW, ModificationTime) {
    std::ostringstream out;
    auto before = std::time(nullptr);
    TarFileWriter writer{out};
    writer.add("t.txt", "t");
    writer.close();
    auto mtime = reader_of(out.str())->entries()[0].mtime;
    EXPECT_LE(std::abs(double(mtime - before)), 2.0);
}

TEST(TarRW, CorruptHeader) {
    std::ostringstream out;
    TarFileWriter writer{out};
    writer.add("a.txt", "a");
    writer.add("b.txt", "b");
    writer.close();
    auto bytes = out.str();

    auto first = bytes;
    first[10] ^= 0x01;
    EXPECT_THROW(reader_of(first), TarError);

    auto second = bytes;
    second[2 * 512 + 10] ^= 0x01;
    EXPECT_THROW(reader_of(second), TarError);

    auto gz = std::string{"\x1f\x8b"} + bytes;
    EXPECT_THROW(reader_of(gz), TarError);
}

TEST(TarRW, TruncatedArchive) {
    std::ostringstream out;
    TarFileWriter writer{out};
    writer.add("d.bin", mixed_data(10000));
    writer.close();
    auto bytes = out.str();

    EXPECT_THROW(reader_of(bytes.substr(0, 2000)), TarError);
    EXPECT_THROW(reader_of(bytes.substr(0, 10)), TarError);
    EXPECT_THROW(reader_of("not a tar archive at all, not even close"), TarError);

    std::ostringstream gz_out;
    TarFileWriter gz_writer{gz_out, Compression::GZIP};
    gz_writer.add("d.bin", mixed_data(10000));
    gz_writer.close();
    auto gz = gz_out.str();
    EXPECT_THROW(reader_of(gz.substr(0, gz.size() / 2)), TarError);
}

TEST(TarRW, InvalidNames) {
    std::ostringstream out;
    TarFileWriter writer{out};
    writer.add("a.txt", "a");
    EXPECT_THROW(writer.add("a.txt", "b"), TarError);
    EXPECT_THROW(writer.add("", "b"), TarError);
    EXPECT_THROW(writer.add("/abs.txt", "b"), TarError);
    EXPECT_THROW(writer.add(std::string_view{"n\0ul", 4}, "b"), TarError);
    writer.close();
    EXPECT_THROW(writer.add("late.txt", "b"), TarError);
    EXPECT_EQ(reader_of(out.str())->entries().size(), 1UL);
}

TEST(TarRW, PaxRecords) {
    using tar::detail::pax_record;
    using tar::detail::parse_pax;
    for (size_t n : {0, 1, 5, 6, 7, 90, 91, 92, 995, 996, 997}) {
        auto rec = pax_record("path", std::string(n, 'x'));
        EXPECT_EQ(std::stoul(rec), rec.size()) << n;
        EXPECT_EQ(parse_pax(rec)["path"], std::string(n, 'x'));
    }
    EXPECT_THROW(parse_pax("99 path=x\n"), TarError);
    EXPECT_THROW(parse_pax("x"), TarError);
}

TEST(TarRW, File) {
    auto fpath = std::filesystem::temp_directory_path() / "nodel_tar_rw_test.tar";
    Finally finally{ [&fpath] () { std::filesystem::remove(fpath); } };
    {
        TarFileWriter writer{fpath};
        writer.add("one.txt", "1");
        writer.add_directory("dir");
        writer.add("dir/two.txt", "2");
    }  // closed by the destructor

    TarFileReader reader{fpath};
    ASSERT_EQ(reader.entries().size(), 3UL);
    EXPECT_EQ(reader.read(*reader.find("dir/two.txt")), "2");
    reader.close();
    EXPECT_THROW(reader.open(*reader.find("one.txt")), TarError);
    EXPECT_THROW(TarFileReader{fpath.string() + ".missing"}, TarError);
}
