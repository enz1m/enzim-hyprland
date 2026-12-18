#pragma once

#include "../../helpers/signal/Signal.hpp"

namespace Screenshare {
    class CCaptureTarget {
      public:
        static bool available(const auto& monitor, const auto& tracker) {
            // Disabled outputs remain in the tracker until physical removal.
            return monitor && monitor->enabled() && monitor->hasOutput() && tracker.contains(monitor);
        }

        void watch(const auto& monitor, auto& removed, const std::function<void()>& stop) {
            m_disconnect = monitor->m_events.disconnect.listen(stop);
            m_removed    = removed.listen([target = monitor.get(), stop](const auto& output) {
                if (output.get() == target)
                    stop();
            });
        }

      private:
        CHyprSignalListener m_disconnect;
        CHyprSignalListener m_removed;
    };
}
