#include <protocols/core/Shm.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <csignal>
#include <span>
#include <sys/mman.h>
#include <unistd.h>

using namespace Hyprutils::OS;

TEST(Protocols, shmPoolSurvivesOnlyItsOwnLostFile) {
    const size_t    PAGE = sysconf(_SC_PAGESIZE);

    CFileDescriptor lostFile{memfd_create("lost", MFD_CLOEXEC)}, keptFile{memfd_create("kept", MFD_CLOEXEC)}, foreignFile{memfd_create("foreign", MFD_CLOEXEC)};
    const int       LOSTFD = lostFile.get();
    for (const auto* file : {&lostFile, &keptFile, &foreignFile})
        ASSERT_EQ(ftruncate(file->get(), 2 * PAGE), 0);

    CSHMPool lost(std::move(lostFile), 2 * PAGE), kept(std::move(keptFile), 2 * PAGE);
    auto     lostData = std::span(static_cast<uint8_t*>(lost.m_data), 2 * PAGE);
    std::ranges::fill(lostData, 0xFF);
    static_cast<uint8_t*>(kept.m_data)[PAGE] = 7;
    EXPECT_FALSE(lost.lost());

    ASSERT_EQ(ftruncate(LOSTFD, 0), 0);
    EXPECT_TRUE(std::ranges::all_of(lostData, [](uint8_t byte) { return byte == 0; }));
    lostData[PAGE] = 1; // writes, like a screen copy, don't fault either
    EXPECT_TRUE(lost.lost());
    EXPECT_FALSE(kept.lost());
    EXPECT_EQ(static_cast<uint8_t*>(kept.m_data)[PAGE], 7);

    // the same fault in memory that isn't a client's still ends the process
    auto* foreign = static_cast<volatile uint8_t*>(mmap(nullptr, PAGE, PROT_READ, MAP_SHARED, foreignFile.get(), 0));
    ASSERT_NE(foreign, MAP_FAILED);
    ASSERT_EQ(ftruncate(foreignFile.get(), 0), 0);
    EXPECT_EXIT((void)*foreign, ::testing::KilledBySignal(SIGBUS), "");
    munmap(const_cast<uint8_t*>(foreign), PAGE);
}
