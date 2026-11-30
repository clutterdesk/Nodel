/// @file
/// @b License: @n Apache License v2.0
/// @copyright Robert Dunnagan
#include <gtest/gtest.h>
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <set>
#include <string>

#include <nodel/core.hxx>
#include <nodel/filesystem.hxx>
#include <nodel/htable.hxx>
#include <nodel/support/Finally.hxx>

using namespace nodel;

using DB = nodel::htable::DB<>;
using nodel::htable::BlockFile;
using nodel::htable::ObjectMap;

namespace {

const char* test_path = "test_data/test.htbl";
const char* swap_path = "test_data/test.htbl.swap";

/// Opens the test file directly, without the DataSource, creating the table
/// if needed.  The file must not be open through a DB at the same time.
template <class Func>
void with_map(Func&& func) {
    BlockFile<> file{test_path};
    if (file.root() == htable::null_fptr)
        file.set_root(ObjectMap::create(file));
    ObjectMap map{file, file.root()};
    func(map);
}

void build_db() {
    with_map([] (ObjectMap& map) {
        map.put(Key{false}, Object{false});
        map.put(Key{true}, Object{true});
        map.put(Key{-7}, Object{-7});
        map.put(Key{7ULL}, Object{7ULL});
        map.put(Key{3.1415926}, Object{3.1415926});
        map.put("tea"_key, Object{"tea"});
        map.put("list"_key, "[1, 2, 3]"_json);
        map.put("map"_key, "{'x': [1], 'y': [2]}"_json);
    });
}

void build_db_for_slicing() {
    with_map([] (ObjectMap& map) {
        for (int i=0; i<10000; i+=3)
            map.put(Key{i}, Object{std::to_string(i)});
    });
}

void delete_db() {
    std::filesystem::remove(test_path);
    std::filesystem::remove(swap_path);
}

std::set<std::string> key_strings(const KeyList& keys) {
    std::set<std::string> result;
    for (auto& key : keys) result.insert(key.to_str());
    return result;
}

TEST(HTableDB, Values) {
    build_db();
    Finally finally{ []() { delete_db(); } };

    Object kst = new DB(test_path, DataSource::Origin::SOURCE);
    EXPECT_EQ(kst.get(false), Object{false});
    EXPECT_EQ(kst.get(true), Object{true});
    EXPECT_EQ(kst.get(-7), Object{-7});
    EXPECT_EQ(kst.get(7UL), Object{7UL});
    EXPECT_EQ(kst.get(3.1415926), Object{3.1415926});
    EXPECT_EQ(kst.get("tea"_key), Object{"tea"});
    EXPECT_EQ(kst.get("list"_key).to_json(), "[1, 2, 3]");
    EXPECT_EQ(kst.get("map"_key).to_json(), json::parse("{'x': [1], 'y': [2]}").to_json());
    EXPECT_TRUE(kst.get("missing"_key) == nil);
}

TEST(HTableDB, CanonicalKeys) {
    build_db();
    Finally finally{ []() { delete_db(); } };

    // Keys that compare equal are the same key.
    Object kst = new DB(test_path, DataSource::Origin::SOURCE);
    EXPECT_EQ(kst.get(1), Object{true});
    EXPECT_EQ(kst.get(0.0), Object{false});
    EXPECT_EQ(kst.get(7), Object{7ULL});
}

TEST(HTableDB, Save) {
    build_db();
    Finally finally{ []() { delete_db(); } };

    Object kst = new DB(test_path, DataSource::Origin::SOURCE);
    kst.set("tmp_1"_key, "tmp_1");
    kst.set("tmp_2"_key, json::parse("[1, 2]"));
    kst.save();

    // A second DB on the same file, while the first is still open.
    Object kst_2 = new DB(test_path, DataSource::Origin::SOURCE);
    EXPECT_EQ(kst_2.get("tmp_1"_key), "tmp_1");
    EXPECT_EQ(kst_2.get("tmp_2"_key).to_json(), "[1, 2]");

    kst_2.del("tmp_1"_key);
    kst_2.del("tmp_2"_key);
    kst_2.save();

    kst.reset();
    EXPECT_TRUE(kst.get("tmp_1"_key) == nil);
    EXPECT_TRUE(kst.get("tmp_2"_key) == nil);
    EXPECT_EQ(kst.get("tea"_key), "tea");
}

TEST(HTableDB, FailedUpdateLeavesFileUnchanged) {
    build_db();
    Finally finally{ []() { delete_db(); } };

    auto& fm = htable::FileManager<>::get_instance();
    auto p_entry = fm.open(test_path);
    Finally close{ [&] () { fm.close(p_entry); } };

    EXPECT_THROW(p_entry->update([] (ObjectMap& m) {
        m.remove("tea"_key);
        for (int i=0; i<1000; ++i)
            m.put(Key{i + 1000}, Object{i});
        throw std::runtime_error("simulated failure");
    }, false), std::runtime_error);

    EXPECT_FALSE(std::filesystem::exists(swap_path));
    EXPECT_EQ(p_entry->map.size(), 8UL);
    EXPECT_EQ(*p_entry->map.get("tea"_key), "tea");
    EXPECT_FALSE(p_entry->map.get(Key{1000}).has_value());
    p_entry->file.validate();

    // The entry is still usable after the failure.
    p_entry->update([] (ObjectMap& m) { m.put("x"_key, Object{1}); }, true);
    EXPECT_EQ(*p_entry->map.get("x"_key), 1);
}

TEST(HTableDB, SaveReplacesStaleSwapFile) {
    build_db();
    Finally finally{ []() { delete_db(); } };

    // A swap file left behind by a crash during a save.
    {
        std::ofstream stale{swap_path};
        stale << "stale";
    }

    {
        Object kst = new DB(test_path, DataSource::Origin::SOURCE);
        kst.set("tmp"_key, "tmp");
        kst.del("tea"_key);
        kst.save();
        EXPECT_FALSE(std::filesystem::exists(swap_path));
    }

    BlockFile<> file{test_path};
    file.validate();
    ObjectMap map{file, file.root()};
    EXPECT_EQ(*map.get("tmp"_key), "tmp");
    EXPECT_FALSE(map.get("tea"_key).has_value());
}

TEST(HTableDB, SaveWithSyncOption) {
    build_db();
    Finally finally{ []() { delete_db(); } };

    {
        Object kst = new DB(test_path, DataSource::Origin::SOURCE);
        kst.set("tmp"_key, "tmp");
        kst.save("{'sync': true}"_json);
        EXPECT_FALSE(kst.is_unsaved());
    }

    Object kst = new DB(test_path, DataSource::Origin::SOURCE);
    EXPECT_EQ(kst.get("tmp"_key), "tmp");
}

TEST(HTableDB, Reopen) {
    Finally finally{ []() { delete_db(); } };

    {
        Object kst = new DB(test_path, DataSource::Origin::SOURCE);
        for (int i=0; i<1000; ++i)
            kst.set(Key{i}, Object{std::to_string(i)});
        kst.set("map"_key, "{'x': [1, {'y': 2}]}"_json);
        kst.save();
    }

    {
        BlockFile<> file{test_path};
        file.validate();
        ObjectMap map{file, file.root()};
        EXPECT_EQ(map.size(), 1001UL);
    }

    Object kst = new DB(test_path, DataSource::Origin::SOURCE);
    for (int i=0; i<1000; ++i)
        ASSERT_EQ(kst.get(i), std::to_string(i));
    EXPECT_EQ(kst.get("map"_key).to_json(), json::parse("{'x': [1, {'y': 2}]}").to_json());
}

TEST(HTableDB, IterKeys) {
    build_db();
    Finally finally{ []() { delete_db(); } };

    Object kst = new DB(test_path, DataSource::Origin::SOURCE);
    KeyList keys;
    for (auto& key : kst.iter_keys()) {
        keys.push_back(key);
    }

    EXPECT_EQ(keys.size(), 8UL);
    // bool keys are canonicalized to Int
    std::set<std::string> expect{"0", "1", "-7", "7", Key{3.1415926}.to_str(), "list", "map", "tea"};
    EXPECT_EQ(key_strings(keys), expect);
}

TEST(HTableDB, IterValues) {
    build_db();
    Finally finally{ []() { delete_db(); } };

    Object kst = new DB(test_path, DataSource::Origin::SOURCE);
    std::set<std::string> values;
    size_t count = 0;
    for (auto& value : kst.iter_values()) {
        values.insert(value.to_json());
        ++count;
    }

    EXPECT_EQ(count, 8UL);
    std::set<std::string> expect{
        "false", "true", "-7", Object{7ULL}.to_json(), Object{3.1415926}.to_json(), "\"tea\"",
        "[1, 2, 3]", R"({"x": [1], "y": [2]})"
    };
    EXPECT_EQ(values, expect);
}

TEST(HTableDB, IterItems) {
    build_db();
    Finally finally{ []() { delete_db(); } };

    Object kst = new DB(test_path, DataSource::Origin::SOURCE);
    ItemList items;
    for (auto& item : kst.iter_items()) {
        items.push_back(item);
    }

    EXPECT_EQ(items.size(), 8UL);
    for (auto& [key, value] : items) {
        if (key == "list")         EXPECT_EQ(value.to_str(), "[1, 2, 3]");
        else if (key == -7)        EXPECT_EQ(value, -7);
        else if (key == 3.1415926) EXPECT_EQ(value, 3.1415926);
        else if (key == 1)         EXPECT_EQ(value, true);
    }
}

TEST(HTableDB, IterKeysSlice) {
    build_db_for_slicing();
    Finally finally{ []() { delete_db(); } };

    Object kst = new DB(test_path, DataSource::Origin::SOURCE);
    std::vector<Int> found;
    Slice slice{Endpoint{7500}, Endpoint{7510}};
    for (auto& key : kst.iter_keys(slice))
        found.push_back(key.as<Int>());

    std::sort(found.begin(), found.end());
    EXPECT_EQ(found, (std::vector<Int>{7500, 7503, 7506, 7509}));
}

TEST(HTableDB, IterValuesSlice) {
    build_db_for_slicing();
    Finally finally{ []() { delete_db(); } };

    Object kst = new DB(test_path, DataSource::Origin::SOURCE);
    std::vector<std::string> found;
    Slice slice{Endpoint{7500}, Endpoint{7510}};
    for (auto& val : kst.iter_values(slice))
        found.push_back(val.as<String>());

    std::sort(found.begin(), found.end());
    EXPECT_EQ(found, (std::vector<std::string>{"7500", "7503", "7506", "7509"}));
}

TEST(HTableDB, IterItemsSlice) {
    build_db_for_slicing();
    Finally finally{ []() { delete_db(); } };

    Object kst = new DB(test_path, DataSource::Origin::SOURCE);
    std::vector<Int> found;
    Slice slice{Endpoint{7500}, Endpoint{7510}};
    for (auto& item : kst.iter_items(slice)) {
        EXPECT_EQ(item.first.to_str(), item.second);
        found.push_back(item.first.as<Int>());
    }

    std::sort(found.begin(), found.end());
    EXPECT_EQ(found, (std::vector<Int>{7500, 7503, 7506, 7509}));
}

TEST(HTableDB, BindNewUnsavedDB) {
    Finally finally{ []() { delete_db(); } };

    nodel::htable::configure();

    {
        Object data = "{'x': 1, 'y': 2}"_json;
        Object db = nodel::bind(String{"htable://?perm=rw&path="} + test_path, data);
        size_t count = 0;
        for (auto& key : db.iter_keys()) {
            (void)key;
            ++count;
        }
        EXPECT_EQ(count, 0UL);  // nothing in the file until saved
        db.save();
    }

    Object db = new DB(test_path, DataSource::Origin::SOURCE);
    EXPECT_EQ(db.get("x"_key), 1);
    EXPECT_EQ(db.get("y"_key), 2);
}

TEST(HTableDB, FilesystemIntegration) {
    build_db();
    Finally finally{ []() { delete_db(); } };

    using namespace nodel::filesystem;
    auto wd = std::filesystem::current_path() / "test_data";

    Ref<Registry> r_reg = new nodel::filesystem::Registry{default_registry()};
    r_reg->associate<DB>(".htbl");

    Object test_data = new Directory(r_reg, wd, DataSource::Origin::SOURCE);
    ASSERT_TRUE(test_data.get("test.htbl"_key) != nil);
    ASSERT_TRUE(test_data.get("test.htbl"_key).data_source<DB>() != nullptr);
    EXPECT_EQ(test_data.get("test.htbl"_key).get("tea"_key), "tea");
}

// Narrower block size widths

template <size_t N>
void test_size_bytes() {
    delete_db();
    Finally finally{ []() { delete_db(); } };

    {
        Object db = new htable::DB<N>(test_path, DataSource::Origin::SOURCE);
        db.set("x"_key, 1);
        db.set("tea"_key, "tea");
        db.set("list"_key, "[1, 2, 3]"_json);
        db.save();
    }
    {
        BlockFile<N> file{test_path};
        EXPECT_NO_THROW(file.validate());
    }

    Object db = new htable::DB<N>(test_path, DataSource::Origin::SOURCE);
    EXPECT_EQ(db.get("x"_key), 1);
    EXPECT_EQ(db.get("tea"_key), "tea");
    EXPECT_EQ(db.get("list"_key).to_json(), "[1, 2, 3]");

    // the file can only be opened with the width it was created with
    if constexpr (N != 2) EXPECT_THROW(Object{new htable::DB<2>(test_path, DataSource::Origin::SOURCE)}, DataSourceError);
    if constexpr (N != 4) EXPECT_THROW(Object{new htable::DB<4>(test_path, DataSource::Origin::SOURCE)}, DataSourceError);
    if constexpr (N != 8) EXPECT_THROW(Object{new htable::DB<8>(test_path, DataSource::Origin::SOURCE)}, DataSourceError);
}

TEST(HTableDB, SizeBytes2) { test_size_bytes<2>(); }
TEST(HTableDB, SizeBytes4) { test_size_bytes<4>(); }
TEST(HTableDB, SizeBytes8) { test_size_bytes<8>(); }

TEST(HTableDB, SizeBytes2RejectsLargeValue) {
    delete_db();
    Finally finally{ []() { delete_db(); } };

    Object db = new htable::DB<2>(test_path, DataSource::Origin::SOURCE);
    db.set("x"_key, 1);
    db.save();

    db.set("big"_key, std::string(BlockFile<2>::max_block_size, 'b'));
    EXPECT_THROW(db.save(), DataSourceError);

    // the failed save left the file unchanged
    Object db_2 = new htable::DB<2>(test_path, DataSource::Origin::SOURCE);
    EXPECT_EQ(db_2.get("x"_key), 1);
    EXPECT_TRUE(db_2.get("big"_key) == nil);
}

TEST(HTableDB, ConfigureSizeBytes) {
    delete_db();
    Finally finally{ []() { delete_db(); nodel::htable::configure(); } };

    nodel::htable::Options options;
    options.size_bytes = 4;
    nodel::htable::configure(options);
    {
        Object db = nodel::bind(String{"htable://?perm=rw&path="} + test_path, "{'x': 1}"_json);
        EXPECT_NE(db.data_source<htable::DB<4>>(), nullptr);
        db.save();
    }
    {
        BlockFile<4> file{test_path};
        EXPECT_NO_THROW(file.validate());
    }
    Object db = new htable::DB<4>(test_path, DataSource::Origin::SOURCE);
    EXPECT_EQ(db.get("x"_key), 1);

    options.size_bytes = 3;
    EXPECT_THROW(nodel::htable::configure(options), std::invalid_argument);
}

TEST(HTableDB, UriSizeBytesAndDetection) {
    delete_db();
    Finally finally{ []() { delete_db(); } };
    nodel::htable::configure();

    auto uri = String{"htable://?perm=rw&path="} + test_path;
    {
        Object db = nodel::bind(uri + "&size_bytes=2", "{'x': 1}"_json);
        EXPECT_NE(db.data_source<htable::DB<2>>(), nullptr);
        db.save();
    }
    EXPECT_EQ(htable::size_bytes_of(std::filesystem::path{test_path}), 2u);

    // an existing file is bound with its own width
    Object db = nodel::bind(uri);
    EXPECT_NE(db.data_source<htable::DB<2>>(), nullptr);
    EXPECT_EQ(db.get("x"_key), 1);

    EXPECT_THROW(nodel::bind(uri + "&size_bytes=3"), std::invalid_argument);
    EXPECT_THROW(nodel::bind(uri + "&size_bytes=four"), std::invalid_argument);
}

TEST(HTableDB, DirectoryDetectsSizeBytes) {
    delete_db();
    Finally finally{ []() { delete_db(); nodel::htable::configure(); } };
    {
        Object db = new htable::DB<4>(test_path, DataSource::Origin::SOURCE);
        db.set("tea"_key, "tea");
        db.save();
    }

    nodel::htable::configure();
    using namespace nodel::filesystem;
    auto wd = std::filesystem::current_path() / "test_data";
    Object test_data = new Directory(new Registry{default_registry()}, wd, DataSource::Origin::SOURCE);
    auto db = test_data.get("test.htbl"_key);
    ASSERT_TRUE(db != nil);
    EXPECT_NE(db.data_source<htable::DB<4>>(), nullptr);
    EXPECT_EQ(db.get("tea"_key), "tea");
}

} // end namespace
