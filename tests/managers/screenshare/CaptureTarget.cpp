#include <managers/screenshare/CaptureTarget.hpp>
#include <managers/screenshare/ScanoutBlockers.hpp>
#include <gtest/gtest.h>

namespace {
    using namespace Screenshare;

    struct SOutput {
        bool enabled() const {
            return active;
        }
        bool hasOutput() const {
            return attached;
        }
        bool active   = true;
        bool attached = true;
        struct {
            CSignalT<> disconnect;
        } m_events;
    };

    struct STracker {
        bool contains(const std::shared_ptr<SOutput>& monitor) const {
            return monitor == tracked;
        }
        std::shared_ptr<SOutput>           tracked = std::make_shared<SOutput>();
        CSignalT<std::shared_ptr<SOutput>> removed;
    };

    TEST(CaptureTarget, retainedSourceCannotBlockAfterDisableOrRemoval) {
        STracker       tracker;
        const auto     source  = tracker.tracked;
        const auto     guard   = std::make_shared<CScanoutBlockers>();
        auto           session = std::make_shared<CScanoutBlockers::CSession>(guard);
        CCaptureTarget target;
        target.watch(source, tracker.removed, [&] { session.reset(); });
        CScanoutBlockers::CSubmission pending, late;
        ASSERT_TRUE(CCaptureTarget::available(source, tracker));
        pending.submit(session);
        session->setSharing(true);
        ASSERT_TRUE(guard->blocksDirectScanout());

        source->active = false;
        source->m_events.disconnect.emit();
        EXPECT_FALSE(guard->blocksDirectScanout());

        auto retained = std::make_shared<CScanoutBlockers::CSession>(guard);
        if (CCaptureTarget::available(source, tracker))
            late.submit(retained);
        EXPECT_FALSE(guard->blocksDirectScanout());
        tracker.tracked.reset();
        tracker.removed.emit(source);
        EXPECT_FALSE(guard->blocksDirectScanout());
        source->active = true;
        EXPECT_FALSE(CCaptureTarget::available(source, tracker));
        tracker.tracked  = source;
        source->attached = false;
        EXPECT_FALSE(CCaptureTarget::available(source, tracker));
    }

    TEST(CaptureTarget, removalWithoutDisconnectRetiresOnlyMatchingSession) {
        STracker       tracker;
        const auto     guard  = std::make_shared<CScanoutBlockers>();
        auto           first  = std::make_shared<CScanoutBlockers::CSession>(guard);
        auto           second = std::make_shared<CScanoutBlockers::CSession>(guard);
        const auto     source = tracker.tracked;
        CCaptureTarget target;
        target.watch(source, tracker.removed, [&] { second.reset(); });
        CScanoutBlockers::CSubmission pending, independent;
        pending.submit(second);
        independent.submit(first);
        tracker.removed.emit(std::make_shared<SOutput>());
        ASSERT_NE(second, nullptr);
        tracker.tracked.reset();
        tracker.removed.emit(source);
        tracker.removed.emit(source);
        EXPECT_TRUE(guard->blocksDirectScanout());
        independent.release();
        EXPECT_FALSE(guard->blocksDirectScanout());
        EXPECT_EQ(second, nullptr);
        pending.release();
        EXPECT_FALSE(guard->blocksDirectScanout());
    }
}
