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


TEST(Zip, Read) {
    auto wd = std::filesystem::current_path() / "test_data";
    Object test_data = new Directory(new Registry{default_registry()}, wd, DataSource::Origin::SOURCE);
    auto zip = test_data.get("example.zip"_key);
    ASSERT_TRUE(zip != nil);
    ASSERT_EQ(zip.size(), 4UL);

    EXPECT_EQ(zip.get("['example.csv'][0][0]"_path), "G46VLEQFV6ZYO9GV");
    EXPECT_EQ(zip.get("['example.json']['teas'][0]"_path), "Assam");
    EXPECT_EQ(zip.get("more['example.csv'][0][0]"_path), "ONVKX941PP5IYUYN");
}

TEST(Zip, WriteFile) {
    auto wd = std::filesystem::current_path() / "test_data";
    Object test_data = new Directory(new Registry{default_registry()}, wd, DataSource::Origin::SOURCE);
    Finally finally{ [&test_data] () { test_data.del("tmp.zip"_key); test_data.save(); } };

    Object content{Object::OMAP};
    content.set("some.json"_key, "tea!");
    test_data.set("tmp.zip"_key, content);
    test_data.save();

    test_data.reset();
    EXPECT_EQ(test_data["['tmp.zip']['some.json']"_path], "tea!");
}

TEST(Zip, WriteFileInDirectory) {
    auto wd = std::filesystem::current_path() / "test_data";
    Object test_data = new Directory(new Registry{default_registry()}, wd, DataSource::Origin::SOURCE);
    Finally finally{ [&test_data] () { test_data.del("tmp.zip"_key); test_data.save(); } };

    Object content{Object::OMAP};
    content.set("tmp['some.json']"_path, "{'tea': 'Assam'}"_json);
    test_data.set("tmp.zip"_key, content);
    test_data.save();

    test_data.reset();
    EXPECT_EQ(test_data["['tmp.zip'].tmp['some.json'].tea"_path], "Assam");
}


//////////////////////////////////////////////////////////////////////////////
// ZipFileReader / ZipFileWriter
//////////////////////////////////////////////////////////////////////////////

#include <nodel/zip.hxx>
#include <random>
#include <sstream>

namespace {

using zip::Method;
using zip::ZipError;
using zip::ZipFileReader;
using zip::ZipFileWriter;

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

std::unique_ptr<ZipFileReader> reader_of(const std::string& bytes) {
    return std::make_unique<ZipFileReader>(std::make_unique<std::istringstream>(bytes));
}

} // namespace

TEST(ZipRW, RoundTrip) {
    std::vector<std::pair<std::string, std::string>> contents = {
        {"empty.txt", ""},
        {"small.txt", "tea!"},
        {"big.bin", mixed_data(1 << 20)},
    };

    for (auto method : {Method::STORED, Method::DEFLATED}) {
        for (bool streamed : {false, true}) {
            std::ostringstream out;
            {
                ZipFileWriter writer{out};
                for (auto& [name, data] : contents) {
                    if (streamed) {
                        std::istringstream in{data};
                        writer.add(name, in, method);
                    } else {
                        writer.add(name, data, method);
                    }
                }
                writer.close();
            }

            auto r_reader = reader_of(out.str());
            ASSERT_EQ(r_reader->entries().size(), contents.size());
            for (size_t i = 0; i < contents.size(); ++i) {
                auto& entry = r_reader->entries()[i];
                EXPECT_EQ(entry.name, contents[i].first);
                EXPECT_EQ(entry.method, method);
                EXPECT_EQ(entry.size, contents[i].second.size());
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

TEST(ZipRW, DeflateCompresses) {
    std::string data(100000, 'x');
    std::ostringstream out;
    ZipFileWriter writer{out};
    writer.add("x.txt", data);
    writer.close();
    auto r_reader = reader_of(out.str());
    EXPECT_LT(r_reader->entries()[0].compressed_size, 1000UL);
    EXPECT_EQ(r_reader->read(r_reader->entries()[0]), data);
}

TEST(ZipRW, Directories) {
    std::ostringstream out;
    ZipFileWriter writer{out};
    writer.add_directory("a");
    writer.add_directory("a/b/");
    writer.add("a/b/c.txt", "c");
    writer.close();

    auto r_reader = reader_of(out.str());
    ASSERT_EQ(r_reader->entries().size(), 3UL);
    EXPECT_EQ(r_reader->entries()[0].name, "a/");
    EXPECT_TRUE(r_reader->entries()[0].is_directory());
    EXPECT_EQ(r_reader->entries()[1].name, "a/b/");
    EXPECT_TRUE(r_reader->entries()[1].is_directory());
    EXPECT_FALSE(r_reader->entries()[2].is_directory());
    EXPECT_EQ(r_reader->read(*r_reader->find("a/b/c.txt")), "c");
}

TEST(ZipRW, ModificationTime) {
    std::ostringstream out;
    ZipFileWriter writer{out};
    auto before = std::time(nullptr);
    writer.add("t.txt", "t");
    writer.close();
    auto mtime = reader_of(out.str())->entries()[0].mtime();
    EXPECT_LE(std::abs(double(mtime - before)), 4.0);
}

TEST(ZipRW, ReadExternalArchive) {
    ZipFileReader reader{std::filesystem::current_path() / "test_data" / "example.zip"};
    size_t files = 0;
    for (auto& entry : reader.entries()) {
        if (entry.is_directory()) continue;
        ++files;
        EXPECT_EQ(entry.method, Method::DEFLATED);
        EXPECT_EQ(reader.read(entry).size(), entry.size);
    }
    EXPECT_EQ(files, 4UL);

    auto p_entry = reader.find("example.json");
    ASSERT_NE(p_entry, nullptr);
    EXPECT_NE(reader.read(*p_entry).find("Assam"), std::string::npos);
}

TEST(ZipRW, CorruptDataFailsCrc) {
    std::string data = mixed_data(10000);
    for (auto method : {Method::STORED, Method::DEFLATED}) {
        std::ostringstream out;
        ZipFileWriter writer{out};
        writer.add("d.bin", data, method);
        writer.close();

        auto bytes = out.str();
        bytes[30 + 5 + 100] ^= 0x01;  // a byte of entry data, after the local header
        auto r_reader = reader_of(bytes);
        EXPECT_THROW(r_reader->read(r_reader->entries()[0]), ZipError);
    }
}

TEST(ZipRW, TruncatedArchive) {
    std::ostringstream out;
    ZipFileWriter writer{out};
    writer.add("d.bin", mixed_data(10000));
    writer.close();
    auto bytes = out.str();

    EXPECT_THROW(reader_of(bytes.substr(0, bytes.size() - 10)), ZipError);
    EXPECT_THROW(reader_of(bytes.substr(0, 10)), ZipError);
    EXPECT_THROW(reader_of("not a zip archive at all, not even close"), ZipError);
}

TEST(ZipRW, InvalidNames) {
    std::ostringstream out;
    ZipFileWriter writer{out};
    writer.add("a.txt", "a");
    EXPECT_THROW(writer.add("a.txt", "b"), ZipError);
    EXPECT_THROW(writer.add("", "b"), ZipError);
    EXPECT_THROW(writer.add("/abs.txt", "b"), ZipError);
    writer.close();
    EXPECT_THROW(writer.add("late.txt", "b"), ZipError);
    EXPECT_EQ(reader_of(out.str())->entries().size(), 1UL);
}

TEST(ZipRW, Zip64EntryCount) {
    const size_t count = 70000;
    std::ostringstream out;
    ZipFileWriter writer{out};
    for (size_t i = 0; i < count; ++i)
        writer.add(std::to_string(i), std::to_string(i * 3), Method::STORED);
    writer.close();

    auto r_reader = reader_of(out.str());
    ASSERT_EQ(r_reader->entries().size(), count);
    EXPECT_EQ(r_reader->read(*r_reader->find("0")), "0");
    EXPECT_EQ(r_reader->read(*r_reader->find("65535")), std::to_string(65535 * 3));
    EXPECT_EQ(r_reader->read(*r_reader->find("69999")), std::to_string(69999 * 3));
}

TEST(ZipRW, File) {
    auto fpath = std::filesystem::temp_directory_path() / "nodel_zip_rw_test.zip";
    Finally finally{ [&fpath] () { std::filesystem::remove(fpath); } };
    {
        ZipFileWriter writer{fpath};
        writer.add("one.txt", "1");
        writer.add_directory("dir");
        writer.add("dir/two.txt", "2", Method::STORED);
    }  // closed by the destructor

    ZipFileReader reader{fpath};
    ASSERT_EQ(reader.entries().size(), 3UL);
    EXPECT_EQ(reader.read(*reader.find("dir/two.txt")), "2");
    reader.close();
    EXPECT_THROW(reader.open(*reader.find("one.txt")), ZipError);
    EXPECT_THROW(ZipFileReader{fpath.string() + ".missing"}, ZipError);
}

TEST(Zip, SaveTwiceAndReload) {
    auto wd = std::filesystem::current_path() / "test_data";
    Object test_data = new Directory(new Registry{default_registry()}, wd, DataSource::Origin::SOURCE);
    Finally finally{ [&test_data] () { test_data.del("tmp.zip"_key); test_data.save(); } };

    Object content{Object::OMAP};
    content.set("a.json"_key, "{'tea': 'Assam'}"_json);
    content.set("b.json"_key, "{'tea': 'Darjeeling'}"_json);
    test_data.set("tmp.zip"_key, content);
    test_data.save();

    // modify one entry of the saved archive, leaving the other unloaded
    test_data.reset();
    test_data.set("['tmp.zip']['a.json']"_path, "{'tea': 'Oolong'}"_json);
    test_data.save();

    test_data.reset();
    EXPECT_EQ(test_data["['tmp.zip']['a.json'].tea"_path], "Oolong");
    EXPECT_EQ(test_data["['tmp.zip']['b.json'].tea"_path], "Darjeeling");
    EXPECT_FALSE(std::filesystem::exists(wd / "tmp.zip.tmp"));
}
