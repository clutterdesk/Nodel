/// @file
/// @b License: @n Apache License v2.0
/// @copyright Robert Dunnagan
#include <gtest/gtest.h>
#include <nodel/htable/hashtable.hxx>

#include <filesystem>
#include <iterator>
#include <map>
#include <random>
#include <string>
#include <utility>
#include <vector>

using namespace nodel::htable;

namespace {

using Reference = std::map<std::pair<EntryType, std::string>, std::pair<EntryType, std::string>>;

/// Checks that @p ht holds exactly the pairs in @p ref, by lookup and by
/// iteration.
template <class HT>
void check_matches(const HT& ht, const Reference& ref) {
    ASSERT_EQ(ht.size(), ref.size());
    for (auto& [key, value] : ref) {
        auto got = ht.get({key.first, key.second});
        ASSERT_TRUE(got.has_value()) << "missing key " << key.second;
        ASSERT_EQ(got->type, value.first);
        ASSERT_EQ(got->data, value.second);
    }
    size_t n = 0;
    std::map<std::pair<EntryType, std::string>, int> seen;
    for (auto [key, value] : ht) {
        auto it = ref.find({key.type, std::string{key.data}});
        ASSERT_NE(it, ref.end());
        ASSERT_EQ(value.type, it->second.first);
        ASSERT_EQ(value.data, it->second.second);
        ASSERT_EQ(++seen[it->first], 1) << "key visited twice";
        ++n;
    }
    ASSERT_EQ(n, ref.size());
}

size_t count_used_blocks(const BlockFile<>& f) { return (size_t)std::distance(f.begin(), f.end()); }

} // namespace

/////////////////////////////////////////////////////////////////////////////
// Entry encoding
/////////////////////////////////////////////////////////////////////////////

TEST(HashTableEntry, HeaderSize) {
    EXPECT_EQ(entry::header_size(0), 4u);
    EXPECT_EQ(entry::header_size(entry::max_short_size), 4u);
    EXPECT_EQ(entry::header_size(entry::max_short_size + 1), 8u);
    EXPECT_EQ(entry::header_size(entry::max_size), 8u);
    EXPECT_EQ(entry::max_short_size, (uint64_t{1} << 23) - 1);
    EXPECT_EQ(entry::max_size, (uint64_t{1} << 55) - 1);
    EXPECT_EQ(entry::encoded_size({1, "abc"}), 7u);
}

TEST(HashTableEntry, ShortHeaderLayout) {
    unsigned char buf[8] = {};
    EXPECT_EQ(entry::write_header(reinterpret_cast<char*>(buf), 0xab, 0x123456), 4u);
    // type, then (size << 1) as a little-endian 24-bit word, low bit clear
    uint32_t word = 0x123456u << 1;
    EXPECT_EQ(buf[0], 0xab);
    EXPECT_EQ(buf[1], word & 0xff);
    EXPECT_EQ(buf[2], (word >> 8) & 0xff);
    EXPECT_EQ(buf[3], (word >> 16) & 0xff);
    EXPECT_EQ(buf[1] & 1, 0);
    EXPECT_EQ(buf[4], 0);  // not written
}

TEST(HashTableEntry, LongHeaderLayout) {
    unsigned char buf[8] = {};
    uint64_t size = entry::max_short_size + 1;
    EXPECT_EQ(entry::write_header(reinterpret_cast<char*>(buf), 7, size), 8u);
    uint64_t word = (size << 1) | 1;
    EXPECT_EQ(buf[0], 7);
    for (int i = 1; i < 8; ++i)
        EXPECT_EQ(buf[i], (word >> (8 * (i - 1))) & 0xff) << "byte " << i;
    EXPECT_EQ(buf[1] & 1, 1);
}

TEST(HashTableEntry, HeaderRoundTrip) {
    for (uint64_t size : {uint64_t{0}, uint64_t{1}, uint64_t{255}, uint64_t{256},
                          entry::max_short_size, entry::max_short_size + 1,
                          uint64_t{1} << 40, entry::max_size}) {
        char buf[8];
        auto n = entry::write_header(buf, 0xff, size);
        uint64_t length = 0;
        // read only computes a view of the data, so avail may exceed the buffer
        auto e = entry::read(buf, n + size, length);
        EXPECT_EQ(e.type, 0xff);
        EXPECT_EQ(e.data.size(), size);
        EXPECT_EQ(e.data.data(), buf + n);
        EXPECT_EQ(length, n + size);
    }
}

TEST(HashTableEntry, WriteReadRoundTrip) {
    std::string data{"hello\0world", 11};
    std::vector<char> buf(64);
    auto n = entry::write(buf.data(), {42, data});
    EXPECT_EQ(n, 4u + data.size());
    uint64_t length;
    auto e = entry::read(buf.data(), buf.size(), length);
    EXPECT_EQ(length, n);
    EXPECT_EQ(e, (Entry{42, data}));
}

TEST(HashTableEntry, ReadRejectsTruncated) {
    char buf[16];
    uint64_t length;
    entry::write_header(buf, 1, 10);
    EXPECT_THROW(entry::read(buf, 3, length), BlockFileError);       // short header cut off
    EXPECT_THROW(entry::read(buf, 4 + 9, length), BlockFileError);   // data cut off
    EXPECT_NO_THROW(entry::read(buf, 4 + 10, length));

    entry::write_header(buf, 1, entry::max_short_size + 1);
    EXPECT_THROW(entry::read(buf, 7, length), BlockFileError);       // long header cut off
    EXPECT_THROW(entry::read(buf, 8, length), BlockFileError);
}

TEST(HashTableEntry, HashIsStable) {
    // 64-bit FNV-1a of the single byte 0
    EXPECT_EQ(entry::hash({0, ""}), 0xaf63bd4c8601b7dfull);
    EXPECT_EQ(entry::hash({1, "abc"}), entry::hash({1, "abc"}));
    EXPECT_NE(entry::hash({1, "abc"}), entry::hash({2, "abc"}));  // type is hashed
    EXPECT_NE(entry::hash({1, "abc"}), entry::hash({1, "abd"}));
}

/////////////////////////////////////////////////////////////////////////////
// HashTable
/////////////////////////////////////////////////////////////////////////////

class HashTableTest : public ::testing::Test
{
  protected:
    void SetUp() override {
        auto name = std::string{"nodel_test_hashtable_"} + ::testing::UnitTest::GetInstance()->current_test_info()->name();
        path = std::filesystem::temp_directory_path() / name;
        std::filesystem::remove(path);
        file.open(path);
    }

    void TearDown() override {
        file.close();
        std::filesystem::remove(path);
    }

    void reopen() {
        file.close();
        file.open(path);
    }

    std::filesystem::path path;
    BlockFile<> file;
};

TEST_F(HashTableTest, CreateEmpty) {
    auto root = HashTable<>::create(file);
    HashTable ht{file, root};
    EXPECT_EQ(ht.root(), root);
    EXPECT_TRUE(ht.empty());
    EXPECT_EQ(ht.size(), 0u);
    EXPECT_EQ(ht.bucket_count(), HashTable<>::min_bucket_count);
    EXPECT_EQ(ht.begin(), ht.end());
    EXPECT_FALSE(ht.get({0, "x"}).has_value());
    EXPECT_EQ(count_used_blocks(file), 2u);  // root and bucket array; no buckets
}

TEST_F(HashTableTest, CreateRoundsBucketCount) {
    EXPECT_EQ(HashTable(file, HashTable<>::create(file, 0)).bucket_count(), 16u);
    EXPECT_EQ(HashTable(file, HashTable<>::create(file, 17)).bucket_count(), 32u);
    EXPECT_EQ(HashTable(file, HashTable<>::create(file, 100)).bucket_count(), 128u);
    EXPECT_EQ(HashTable(file, HashTable<>::create(file, 1024)).bucket_count(), 1024u);
    EXPECT_THROW(HashTable<>::create(file, uint64_t{1} << 60), BlockFileError);
}

TEST_F(HashTableTest, PutAndGet) {
    HashTable ht{file, HashTable<>::create(file)};
    EXPECT_TRUE(ht.put({1, "apple"}, {10, "red"}));
    EXPECT_TRUE(ht.put({1, "banana"}, {11, "yellow"}));
    EXPECT_EQ(ht.size(), 2u);

    auto v = ht.get({1, "apple"});
    ASSERT_TRUE(v.has_value());
    EXPECT_EQ(v->type, 10);
    EXPECT_EQ(v->data, "red");
    EXPECT_EQ(ht.get({1, "banana"})->data, "yellow");
    EXPECT_TRUE(ht.contains({1, "apple"}));
    EXPECT_FALSE(ht.contains({1, "cherry"}));
}

TEST_F(HashTableTest, TypeIsPartOfKey) {
    HashTable ht{file, HashTable<>::create(file)};
    EXPECT_TRUE(ht.put({1, "k"}, {0, "one"}));
    EXPECT_TRUE(ht.put({2, "k"}, {0, "two"}));
    EXPECT_EQ(ht.size(), 2u);
    EXPECT_EQ(ht.get({1, "k"})->data, "one");
    EXPECT_EQ(ht.get({2, "k"})->data, "two");
    EXPECT_FALSE(ht.contains({3, "k"}));
}

TEST_F(HashTableTest, ReplaceSameSizeInPlace) {
    HashTable ht{file, HashTable<>::create(file)};
    ht.put({1, "k"}, {5, "aaaa"});
    auto before = ht.get({1, "k"})->data.data();
    EXPECT_FALSE(ht.put({1, "k"}, {6, "bbbb"}));
    auto v = ht.get({1, "k"});
    EXPECT_EQ(v->type, 6);
    EXPECT_EQ(v->data, "bbbb");
    EXPECT_EQ(v->data.data(), before);
    EXPECT_EQ(ht.size(), 1u);
}

TEST_F(HashTableTest, ReplaceDifferentSize) {
    HashTable ht{file, HashTable<>::create(file)};
    ht.put({1, "a"}, {0, "short"});
    ht.put({1, "b"}, {0, "other"});
    EXPECT_FALSE(ht.put({1, "a"}, {0, "a much longer value than before"}));
    EXPECT_EQ(ht.get({1, "a"})->data, "a much longer value than before");
    EXPECT_FALSE(ht.put({1, "a"}, {0, ""}));
    EXPECT_EQ(ht.get({1, "a"})->data, "");
    EXPECT_EQ(ht.get({1, "b"})->data, "other");
    EXPECT_EQ(ht.size(), 2u);
}

TEST_F(HashTableTest, EmptyAndBinaryKeys) {
    HashTable ht{file, HashTable<>::create(file)};
    std::string binary{"\0\1\2\0", 4};
    EXPECT_TRUE(ht.put({0, ""}, {0, "empty key"}));
    EXPECT_TRUE(ht.put({0, binary}, {0, binary}));
    EXPECT_TRUE(ht.put({0, std::string{"\0", 1}}, {0, ""}));
    EXPECT_EQ(ht.size(), 3u);
    EXPECT_EQ(ht.get({0, ""})->data, "empty key");
    EXPECT_EQ(ht.get({0, binary})->data, binary);
    EXPECT_EQ(ht.get({0, std::string{"\0", 1}})->data, "");
}

TEST_F(HashTableTest, Remove) {
    HashTable ht{file, HashTable<>::create(file)};
    ht.put({1, "a"}, {0, "1"});
    ht.put({1, "b"}, {0, "2"});
    ht.put({1, "c"}, {0, "3"});
    EXPECT_TRUE(ht.remove({1, "b"}));
    EXPECT_FALSE(ht.remove({1, "b"}));
    EXPECT_FALSE(ht.remove({2, "a"}));
    EXPECT_EQ(ht.size(), 2u);
    EXPECT_FALSE(ht.contains({1, "b"}));
    EXPECT_EQ(ht.get({1, "a"})->data, "1");
    EXPECT_EQ(ht.get({1, "c"})->data, "3");
}

TEST_F(HashTableTest, RemoveFreesEmptyBuckets) {
    HashTable ht{file, HashTable<>::create(file)};
    for (int i = 0; i < 20; ++i)
        ht.put({0, std::to_string(i)}, {0, "v"});
    EXPECT_GT(count_used_blocks(file), 2u);
    for (int i = 0; i < 20; ++i)
        EXPECT_TRUE(ht.remove({0, std::to_string(i)}));
    EXPECT_TRUE(ht.empty());
    EXPECT_EQ(ht.begin(), ht.end());
    EXPECT_EQ(count_used_blocks(file), 2u);
}

TEST_F(HashTableTest, RehashDoublesBuckets) {
    HashTable ht{file, HashTable<>::create(file)};
    Reference ref;
    uint64_t limit = HashTable<>::max_load * HashTable<>::min_bucket_count;
    for (uint64_t i = 0; i < limit; ++i) {
        ht.put({0, "key" + std::to_string(i)}, {1, "value" + std::to_string(i)});
        ref[{0, "key" + std::to_string(i)}] = {1, "value" + std::to_string(i)};
    }
    EXPECT_EQ(ht.bucket_count(), HashTable<>::min_bucket_count);
    ht.put({0, "one more"}, {1, "!"});
    ref[{0, "one more"}] = {1, "!"};
    EXPECT_EQ(ht.bucket_count(), 2 * HashTable<>::min_bucket_count);
    check_matches(ht, ref);

    for (int i = 0; i < 10000; ++i) {
        ht.put({2, std::to_string(i)}, {3, std::string(i % 50, 'x')});
        ref[{2, std::to_string(i)}] = {3, std::string(i % 50, 'x')};
    }
    EXPECT_LE(ht.size(), HashTable<>::max_load * ht.bucket_count());
    check_matches(ht, ref);
}

TEST_F(HashTableTest, BucketGrowsBeyondInitialCapacity) {
    // values far larger than the minimum bucket capacity force each bucket to
    // move to a larger block, repeatedly where keys share a bucket
    HashTable ht{file, HashTable<>::create(file)};
    Reference ref;
    for (int i = 0; i < 30; ++i) {
        std::string value(1000 + i, (char)('a' + i));
        ht.put({0, std::to_string(i)}, {0, value});
        ref[{0, std::to_string(i)}] = {0, value};
    }
    check_matches(ht, ref);
}

TEST_F(HashTableTest, LargeEntriesUseLongHeader) {
    HashTable ht{file, HashTable<>::create(file)};
    std::string big(entry::max_short_size + 100, 'B');
    std::string big_key(entry::max_short_size + 1, 'K');
    EXPECT_TRUE(ht.put({1, "big value"}, {2, big}));
    EXPECT_TRUE(ht.put({1, big_key}, {2, "big key"}));
    EXPECT_TRUE(ht.put({1, "small"}, {2, "small"}));
    EXPECT_EQ(ht.get({1, "big value"})->data, big);
    EXPECT_EQ(ht.get({1, big_key})->data, "big key");
    EXPECT_EQ(ht.get({1, "small"})->data, "small");
    EXPECT_TRUE(ht.remove({1, big_key}));
    EXPECT_EQ(ht.get({1, "big value"})->data, big);
}

TEST_F(HashTableTest, ArgumentsReferringToFile) {
    HashTable ht{file, HashTable<>::create(file)};
    ht.put({1, "source key"}, {2, "source value"});

    // put many pairs whose key and value are views into the mapped file, so
    // that buckets move, the table rehashes, and the file is remapped
    Reference ref;
    ref[{1, "source key"}] = {2, "source value"};
    for (int i = 0; i < 3000; ++i) {
        auto value = *ht.get({1, "source key"});
        ASSERT_TRUE(file.contains(value.data.data()));
        ht.put({3, std::to_string(i)}, value);
        ref[{3, std::to_string(i)}] = {2, "source value"};
    }
    check_matches(ht, ref);

    // a key that refers to the file, replaced with a value of a new size
    auto [key, value] = *ht.begin();
    std::string key_copy{key.data};
    EntryType key_type = key.type;
    ht.put(key, {9, std::string(5000, 'z')});
    EXPECT_EQ(ht.get({key_type, key_copy})->data, std::string(5000, 'z'));
}

TEST_F(HashTableTest, IteratorPostIncrement) {
    HashTable ht{file, HashTable<>::create(file)};
    ht.put({0, "only"}, {0, "one"});
    auto it = ht.begin();
    auto prev = it++;
    EXPECT_EQ((*prev).first.data, "only");
    EXPECT_EQ(it, ht.end());
}

TEST_F(HashTableTest, PersistsAcrossReopen) {
    Reference ref;
    {
        auto root = HashTable<>::create(file);
        file.set_root(root);
        HashTable ht{file, root};
        for (int i = 0; i < 1000; ++i) {
            ht.put({(EntryType)(i % 4), "k" + std::to_string(i)}, {(EntryType)i, std::to_string(i * i)});
            ref[{(EntryType)(i % 4), "k" + std::to_string(i)}] = {(EntryType)i, std::to_string(i * i)};
        }
        file.sync();
    }
    reopen();
    HashTable ht{file, file.root()};
    check_matches(ht, ref);
}

TEST_F(HashTableTest, MultipleTablesInOneFile) {
    HashTable a{file, HashTable<>::create(file)};
    HashTable b{file, HashTable<>::create(file)};
    for (int i = 0; i < 500; ++i) {
        a.put({0, std::to_string(i)}, {0, "a"});
        b.put({0, std::to_string(i * 2)}, {0, "b"});
    }
    EXPECT_EQ(a.size(), 500u);
    EXPECT_EQ(b.size(), 500u);
    EXPECT_EQ(a.get({0, "2"})->data, "a");
    EXPECT_EQ(b.get({0, "2"})->data, "b");
    EXPECT_FALSE(b.contains({0, "1"}));
    a.destroy();
    EXPECT_EQ(b.size(), 500u);
    EXPECT_EQ(b.get({0, "998"})->data, "b");
}

TEST_F(HashTableTest, Clear) {
    HashTable ht{file, HashTable<>::create(file)};
    for (int i = 0; i < 100; ++i)
        ht.put({0, std::to_string(i)}, {0, "v"});
    auto buckets = ht.bucket_count();
    ht.clear();
    EXPECT_TRUE(ht.empty());
    EXPECT_EQ(ht.begin(), ht.end());
    EXPECT_EQ(ht.bucket_count(), buckets);
    EXPECT_EQ(count_used_blocks(file), 2u);
    EXPECT_TRUE(ht.put({0, "again"}, {0, "ok"}));
    EXPECT_EQ(ht.get({0, "again"})->data, "ok");
}

TEST_F(HashTableTest, DestroyFreesEveryBlock) {
    auto root = HashTable<>::create(file);
    file.set_root(root);
    HashTable ht{file, root};
    for (int i = 0; i < 1000; ++i)
        ht.put({0, std::to_string(i)}, {0, std::string(i % 100, 'd')});
    ht.destroy();
    EXPECT_EQ(file.first(), null_fptr);
    EXPECT_EQ(file.root(), null_fptr);
}

TEST_F(HashTableTest, RejectsInvalidRoot) {
    auto root = HashTable<>::create(file);
    auto small = file.allocate(8);
    EXPECT_THROW(HashTable(file, null_fptr), BlockFileError);
    EXPECT_THROW(HashTable(file, small), BlockFileError);       // too small for a header
    EXPECT_THROW(HashTable(file, root + 16), BlockFileError);   // not a block

    auto other = file.allocate(sizeof(TableHeader));
    std::memset(file.data(other), 0, sizeof(TableHeader));
    EXPECT_THROW(HashTable(file, other), BlockFileError);       // bad magic

    file.deallocate(root);
    EXPECT_THROW(HashTable(file, root), BlockFileError);        // freed
}

TEST_F(HashTableTest, RejectsCorruptHeader) {
    auto root = HashTable<>::create(file);
    auto& hdr = *static_cast<TableHeader*>(file.data(root));

    hdr.version = TableHeader::current_version + 1;
    EXPECT_THROW(HashTable(file, root), BlockFileError);
    hdr.version = TableHeader::current_version;

    hdr.bucket_count = 24;  // not a power of two
    EXPECT_THROW(HashTable(file, root), BlockFileError);
    hdr.bucket_count = 1024;  // larger than the bucket array
    EXPECT_THROW(HashTable(file, root), BlockFileError);
    hdr.bucket_count = HashTable<>::min_bucket_count;

    auto buckets = hdr.buckets;
    hdr.buckets = null_fptr;
    EXPECT_THROW(HashTable(file, root), BlockFileError);
    hdr.buckets = buckets;
    EXPECT_NO_THROW(HashTable(file, root));
}

TEST_F(HashTableTest, CorruptBucketThrows) {
    HashTable ht{file, HashTable<>::create(file)};
    ht.put({1, "k"}, {2, "v"});
    // bucket: [used][key header]["k"][value header]["v"]; overwrite the key size
    auto value = ht.get({1, "k"})->data.data();
    auto key_header = reinterpret_cast<unsigned char*>(const_cast<char*>(value)) - 4 - 1 - 4;
    ASSERT_EQ(key_header[0], 1);
    key_header[1] = 0xfe;
    key_header[2] = 0xff;
    key_header[3] = 0xff;
    EXPECT_THROW(ht.get({1, "k"}), BlockFileError);
    EXPECT_THROW(ht.remove({1, "k"}), BlockFileError);
    EXPECT_THROW(*ht.begin(), BlockFileError);
}

TEST_F(HashTableTest, RandomAgainstReference) {
    auto root = HashTable<>::create(file);
    file.set_root(root);
    Reference ref;
    std::mt19937 rng{7};
    {
        HashTable ht{file, root};
        for (int i = 0; i < 50000; ++i) {
            EntryType key_type = (EntryType)(rng() % 3);
            std::string key = "k" + std::to_string(rng() % 5000);
            if (rng() % 10 < 6) {
                EntryType value_type = (EntryType)(rng() % 256);
                std::string value(rng() % 300, (char)('a' + rng() % 26));
                bool fresh = ref.count({key_type, key}) == 0;
                ASSERT_EQ(ht.put({key_type, key}, {value_type, value}), fresh);
                ref[{key_type, key}] = {value_type, value};
            } else {
                ASSERT_EQ(ht.remove({key_type, key}), ref.erase({key_type, key}) == 1);
            }
        }
        check_matches(ht, ref);
    }
    reopen();
    HashTable ht{file, file.root()};
    check_matches(ht, ref);
}

/////////////////////////////////////////////////////////////////////////////
// Hash tables in a block file accessed with stdio
/////////////////////////////////////////////////////////////////////////////

namespace {

struct TempPath
{
    explicit TempPath(const std::string& name)
      : path{std::filesystem::temp_directory_path() / ("nodel_test_hashtable_" + name)} {
        std::filesystem::remove(path);
    }
    ~TempPath() { std::filesystem::remove(path); }
    std::filesystem::path path;
};

/// Applies random puts and removes to a table in a @p File, and checks it,
/// and the same file reopened with memory mapping, against a reference.
template <class File>
void random_against_reference(const std::filesystem::path& path) {
    Reference ref;
    std::mt19937 rng{11};
    {
        File file{path};
        auto root = HashTable<File>::create(file);
        file.set_root(root);
        HashTable ht{file, root};
        for (int i = 0; i < 50000; ++i) {
            EntryType key_type = (EntryType)(rng() % 3);
            std::string key = "k" + std::to_string(rng() % 5000);
            if (rng() % 10 < 6) {
                EntryType value_type = (EntryType)(rng() % 256);
                std::string value(rng() % 300, (char)('a' + rng() % 26));
                bool fresh = ref.count({key_type, key}) == 0;
                ASSERT_EQ(ht.put({key_type, key}, {value_type, value}), fresh);
                ref[{key_type, key}] = {value_type, value};
            } else {
                ASSERT_EQ(ht.remove({key_type, key}), ref.erase({key_type, key}) == 1);
            }
        }
        check_matches(ht, ref);
        ASSERT_NO_THROW(file.validate());
    }
    {
        File file{path};
        check_matches(HashTable{file, file.root()}, ref);
    }
    BlockFile<File::size_bytes> mapped{path};
    ASSERT_NO_THROW(mapped.validate());
    check_matches(HashTable{mapped, mapped.root()}, ref);
}

} // namespace

TEST(HashTableStream, RandomAgainstReference) {
    TempPath tmp{"stream_random"};
    random_against_reference<StreamBlockFile<>>(tmp.path);
}

TEST(HashTableStream, RandomAgainstReference4Byte) {
    TempPath tmp{"stream_random_4"};
    random_against_reference<StreamBlockFile<4>>(tmp.path);
}

TEST(HashTableStream, ArgumentsReferringToFile) {
    TempPath tmp{"stream_arguments"};
    StreamBlockFile<> file{tmp.path};
    HashTable ht{file, HashTable<StreamBlockFile<>>::create(file)};
    ht.put({1, "source key"}, {2, "source value"});

    // put many pairs whose value is a view into a cached block, so that
    // buckets move, the table rehashes, and blocks are dropped from the cache
    Reference ref;
    ref[{1, "source key"}] = {2, "source value"};
    for (int i = 0; i < 3000; ++i) {
        auto value = *ht.get({1, "source key"});
        ASSERT_TRUE(file.contains(value.data.data()));
        ht.put({3, std::to_string(i)}, value);
        ref[{3, std::to_string(i)}] = {2, "source value"};
    }
    check_matches(ht, ref);
}
