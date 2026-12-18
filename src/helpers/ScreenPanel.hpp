#pragma once

#include "ScreenCorners.hpp"
#include "../config/ConfigValue.hpp"
#include "../output/Monitor.hpp"
#include "../managers/fullscreen/FullscreenController.hpp"

namespace ScreenCorners {
    inline int policy() {
        static auto POLICY = CConfigValue<Config::INTEGER>("decoration:screen_corners");
        return *POLICY;
    }

    inline bool enabled(const PHLMONITOR& monitor) {
        return policy() && selected(policy(), monitor->m_name) && !Fullscreen::controller()->hasFullscreen(monitor);
    }

    inline Vector2D constrain(const PHLMONITOR& monitor, Vector2D point) {
        return enabled(monitor) ? project(point, monitor->m_position, monitor->m_size, RADIUS) : point;
    }
}
