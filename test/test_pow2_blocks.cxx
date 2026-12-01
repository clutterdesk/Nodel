/// @file
/// @b License: @n Apache License v2.0
/// @copyright Robert Dunnagan
#include <gtest/gtest.h>
#include <nodel/htbl/Pow2BlockFile.hxx>

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <random>
#include <string>
#include <vector>

using namespace nodel::htbl;

class Pow2BlockFileTest : public ::testing::Test
{
  protected:
    void SetUp() override {
        auto info = ::testing::UnitTest::GetInstance()->current_test_info();
        path = std::filesystem::temp_directory_path() / (std::string{"nodel_test_pow2_blocks_"} + info->name());
        std::filesystem::remove(path);
    }

    void TearDown() override {
        std::filesystem::remove(path);
        std::filesystem::remove(Pow2BlockFile::swap_path(path));
    }

    /// Returns the free list for 2^exponent byte blocks, from head to tail.
    static std::vector<FilePtr> free_list(const Pow2BlockFile& f, unsigned exponent) {
        std::vector<FilePtr> list;
        for (auto b = f.free_head(exponent); !b.is_null(); b = f.next_free(b)) {
            EXPECT_EQ(b.exponent, exponent);
            list.push_back(b.ptr);
        }
        return list;
    }

    /// Expects the free count of every size to be the length of its list.
    static void expect_free_counts(const Pow2BlockFile& f) {
        for (unsigned e = Pow2BlockFile::min_exponent; e <= Pow2BlockFile::max_exponent; ++e)
            EXPECT_EQ(f.free_count(e), free_list(f, e).size()) << "exponent " << e;
    }

    /// Total bytes in blocks of every size.
    static uint64_t block_bytes(const Pow2BlockFile& f) {
        uint64_t total = 0;
        for (unsigned e = Pow2BlockFile::min_exponent; e <= Pow2BlockFile::max_exponent; ++e)
            total += f.block_count(e) << e;
        return total;
    }

    std::filesystem::path path;
};

TEST_F(Pow2BlockFileTest, Create) {
    Pow2BlockFile f{path};
    EXPECT_TRUE(f.is_open());
    EXPECT_EQ(f.file_size(), Pow2BlockFile::header_size);
    for (unsigned e = Pow2BlockFile::min_exponent; e <= Pow2BlockFile::max_exponent; ++e) {
        EXPECT_EQ(f.block_count(e), 0u);
        EXPECT_TRUE(f.free_head(e).is_null());
        EXPECT_TRUE(f.free_tail(e).is_null());
    }
    EXPECT_TRUE(f.root().is_null());
    EXPECT_NO_THROW(f.validate());
}

TEST_F(Pow2BlockFileTest, ExponentFor) {
    EXPECT_EQ(Pow2BlockFile::exponent_for(0), 4u);
    EXPECT_EQ(Pow2BlockFile::exponent_for(1), 4u);
    EXPECT_EQ(Pow2BlockFile::exponent_for(16), 4u);
    EXPECT_EQ(Pow2BlockFile::exponent_for(17), 5u);
    EXPECT_EQ(Pow2BlockFile::exponent_for(4096), 12u);
    EXPECT_EQ(Pow2BlockFile::exponent_for(4097), 13u);
    EXPECT_EQ(Pow2BlockFile::exponent_for(uint64_t{1} << 63), 63u);
    EXPECT_THROW(Pow2BlockFile::exponent_for((uint64_t{1} << 63) + 1), BlockFileError);
}

TEST_F(Pow2BlockFileTest, InvalidExponent) {
    Pow2BlockFile f{path};
    EXPECT_THROW(f.block_count(3), BlockFileError);
    EXPECT_THROW(f.block_count(64), BlockFileError);
    EXPECT_THROW(f.free_head(0), BlockFileError);
}

TEST_F(Pow2BlockFileTest, AllocateReturnsSize) {
    Pow2BlockFile f{path};
    auto b = f.allocate(100);
    EXPECT_TRUE(b);
    EXPECT_TRUE(b.belongs_to(f));
    EXPECT_EQ(b.exponent(), 7u);
    EXPECT_EQ(b.size(), 128u);
    EXPECT_EQ(b.ptr() % 128, 0u);
    EXPECT_GE(b.ptr(), Pow2BlockFile::header_size);
    EXPECT_LE(b.ptr() + 128, f.file_size());
    EXPECT_EQ(b.data(), f.data(b.get()));
    EXPECT_NO_THROW(f.validate());
}

TEST_F(Pow2BlockFileTest, AlignmentGapIsCarved) {
    Pow2BlockFile f{path};
    // The header is 2000 bytes, so a 2 KiB block starts at 2048, and the gap
    // becomes a 16-byte block at 2000 and a 32-byte block at 2016.
    auto b = f.allocate(2048);
    EXPECT_EQ(b.ptr(), 2048u);
    EXPECT_EQ(free_list(f, 4), std::vector<FilePtr>{2000});
    EXPECT_EQ(free_list(f, 5), std::vector<FilePtr>{2016});
    EXPECT_EQ(f.free_count(4), 1u);
    EXPECT_EQ(f.free_count(5), 1u);
    EXPECT_EQ(block_bytes(f), f.file_size() - Pow2BlockFile::header_size);
    EXPECT_NO_THROW(f.validate());
}

TEST_F(Pow2BlockFileTest, MixedSizesDistinctAligned) {
    Pow2BlockFile f{path};
    std::mt19937_64 rng{42};
    std::map<FilePtr, Pow2Block> live;
    for (int i = 0; i < 5000; ++i) {
        uint64_t size = uint64_t{1} << (rng() % 14);
        size += rng() % size;
        auto b = f.allocate(size);
        ASSERT_GE(b.size(), size);
        ASSERT_LT(b.size() / 2, std::max<uint64_t>(size, 16));
        ASSERT_EQ(b.ptr() % b.size(), 0u);
        ASSERT_LE(b.ptr() + b.size(), f.file_size());
        ASSERT_EQ(reinterpret_cast<uintptr_t>(b.data()) % 16, 0u);

        // no overlap with neighbours
        auto next = live.lower_bound(b.ptr());
        if (next != live.end()) ASSERT_LE(b.ptr() + b.size(), next->first);
        if (next != live.begin()) {
            auto prev = std::prev(next);
            ASSERT_LE(prev->first + prev->second.size(), b.ptr());
        }
        live[b.ptr()] = std::move(b);

        if (rng() % 3 == 0) {
            auto it = live.begin();
            std::advance(it, rng() % live.size());
            live.erase(it);  // deallocates
        }
    }
    EXPECT_EQ(block_bytes(f), f.file_size() - Pow2BlockFile::header_size);
    EXPECT_NO_THROW(f.validate());
    live.clear();
    EXPECT_NO_THROW(f.validate());
}

TEST_F(Pow2BlockFileTest, Growth) {
    Pow2BlockFile f{path};
    std::vector<Pow2Block> blocks;
    blocks.push_back(f.allocate(4096));
    EXPECT_EQ(f.block_count(12), 16u);  // min_grow_size / 4096
    EXPECT_EQ(free_list(f, 12).size(), 15u);
    for (int i = 0; i < 15; ++i) blocks.push_back(f.allocate(4096));
    EXPECT_TRUE(f.free_head(12).is_null());
    EXPECT_TRUE(f.free_tail(12).is_null());
    blocks.push_back(f.allocate(4096));
    EXPECT_EQ(f.block_count(12), 32u);  // grows by the space in 4 KiB blocks
    EXPECT_NO_THROW(f.validate());
}

TEST_F(Pow2BlockFileTest, Fragmentation) {
    Pow2BlockFile f{path};
    EXPECT_EQ(f.fragmentation(), 0.0);  // no blocks

    // The free space is the 4 KiB run less one block, plus the carved gap
    // between the header and the run, which is all free.
    std::vector<Pow2Block> blocks;
    blocks.push_back(f.allocate(4096));
    uint64_t total = block_bytes(f);
    uint64_t gap   = 4096 - Pow2BlockFile::header_size;
    EXPECT_DOUBLE_EQ(f.fragmentation(), double(gap + 15 * 4096) / double(total));

    for (int i = 0; i < 15; ++i) blocks.push_back(f.allocate(4096));
    EXPECT_DOUBLE_EQ(f.fragmentation(), double(gap) / double(total));

    // Freeing every other block leaves half the run free.
    for (size_t i = 0; i < blocks.size(); i += 2) blocks[i].reset();
    EXPECT_EQ(f.free_count(12), 8u);
    EXPECT_DOUBLE_EQ(f.fragmentation(), double(gap + 8 * 4096) / double(total));

    blocks.clear();
    EXPECT_DOUBLE_EQ(f.fragmentation(), 1.0);

    f.close();
    EXPECT_THROW(f.fragmentation(), BlockFileError);
}

TEST_F(Pow2BlockFileTest, FreeCounts) {
    Pow2BlockFile f{path};
    std::mt19937 rng{42};
    std::vector<Pow2Block> blocks;
    for (int i = 0; i < 2000; ++i) {
        if (!blocks.empty() && rng() % 3 == 0) {
            std::swap(blocks[rng() % blocks.size()], blocks.back());
            blocks.pop_back();
        } else {
            blocks.push_back(f.allocate(uint64_t{1} << (4 + rng() % 10)));
        }
    }
    expect_free_counts(f);
    EXPECT_NO_THROW(f.validate());

    // The counts persist.
    blocks.clear();
    auto counts = [&] {
        std::vector<uint64_t> v;
        for (unsigned e = Pow2BlockFile::min_exponent; e <= Pow2BlockFile::max_exponent; ++e)
            v.push_back(f.free_count(e));
        return v;
    };
    auto before = counts();
    f.close();
    f.open(path);
    EXPECT_EQ(counts(), before);
    expect_free_counts(f);
    EXPECT_DOUBLE_EQ(f.fragmentation(), 1.0);
}

TEST_F(Pow2BlockFileTest, ValidateDetectsWrongFreeCount) {
    Pow2BlockFile f{path};
    auto a = f.allocate(4096);
    // Unlink the second block of the list, leaving the head and tail intact.
    auto head = f.free_head(12);
    auto skip = f.next_free(f.next_free(head));
    ASSERT_FALSE(skip.is_null());
    std::memcpy(f.data(head), &skip.ptr, sizeof(skip.ptr));
    EXPECT_THROW(f.validate(), BlockFileError);
}

TEST_F(Pow2BlockFileTest, OpenDetectsBadFreeCount) {
    {
        Pow2BlockFile f{path};
        f.allocate(4096).release();
    }
    {
        // More free blocks than blocks of the size.
        std::fstream s{path, std::ios::in | std::ios::out | std::ios::binary};
        uint64_t count = 1000;
        s.seekp(offsetof(Pow2FileHeader, free_counts) + (12 - Pow2BlockFile::min_exponent) * sizeof(uint64_t));
        s.write(reinterpret_cast<const char*>(&count), sizeof(count));
    }
    Pow2BlockFile f;
    EXPECT_THROW(f.open(path), BlockFileError);
}

TEST_F(Pow2BlockFileTest, SizesGrowIndependently) {
    Pow2BlockFile f{path};
    auto a = f.allocate(16);
    EXPECT_EQ(f.block_count(4), 4096u);  // min_grow_size / 16; the header end is 16-byte aligned
    auto b = f.allocate(1 << 20);
    EXPECT_EQ(f.block_count(20), 1u);
    EXPECT_EQ(f.block_count(4), 4096u + 1u);  // the 1 MiB alignment gap starts with a 16-byte block
    EXPECT_NO_THROW(f.validate());
}

TEST_F(Pow2BlockFileTest, FreedBlocksGoToTail) {
    Pow2BlockFile f{path};
    auto a = f.allocate(4096);
    auto b = f.allocate(4096);
    auto c = f.allocate(4096);
    auto rest = free_list(f, 12);
    ASSERT_EQ(rest.size(), 13u);
    auto expected = rest;
    expected.insert(expected.end(), {a.ptr(), c.ptr(), b.ptr()});

    a.reset();
    EXPECT_FALSE(a);
    EXPECT_EQ(f.free_tail(12).ptr, expected[13]);
    c.reset();
    b.reset();
    EXPECT_EQ(f.free_tail(12).ptr, expected[15]);
    EXPECT_NO_THROW(f.validate());
    EXPECT_EQ(free_list(f, 12), expected);

    std::vector<Pow2Block> drained;
    std::vector<FilePtr> ptrs;
    for (size_t i = 0; i < expected.size(); ++i) {
        drained.push_back(f.allocate(4096));
        ptrs.push_back(drained.back().ptr());
    }
    EXPECT_EQ(ptrs, expected);
    EXPECT_TRUE(f.free_head(12).is_null());
}

TEST_F(Pow2BlockFileTest, DestructorDeallocates) {
    Pow2BlockFile f{path};
    Pow2Addr addr;
    {
        auto a = f.allocate(64);
        addr = a.get();
    }
    EXPECT_EQ(f.free_tail(6), addr);
    EXPECT_NO_THROW(f.validate());
}

TEST_F(Pow2BlockFileTest, DiscardedAllocationIsFreed) {
    Pow2BlockFile f{path};
    (void)f.allocate(64);
    auto tail = f.free_tail(6);
    auto b = f.allocate(64);
    EXPECT_NE(b.get(), tail);  // the freed block went to the tail, not the head
    EXPECT_EQ(free_list(f, 6).size(), f.block_count(6) - 1);
}

TEST_F(Pow2BlockFileTest, MoveTransfersOwnership) {
    Pow2BlockFile f{path};
    auto a = f.allocate(64);
    auto addr = a.get();

    Pow2Block b{std::move(a)};
    EXPECT_FALSE(a);
    EXPECT_EQ(b.get(), addr);
    a.reset();  // null, no effect
    EXPECT_NE(f.free_tail(6), addr);

    auto c = f.allocate(64);
    auto c_addr = c.get();
    c = std::move(b);  // frees c's old block
    EXPECT_EQ(f.free_tail(6), c_addr);
    EXPECT_EQ(c.get(), addr);
    EXPECT_FALSE(b);

    auto& alias = c;
    c = std::move(alias);  // self move keeps the block
    EXPECT_EQ(c.get(), addr);
    EXPECT_NO_THROW(f.validate());
}

TEST_F(Pow2BlockFileTest, ReleaseAndAdopt) {
    Pow2BlockFile f{path};
    auto a = f.allocate(64);
    auto addr = a.release();
    EXPECT_FALSE(a);
    a.reset();
    EXPECT_NE(f.free_tail(6), addr);  // released, so not freed

    Pow2Block adopted{f, addr};
    adopted.reset();
    EXPECT_EQ(f.free_tail(6), addr);
    EXPECT_NO_THROW(f.validate());
}

TEST_F(Pow2BlockFileTest, Persistence) {
    std::vector<Pow2Addr> blocks;
    std::vector<std::vector<FilePtr>> lists;
    Pow2Addr root;
    uint64_t fsize;
    {
        Pow2BlockFile f{path};
        for (int i = 0; i < 100; ++i) {
            auto b = f.allocate(16 << (i % 8));
            std::memset(b.data(), i, b.size());
            blocks.push_back(b.release());
        }
        for (int i = 0; i < 100; i += 3) Pow2Block{f, blocks[i]}.reset();
        root = blocks[1];
        f.set_root(root);
        for (unsigned e = 4; e <= 63; ++e) lists.push_back(free_list(f, e));
        fsize = f.file_size();
        f.sync();
    }
    Pow2BlockFile f{path};
    EXPECT_NO_THROW(f.validate());
    EXPECT_EQ(f.file_size(), fsize);
    EXPECT_EQ(f.root(), root);
    for (unsigned e = 4; e <= 63; ++e) EXPECT_EQ(free_list(f, e), lists[e - 4]);
    for (int i = 1; i < 100; ++i) {
        if (i % 3 == 0) continue;
        auto p = static_cast<const unsigned char*>(f.data(blocks[i]));
        for (uint64_t j = 0; j < blocks[i].size(); ++j) ASSERT_EQ(p[j], (unsigned char)i) << "block " << i;
    }
}

TEST_F(Pow2BlockFileTest, NotABlockFile) {
    { std::ofstream os{path, std::ios::binary}; os << std::string(2000, 'x'); }
    Pow2BlockFile f;
    EXPECT_THROW(f.open(path), BlockFileError);
    EXPECT_FALSE(f.is_open());
}

TEST_F(Pow2BlockFileTest, OpenDetectsTruncation) {
    {
        Pow2BlockFile f{path};
        f.allocate(4096).release();
    }
    std::filesystem::resize_file(path, std::filesystem::file_size(path) - 4096);
    Pow2BlockFile f;
    EXPECT_THROW(f.open(path), BlockFileError);
}

TEST_F(Pow2BlockFileTest, InvalidPointers) {
    Pow2BlockFile f{path};
    auto b = f.allocate(64);
    for (Pow2Addr addr : {Pow2Addr{b.ptr() + 16, 6}, Pow2Addr{b.ptr(), 3}, Pow2Addr{b.ptr(), 64},
                          Pow2Addr{f.file_size(), 6}})
        EXPECT_THROW((Pow2Block{f, addr}), BlockFileError) << addr.ptr << " " << int(addr.exponent);
    EXPECT_EQ(f.live_blocks(), 1u);
    EXPECT_FALSE((Pow2Block{f, {null_fptr, 6}}));  // null, no effect
    EXPECT_THROW(f.data({b.ptr() + 1, 6}), BlockFileError);
    EXPECT_THROW(Pow2Block{}.data(), BlockFileError);
    EXPECT_THROW(f.set_root({1, 4}), BlockFileError);
    EXPECT_NO_THROW(f.validate());
}

TEST_F(Pow2BlockFileTest, DoubleFreeOfHeadOrTail) {
    Pow2BlockFile f{path};
    auto a = f.allocate(256);
    auto addr = a.get();
    a.reset();
    EXPECT_THROW((Pow2Block{f, addr}.reset()), BlockFileError);             // tail
    EXPECT_THROW((Pow2Block{f, f.free_head(8)}.reset()), BlockFileError);   // head
    EXPECT_NO_THROW(f.validate());
}

TEST_F(Pow2BlockFileTest, DeallocateRoot) {
    Pow2BlockFile f{path};
    auto a = f.allocate(32);
    f.set_root(a.get());
    EXPECT_EQ(f.root(), a.get());
    a.reset();
    EXPECT_TRUE(f.root().is_null());
    EXPECT_EQ(f.root().exponent, 0u);
}

TEST_F(Pow2BlockFileTest, ValidateDetectsCycle) {
    Pow2BlockFile f{path};
    auto a = f.allocate(4096);
    auto head = f.free_head(12);
    ASSERT_NE(head, f.free_tail(12));
    FilePtr self = head.ptr;
    std::memcpy(f.data(head), &self, sizeof(self));
    EXPECT_THROW(f.validate(), BlockFileError);
    a.release();
}

TEST_F(Pow2BlockFileTest, OpenDetectsBadTail) {
    {
        Pow2BlockFile f{path};
        f.allocate(4096).release();
        auto tail = f.free_tail(12);
        FilePtr next = f.free_head(12).ptr;
        std::memcpy(f.data(tail), &next, sizeof(next));
    }
    Pow2BlockFile f;
    EXPECT_THROW(f.open(path), BlockFileError);
}

TEST_F(Pow2BlockFileTest, LiveBlockCount) {
    Pow2BlockFile f{path};
    EXPECT_EQ(f.live_blocks(), 0u);
    auto a = f.allocate(64);
    auto b = f.allocate(64);
    EXPECT_EQ(f.live_blocks(), 2u);

    Pow2Block c{std::move(a)};  // moving keeps the count
    EXPECT_EQ(f.live_blocks(), 2u);
    c.swap(a);
    EXPECT_EQ(f.live_blocks(), 2u);
    a = std::move(b);           // frees a's old block
    EXPECT_EQ(f.live_blocks(), 1u);

    auto addr = a.release();
    EXPECT_EQ(f.live_blocks(), 0u);
    Pow2Block d{f, addr};
    EXPECT_EQ(f.live_blocks(), 1u);
    d.reset();
    EXPECT_EQ(f.live_blocks(), 0u);

    auto e = f.allocate(4096);
    auto e_addr = e.get();
    a = Pow2Block{f, e_addr};   // owned twice: the second free is refused
    EXPECT_EQ(f.live_blocks(), 2u);
    e.reset();
    EXPECT_THROW(a.reset(), BlockFileError);
    EXPECT_EQ(f.live_blocks(), 0u);
    EXPECT_NO_THROW(f.validate());
}

TEST_F(Pow2BlockFileTest, CloseDetachesLiveBlocks) {
    Pow2BlockFile f{path};
    auto a = f.allocate(64);
    auto b = f.allocate(64);
    auto addr = a.get();
    f.close();
    EXPECT_FALSE(f.is_open());
    EXPECT_EQ(f.live_blocks(), 0u);
    EXPECT_TRUE(a.is_detached());
    EXPECT_FALSE(a.belongs_to(f));
    EXPECT_EQ(a.get(), addr);
    EXPECT_THROW(a.data(), BlockFileError);
    EXPECT_THROW(a.reset(), BlockFileError);
    EXPECT_FALSE(a);
    EXPECT_FALSE(a.is_detached());

    // Reopening gives a new state; the detached handle b is unaffected, and
    // its block stays allocated.
    f.open(path);
    EXPECT_FALSE(b.belongs_to(f));
    EXPECT_TRUE(b.is_detached());
    EXPECT_EQ(f.live_blocks(), 0u);
    for (auto e = f.free_head(6); !e.is_null(); e = f.next_free(e)) {
        EXPECT_NE(e.ptr, addr.ptr);
        EXPECT_NE(e.ptr, b.ptr());
    }
    b = Pow2Block{};  // destroying a detached handle is harmless
    EXPECT_NO_THROW(f.validate());
}

TEST_F(Pow2BlockFileTest, HandleOutlivesFile) {
    Pow2Block b;
    {
        Pow2BlockFile f{path};
        b = f.allocate(64);
    }
    EXPECT_TRUE(b.is_detached());
    EXPECT_THROW(b.data(), BlockFileError);
    // b's destructor releases the last reference to the state
}

TEST_F(Pow2BlockFileTest, MoveFileWithLiveBlocks) {
    Pow2BlockFile f{path};
    auto a = f.allocate(64);
    auto addr = a.get();
    Pow2BlockFile g{std::move(f)};
    EXPECT_FALSE(f.is_open());
    EXPECT_TRUE(a.belongs_to(g));
    EXPECT_EQ(g.live_blocks(), 1u);
    EXPECT_EQ(a.data(), g.data(addr));

    Pow2BlockFile h;
    h = std::move(g);
    EXPECT_TRUE(a.belongs_to(h));
    a.reset();
    EXPECT_EQ(h.free_tail(6), addr);
    EXPECT_EQ(h.live_blocks(), 0u);
    EXPECT_NO_THROW(h.validate());
}

TEST_F(Pow2BlockFileTest, MoveFile) {
    Pow2BlockFile f{path};
    auto addr = f.allocate(64).release();
    Pow2BlockFile g{std::move(f)};
    EXPECT_FALSE(f.is_open());
    EXPECT_TRUE(g.is_open());
    Pow2Block{g, addr}.reset();
    EXPECT_EQ(g.free_tail(6), addr);
    EXPECT_NO_THROW(g.validate());
}

TEST_F(Pow2BlockFileTest, DefragmentTruncatesTrailingFreeBlocks) {
    std::vector<Pow2Addr> kept;
    std::vector<FilePtr> run;
    uint64_t gap_bytes;
    {
        Pow2BlockFile f{path};
        std::vector<Pow2Block> blocks;
        for (int i = 0; i < 16; ++i) blocks.push_back(f.allocate(4096));
        gap_bytes = block_bytes(f) - 16 * 4096;
        for (auto& b : blocks) run.push_back(b.ptr());
        for (size_t i : {0, 5}) {
            std::memset(blocks[i].data(), int(i + 1), 4096);
            kept.push_back(blocks[i].release());
        }
        f.set_root(kept[1]);
        // Free in reverse order, so the free list is not in file order.
        while (!blocks.empty()) blocks.pop_back();
    }

    Pow2BlockFile f;
    f.defragment(path);
    EXPECT_FALSE(f.is_open());

    f.open(path);
    EXPECT_NO_THROW(f.validate());
    EXPECT_EQ(f.file_size(), kept[1].ptr + 4096);
    EXPECT_EQ(f.block_count(12), 6u);
    EXPECT_EQ(free_list(f, 12), (std::vector<FilePtr>{run[1], run[2], run[3], run[4]}));
    EXPECT_EQ(block_bytes(f), f.file_size() - Pow2BlockFile::header_size);
    EXPECT_DOUBLE_EQ(f.fragmentation(), double(gap_bytes + 4 * 4096) / double(gap_bytes + 6 * 4096));
    expect_free_counts(f);
    EXPECT_EQ(f.root(), kept[1]);
    for (size_t k = 0; k < kept.size(); ++k) {
        auto p = static_cast<const unsigned char*>(f.data(kept[k]));
        EXPECT_EQ(p[0], k == 0? 1: 6);
        EXPECT_EQ(p[4095], k == 0? 1: 6);
    }

    // Allocation takes the lowest free block first.
    auto b = f.allocate(4096);
    EXPECT_EQ(b.ptr(), run[1]);
}

TEST_F(Pow2BlockFileTest, DefragmentAllFree) {
    {
        Pow2BlockFile f{path};
        auto a = f.allocate(4096);
        auto b = f.allocate(16);
        auto c = f.allocate(1 << 20);
    }
    Pow2BlockFile f;
    f.defragment(path);
    f.open(path);
    EXPECT_EQ(f.file_size(), Pow2BlockFile::header_size);
    for (unsigned e = Pow2BlockFile::min_exponent; e <= Pow2BlockFile::max_exponent; ++e) {
        EXPECT_EQ(f.block_count(e), 0u);
        EXPECT_EQ(f.free_count(e), 0u);
    }
    EXPECT_EQ(f.fragmentation(), 0.0);
    EXPECT_NO_THROW(f.validate());
    auto a = f.allocate(4096);
    EXPECT_NO_THROW(f.validate());
}

TEST_F(Pow2BlockFileTest, DefragmentNothingToReclaim) {
    uint64_t size;
    {
        Pow2BlockFile f{path};
        std::vector<Pow2Block> blocks;
        for (int i = 0; i < 16; ++i) blocks.push_back(f.allocate(4096));
        blocks[3].reset();
        blocks[1].reset();
        for (auto& b : blocks) b.release();
        size = f.file_size();
    }
    Pow2BlockFile f;
    f.defragment(path);
    f.open(path);
    EXPECT_EQ(f.file_size(), size);
    auto list = free_list(f, 12);
    EXPECT_TRUE(std::is_sorted(list.begin(), list.end()));
    EXPECT_EQ(list.size(), 2u);
    EXPECT_NO_THROW(f.validate());
}

TEST_F(Pow2BlockFileTest, DefragmentRequiresClosedFile) {
    Pow2BlockFile f{path};
    EXPECT_THROW(f.defragment(path), BlockFileError);
    EXPECT_TRUE(f.is_open());
}

TEST_F(Pow2BlockFileTest, DefragmentLeavesInvalidFileUnchanged) {
    uint64_t size;
    {
        Pow2BlockFile f{path};
        f.allocate(4096).release();
        auto head = f.free_head(12);
        FilePtr self = head.ptr;
        std::memcpy(f.data(head), &self, sizeof(self));  // a cycle
        size = f.file_size();
    }
    Pow2BlockFile f;
    EXPECT_THROW(f.defragment(path), BlockFileError);
    EXPECT_EQ(std::filesystem::file_size(path), size);
    EXPECT_FALSE(std::filesystem::exists(Pow2BlockFile::swap_path(path)));
}

TEST_F(Pow2BlockFileTest, DefragmentReplacesStaleSwapFile) {
    {
        Pow2BlockFile f{path};
        f.set_root(f.allocate(16).release());
        auto freed = f.allocate(4096);  // freed at the end of the scope
    }
    auto swap = Pow2BlockFile::swap_path(path);
    std::ofstream{swap} << "stale";

    Pow2BlockFile f;
    f.defragment(path);
    EXPECT_FALSE(std::filesystem::exists(swap));
    f.open(path);
    EXPECT_NO_THROW(f.validate());
    EXPECT_FALSE(f.root().is_null());
}

TEST_F(Pow2BlockFileTest, DefragmentedFlag) {
    {
        Pow2BlockFile f{path};
        EXPECT_TRUE(f.is_defragmented());  // a new file
    }
    {
        Pow2BlockFile f{path};
        EXPECT_TRUE(f.is_defragmented());  // persisted
        f.set_root(f.allocate(16).release());
        auto freed = f.allocate(4096);
        EXPECT_FALSE(f.is_defragmented());
    }
    {
        Pow2BlockFile f{path};
        EXPECT_FALSE(f.is_defragmented());  // the cleared flag was saved
    }

    Pow2BlockFile f;
    f.defragment(path);
    f.open(path);
    EXPECT_TRUE(f.is_defragmented());

    // Reading, and writing block data, leave the flag set.
    std::memset(f.data(f.root()), 7, 16);
    f.close();
    f.open(path);
    EXPECT_TRUE(f.is_defragmented());

    // Any allocation clears it.
    f.allocate(16).release();
    EXPECT_FALSE(f.is_defragmented());
    f.close();
    f.open(path);
    EXPECT_FALSE(f.is_defragmented());

    EXPECT_THROW(Pow2BlockFile{}.is_defragmented(), BlockFileError);
}

TEST_F(Pow2BlockFileTest, DefragmentedFlagOfOldFile) {
    {
        Pow2BlockFile f{path};
        f.set_root(f.allocate(16).release());
    }
    // A file written before the flag existed has a zero flags byte.
    {
        std::fstream file{path, std::ios::in | std::ios::out | std::ios::binary};
        file.seekp(offsetof(Pow2FileHeader, flags));
        file.put('\0');
    }
    Pow2BlockFile f{path};
    EXPECT_FALSE(f.is_defragmented());
    EXPECT_NO_THROW(f.validate());
}
