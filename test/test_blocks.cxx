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
#include <vector>

using namespace nodel::htable;

namespace {

/// Size of a block, including its header.
uint64_t block_size(const BlockFile& f, FilePtr block) { return f.capacity(block) + sizeof(BlockHeader); }

/// Checks every structural invariant of an open block file.
void check_invariants(const BlockFile& f) {
    ASSERT_NO_THROW(f.validate());

    // blocks tile the file, and no two free blocks are adjacent
    uint64_t used_count = 0;
    uint64_t free_count = 0;
    FilePtr end = BlockFile::header_size;
    bool prev_free = false;
    for (auto b = f.first_in_file(); b != null_fptr; b = f.next_in_file(b)) {
        ASSERT_EQ(b, end);
        ASSERT_EQ(b % BlockFile::alignment, 0u);
        bool is_free = !f.is_used(b);
        ASSERT_FALSE(is_free && prev_free) << "adjacent free blocks at " << b;
        is_free? ++free_count: ++used_count;
        prev_free = is_free;
        end = b + block_size(f, b);
    }
    ASSERT_EQ(end, f.file_size());

    // used list is doubly linked, and holds every used block
    uint64_t count = 0;
    FilePtr prev = null_fptr;
    for (auto b = f.first(); b != null_fptr; prev = b, b = f.next(b)) {
        ASSERT_TRUE(f.is_used(b));
        ASSERT_EQ(f.prev(b), prev);
        ASSERT_LE(++count, used_count);
    }
    ASSERT_EQ(count, used_count);

    // each free list is doubly linked and holds blocks of its size class
    count = 0;
    for (size_t k = 0; k < free_list_count; ++k) {
        prev = null_fptr;
        for (auto b = f.first_free(k); b != null_fptr; prev = b, b = f.next(b)) {
            ASSERT_FALSE(f.is_used(b));
            ASSERT_EQ((size_t)std::bit_width(block_size(f, b)) - 1, k);
            ASSERT_EQ(f.prev(b), prev);
            ASSERT_LE(++count, free_count);
        }
    }
    ASSERT_EQ(count, free_count);
}

size_t count_used(const BlockFile& f) { return (size_t)std::distance(f.begin(), f.end()); }

size_t count_free(const BlockFile& f) {
    size_t n = 0;
    for (auto b = f.first_in_file(); b != null_fptr; b = f.next_in_file(b))
        if (!f.is_used(b)) ++n;
    return n;
}

void fill(BlockFile& f, FilePtr block, uint64_t size, char c) { std::memset(f.data(block), c, size); }

bool filled(const BlockFile& f, FilePtr block, uint64_t size, char c) {
    auto p = static_cast<const char*>(f.data(block));
    return std::all_of(p, p + size, [c] (char x) { return x == c; });
}

} // namespace

class BlockFileTest : public ::testing::Test
{
  protected:
    void SetUp() override {
        auto name = std::string{"nodel_test_blocks_"} + ::testing::UnitTest::GetInstance()->current_test_info()->name();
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

    std::filesystem::path path;
};

TEST_F(BlockFileTest, CreateEmpty) {
    BlockFile f{path};
    EXPECT_TRUE(f.is_open());
    EXPECT_EQ(f.version(), FileHeader::current_version);
    EXPECT_EQ(f.file_size(), BlockFile::header_size);
    EXPECT_EQ(f.first(), null_fptr);
    EXPECT_EQ(f.first_in_file(), null_fptr);
    EXPECT_EQ(f.root(), null_fptr);
    EXPECT_EQ(f.begin(), f.end());
    for (size_t k = 0; k < free_list_count; ++k)
        EXPECT_EQ(f.first_free(k), null_fptr);
    EXPECT_EQ(std::filesystem::file_size(path), BlockFile::header_size);
}

TEST_F(BlockFileTest, ReopenEmpty) {
    { BlockFile f{path}; }
    BlockFile f{path};
    EXPECT_EQ(f.file_size(), BlockFile::header_size);
    EXPECT_EQ(f.first(), null_fptr);
}

TEST_F(BlockFileTest, DefaultConstructedIsClosed) {
    BlockFile f;
    EXPECT_FALSE(f.is_open());
    EXPECT_THROW(f.allocate(1), BlockFileError);
    EXPECT_THROW(f.deallocate(BlockFile::header_size), BlockFileError);
    EXPECT_NO_THROW(f.sync());
    EXPECT_NO_THROW(f.close());
    f.open(path);
    EXPECT_TRUE(f.is_open());
}

TEST_F(BlockFileTest, OpenTwiceThrows) {
    BlockFile f{path};
    EXPECT_THROW(f.open(path), BlockFileError);
    EXPECT_TRUE(f.is_open());
}

TEST_F(BlockFileTest, CloseAndReopenSameObject) {
    BlockFile f{path};
    auto b = f.allocate(10);
    fill(f, b, 10, 'z');
    f.close();
    EXPECT_FALSE(f.is_open());
    f.open(path);
    EXPECT_EQ(f.first(), b);
    EXPECT_TRUE(filled(f, b, 10, 'z'));
}

TEST_F(BlockFileTest, AllocateCapacityAndAlignment) {
    BlockFile f{path};
    for (uint64_t size : {0, 1, 15, 16, 17, 100, 1000, 4096, 100000}) {
        auto b = f.allocate(size);
        EXPECT_GE(f.capacity(b), size);
        EXPECT_GE(block_size(f, b), BlockFile::min_block_size);
        EXPECT_EQ(b % BlockFile::alignment, 0u);
        EXPECT_EQ(reinterpret_cast<uintptr_t>(f.data(b)) % BlockFile::alignment, 0u);
        EXPECT_TRUE(f.is_used(b));
        fill(f, b, size, 'x');
    }
    check_invariants(f);
}

TEST_F(BlockFileTest, AllocateTooLargeThrows) {
    BlockFile f{path};
    EXPECT_THROW(f.allocate(BlockFile::max_alloc_size + 1), BlockFileError);
    EXPECT_EQ(f.file_size(), BlockFile::header_size);
}

TEST_F(BlockFileTest, UsedListIsNewestFirst) {
    BlockFile f{path};
    std::vector<FilePtr> blocks;
    for (int i = 0; i < 100; ++i)
        blocks.push_back(f.allocate(i));

    std::vector<FilePtr> listed(f.begin(), f.end());
    std::reverse(blocks.begin(), blocks.end());
    EXPECT_EQ(listed, blocks);
    EXPECT_EQ(f.prev(f.first()), null_fptr);
    check_invariants(f);
}

TEST_F(BlockFileTest, IteratorPostIncrement) {
    BlockFile f{path};
    auto a = f.allocate(1);
    auto b = f.allocate(1);
    auto it = f.begin();
    EXPECT_EQ(*it++, b);
    EXPECT_EQ(*it, a);
    EXPECT_EQ(++it, f.end());
}

TEST_F(BlockFileTest, DeallocateHeadMiddleTail) {
    BlockFile f{path};
    auto a = f.allocate(8);
    auto b = f.allocate(8);
    auto c = f.allocate(8);
    auto d = f.allocate(8);
    auto e = f.allocate(8);  // used list: e d c b a

    f.deallocate(c);  // middle
    EXPECT_EQ((std::vector<FilePtr>{f.begin(), f.end()}), (std::vector<FilePtr>{e, d, b, a}));
    f.deallocate(e);  // head
    EXPECT_EQ((std::vector<FilePtr>{f.begin(), f.end()}), (std::vector<FilePtr>{d, b, a}));
    f.deallocate(a);  // tail
    EXPECT_EQ((std::vector<FilePtr>{f.begin(), f.end()}), (std::vector<FilePtr>{d, b}));
    check_invariants(f);
    f.deallocate(b);
    f.deallocate(d);
    EXPECT_EQ(f.first(), null_fptr);
    check_invariants(f);
}

TEST_F(BlockFileTest, DoubleFreeThrows) {
    BlockFile f{path};
    auto a = f.allocate(8);
    f.allocate(8);
    f.deallocate(a);
    EXPECT_THROW(f.deallocate(a), BlockFileError);
    check_invariants(f);
}

TEST_F(BlockFileTest, InvalidFilePointerThrows) {
    BlockFile f{path};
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

TEST_F(BlockFileTest, FreedSpaceIsReused) {
    BlockFile f{path};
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

TEST_F(BlockFileTest, SplitLeavesRemainderFree) {
    BlockFile f{path};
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

/// Allocates three adjacent blocks, followed by a guard block so that they
/// do not coalesce with the free space at the end of the file.
struct ThreeBlocks
{
    explicit ThreeBlocks(BlockFile& f) {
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

TEST_F(BlockFileTest, CoalesceWithNext) {
    BlockFile f{path};
    ThreeBlocks t{f};
    auto expect = block_size(f, t.a) + block_size(f, t.b);
    f.deallocate(t.b);
    f.deallocate(t.a);
    EXPECT_FALSE(f.is_used(t.a));
    EXPECT_EQ(block_size(f, t.a), expect);
    EXPECT_EQ(f.next_in_file(t.a), t.c);
    check_invariants(f);
}

TEST_F(BlockFileTest, CoalesceWithPrevious) {
    BlockFile f{path};
    ThreeBlocks t{f};
    auto expect = block_size(f, t.a) + block_size(f, t.b);
    f.deallocate(t.a);
    f.deallocate(t.b);
    EXPECT_EQ(block_size(f, t.a), expect);
    EXPECT_EQ(f.next_in_file(t.a), t.c);
    check_invariants(f);
}

TEST_F(BlockFileTest, CoalesceWithBoth) {
    BlockFile f{path};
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

TEST_F(BlockFileTest, FreeAllCoalescesToOneBlock) {
    BlockFile f{path};
    std::vector<FilePtr> blocks;
    for (int i = 0; i < 500; ++i)
        blocks.push_back(f.allocate((uint64_t)(i * 37 % 300)));
    std::mt19937 rng{3};
    std::shuffle(blocks.begin(), blocks.end(), rng);
    for (auto b : blocks)
        f.deallocate(b);

    EXPECT_EQ(f.first(), null_fptr);
    auto only = f.first_in_file();
    ASSERT_NE(only, null_fptr);
    EXPECT_FALSE(f.is_used(only));
    EXPECT_EQ(f.next_in_file(only), null_fptr);
    EXPECT_EQ(block_size(f, only), f.file_size() - BlockFile::header_size);
    check_invariants(f);
}

TEST_F(BlockFileTest, GrowPreservesData) {
    BlockFile f{path};
    std::vector<FilePtr> blocks;
    for (int i = 0; i < 2000; ++i) {
        auto b = f.allocate(100);
        fill(f, b, 100, (char)i);
        blocks.push_back(b);
    }
    EXPECT_GT(f.file_size(), BlockFile::min_grow_size);
    for (size_t i = 0; i < blocks.size(); ++i)
        EXPECT_TRUE(filled(f, blocks[i], 100, (char)i)) << "block " << i;
    check_invariants(f);
}

TEST_F(BlockFileTest, GrowExtendsFreeTail) {
    BlockFile f{path};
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
    EXPECT_EQ(f.file_size() - old_size, request + sizeof(BlockHeader) - tail_size);
    EXPECT_EQ(std::filesystem::file_size(path), f.file_size());
    check_invariants(f);
}

TEST_F(BlockFileTest, GrowthIsGeometric) {
    BlockFile f{path};
    f.allocate(1);
    EXPECT_EQ(f.file_size(), BlockFile::header_size + BlockFile::min_grow_size);
    auto first = f.file_size();
    while (f.file_size() == first)
        f.allocate(1000);
    EXPECT_EQ(f.file_size(), 2 * first);  // grows by the current size
    check_invariants(f);
}

TEST_F(BlockFileTest, FileSizeOnDiskMatches) {
    {
        BlockFile f{path};
        for (int i = 0; i < 1000; ++i)
            f.allocate(500);
        f.sync();
        EXPECT_EQ(std::filesystem::file_size(path), f.file_size());
    }
    BlockFile f{path};
    EXPECT_EQ(std::filesystem::file_size(path), f.file_size());
}

TEST_F(BlockFileTest, DataPersistsAcrossReopen) {
    std::vector<FilePtr> blocks;
    {
        BlockFile f{path};
        for (int i = 0; i < 300; ++i) {
            auto b = f.allocate((uint64_t)i + 1);
            fill(f, b, (uint64_t)i + 1, (char)i);
            blocks.push_back(b);
        }
        for (size_t i = 0; i < blocks.size(); i += 3)
            f.deallocate(blocks[i]);
        f.sync();
    }
    BlockFile f{path};
    check_invariants(f);
    EXPECT_EQ(count_used(f), 200u);
    for (size_t i = 0; i < blocks.size(); ++i) {
        if (i % 3 == 0) continue;
        EXPECT_TRUE(f.is_used(blocks[i]));
        EXPECT_TRUE(filled(f, blocks[i], i + 1, (char)i)) << "block " << i;
    }
}

TEST_F(BlockFileTest, Root) {
    FilePtr a;
    {
        BlockFile f{path};
        a = f.allocate(10);
        f.set_root(a);
        EXPECT_EQ(f.root(), a);
        EXPECT_THROW(f.set_root(a + 1), BlockFileError);
        EXPECT_EQ(f.root(), a);
    }
    BlockFile f{path};
    EXPECT_EQ(f.root(), a);
    f.deallocate(a);
    EXPECT_EQ(f.root(), null_fptr);
    auto b = f.allocate(10);
    f.set_root(b);
    f.set_root(null_fptr);
    EXPECT_EQ(f.root(), null_fptr);
}

TEST_F(BlockFileTest, Contains) {
    BlockFile f{path};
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

TEST_F(BlockFileTest, MoveConstructAndAssign) {
    BlockFile f{path};
    auto b = f.allocate(10);
    fill(f, b, 10, 'm');

    BlockFile g{std::move(f)};
    EXPECT_FALSE(f.is_open());
    EXPECT_TRUE(g.is_open());
    EXPECT_TRUE(filled(g, b, 10, 'm'));

    BlockFile h;
    h = std::move(g);
    EXPECT_FALSE(g.is_open());
    EXPECT_TRUE(filled(h, b, 10, 'm'));
    h.allocate(1000000);  // still usable after the moves
    check_invariants(h);
}

TEST_F(BlockFileTest, RejectsBadMagic) {
    { BlockFile f{path}; f.allocate(10); }
    uint32_t magic = 0x12345678;
    poke(offsetof(FileHeader, magic), &magic, sizeof(magic));
    BlockFile f;
    EXPECT_THROW(f.open(path), BlockFileError);
    EXPECT_FALSE(f.is_open());
}

TEST_F(BlockFileTest, RejectsUnsupportedVersion) {
    { BlockFile f{path}; }
    uint32_t version = FileHeader::current_version + 1;
    poke(offsetof(FileHeader, version), &version, sizeof(version));
    EXPECT_THROW(BlockFile{path}, BlockFileError);
}

TEST_F(BlockFileTest, RejectsBadFileSize) {
    { BlockFile f{path}; f.allocate(10); }
    std::filesystem::resize_file(path, std::filesystem::file_size(path) + 1);  // not aligned
    EXPECT_THROW(BlockFile{path}, BlockFileError);
    std::filesystem::resize_file(path, BlockFile::header_size - BlockFile::alignment);
    EXPECT_THROW(BlockFile{path}, BlockFileError);
}

TEST_F(BlockFileTest, RejectsTruncatedFile) {
    { BlockFile f{path}; f.allocate(10); }
    std::filesystem::resize_file(path, std::filesystem::file_size(path) - 1024);
    EXPECT_THROW(BlockFile{path}, BlockFileError);
}

// Corruption of the file header, or of a block it points to directly, is
// detected by open.

TEST_F(BlockFileTest, RejectsCorruptUsedHeadSize) {
    FilePtr b;
    { BlockFile f{path}; b = f.allocate(10); }  // b is the head of the used list
    poke_u64(b + offsetof(BlockHeader, size_flags), (uint64_t{1} << 40) | BlockHeader::used_flag);
    EXPECT_THROW(BlockFile{path}, BlockFileError);
}

TEST_F(BlockFileTest, RejectsUsedHeadPointingAtFreeBlock) {
    FilePtr a;
    { BlockFile f{path}; a = f.allocate(10); f.allocate(10); f.allocate(10); f.deallocate(a); }
    poke_u64(offsetof(FileHeader, used_head), a);
    EXPECT_THROW(BlockFile{path}, BlockFileError);
}

TEST_F(BlockFileTest, RejectsFreeHeadInWrongClass) {
    FilePtr a;
    { BlockFile f{path}; a = f.allocate(10); f.allocate(10); f.deallocate(a); }
    auto k = (size_t)std::bit_width(uint64_t{BlockFile::min_block_size}) - 1;
    poke_u64(offsetof(FileHeader, free_heads) + (k + 1) * sizeof(FilePtr), a);
    EXPECT_THROW(BlockFile{path}, BlockFileError);
}

TEST_F(BlockFileTest, RejectsBadLastBlock) {
    FilePtr a;
    { BlockFile f{path}; a = f.allocate(10); f.allocate(10); }
    poke_u64(offsetof(FileHeader, last_block), a);  // does not end at the end of the file
    EXPECT_THROW(BlockFile{path}, BlockFileError);
}

TEST_F(BlockFileTest, RejectsLastBlockInEmptyFile) {
    { BlockFile f{path}; }
    poke_u64(offsetof(FileHeader, last_block), BlockFile::header_size);
    EXPECT_THROW(BlockFile{path}, BlockFileError);
}

TEST_F(BlockFileTest, RejectsBadRoot) {
    FilePtr a;
    { BlockFile f{path}; a = f.allocate(10); f.allocate(10); }
    poke_u64(offsetof(FileHeader, root), a + 16);
    EXPECT_THROW(BlockFile{path}, BlockFileError);
}

// Open takes constant time, so corruption deeper in the file is detected only
// by validate.

TEST_F(BlockFileTest, ValidateAcceptsGoodFile) {
    BlockFile f{path};
    EXPECT_NO_THROW(f.validate());
    std::vector<FilePtr> blocks;
    for (int i = 0; i < 100; ++i)
        blocks.push_back(f.allocate((uint64_t)i * 10));
    for (size_t i = 0; i < blocks.size(); i += 2)
        f.deallocate(blocks[i]);
    f.set_root(blocks[1]);
    EXPECT_NO_THROW(f.validate());
}

TEST_F(BlockFileTest, ValidateClosedThrows) {
    BlockFile f;
    EXPECT_THROW(f.validate(), BlockFileError);
}

TEST_F(BlockFileTest, ValidateDetectsCorruptBlockSize) {
    FilePtr a;
    { BlockFile f{path}; a = f.allocate(10); f.allocate(10); }  // a is not the used head
    poke_u64(a + offsetof(BlockHeader, size_flags), (uint64_t{1} << 40) | BlockHeader::used_flag);
    BlockFile f{path};
    EXPECT_THROW(f.validate(), BlockFileError);
}

TEST_F(BlockFileTest, ValidateDetectsCorruptPrevSize) {
    FilePtr b;
    { BlockFile f{path}; f.allocate(10); b = f.allocate(10); }
    poke_u64(b + offsetof(BlockHeader, prev_size), 0);
    BlockFile f{path};
    EXPECT_THROW(f.validate(), BlockFileError);
}

TEST_F(BlockFileTest, ValidateDetectsUsedListCycle) {
    FilePtr a, b;
    { BlockFile f{path}; a = f.allocate(10); b = f.allocate(10); }  // used list: b a
    poke_u64(a + offsetof(BlockHeader, next), b);
    BlockFile f{path};
    EXPECT_THROW(f.validate(), BlockFileError);
}

TEST_F(BlockFileTest, ValidateDetectsBlockMissingFromFreeList) {
    FilePtr a;
    { BlockFile f{path}; a = f.allocate(10); f.allocate(10); f.deallocate(a); }
    auto k = (size_t)std::bit_width(uint64_t{BlockFile::min_block_size}) - 1;
    poke_u64(offsetof(FileHeader, free_heads) + k * sizeof(FilePtr), null_fptr);
    BlockFile f{path};
    EXPECT_THROW(f.validate(), BlockFileError);
}

TEST_F(BlockFileTest, ValidateDetectsAdjacentFreeBlocks) {
    FilePtr a, b;
    { BlockFile f{path}; a = f.allocate(10); b = f.allocate(10); f.allocate(10); f.deallocate(a); }
    // clear b's used flag in place, leaving it next to the free block a
    BlockHeader bh;
    { BlockFile f{path}; std::memcpy(&bh, static_cast<char*>(f.data(b)) - sizeof(BlockHeader), sizeof(bh)); }
    poke_u64(b + offsetof(BlockHeader, size_flags), bh.size_flags & ~BlockHeader::used_flag);
    BlockFile f{path};
    EXPECT_THROW(f.validate(), BlockFileError);
}

TEST_F(BlockFileTest, RandomStress) {
    struct Live { FilePtr block; uint64_t size; char fill; };
    std::vector<Live> live;
    std::mt19937 rng{42};
    {
        BlockFile f{path};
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
    BlockFile f{path};
    check_invariants(f);
    EXPECT_EQ(count_used(f), live.size());
    for (auto& l : live)
        ASSERT_TRUE(filled(f, l.block, l.size, l.fill));
}
