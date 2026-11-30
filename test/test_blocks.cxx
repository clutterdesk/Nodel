/// @file
/// @b License: @n Apache License v2.0
/// @copyright Robert Dunnagan
#include <gtest/gtest.h>
#include <nodel/htable/block.hxx>

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <random>
#include <string>
#include <type_traits>
#include <vector>

using namespace nodel::htable;

namespace {

/// Size of a block, including its header.
template <typename File>
uint64_t block_size(const File& f, FilePtr block) { return f.capacity(block) + File::block_header_size; }

/// Checks every structural invariant of an open block file.
template <typename File>
void check_invariants(const File& f) {
    ASSERT_NO_THROW(f.validate());

    // blocks tile the file, and no two free blocks that could be coalesced
    // are adjacent
    uint64_t used_count = 0;
    uint64_t free_count = 0;
    FilePtr end = File::first_offset;
    bool prev_free = false;
    uint64_t prev_size = 0;
    for (auto b = f.first_in_file(); b != null_fptr; b = f.next_in_file(b)) {
        ASSERT_EQ(b, end);
        ASSERT_EQ((b - File::first_offset) % File::alignment, 0u);
        bool is_free = !f.is_used(b);
        auto size = block_size(f, b);
        if (size <= (1 << 20))  // stdio storage reads the whole block
            ASSERT_EQ(reinterpret_cast<uintptr_t>(f.data(b)) % File::alignment, 0u);
        ASSERT_LE(size, File::max_block_size);
        bool too_large = prev_size + size > File::max_block_size;
        ASSERT_FALSE(is_free && prev_free && !too_large) << "adjacent free blocks at " << b;
        is_free? ++free_count: ++used_count;
        prev_free = is_free;
        prev_size = size;
        end = b + size;
    }
    ASSERT_EQ(end, f.file_size());

    // first and next visit every used block, in file order
    uint64_t count = 0;
    FilePtr prev = null_fptr;
    for (auto b = f.first(); b != null_fptr; prev = b, b = f.next(b)) {
        ASSERT_TRUE(f.is_used(b));
        ASSERT_GT(b, prev);
        ASSERT_LE(++count, used_count);
    }
    ASSERT_EQ(count, used_count);

    // each free list is doubly linked and holds blocks of its size class
    count = 0;
    for (size_t k = 0; k < free_list_count; ++k) {
        prev = null_fptr;
        for (auto b = f.first_free(k); b != null_fptr; prev = b, b = f.next_free(b)) {
            ASSERT_FALSE(f.is_used(b));
            ASSERT_EQ((size_t)std::bit_width(block_size(f, b)) - 1, k);
            ASSERT_EQ(f.prev_free(b), prev);
            ASSERT_LE(++count, free_count);
        }
    }
    ASSERT_EQ(count, free_count);
}

template <typename File>
size_t count_used(const File& f) { return (size_t)std::distance(f.begin(), f.end()); }

template <typename File>
size_t count_free(const File& f) {
    size_t n = 0;
    for (auto b = f.first_in_file(); b != null_fptr; b = f.next_in_file(b))
        if (!f.is_used(b)) ++n;
    return n;
}

template <typename File>
void fill(File& f, FilePtr block, uint64_t size, char c) { std::memset(f.data(block), c, size); }

template <typename File>
bool filled(const File& f, FilePtr block, uint64_t size, char c) {
    auto p = static_cast<const char*>(f.data(block));
    return std::all_of(p, p + size, [c] (char x) { return x == c; });
}

uint64_t round_up(uint64_t n) { return (n + 15) & ~uint64_t{15}; }

/// Allocates three adjacent blocks, followed by a guard block so that they
/// do not coalesce with the free space at the end of the file.
template <typename File>
struct ThreeBlocks
{
    explicit ThreeBlocks(File& f) {
        a = f.allocate(100);
        b = f.allocate(100);
        c = f.allocate(100);
        f.allocate(100);
        EXPECT_EQ(f.next_in_file(a), b);
        EXPECT_EQ(f.next_in_file(b), c);
        total = block_size(f, a) + block_size(f, b) + block_size(f, c);
    }
    FilePtr a, b, c;
    uint64_t total;
};

} // namespace

/// A test configuration: the block size width and the storage.
template <size_t N, class S>
struct Config
{
    static constexpr size_t value = N;
    using Storage = S;
};

template <typename T>
class BlockFileTest : public ::testing::Test
{
  protected:
    static constexpr size_t size_bytes = T::value;
    static constexpr bool   is_stream  = std::is_same_v<typename T::Storage, StreamStorage>;
    using File   = BlockFile<size_bytes, typename T::Storage>;
    using Header = typename File::Header;

    void SetUp() override {
        auto info = ::testing::UnitTest::GetInstance()->current_test_info();
        auto name = std::string{"nodel_test_blocks_"} + info->name() + "_" + std::to_string(size_bytes) +
                    (is_stream? "_stream": "_mapped");
        path = std::filesystem::temp_directory_path() / name;
        std::filesystem::remove(path);
    }

    void TearDown() override { std::filesystem::remove(path); }

    /// Overwrites @p size bytes at @p offset of the closed file.
    void poke(uint64_t offset, const void* p, size_t size) {
        std::fstream fs{path, std::ios::in | std::ios::out | std::ios::binary};
        fs.seekp((std::streamoff)offset);
        fs.write(static_cast<const char*>(p), (std::streamsize)size);
    }

    void poke_u64(uint64_t offset, uint64_t value) { poke(offset, &value, sizeof(value)); }

    /// Overwrites the @c size_flags field of the header of @p block.
    void poke_size(FilePtr block, uint64_t size, bool used) {
        Header h{};
        h.set_block_size(size, used);
        poke(block + offsetof(Header, size_flags), &h.size_flags, sizeof(h.size_flags));
    }

    /// Overwrites the @c prev_size field of the header of @p block.
    void poke_prev_size(FilePtr block, uint64_t size) {
        Header h{};
        h.set_prev_block_size(size);
        poke(block + offsetof(Header, prev_size), &h.prev_size, sizeof(h.prev_size));
    }

    std::filesystem::path path;
};

using Configs = ::testing::Types<Config<2, MappedStorage>, Config<4, MappedStorage>, Config<8, MappedStorage>,
                                 Config<2, StreamStorage>, Config<4, StreamStorage>, Config<8, StreamStorage>>;

struct ConfigNames
{
    template <typename T>
    static std::string GetName(int) {
        return std::to_string(T::value) + "byte" +
               (std::is_same_v<typename T::Storage, StreamStorage>? "Stream": "Mapped");
    }
};

TYPED_TEST_SUITE(BlockFileTest, Configs, ConfigNames);

TEST(BlockHeader, Layout) {
    EXPECT_EQ(BlockFile<2>::block_header_size, 4u);
    EXPECT_EQ(BlockFile<4>::block_header_size, 8u);
    EXPECT_EQ(BlockFile<8>::block_header_size, 16u);
    EXPECT_EQ(BlockFile<2>::first_offset, 556u);
    EXPECT_EQ(BlockFile<4>::first_offset, 552u);
    EXPECT_EQ(BlockFile<8>::first_offset, 544u);
    EXPECT_EQ(BlockFile<2>::max_block_size, (uint64_t{1} << 15) * 16 - 16);
    EXPECT_EQ(BlockFile<4>::max_block_size, (uint64_t{1} << 31) * 16 - 16);
    EXPECT_EQ(BlockFile<2>::max_alloc_size, BlockFile<2>::max_block_size - 4);
    EXPECT_EQ(BlockFile<4>::max_alloc_size, BlockFile<4>::max_block_size - 8);
    EXPECT_EQ(BlockFile<8>::max_alloc_size, uint64_t{1} << 62);
    EXPECT_TRUE((std::is_same_v<BlockFile<>, BlockFile<8>>));
}

TEST(BlockHeader, Encoding) {
    BlockHeader<2> h2{};
    h2.set_block_size(BlockFile<2>::max_block_size, true);
    h2.set_prev_block_size(48);
    EXPECT_EQ(h2.size_flags, 0xffff);
    EXPECT_EQ(h2.prev_size, 3);
    EXPECT_EQ(h2.block_size(), BlockFile<2>::max_block_size);
    EXPECT_TRUE(h2.is_used());

    BlockHeader<4> h4{};
    h4.set_block_size(32, false);
    EXPECT_EQ(h4.size_flags, 2u);
    EXPECT_FALSE(h4.is_used());

    BlockHeader<8> h8{};
    h8.set_block_size(32, true);
    h8.set_prev_block_size(48);
    EXPECT_EQ(h8.size_flags, 33u);
    EXPECT_EQ(h8.prev_size, 48u);
    EXPECT_EQ(h8.block_size(), 32u);
}

TYPED_TEST(BlockFileTest, CreateEmpty) {
    using File = typename TestFixture::File;
    File f{this->path};
    EXPECT_TRUE(f.is_open());
    EXPECT_EQ(f.version(), FileHeader::current_version);
    EXPECT_EQ(f.file_size(), File::first_offset);
    EXPECT_EQ(f.first(), null_fptr);
    EXPECT_EQ(f.first_in_file(), null_fptr);
    EXPECT_EQ(f.root(), null_fptr);
    EXPECT_EQ(f.begin(), f.end());
    for (size_t k = 0; k < free_list_count; ++k)
        EXPECT_EQ(f.first_free(k), null_fptr);
    EXPECT_EQ(std::filesystem::file_size(this->path), File::first_offset);
}

TYPED_TEST(BlockFileTest, ReopenEmpty) {
    using File = typename TestFixture::File;
    { File f{this->path}; }
    File f{this->path};
    EXPECT_EQ(f.file_size(), File::first_offset);
    EXPECT_EQ(f.first(), null_fptr);
}

TYPED_TEST(BlockFileTest, DefaultConstructedIsClosed) {
    using File = typename TestFixture::File;
    File f;
    EXPECT_FALSE(f.is_open());
    EXPECT_THROW(f.allocate(1), BlockFileError);
    EXPECT_THROW(f.deallocate(File::first_offset), BlockFileError);
    EXPECT_NO_THROW(f.sync());
    EXPECT_NO_THROW(f.close());
    f.open(this->path);
    EXPECT_TRUE(f.is_open());
}

TYPED_TEST(BlockFileTest, OpenTwiceThrows) {
    using File = typename TestFixture::File;
    File f{this->path};
    EXPECT_THROW(f.open(this->path), BlockFileError);
    EXPECT_TRUE(f.is_open());
}

TYPED_TEST(BlockFileTest, CloseAndReopenSameObject) {
    using File = typename TestFixture::File;
    File f{this->path};
    auto b = f.allocate(10);
    fill(f, b, 10, 'z');
    f.close();
    EXPECT_FALSE(f.is_open());
    f.open(this->path);
    EXPECT_EQ(f.first(), b);
    EXPECT_TRUE(filled(f, b, 10, 'z'));
}

TYPED_TEST(BlockFileTest, RejectsOtherSizeWidth) {
    using File = typename TestFixture::File;
    { File f{this->path}; f.allocate(10); }
    if constexpr (TestFixture::size_bytes != 2) EXPECT_THROW(BlockFile<2>{this->path}, BlockFileError);
    if constexpr (TestFixture::size_bytes != 4) EXPECT_THROW(BlockFile<4>{this->path}, BlockFileError);
    if constexpr (TestFixture::size_bytes != 8) EXPECT_THROW(BlockFile<8>{this->path}, BlockFileError);
    File f{this->path};
    check_invariants(f);
}

TYPED_TEST(BlockFileTest, AllocateCapacityAndAlignment) {
    using File = typename TestFixture::File;
    File f{this->path};
    for (uint64_t size : {0, 1, 8, 12, 15, 16, 17, 24, 28, 100, 1000, 4096, 100000}) {
        auto b = f.allocate(size);
        EXPECT_GE(f.capacity(b), size);
        EXPECT_EQ(block_size(f, b), std::max(File::min_block_size, round_up(File::block_header_size + size)));
        EXPECT_EQ((b - File::first_offset) % File::alignment, 0u);
        EXPECT_EQ(reinterpret_cast<uintptr_t>(f.data(b)) % File::alignment, 0u);
        EXPECT_TRUE(f.is_used(b));
        fill(f, b, size, 'x');
    }
    check_invariants(f);
}

TYPED_TEST(BlockFileTest, AllocateTooLargeThrows) {
    using File = typename TestFixture::File;
    File f{this->path};
    EXPECT_THROW(f.allocate(File::max_alloc_size + 1), BlockFileError);
    EXPECT_EQ(f.file_size(), File::first_offset);
}

TYPED_TEST(BlockFileTest, IteratesInFileOrder) {
    using File = typename TestFixture::File;
    File f{this->path};
    std::vector<FilePtr> blocks;
    for (int i = 0; i < 100; ++i)
        blocks.push_back(f.allocate(i));
    EXPECT_TRUE(std::is_sorted(blocks.begin(), blocks.end()));
    EXPECT_EQ((std::vector<FilePtr>{f.begin(), f.end()}), blocks);

    // free blocks, including the first block of the file, are skipped
    std::vector<FilePtr> kept;
    for (size_t i = 0; i < blocks.size(); ++i) {
        if (i % 2 == 0) f.deallocate(blocks[i]);
        else            kept.push_back(blocks[i]);
    }
    EXPECT_FALSE(f.is_used(f.first_in_file()));
    EXPECT_EQ(f.first(), kept.front());
    EXPECT_EQ((std::vector<FilePtr>{f.begin(), f.end()}), kept);
    check_invariants(f);
}

TYPED_TEST(BlockFileTest, IteratorPostIncrement) {
    using File = typename TestFixture::File;
    File f{this->path};
    auto a = f.allocate(1);
    auto b = f.allocate(1);
    auto it = f.begin();
    EXPECT_EQ(*it++, a);
    EXPECT_EQ(*it, b);
    EXPECT_EQ(++it, f.end());
}

TYPED_TEST(BlockFileTest, DeallocateWhileIterating) {
    using File = typename TestFixture::File;
    File f{this->path};
    for (int i = 0; i < 50; ++i)
        f.allocate((uint64_t)i * 7);
    for (auto it = f.begin(); it != f.end();)
        f.deallocate(*it++);
    EXPECT_EQ(f.first(), null_fptr);
    check_invariants(f);
}

TYPED_TEST(BlockFileTest, DeallocateFirstMiddleLast) {
    using File = typename TestFixture::File;
    File f{this->path};
    auto a = f.allocate(8);
    auto b = f.allocate(8);
    auto c = f.allocate(8);
    auto d = f.allocate(8);
    auto e = f.allocate(8);  // file order: a b c d e

    f.deallocate(c);  // middle
    EXPECT_EQ((std::vector<FilePtr>{f.begin(), f.end()}), (std::vector<FilePtr>{a, b, d, e}));
    f.deallocate(a);  // first
    EXPECT_EQ((std::vector<FilePtr>{f.begin(), f.end()}), (std::vector<FilePtr>{b, d, e}));
    f.deallocate(e);  // last
    EXPECT_EQ((std::vector<FilePtr>{f.begin(), f.end()}), (std::vector<FilePtr>{b, d}));
    check_invariants(f);
    f.deallocate(b);
    f.deallocate(d);
    EXPECT_EQ(f.first(), null_fptr);
    check_invariants(f);
}

TYPED_TEST(BlockFileTest, DoubleFreeThrows) {
    using File = typename TestFixture::File;
    File f{this->path};
    auto a = f.allocate(8);
    f.allocate(8);
    f.deallocate(a);
    EXPECT_THROW(f.deallocate(a), BlockFileError);
    check_invariants(f);
}

TYPED_TEST(BlockFileTest, InvalidFilePointerThrows) {
    using File = typename TestFixture::File;
    File f{this->path};
    auto a = f.allocate(100);
    f.allocate(100);
    EXPECT_THROW(f.deallocate(null_fptr), BlockFileError);
    EXPECT_THROW(f.deallocate(a + 1), BlockFileError);               // unaligned
    EXPECT_THROW(f.deallocate(a + 48), BlockFileError);              // inside a block
    EXPECT_THROW(f.deallocate(f.file_size()), BlockFileError);       // past the end
    EXPECT_THROW(f.data(f.file_size() + 4096), BlockFileError);
    EXPECT_THROW(f.next(8), BlockFileError);                         // inside the file header
    EXPECT_EQ(count_used(f), 2u);
    check_invariants(f);
}

TYPED_TEST(BlockFileTest, DeallocateRejectsForgedHeader) {
    using File   = typename TestFixture::File;
    using Header = typename TestFixture::Header;
    File f{this->path};
    auto a = f.allocate(100);
    f.allocate(100);
    fill(f, a, 100, 0);
    // a header inside a's data, whose prev_size leads back to a, which is
    // not that size
    auto forged = a + 32;
    Header h{};
    h.set_block_size(32, true);
    h.set_prev_block_size(forged - a);
    std::memcpy(static_cast<char*>(f.data(a)) + (forged - a - File::block_header_size), &h, sizeof(h));
    f.sync();  // so that stdio storage reads the forged header
    EXPECT_THROW(f.deallocate(forged), BlockFileError);
    EXPECT_EQ(count_used(f), 2u);
    check_invariants(f);
}

TYPED_TEST(BlockFileTest, FreedSpaceIsReused) {
    using File = typename TestFixture::File;
    File f{this->path};
    std::vector<FilePtr> blocks;
    for (int i = 0; i < 100; ++i)
        blocks.push_back(f.allocate(200));
    auto size = f.file_size();
    for (int round = 0; round < 10; ++round) {
        for (auto& b : blocks) {
            f.deallocate(b);
            b = f.allocate(200);
        }
    }
    EXPECT_EQ(f.file_size(), size);
    check_invariants(f);
}

TYPED_TEST(BlockFileTest, SplitLeavesRemainderFree) {
    using File = typename TestFixture::File;
    File f{this->path};
    auto a = f.allocate(1000);
    f.allocate(8);  // keeps a from coalescing with the tail
    auto a_size = block_size(f, a);
    f.deallocate(a);
    auto b = f.allocate(100);
    EXPECT_EQ(b, a);  // taken from the front of the freed block
    auto rest = f.next_in_file(b);
    ASSERT_NE(rest, null_fptr);
    EXPECT_FALSE(f.is_used(rest));
    EXPECT_EQ(block_size(f, b) + block_size(f, rest), a_size);
    check_invariants(f);
}

TYPED_TEST(BlockFileTest, CoalesceWithNext) {
    using File = typename TestFixture::File;
    File f{this->path};
    ThreeBlocks t{f};
    auto expect = block_size(f, t.a) + block_size(f, t.b);
    f.deallocate(t.b);
    f.deallocate(t.a);
    EXPECT_FALSE(f.is_used(t.a));
    EXPECT_EQ(block_size(f, t.a), expect);
    EXPECT_EQ(f.next_in_file(t.a), t.c);
    check_invariants(f);
}

TYPED_TEST(BlockFileTest, CoalesceWithPrevious) {
    using File = typename TestFixture::File;
    File f{this->path};
    ThreeBlocks t{f};
    auto expect = block_size(f, t.a) + block_size(f, t.b);
    f.deallocate(t.a);
    f.deallocate(t.b);
    EXPECT_EQ(block_size(f, t.a), expect);
    EXPECT_EQ(f.next_in_file(t.a), t.c);
    check_invariants(f);
}

TYPED_TEST(BlockFileTest, CoalesceWithBoth) {
    using File = typename TestFixture::File;
    File f{this->path};
    ThreeBlocks t{f};
    f.deallocate(t.a);
    f.deallocate(t.c);
    EXPECT_EQ(count_free(f), 3u);  // a, c, and the tail of the file
    f.deallocate(t.b);
    EXPECT_EQ(count_free(f), 2u);
    EXPECT_FALSE(f.is_used(t.a));
    EXPECT_EQ(block_size(f, t.a), t.total);
    check_invariants(f);
}

TYPED_TEST(BlockFileTest, FreeAllCoalescesToOneBlock) {
    using File = typename TestFixture::File;
    File f{this->path};
    std::vector<FilePtr> blocks;
    for (int i = 0; i < 500; ++i)
        blocks.push_back(f.allocate((uint64_t)(i * 37 % 300)));
    std::mt19937 rng{3};
    std::shuffle(blocks.begin(), blocks.end(), rng);
    for (auto b : blocks)
        f.deallocate(b);

    ASSERT_LE(f.file_size() - File::first_offset, File::max_block_size);
    EXPECT_EQ(f.first(), null_fptr);
    auto only = f.first_in_file();
    ASSERT_NE(only, null_fptr);
    EXPECT_FALSE(f.is_used(only));
    EXPECT_EQ(f.next_in_file(only), null_fptr);
    EXPECT_EQ(block_size(f, only), f.file_size() - File::first_offset);
    check_invariants(f);
}

TYPED_TEST(BlockFileTest, GrowPreservesData) {
    using File = typename TestFixture::File;
    File f{this->path};
    std::vector<FilePtr> blocks;
    for (int i = 0; i < 2000; ++i) {
        auto b = f.allocate(100);
        fill(f, b, 100, (char)i);
        blocks.push_back(b);
    }
    EXPECT_GT(f.file_size(), File::min_grow_size);
    for (size_t i = 0; i < blocks.size(); ++i)
        EXPECT_TRUE(filled(f, blocks[i], 100, (char)i)) << "block " << i;
    check_invariants(f);
}

TYPED_TEST(BlockFileTest, GrowExtendsFreeTail) {
    using File = typename TestFixture::File;
    File f{this->path};
    auto a = f.allocate(8);
    auto tail = f.next_in_file(a);
    ASSERT_NE(tail, null_fptr);
    ASSERT_FALSE(f.is_used(tail));
    auto tail_size = block_size(f, tail);

    auto old_size = f.file_size();
    auto request = old_size * 3;  // larger than the free tail
    auto big = f.allocate(request);
    EXPECT_EQ(big, tail);  // the free tail was extended, not left behind
    EXPECT_GE(f.capacity(big), request);
    EXPECT_EQ(f.file_size() - old_size, round_up(request + File::block_header_size) - tail_size);
    EXPECT_EQ(std::filesystem::file_size(this->path), f.file_size());
    check_invariants(f);
}

TYPED_TEST(BlockFileTest, GrowthIsGeometric) {
    using File = typename TestFixture::File;
    File f{this->path};
    f.allocate(1);
    EXPECT_EQ(f.file_size(), File::first_offset + File::min_grow_size);
    auto first = f.file_size();
    while (f.file_size() == first)
        f.allocate(1000);
    EXPECT_EQ(f.file_size(), first + round_up(first));  // grows by the current size
    check_invariants(f);
}

TYPED_TEST(BlockFileTest, FileSizeOnDiskMatches) {
    using File = typename TestFixture::File;
    {
        File f{this->path};
        for (int i = 0; i < 1000; ++i)
            f.allocate(500);
        f.sync();
        EXPECT_EQ(std::filesystem::file_size(this->path), f.file_size());
    }
    File f{this->path};
    EXPECT_EQ(std::filesystem::file_size(this->path), f.file_size());
    check_invariants(f);
}

TYPED_TEST(BlockFileTest, DataPersistsAcrossReopen) {
    using File = typename TestFixture::File;
    std::vector<FilePtr> blocks;
    {
        File f{this->path};
        for (int i = 0; i < 300; ++i) {
            auto b = f.allocate((uint64_t)i + 1);
            fill(f, b, (uint64_t)i + 1, (char)i);
            blocks.push_back(b);
        }
        for (size_t i = 0; i < blocks.size(); i += 3)
            f.deallocate(blocks[i]);
        f.sync();
    }
    File f{this->path};
    check_invariants(f);
    EXPECT_EQ(count_used(f), 200u);
    for (size_t i = 0; i < blocks.size(); ++i) {
        if (i % 3 == 0) continue;
        EXPECT_TRUE(f.is_used(blocks[i]));
        EXPECT_TRUE(filled(f, blocks[i], i + 1, (char)i)) << "block " << i;
    }
}

TYPED_TEST(BlockFileTest, Root) {
    using File = typename TestFixture::File;
    FilePtr a;
    {
        File f{this->path};
        a = f.allocate(10);
        f.set_root(a);
        EXPECT_EQ(f.root(), a);
        EXPECT_THROW(f.set_root(a + 1), BlockFileError);
        EXPECT_EQ(f.root(), a);
    }
    File f{this->path};
    EXPECT_EQ(f.root(), a);
    f.deallocate(a);
    EXPECT_EQ(f.root(), null_fptr);
    auto b = f.allocate(10);
    f.set_root(b);
    f.set_root(null_fptr);
    EXPECT_EQ(f.root(), null_fptr);
}

TYPED_TEST(BlockFileTest, Contains) {
    using File = typename TestFixture::File;
    File f{this->path};
    auto b = f.allocate(10);
    auto p = static_cast<char*>(f.data(b));
    EXPECT_TRUE(f.contains(p));
    EXPECT_TRUE(f.contains(p + f.capacity(b) - 1));
    int local = 0;
    EXPECT_FALSE(f.contains(&local));
    EXPECT_FALSE(f.contains(nullptr));
    f.close();
    EXPECT_FALSE(f.contains(p));
}

TYPED_TEST(BlockFileTest, MoveConstructAndAssign) {
    using File = typename TestFixture::File;
    File f{this->path};
    auto b = f.allocate(10);
    fill(f, b, 10, 'm');

    File g{std::move(f)};
    EXPECT_FALSE(f.is_open());
    EXPECT_TRUE(g.is_open());
    EXPECT_TRUE(filled(g, b, 10, 'm'));

    File h;
    h = std::move(g);
    EXPECT_FALSE(g.is_open());
    EXPECT_TRUE(filled(h, b, 10, 'm'));
    h.allocate(std::min<uint64_t>(1000000, File::max_alloc_size));  // still usable after the moves
    check_invariants(h);
}

// Blocks are limited to max_block_size.  The 4-byte width test uses a sparse
// file of about 33 GiB, of which only a few pages are written.

TYPED_TEST(BlockFileTest, LargeFreeBlocksStayApart) {
    using File = typename TestFixture::File;
    if constexpr (TestFixture::size_bytes == 8) {
        GTEST_SKIP() << "blocks are limited only by the file size";
    } else {
#ifdef _WIN32
        if (TestFixture::size_bytes == 4) GTEST_SKIP() << "needs a sparse file";
#endif
        File f{this->path};
        auto a = f.allocate(File::max_alloc_size);
        EXPECT_EQ(block_size(f, a), File::max_block_size);
        auto b = f.allocate(16);
        f.deallocate(a);
        f.deallocate(b);  // coalesces with the free tail, but not with a
        EXPECT_FALSE(f.is_used(a));
        EXPECT_EQ(block_size(f, a), File::max_block_size);
        auto tail = f.next_in_file(a);
        ASSERT_NE(tail, null_fptr);
        EXPECT_FALSE(f.is_used(tail));
        EXPECT_EQ(f.first(), null_fptr);
        check_invariants(f);

        // from the smallest free block, which is not a.  With 2-byte sizes,
        // the tail is itself two blocks, and c is in the second, so first
        // skips two adjacent free blocks.
        auto c = f.allocate(100);
        EXPECT_GE(c, tail);
        EXPECT_EQ(f.first(), c);
        check_invariants(f);
    }
}

TYPED_TEST(BlockFileTest, GrowthIsDividedIntoMaxBlocks) {
    using File = typename TestFixture::File;
    if constexpr (TestFixture::size_bytes != 2) {
        GTEST_SKIP() << "growth increments are smaller than the largest block";
    } else {
        File f{this->path};
        std::vector<FilePtr> blocks;
        while (f.file_size() < 8 * File::max_block_size)
            blocks.push_back(f.allocate(1000));
        check_invariants(f);

        // the free tail is split into several blocks
        size_t large_free = 0;
        for (auto b = f.first_in_file(); b != null_fptr; b = f.next_in_file(b))
            if (!f.is_used(b) && block_size(f, b) == File::max_block_size) ++large_free;
        EXPECT_GT(large_free, 1u);

        // the largest blocks can be allocated, from free blocks or the tail
        while (f.file_size() < 16 * File::max_block_size)
            blocks.push_back(f.allocate(File::max_alloc_size));
        check_invariants(f);
        for (auto b : blocks) f.deallocate(b);
        check_invariants(f);
        EXPECT_EQ(f.first(), null_fptr);
    }
}

TYPED_TEST(BlockFileTest, RejectsBadMagic) {
    using File = typename TestFixture::File;
    { File f{this->path}; f.allocate(10); }
    uint32_t magic = 0x12345678;
    this->poke(offsetof(FileHeader, magic), &magic, sizeof(magic));
    File f;
    EXPECT_THROW(f.open(this->path), BlockFileError);
    EXPECT_FALSE(f.is_open());
}

TYPED_TEST(BlockFileTest, RejectsUnsupportedVersion) {
    using File = typename TestFixture::File;
    { File f{this->path}; }
    uint32_t version = FileHeader::current_version + 1;
    this->poke(offsetof(FileHeader, version), &version, sizeof(version));
    EXPECT_THROW(File{this->path}, BlockFileError);
}

TYPED_TEST(BlockFileTest, RejectsBadSizeWidth) {
    using File = typename TestFixture::File;
    { File f{this->path}; }
    uint32_t size_bytes = 3;
    this->poke(offsetof(FileHeader, size_bytes), &size_bytes, sizeof(size_bytes));
    EXPECT_THROW(File{this->path}, BlockFileError);
}

TYPED_TEST(BlockFileTest, RejectsBadFileSize) {
    using File = typename TestFixture::File;
    { File f{this->path}; f.allocate(10); }
    std::filesystem::resize_file(this->path, std::filesystem::file_size(this->path) + 1);  // not aligned
    EXPECT_THROW(File{this->path}, BlockFileError);
    std::filesystem::resize_file(this->path, File::header_size - File::alignment);
    EXPECT_THROW(File{this->path}, BlockFileError);
}

TYPED_TEST(BlockFileTest, RejectsTruncatedFile) {
    using File = typename TestFixture::File;
    { File f{this->path}; f.allocate(10); }
    std::filesystem::resize_file(this->path, std::filesystem::file_size(this->path) - 1024);
    EXPECT_THROW(File{this->path}, BlockFileError);
}

// Corruption of the file header, or of a block it points to directly, is
// detected by open.

TYPED_TEST(BlockFileTest, RejectsCorruptFirstBlockSize) {
    using File = typename TestFixture::File;
    FilePtr b;
    { File f{this->path}; b = f.allocate(10); f.allocate(10); }  // b is the first block
    ASSERT_EQ(b, File::first_offset);
    this->poke_size(b, File::max_block_size, true);  // larger than the file
    EXPECT_THROW(File{this->path}, BlockFileError);
}

TYPED_TEST(BlockFileTest, RejectsFreeHeadWithPrev) {
    using File = typename TestFixture::File;
    FilePtr a, c;
    { File f{this->path}; a = f.allocate(10); f.allocate(10); c = f.allocate(10); f.allocate(10);
      f.deallocate(a); f.deallocate(c); }  // free list: c a
    this->poke_u64(c + File::block_header_size + offsetof(FreeLinks, prev), a);
    EXPECT_THROW(File{this->path}, BlockFileError);
}

TYPED_TEST(BlockFileTest, RejectsFreeHeadInWrongClass) {
    using File = typename TestFixture::File;
    FilePtr a;
    { File f{this->path}; a = f.allocate(10); f.allocate(10); f.deallocate(a); }
    auto k = (size_t)std::bit_width(uint64_t{File::min_block_size}) - 1;
    this->poke_u64(offsetof(FileHeader, free_heads) + (k + 1) * sizeof(FilePtr), a);
    EXPECT_THROW(File{this->path}, BlockFileError);
}

TYPED_TEST(BlockFileTest, RejectsBadLastBlock) {
    using File = typename TestFixture::File;
    FilePtr a;
    { File f{this->path}; a = f.allocate(10); f.allocate(10); }
    this->poke_u64(offsetof(FileHeader, last_block), a);  // does not end at the end of the file
    EXPECT_THROW(File{this->path}, BlockFileError);
}

TYPED_TEST(BlockFileTest, RejectsLastBlockInEmptyFile) {
    using File = typename TestFixture::File;
    { File f{this->path}; }
    this->poke_u64(offsetof(FileHeader, last_block), File::first_offset);
    EXPECT_THROW(File{this->path}, BlockFileError);
}

TYPED_TEST(BlockFileTest, RejectsBadRoot) {
    using File = typename TestFixture::File;
    FilePtr a;
    { File f{this->path}; a = f.allocate(10); f.allocate(10); }
    this->poke_u64(offsetof(FileHeader, root), a + 16);
    EXPECT_THROW(File{this->path}, BlockFileError);
}

// Open takes constant time, so corruption deeper in the file is detected only
// by validate.

TYPED_TEST(BlockFileTest, ValidateAcceptsGoodFile) {
    using File = typename TestFixture::File;
    File f{this->path};
    EXPECT_NO_THROW(f.validate());
    std::vector<FilePtr> blocks;
    for (int i = 0; i < 100; ++i)
        blocks.push_back(f.allocate((uint64_t)i * 10));
    for (size_t i = 0; i < blocks.size(); i += 2)
        f.deallocate(blocks[i]);
    f.set_root(blocks[1]);
    EXPECT_NO_THROW(f.validate());
}

TYPED_TEST(BlockFileTest, ValidateClosedThrows) {
    using File = typename TestFixture::File;
    File f;
    EXPECT_THROW(f.validate(), BlockFileError);
}

TYPED_TEST(BlockFileTest, ValidateDetectsCorruptBlockSize) {
    using File = typename TestFixture::File;
    FilePtr b;
    { File f{this->path}; f.allocate(10); b = f.allocate(10); f.allocate(10); }  // b is not checked by open
    this->poke_size(b, File::max_block_size, true);
    File f{this->path};
    EXPECT_THROW(f.validate(), BlockFileError);
}

TYPED_TEST(BlockFileTest, ValidateDetectsCorruptPrevSize) {
    using File = typename TestFixture::File;
    FilePtr b;
    { File f{this->path}; f.allocate(10); b = f.allocate(10); }
    this->poke_prev_size(b, 0);
    File f{this->path};
    EXPECT_THROW(f.validate(), BlockFileError);
}

TYPED_TEST(BlockFileTest, ValidateDetectsFreeListCycle) {
    using File = typename TestFixture::File;
    FilePtr a, c;
    { File f{this->path}; a = f.allocate(10); f.allocate(10); c = f.allocate(10); f.allocate(10);
      f.deallocate(a); f.deallocate(c); }  // free list: c a
    this->poke_u64(a + File::block_header_size + offsetof(FreeLinks, next), c);
    File f{this->path};
    EXPECT_THROW(f.validate(), BlockFileError);
}

TYPED_TEST(BlockFileTest, ValidateDetectsBlockMissingFromFreeList) {
    using File = typename TestFixture::File;
    FilePtr a;
    { File f{this->path}; a = f.allocate(10); f.allocate(10); f.deallocate(a); }
    auto k = (size_t)std::bit_width(uint64_t{File::min_block_size}) - 1;
    this->poke_u64(offsetof(FileHeader, free_heads) + k * sizeof(FilePtr), null_fptr);
    File f{this->path};
    EXPECT_THROW(f.validate(), BlockFileError);
}

TYPED_TEST(BlockFileTest, ValidateDetectsAdjacentFreeBlocks) {
    using File = typename TestFixture::File;
    FilePtr a, b;
    uint64_t b_size;
    { File f{this->path}; a = f.allocate(10); b = f.allocate(10); f.allocate(10); f.deallocate(a);
      b_size = block_size(f, b); }
    this->poke_size(b, b_size, false);  // b is now free, next to the free block a
    File f{this->path};
    EXPECT_THROW(f.validate(), BlockFileError);
}

TYPED_TEST(BlockFileTest, RandomStress) {
    using File = typename TestFixture::File;
    struct Live { FilePtr block; uint64_t size; char fill; };
    std::vector<Live> live;
    std::mt19937 rng{42};
    {
        File f{this->path};
        for (int i = 0; i < 20000; ++i) {
            if (live.empty() || rng() % 3 != 0) {
                uint64_t size = rng() % 4 == 0? rng() % 20000: rng() % 300;
                char c = (char)(rng() % 256);
                auto b = f.allocate(size);
                fill(f, b, size, c);
                live.push_back({b, size, c});
            } else {
                auto k = rng() % live.size();
                f.deallocate(live[k].block);
                live[k] = live.back();
                live.pop_back();
            }
        }
        check_invariants(f);
        EXPECT_EQ(count_used(f), live.size());
    }
    File f{this->path};
    check_invariants(f);
    EXPECT_EQ(count_used(f), live.size());
    for (auto& l : live)
        ASSERT_TRUE(filled(f, l.block, l.size, l.fill));
}

// Mapped and stdio storage

TYPED_TEST(BlockFileTest, StorageIsInterchangeable) {
    using File = typename TestFixture::File;
    constexpr size_t N = TestFixture::size_bytes;
    using Other = std::conditional_t<TestFixture::is_stream, BlockFile<N, MappedStorage>, BlockFile<N, StreamStorage>>;

    std::vector<FilePtr> blocks;
    {
        File f{this->path};
        for (int i = 0; i < 500; ++i) {
            auto b = f.allocate((uint64_t)(i * 37 % 300) + 1);
            fill(f, b, (uint64_t)(i * 37 % 300) + 1, (char)i);
            blocks.push_back(b);
        }
        for (size_t i = 0; i < blocks.size(); i += 2)
            f.deallocate(blocks[i]);
        f.set_root(blocks[1]);
    }
    {
        Other g{this->path};
        check_invariants(g);
        EXPECT_EQ(g.root(), blocks[1]);
        for (size_t i = 1; i < blocks.size(); i += 2) {
            EXPECT_TRUE(filled(g, blocks[i], (i * 37 % 300) + 1, (char)i)) << "block " << i;
            fill(g, blocks[i], 1, 'z');
        }
        g.deallocate(blocks[3]);
    }
    File f{this->path};
    check_invariants(f);
    EXPECT_EQ(count_used(f), blocks.size() / 2 - 1);
    EXPECT_TRUE(filled(f, blocks[1], 1, 'z'));
}

TYPED_TEST(BlockFileTest, DataPointerIsStable) {
    using File = typename TestFixture::File;
    File f{this->path};
    auto a = f.allocate(100);
    auto b = f.allocate(100);
    auto p = f.data(a);
    fill(f, b, 100, 'b');
    EXPECT_EQ(f.data(a), p);
    f.deallocate(b);  // deallocating another block keeps the pointer valid
    EXPECT_EQ(f.data(a), p);
    EXPECT_TRUE(f.contains(p));
}

TYPED_TEST(BlockFileTest, FreedDataIsNotWrittenBack) {
    using File = typename TestFixture::File;
    {
        File f{this->path};
        auto a = f.allocate(100);
        auto b = f.allocate(100);
        auto c = f.allocate(100);
        f.allocate(100);
        fill(f, b, 100, 'x');  // modified, so stdio storage would write it back
        f.deallocate(a);
        f.deallocate(c);
        f.deallocate(b);  // its data now holds free list links
        f.sync();
        check_invariants(f);
    }
    File f{this->path};
    check_invariants(f);
}

TYPED_TEST(BlockFileTest, ModificationsPersistAcrossCacheTrims) {
    using File = typename TestFixture::File;
    constexpr uint64_t size = 1 << 20;
    if constexpr (File::max_alloc_size < size) {
        GTEST_SKIP() << "blocks are too small";
    } else {
        std::vector<FilePtr> blocks;
        {
            File f{this->path};
            // more than StreamStorage::max_cache_bytes, so the cache is trimmed
            for (int i = 0; i < 80; ++i) {
                auto b = f.allocate(size);
                fill(f, b, size, (char)i);
                blocks.push_back(b);
            }
            if constexpr (TestFixture::is_stream)
                EXPECT_LE(f.storage().cache_bytes(), StreamStorage::max_cache_bytes + size);
        }
        BlockFile<TestFixture::size_bytes, MappedStorage> g{this->path};
        check_invariants(g);
        for (size_t i = 0; i < blocks.size(); ++i)
            EXPECT_TRUE(filled(g, blocks[i], size, (char)i)) << "block " << i;
    }
}
