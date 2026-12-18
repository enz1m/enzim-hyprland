#include <managers/screenshare/ScanoutBlockers.hpp>
#include <gtest/gtest.h>
#include <vector>

using Screenshare::CScanoutBlockers;
using Session    = CScanoutBlockers::CSession;
using Submission = CScanoutBlockers::CSubmission;

TEST(ScanoutBlockers, heldFirstFrameAndStreamBetweenBuffers) {
    auto       guard   = std::make_shared<CScanoutBlockers>();
    auto       session = std::make_shared<Session>(guard);
    Submission first;
    EXPECT_FALSE(guard->blocksDirectScanout());

    first.submit(session);
    EXPECT_TRUE(guard->blocksDirectScanout());
    session->setSharing(true);
    first.release();
    EXPECT_FALSE(guard->hasSubmissions());
    EXPECT_TRUE(guard->blocksDirectScanout());

    Submission waiting;
    waiting.submit(session);
    // Fire the inactivity timer while the next copy is still waiting for permission.
    session->setSharing(false);
    EXPECT_TRUE(guard->blocksDirectScanout());
    waiting.release();
    EXPECT_FALSE(guard->blocksDirectScanout());
}

TEST(ScanoutBlockers, abruptDisconnectDoesNotReleaseOtherOutput) {
    auto       guard  = std::make_shared<CScanoutBlockers>();
    auto       first  = std::make_shared<Session>(guard);
    auto       second = std::make_shared<Session>(guard);
    Submission inFlight, held;
    first->setSharing(true);
    inFlight.submit(first);
    held.submit(second);
    first.reset();
    EXPECT_TRUE(guard->blocksDirectScanout());
    inFlight.release();
    EXPECT_TRUE(guard->blocksDirectScanout());
    second.reset();
    EXPECT_FALSE(guard->blocksDirectScanout());
    held.release();
    EXPECT_FALSE(guard->blocksDirectScanout());
}

TEST(ScanoutBlockers, repeatedReleaseAndSuspendAreIdempotent) {
    auto       guard   = std::make_shared<CScanoutBlockers>();
    auto       session = std::make_shared<Session>(guard);
    Submission failed, lost;
    session->setSharing(true);
    session->setSharing(true);
    failed.submit(session);
    lost.submit(session);
    failed.release();
    failed.release();
    session->setSharing(false);
    session->setSharing(false);
    EXPECT_TRUE(guard->blocksDirectScanout());
    lost.release();
    lost.release();
    EXPECT_FALSE(guard->blocksDirectScanout());
    {
        Submission cancelled;
        cancelled.submit(session);
        EXPECT_TRUE(guard->blocksDirectScanout());
    }
    EXPECT_FALSE(guard->blocksDirectScanout());
}

TEST(ScanoutBlockers, idleSessionWithUnsubmittedFrames) {
    auto                    guard   = std::make_shared<CScanoutBlockers>();
    auto                    session = std::make_shared<Session>(guard);
    std::vector<Submission> frames(65536);
    frames.back().submit(session);
    frames.back().release();
    EXPECT_FALSE(guard->hasSubmissions());
    EXPECT_FALSE(guard->blocksDirectScanout());
}

TEST(ScanoutBlockers, independentStreamTimeouts) {
    auto guard  = std::make_shared<CScanoutBlockers>();
    auto first  = std::make_shared<Session>(guard);
    auto second = std::make_shared<Session>(guard);
    first->setSharing(true);
    second->setSharing(true);
    first.reset();
    EXPECT_TRUE(guard->blocksDirectScanout());
    second->setSharing(false);
    EXPECT_FALSE(guard->blocksDirectScanout());
}
