#include "InputManager.hpp"
#include "../../helpers/ScreenPanel.hpp"
#include "../../render/decorations/CHyprTitleBarDecoration.hpp"
#include "../SessionLockManager.hpp"
#include "../../protocols/SessionLock.hpp"
#include "../../protocols/LayerShell.hpp"
#include "../../protocols/XDGActivation.hpp"
#include "../../Compositor.hpp"
#include "../../desktop/view/LayerSurface.hpp"
#include "../../desktop/state/FocusState.hpp"
#include "../../config/ConfigValue.hpp"
#include "../../output/Monitor.hpp"
#include "../../state/MonitorState.hpp"
#include "../../devices/ITouch.hpp"
#include "../../event/EventBus.hpp"
#include "../SeatManager.hpp"
#include "../../protocols/core/DataDevice.hpp"
#include "debug/log/Logger.hpp"
#include "UnifiedWorkspaceSwipeGesture.hpp"

// A finger can't hit a thin border, so it also resizes from this far outside of it.
static constexpr double TOUCH_RESIZE_MARGIN = 16;
// This much of every screen edge is left to edge gestures.
static constexpr double SCREEN_EDGE = 12;

static Vector2D         touchPosition(PHLMONITOR monitor, Vector2D normalized) {
    return ScreenCorners::constrain(monitor, monitor->m_position + normalized * monitor->m_size);
}

PHLWINDOW CInputManager::touchResizeWindow(const Vector2D& pos, PHLMONITOR monitor) const {
    if (!m_foundLSToFocus.expired() && m_foundLSToFocus->m_layer > ZWLR_LAYER_SHELL_V1_LAYER_BOTTOM)
        return nullptr;

    const auto WINDOW = m_foundWindowToFocus.lock();
    if (WINDOW && (WINDOW->getWindowBoxUnified(Desktop::View::RESERVED_EXTENTS).containsPoint(pos) || WINDOW->hasPopupAt(pos)))
        return WINDOW;
    if (!monitor->logicalBox().expand(-SCREEN_EDGE).containsPoint(pos) || !monitor->logicalBoxMinusReserved().containsPoint(pos))
        return nullptr;
    return Desktop::viewState()->hitTest().windowNear(pos, TOUCH_RESIZE_MARGIN, monitor);
}

void CInputManager::onTouchDown(ITouch::SDownEvent e) {
    m_lastInputTouch      = true;
    const bool USER_PRESS = !e.device->isVirtual();
    if (USER_PRESS)
        PROTO::activation->invalidateInput();

    static auto PSWIPETOUCH  = CConfigValue<Config::INTEGER>("gestures:workspace_swipe_touch");
    static auto PGAPSOUTDATA = CConfigValue<Config::IComplexConfigValue>("general:gaps_out");
    auto* const PGAPSOUT     = sc<Config::CCssGapData*>((PGAPSOUTDATA.ptr()));
    // TODO: WORKSPACERULE.gapsOut.value_or()
    auto                 gapsOut     = *PGAPSOUT;
    static auto          PBORDERSIZE = CConfigValue<Config::INTEGER>("general:border_size");
    static auto          PSWIPEINVR  = CConfigValue<Config::INTEGER>("gestures:workspace_swipe_touch_invert");

    Event::SCallbackInfo info;
    Event::bus()->m_events.input.touch.down.emit(e, info);
    if (info.cancelled)
        return;

    auto PMONITOR = State::monitorState()->query().name(!e.device->m_boundOutput.empty() ? e.device->m_boundOutput : "").run();

    PMONITOR = PMONITOR ? PMONITOR : Desktop::focusState()->monitor();

    if (!PMONITOR)
        return;

    if (PMONITOR != Desktop::focusState()->monitor())
        Desktop::focusState()->rawMonitorFocus(PMONITOR);

    const auto TOUCH_COORDS = touchPosition(PMONITOR, e.pos);

    m_touchData.lastTouchPos = TOUCH_COORDS;

    refocus(TOUCH_COORDS);

    if (g_pSessionLockManager->forcesOpaqueLock()) {
        const auto LOCK = g_pSessionLockManager->getSessionLockSurfaceForMonitor(PMONITOR->m_id);
        if (!LOCK)
            return;
        m_touchData.touchFocusLockSurface = LOCK;
        const auto SURFACE                = LOCK->pWlrSurface.lock();
        m_touchData.touchFocusSurface     = SURFACE;

        m_heldTouches[{e.device.get(), e.touchID}] = {.monitor = PMONITOR, .pos = TOUCH_COORDS};
        g_pSeatManager->sendTouchDown(SURFACE, e.timeMs, e.touchID, TOUCH_COORDS - PMONITOR->m_position, USER_PRESS);
        return;
    }

    if (m_clickBehavior == CLICKMODE_KILL) {
        IPointer::SButtonEvent e;
        e.state = WL_POINTER_BUTTON_STATE_PRESSED;
        g_pInputManager->processMouseDownKill(e);
        return;
    }

    // Don't propagate new touches when a workspace swipe is in progress.
    if (g_pUnifiedWorkspaceSwipe->isGestureInProgress()) {
        return;
        // TODO: Don't swipe if you touched a floating window.
    }
    if (m_foundLSToFocus.expired() && CHyprTitleBarDecoration::beginContact({e.device.get(), e.touchID}, m_foundWindowToFocus.lock(), TOUCH_COORDS, e.timeMs, true, PMONITOR))
        return;

    if (*PSWIPETOUCH && (m_foundLSToFocus.expired() || m_foundLSToFocus->m_layer <= 1) && !g_pSessionLockManager->isSessionLocked()) {
        const auto   PWORKSPACE  = PMONITOR->m_activeWorkspace;
        const auto   STYLE       = PWORKSPACE->m_renderOffset->getStyle();
        const bool   VERTANIMS   = STYLE == "slidevert" || STYLE.starts_with("slidefadevert");
        const double TARGETLEFT  = ((VERTANIMS ? gapsOut.m_top : gapsOut.m_left) + *PBORDERSIZE) / (VERTANIMS ? PMONITOR->m_size.y : PMONITOR->m_size.x);
        const double TARGETRIGHT = 1 - (((VERTANIMS ? gapsOut.m_bottom : gapsOut.m_right) + *PBORDERSIZE) / (VERTANIMS ? PMONITOR->m_size.y : PMONITOR->m_size.x));
        const double POSITION    = (VERTANIMS ? e.pos.y : e.pos.x);
        if (POSITION < TARGETLEFT || POSITION > TARGETRIGHT) {
            g_pUnifiedWorkspaceSwipe->begin();
            g_pUnifiedWorkspaceSwipe->m_touchID = e.touchID;
            // Set the initial direction based on which edge you started from
            if (POSITION > 0.5)
                g_pUnifiedWorkspaceSwipe->m_initialDirection = *PSWIPEINVR ? -1 : 1;
            else
                g_pUnifiedWorkspaceSwipe->m_initialDirection = *PSWIPEINVR ? 1 : -1;
            return;
        }
    }

    if (const auto WINDOW = touchResizeWindow(TOUCH_COORDS, PMONITOR);
        WINDOW && CHyprTitleBarDecoration::beginBorderContact({e.device.get(), e.touchID}, WINDOW, TOUCH_COORDS, PMONITOR, TOUCH_RESIZE_MARGIN))
        return;

    // could have abovelock surface, thus only use lock if no ls found
    if (g_pSessionLockManager->isSessionLocked() && m_foundLSToFocus.expired()) {
        m_touchData.touchFocusLockSurface = g_pSessionLockManager->getSessionLockSurfaceForMonitor(PMONITOR->m_id);
        if (!m_touchData.touchFocusLockSurface)
            return;
        m_touchData.touchFocusSurface = m_touchData.touchFocusLockSurface->pWlrSurface;
    } else {
        if (m_foundSurfaceToFocus.expired())
            return;
        m_touchData.touchFocusLockSurface.reset();
        m_touchData.touchFocusWindow  = m_foundWindowToFocus;
        m_touchData.touchFocusSurface = m_foundSurfaceToFocus;
        m_touchData.touchFocusLS      = m_foundLSToFocus;
    }

    Vector2D local;

    if (m_touchData.touchFocusLockSurface) {
        local                          = TOUCH_COORDS - PMONITOR->m_position;
        m_touchData.touchSurfaceOrigin = TOUCH_COORDS - local;
    } else if (!m_touchData.touchFocusWindow.expired()) {
        if (m_touchData.touchFocusWindow->backend().isX11()) {
            local = m_touchData.touchFocusWindow->backend().surfaceLocalToBuffer(TOUCH_COORDS - m_touchData.touchFocusWindow->position(Desktop::View::IGeometric::GEOMETRIC_GOAL));
            m_touchData.touchSurfaceOrigin = m_touchData.touchFocusWindow->position(Desktop::View::IGeometric::GEOMETRIC_GOAL);
        } else {
            Desktop::viewState()->hitTest().windowSurfaceAt(TOUCH_COORDS, m_touchData.touchFocusWindow.lock(), local);
            m_touchData.touchSurfaceOrigin = TOUCH_COORDS - local;
        }
    } else if (!m_touchData.touchFocusLS.expired()) {
        PHLLS    foundSurf;
        Vector2D foundCoords;
        auto     surf = Desktop::viewState()->hitTest().layerPopupSurfaceAt(TOUCH_COORDS, PMONITOR, &foundCoords, &foundSurf);
        if (surf) {
            local                         = foundCoords;
            m_touchData.touchFocusSurface = surf;
        } else
            local = TOUCH_COORDS - m_touchData.touchFocusLS->m_geometry.pos();

        m_touchData.touchSurfaceOrigin = TOUCH_COORDS - local;
    } else
        return; // oops, nothing found.

    m_heldTouches[{e.device.get(), e.touchID}] = {.monitor = PMONITOR, .pos = TOUCH_COORDS};
    g_pSeatManager->sendTouchDown(m_touchData.touchFocusSurface.lock(), e.timeMs, e.touchID, local, USER_PRESS);
}

void CInputManager::onTouchUp(ITouch::SUpEvent e, const SP<ITouch>& device) {
    m_lastInputTouch = true;
    const bool HELD = m_heldTouches.erase({device.get(), e.touchID}) > 0;

    Event::SCallbackInfo info;
    Event::bus()->m_events.input.touch.up.emit(e, info);
    if (CHyprTitleBarDecoration::endContact({device.get(), e.touchID}, std::nullopt, e.timeMs, info.cancelled) || info.cancelled)
        return;

    if (g_pUnifiedWorkspaceSwipe->isGestureInProgress()) {
        // If there was a swipe from this finger, end it.
        if (e.touchID == g_pUnifiedWorkspaceSwipe->m_touchID)
            g_pUnifiedWorkspaceSwipe->end();
        return;
    }

    if (HELD && m_touchData.touchFocusSurface)
        g_pSeatManager->sendTouchUp(e.timeMs, e.touchID);
}

void CInputManager::onTouchCancel(ITouch::SCancelEvent e, const SP<ITouch>& device) {
    if (!CHyprTitleBarDecoration::endContact({device.get(), e.touchID}, std::nullopt, e.timeMs, true)) {
        m_heldTouches.clear();
        g_pSeatManager->sendTouchCancel();
    }
}

void CInputManager::onTouchMove(ITouch::SMotionEvent e, const SP<ITouch>& device) {
    m_lastInputTouch = true;

    m_lastCursorMovement.reset();

    // Cache the global touch position so listeners (in particular the dnd
    // touchMove listener emitted just below) and renderers can resolve where
    // the finger currently is in layout coordinates.
    if (const auto PMONITOR = Desktop::focusState()->monitor(); PMONITOR)
        m_touchData.lastTouchPos = touchPosition(PMONITOR, e.pos);

    Event::SCallbackInfo info;
    Event::bus()->m_events.input.touch.motion.emit(e, info);
    if (info.cancelled || CHyprTitleBarDecoration::moveTouchContact({device.get(), e.touchID}, e.pos))
        return;

    if (const auto IT = m_heldTouches.find({device.get(), e.touchID}); IT != m_heldTouches.end()) {
        if (const auto MONITOR = IT->second.monitor.lock())
            IT->second.pos = touchPosition(MONITOR, e.pos);
    }

    if (g_pUnifiedWorkspaceSwipe->isGestureInProgress()) {
        // Do nothing if this is using a different finger.
        if (e.touchID != g_pUnifiedWorkspaceSwipe->m_touchID)
            return;

        const auto  ANIMSTYLE     = g_pUnifiedWorkspaceSwipe->m_workspaceBegin->m_renderOffset->getStyle();
        const bool  VERTANIMS     = ANIMSTYLE == "slidevert" || ANIMSTYLE.starts_with("slidefadevert");
        static auto PSWIPEINVR    = CConfigValue<Config::INTEGER>("gestures:workspace_swipe_touch_invert");
        static auto PSWIPEDIST    = CConfigValue<Config::INTEGER>("gestures:workspace_swipe_distance");
        const auto  SWIPEDISTANCE = std::clamp(*PSWIPEDIST, sc<int64_t>(1LL), sc<int64_t>(UINT32_MAX));
        // Handle the workspace swipe if there is one
        if (g_pUnifiedWorkspaceSwipe->m_initialDirection == -1) {
            if (*PSWIPEINVR)
                // go from 0 to -SWIPEDISTANCE
                g_pUnifiedWorkspaceSwipe->update(SWIPEDISTANCE * ((VERTANIMS ? e.pos.y : e.pos.x) - 1));
            else
                // go from 0 to -SWIPEDISTANCE
                g_pUnifiedWorkspaceSwipe->update(SWIPEDISTANCE * (-1 * (VERTANIMS ? e.pos.y : e.pos.x)));
        } else if (*PSWIPEINVR)
            // go from 0 to SWIPEDISTANCE
            g_pUnifiedWorkspaceSwipe->update(SWIPEDISTANCE * (VERTANIMS ? e.pos.y : e.pos.x));
        else
            // go from 0 to SWIPEDISTANCE
            g_pUnifiedWorkspaceSwipe->update(SWIPEDISTANCE * (1 - (VERTANIMS ? e.pos.y : e.pos.x)));
        return;
    }
    // During a drag-and-drop session, repick the surface under the finger so
    // wl_data_device enter/leave/offer follow the touch point, the same way
    // cursor motion drives pointer focus during mouse drags. Touch events are
    // not delivered to surfaces during the drag (mouse drags work likewise).
    if (PROTO::data->dndActive()) {
        refocus(m_touchData.lastTouchPos);
        return;
    }
    // A finger that landed on nothing must not reach the surface another touch focused.
    if (!m_heldTouches.contains({device.get(), e.touchID}))
        return;
    if (m_touchData.touchFocusLockSurface) {
        const auto PMONITOR = State::monitorState()->query().id(m_touchData.touchFocusLockSurface->iMonitorID).run();
        if (!PMONITOR)
            return;
        const auto TOUCH_COORDS = touchPosition(PMONITOR, e.pos);
        const auto LOCAL        = TOUCH_COORDS - PMONITOR->m_position;
        g_pSeatManager->sendTouchMotion(e.timeMs, e.touchID, LOCAL);
    } else if (validMapped(m_touchData.touchFocusWindow)) {
        const auto PMONITOR     = m_touchData.touchFocusWindow->m_monitor.lock();
        const auto TOUCH_COORDS = touchPosition(PMONITOR, e.pos);
        auto       local        = TOUCH_COORDS - m_touchData.touchSurfaceOrigin;
        if (m_touchData.touchFocusWindow->backend().isX11())
            local = m_touchData.touchFocusWindow->backend().surfaceLocalToBuffer(local);

        g_pSeatManager->sendTouchMotion(e.timeMs, e.touchID, local);
    } else if (validMapped(m_touchData.touchFocusLS)) {
        const auto PMONITOR     = m_touchData.touchFocusLS->m_monitor.lock();
        const auto TOUCH_COORDS = touchPosition(PMONITOR, e.pos);
        const auto LOCAL        = TOUCH_COORDS - m_touchData.touchSurfaceOrigin;

        g_pSeatManager->sendTouchMotion(e.timeMs, e.touchID, LOCAL);
    }
}
