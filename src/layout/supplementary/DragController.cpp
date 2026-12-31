#include "DragController.hpp"
#include "../../desktop/view/window/WindowEffectsController.hpp"
#include "../../desktop/view/window/WindowGroupMembership.hpp"
#include "../../desktop/view/window/WindowPresentation.hpp"

#include "../LayoutManager.hpp"
#include "../space/Space.hpp"
#include "../target/WindowTarget.hpp"

#include "../../Compositor.hpp"
#include "../../managers/SeatManager.hpp"
#include "../../pointer/PointerManager.hpp"
#include "../../pointer/cursor/CursorShapeOverrideController.hpp"
#include "../../managers/fullscreen/FullscreenController.hpp"
#include "../../desktop/state/FocusState.hpp"
#include "../../desktop/state/WindowState.hpp"
#include "../../desktop/view/Group.hpp"
#include "../../render/Renderer.hpp"
#include "../../state/MonitorState.hpp"
#include "../../protocols/core/Compositor.hpp"

#include <hyprutils/utils/ScopeGuard.hpp>
#include <string_view>

using namespace Layout;
using namespace Layout::Supplementary;

static PHLWINDOWREF s_maximizedRestoreWindow;

static bool         isResizeMode(eMouseBindMode mode) {
    return mode == MBIND_RESIZE || mode == MBIND_RESIZE_FORCE_RATIO || mode == MBIND_RESIZE_BLOCK_RATIO;
}

static std::string_view cursorForResizeEdge(eRectCorner edge) {
    if (edgeTop(edge) && edgeLeft(edge))
        return "nw-resize";
    if (edgeTop(edge) && edgeRight(edge))
        return "ne-resize";
    if (edgeBottom(edge) && edgeRight(edge))
        return "se-resize";
    if (edgeBottom(edge) && edgeLeft(edge))
        return "sw-resize";
    if (edgeTop(edge))
        return "n-resize";
    if (edgeBottom(edge))
        return "s-resize";
    if (edgeLeft(edge))
        return "w-resize";
    if (edgeRight(edge))
        return "e-resize";

    return "se-resize";
}

static void setClientResizingState(SP<ITarget> target, bool resizing) {
    if (!target || !target->window())
        return;

    target->window()->backend().setResizing(resizing);
}

static bool showsCommittedSize(const SP<ITarget>& target) {
    const auto WINDOW = target ? target->window() : nullptr;
    return validMapped(WINDOW) && !WINDOW->backend().isX11() && target->floating() && !Fullscreen::controller()->isFullscreen(WINDOW);
}

static std::optional<Vector2D> committedSize(const PHLWINDOW& window) {
    const auto SURFACE = window->backend().surface();
    if (!SURFACE || !SURFACE->m_current.texture)
        return std::nullopt;

    const auto BOX = window->backend().clientToLogical(window->backend().geometry().box, window->m_monitor.lock());
    if (BOX.w < 1 || BOX.h < 1)
        return std::nullopt;

    return BOX.size();
}

static CBox anchoredBox(const CBox& requested, const Vector2D& size, eRectCorner corner) {
    CBox box = {edgeLeft(corner) ? requested.x + requested.w - size.x : requested.x, edgeTop(corner) ? requested.y + requested.h - size.y : requested.y, size.x, size.y};
    return box.round();
}

bool CDragStateController::showCommittedSize(const SP<ITarget>& target) {
    const auto SIZE = committedSize(target->window());
    if (!SIZE)
        return false;

    const auto BOX = anchoredBox(m_committedResize.requested, *SIZE, m_committedResize.corner);
    if (BOX == target->position())
        return false;

    target->setPositionGlobal(BOX, TARGET_UPDATE_NO_CLIENT_CONFIGURE);
    target->warpPositionSize();
    m_committedResize.shown = target->position();
    return true;
}

void CDragStateController::finishCommittedResize() {
    const auto TARGET = m_committedResize.target.lock();
    const auto SHOWN  = m_committedResize.shown;
    const auto BOX    = m_committedResize.requested;
    m_committedResize = {};

    if (TARGET && showsCommittedSize(TARGET) && TARGET->position() == SHOWN && BOX != SHOWN) {
        TARGET->setPositionGlobal(BOX, TARGET_UPDATE_NO_CLIENT_CONFIGURE);
        TARGET->warpPositionSize();
    }
}

std::optional<CBox> CDragStateController::committedResizeRequest(const ITarget* target) const {
    const auto TARGET = m_committedResize.target.lock();
    if (!TARGET || TARGET.get() != target || TARGET->position().size() != m_committedResize.shown.size())
        return std::nullopt;

    return m_committedResize.requested;
}

void CDragStateController::onWindowCommit(PHLWINDOW window) {
    const auto TARGET = m_committedResize.target.lock();
    if (!TARGET || TARGET->window() != window)
        return;

    if (!showsCommittedSize(TARGET) || TARGET->position().size() != m_committedResize.shown.size()) {
        m_committedResize = {};
        return;
    }

    if (const auto MOVED = TARGET->position().pos() - m_committedResize.shown.pos(); MOVED != Vector2D{}) {
        m_committedResize.requested.translate(MOVED);
        m_committedResize.shown.translate(MOVED);
    }

    showCommittedSize(TARGET);

    const auto CONFIGURED = window->backend().logicalToClient(m_committedResize.requested, window->m_monitor.lock()).size();
    if (m_target.lock() != TARGET && window->backend().reportedSize() == CONFIGURED)
        m_committedResize = {};
}

SP<ITarget> CDragStateController::target() const {
    return m_target.lock();
}

bool CDragStateController::affects(const PHLWINDOW& window) const {
    const auto DRAGGED = m_target.lock();
    const auto TARGET  = window->layoutTarget();

    if (!DRAGGED || !TARGET)
        return false;

    // resizing a tile by hand also resizes its neighbours
    return DRAGGED == TARGET || (isResizeMode(m_dragMode) && !DRAGGED->floating() && !TARGET->floating() && DRAGGED->workspace() == TARGET->workspace());
}

eMouseBindMode CDragStateController::mode() const {
    return m_dragMode;
}

bool CDragStateController::wasDraggingWindow() const {
    return m_wasDraggingWindow;
}

bool CDragStateController::dragThresholdReached() const {
    return m_dragThresholdReached;
}

void CDragStateController::resetDragThresholdReached() {
    m_dragThresholdReached = false;
}

bool CDragStateController::draggingTiled() const {
    return m_draggingTiled;
}

bool CDragStateController::exclusiveDeviceGrab() const {
    return m_exclusiveDeviceGrab && !m_target.expired();
}

bool CDragStateController::updateDragWindow() {
    const auto  DRAGGINGTARGET = m_target.lock();
    const bool  WAS_FULLSCREEN = DRAGGINGTARGET->window() ? Fullscreen::controller()->isFullscreen(DRAGGINGTARGET->window()) : false;
    static auto PDRAGCENTER    = CConfigValue<Config::BOOL>("binds:drag_center_window");

    // geometry before we un-fullscreen / untile, needed to map the grab point onto the new window
    const CBox PRE_DRAG_BOX = DRAGGINGTARGET->position();

    // places the window under the cursor after its geometry changed. Without drag_center_window, the
    // grab point keeps its relative position: grabbing 80% across the fullscreen surface leaves the
    // cursor 80% across the restored window
    const auto MAPDRAGHOTSPOT = [this](const SP<ITarget>& target, const CBox& oldBox) {
        const auto MOUSECOORDS = m_grabPosition.value_or(g_pInputManager->getMouseCoordsInternal());
        const auto NEWSIZE     = target->position().size();
        const auto OLDSIZE     = oldBox.size();

        if (*PDRAGCENTER)
            m_dragHotspot = NEWSIZE / 2.F;
        else {
            const Vector2D REL = {OLDSIZE.x > 0 ? (MOUSECOORDS.x - oldBox.pos().x) / OLDSIZE.x : 0.5, OLDSIZE.y > 0 ? (MOUSECOORDS.y - oldBox.pos().y) / OLDSIZE.y : 0.5};

            m_dragHotspot = REL.clamp(Vector2D{0.F, 0.F}, Vector2D{1.F, 1.F}) * NEWSIZE;
        }

        target->setPositionGlobal(CBox{MOUSECOORDS - m_dragHotspot, NEWSIZE});
    };

    if (m_dragThresholdReached) {
        if (WAS_FULLSCREEN) {
            LOG(Log::DEBUG, "Dragging a fullscreen window");
            if (m_dragMode == MBIND_MOVE && DRAGGINGTARGET->floating() &&
                Fullscreen::controller()->getFullscreenModes(DRAGGINGTARGET->window()).internal == Fullscreen::FSMODE_MAXIMIZED)
                s_maximizedRestoreWindow = DRAGGINGTARGET->window();
            Fullscreen::controller()->setFullscreenMode(DRAGGINGTARGET->window(), Fullscreen::FSMODE_NONE);
        }

        const auto PWORKSPACE     = DRAGGINGTARGET->workspace();
        const auto DRAGGINGWINDOW = DRAGGINGTARGET->window();

        if (Fullscreen::controller()->hasFullscreen(PWORKSPACE) && (!DRAGGINGTARGET->floating() || !DRAGGINGWINDOW->isAllowedOverFullscreen())) {
            LOG(Log::DEBUG, "Rejecting drag on a fullscreen workspace. (window under fullscreen)");
            dragEnd();
            return true;
        }
    }

    m_draggingTiled                   = false;
    m_draggingWindowOriginalFloatSize = DRAGGINGTARGET->lastFloatingSize();

    if (WAS_FULLSCREEN && DRAGGINGTARGET->floating() && m_dragThresholdReached) {
        MAPDRAGHOTSPOT(DRAGGINGTARGET, PRE_DRAG_BOX);
    } else if (!DRAGGINGTARGET->floating() && m_dragMode == MBIND_MOVE) {
        Vector2D MINSIZE = DRAGGINGTARGET->minSize().value_or(Vector2D{MIN_WINDOW_SIZE, MIN_WINDOW_SIZE});
        DRAGGINGTARGET->rememberFloatingSize((DRAGGINGTARGET->position().size() * 0.8489).clamp(MINSIZE, Vector2D{}).floor());

        if (m_dragThresholdReached) {
            g_layoutManager->changeFloatingMode(DRAGGINGTARGET);
            m_draggingTiled = true;

            MAPDRAGHOTSPOT(DRAGGINGTARGET, PRE_DRAG_BOX);
        }
    }

    const auto DRAG_ORIGINAL_BOX = DRAGGINGTARGET->position();

    m_beginDragXY              = m_grabPosition.value_or(g_pInputManager->getMouseCoordsInternal());
    m_beginDragUntransformedXY = Pointer::mgr()->untransformedPosition();
    m_beginDragPositionXY      = DRAG_ORIGINAL_BOX.pos();
    m_beginDragSizeXY          = DRAG_ORIGINAL_BOX.size();
    m_lastDragXY               = m_beginDragXY;
    m_dragHotspot              = m_beginDragXY - m_beginDragPositionXY;

    return false;
}

void CDragStateController::dragBegin(SP<ITarget> target, eMouseBindMode mode, std::optional<eRectCorner> forcedEdge, bool exclusiveDeviceGrab,
                                     std::optional<Vector2D> grabPosition) {
    s_maximizedRestoreWindow.reset();
    if (m_committedResize.target.lock() != target || !isResizeMode(mode))
        finishCommittedResize();

    m_grabPosition        = grabPosition;
    m_target              = target;
    m_dragStartMonitor    = target && target->window() ? target->window()->m_monitor : PHLMONITORREF{};
    m_dragMode            = mode;
    m_draggingTiled       = false;
    m_forcedGrabbedCorner = forcedEdge;
    m_exclusiveDeviceGrab = exclusiveDeviceGrab;
    m_grabbedCorner       = CORNER_NONE;

    const auto  DRAGGINGTARGET = m_target.lock();
    static auto PDRAGTHRESHOLD = CConfigValue<Config::INTEGER>("binds:drag_threshold");

    m_mouseMoveEventCount = 1;
    m_beginDragSizeXY     = Vector2D();

    // Window will be floating. Let's check if it's valid. It should be, but I don't like crashing.
    if (!validMapped(DRAGGINGTARGET->window())) {
        LOG(Log::ERR, "Dragging attempted on an invalid window (not mapped)");
        dragEnd();
        return;
    }

    if (!DRAGGINGTARGET->workspace()) {
        LOG(Log::ERR, "Dragging attempted on an invalid window (no workspace)");
        dragEnd();
        return;
    }

    // A title bar supplies a grab position after already crossing the drag threshold.
    m_dragThresholdReached = m_grabPosition.has_value() || *PDRAGTHRESHOLD <= 0;
    if (updateDragWindow())
        return;

    // get the grab corner
    static auto RESIZECORNER = CConfigValue<Config::INTEGER>("general:resize_corner");
    if (m_forcedGrabbedCorner && *m_forcedGrabbedCorner != CORNER_NONE) {
        m_grabbedCorner = *m_forcedGrabbedCorner;
        Pointer::Cursor::overrideController->setOverride(std::string{cursorForResizeEdge(m_grabbedCorner)}, Pointer::Cursor::CURSOR_OVERRIDE_SPECIAL_ACTION);
    } else if (*RESIZECORNER != 0 && *RESIZECORNER <= 4 && DRAGGINGTARGET->floating()) {
        switch (*RESIZECORNER) {
            case 1:
                m_grabbedCorner = CORNER_TOPLEFT;
                Pointer::Cursor::overrideController->setOverride("nw-resize", Pointer::Cursor::CURSOR_OVERRIDE_SPECIAL_ACTION);
                break;
            case 2:
                m_grabbedCorner = CORNER_TOPRIGHT;
                Pointer::Cursor::overrideController->setOverride("ne-resize", Pointer::Cursor::CURSOR_OVERRIDE_SPECIAL_ACTION);
                break;
            case 3:
                m_grabbedCorner = CORNER_BOTTOMRIGHT;
                Pointer::Cursor::overrideController->setOverride("se-resize", Pointer::Cursor::CURSOR_OVERRIDE_SPECIAL_ACTION);
                break;
            case 4:
                m_grabbedCorner = CORNER_BOTTOMLEFT;
                Pointer::Cursor::overrideController->setOverride("sw-resize", Pointer::Cursor::CURSOR_OVERRIDE_SPECIAL_ACTION);
                break;
        }
    } else if (m_beginDragXY.x < m_beginDragPositionXY.x + m_beginDragSizeXY.x / 2.F) {
        if (m_beginDragXY.y < m_beginDragPositionXY.y + m_beginDragSizeXY.y / 2.F) {
            m_grabbedCorner = CORNER_TOPLEFT;
            Pointer::Cursor::overrideController->setOverride("nw-resize", Pointer::Cursor::CURSOR_OVERRIDE_SPECIAL_ACTION);
        } else {
            m_grabbedCorner = CORNER_BOTTOMLEFT;
            Pointer::Cursor::overrideController->setOverride("sw-resize", Pointer::Cursor::CURSOR_OVERRIDE_SPECIAL_ACTION);
        }
    } else {
        if (m_beginDragXY.y < m_beginDragPositionXY.y + m_beginDragSizeXY.y / 2.F) {
            m_grabbedCorner = CORNER_TOPRIGHT;
            Pointer::Cursor::overrideController->setOverride("ne-resize", Pointer::Cursor::CURSOR_OVERRIDE_SPECIAL_ACTION);
        } else {
            m_grabbedCorner = CORNER_BOTTOMRIGHT;
            Pointer::Cursor::overrideController->setOverride("se-resize", Pointer::Cursor::CURSOR_OVERRIDE_SPECIAL_ACTION);
        }
    }

    if (!isResizeMode(m_dragMode))
        Pointer::Cursor::overrideController->setOverride("grabbing", Pointer::Cursor::CURSOR_OVERRIDE_SPECIAL_ACTION);

    if (m_exclusiveDeviceGrab)
        g_pSeatManager->setPointerFocus(nullptr, {});

    DRAGGINGTARGET->damageEntire();

    Keybinds::mgr()->shadowBinds();

    if (DRAGGINGTARGET->window()) {
        Desktop::focusState()->rawWindowFocus(DRAGGINGTARGET->window(), Desktop::FOCUS_REASON_DESKTOP_STATE_CHANGE);
        Desktop::windowState()->raise(DRAGGINGTARGET->window());
    }

    if (isResizeMode(m_dragMode))
        setClientResizingState(DRAGGINGTARGET, true);
}
bool CDragStateController::dragEnd() {
    s_maximizedRestoreWindow.reset();
    auto draggingTarget = m_target.lock();

    if (!draggingTarget)
        return false;

    Hyprutils::Utils::CScopeGuard notifyEnded([this] { m_events.ended.emit(); });

    m_mouseMoveEventCount = 1;

    if (!validMapped(draggingTarget->window())) {
        if (draggingTarget->window()) {
            Pointer::Cursor::overrideController->unsetOverride(Pointer::Cursor::CURSOR_OVERRIDE_SPECIAL_ACTION);
            m_target.reset();
        }
        m_dragMode            = MBIND_INVALID;
        m_exclusiveDeviceGrab = false;
        m_forcedGrabbedCorner.reset();
        return true;
    }

    Pointer::Cursor::overrideController->unsetOverride(Pointer::Cursor::CURSOR_OVERRIDE_SPECIAL_ACTION);
    m_target.reset();
    m_wasDraggingWindow = true;

    if (m_dragMode == MBIND_MOVE && draggingTarget->window()) {
        draggingTarget->damageEntire();

        const auto DRAGGING_WINDOW = draggingTarget->window();

        const auto MOUSECOORDS = m_grabPosition ? m_lastDragXY : g_pInputManager->getMouseCoordsInternal();
        PHLWINDOW  pWindow =
            Desktop::viewState()->hitTest().windowAt(MOUSECOORDS, Desktop::View::RESERVED_EXTENTS | Desktop::View::INPUT_EXTENTS | Desktop::View::ALLOW_FLOATING, DRAGGING_WINDOW);

        if (pWindow) {
            if (pWindow->presentation().checkInputOnDecorations(INPUT_TYPE_DRAG_END, MOUSECOORDS, DRAGGING_WINDOW)) {
                m_wasDraggingWindow   = false;
                m_dragMode            = MBIND_INVALID;
                m_exclusiveDeviceGrab = false;
                m_forcedGrabbedCorner.reset();
                return true;
            }

            const bool  FLOATEDINTOTILED = !pWindow->isFloating() && !m_draggingTiled;
            static auto PDRAGINTOGROUP   = CConfigValue<Config::INTEGER>("group:drag_into_group");

            if (pWindow->grouping().group() && DRAGGING_WINDOW->grouping().canBeGroupedInto(pWindow->grouping().group()) && *PDRAGINTOGROUP == 1 && !FLOATEDINTOTILED) {
                pWindow->grouping().group()->add(DRAGGING_WINDOW);
                // fix the draggingTarget, now it's DRAGGING_WINDOW
                draggingTarget = DRAGGING_WINDOW->windowTarget();
            }
        }
    }

    if (const auto W = draggingTarget->window(); W) {
        W->effects().resetMotionBlur();
        W->presentation().clearFloatingOffset();
    }

    if (m_draggingTiled) {
        // make sure to check if we are floating because drag into group could make us tiled already
        if (draggingTarget->floating())
            g_layoutManager->changeFloatingMode(draggingTarget);

        draggingTarget->rememberFloatingSize(m_draggingWindowOriginalFloatSize);
    }

    draggingTarget->damageEntire();

    const bool SHOWS_COMMITTED = m_committedResize.target.lock() == draggingTarget && showsCommittedSize(draggingTarget);
    auto       geometry        = SHOWS_COMMITTED ? m_committedResize.requested : draggingTarget->position();
    const auto WINDOW          = draggingTarget->window();
    const auto MONITOR         = WINDOW->m_monitor.lock();

    if (m_dragMode == MBIND_MOVE && draggingTarget->floating() && MONITOR && MONITOR != m_dragStartMonitor) {
        // A window can fit the new output's work area and still extend below it at the drop position.
        const auto AREA     = draggingTarget->space()->workArea(true);
        const bool MUST_FIT = geometry.w > AREA.w || geometry.h > AREA.h || WINDOW->backend().metadata().appID == "dev.enzim.Settings";
        if (AREA.w > 0 && AREA.h > 0 && MUST_FIT) {
            geometry.w = std::min(geometry.w, AREA.w);
            geometry.h = std::min(geometry.h, AREA.h);
            geometry.x = std::clamp(geometry.x, AREA.x, AREA.x + AREA.w - geometry.w);
            geometry.y = std::clamp(geometry.y, AREA.y, AREA.y + AREA.h - geometry.h);
        }
    }

    g_layoutManager->setTargetGeom(geometry, draggingTarget);

    if (SHOWS_COMMITTED) {
        m_committedResize.requested = draggingTarget->position();
        m_committedResize.shown     = draggingTarget->position();
        showCommittedSize(draggingTarget);

        if (WINDOW->backend().reportedSize() == WINDOW->backend().logicalToClient(m_committedResize.requested, WINDOW->m_monitor.lock()).size())
            m_committedResize = {};
    } else if (m_committedResize.target.lock() == draggingTarget)
        m_committedResize = {};

    Desktop::focusState()->fullWindowFocus(draggingTarget->window(), Desktop::FOCUS_REASON_DESKTOP_STATE_CHANGE);

    m_wasDraggingWindow = false;
    if (isResizeMode(m_dragMode))
        setClientResizingState(draggingTarget, false);

    m_dragMode            = MBIND_INVALID;
    m_exclusiveDeviceGrab = false;
    m_draggingTiled       = false;
    m_forcedGrabbedCorner.reset();
    return true;
}

void CDragStateController::mouseMove(const Vector2D& mousePos) {
    if (m_target.expired())
        return;

    const auto  DRAGGINGTARGET = m_target.lock();
    static auto PDRAGTHRESHOLD = CConfigValue<Config::INTEGER>("binds:drag_threshold");

    // Window invalid or drag begin size 0,0 meaning we rejected it.
    if ((!validMapped(DRAGGINGTARGET->window()) || m_beginDragSizeXY == Vector2D())) {
        dragEnd();
        return;
    }

    // Yoink dragged window here instead if using drag_threshold and it has been reached
    if (*PDRAGTHRESHOLD > 0 && !m_dragThresholdReached) {
        if ((m_beginDragUntransformedXY.distanceSq(Pointer::mgr()->untransformedPosition()) <= std::pow(*PDRAGTHRESHOLD, 2) && m_beginDragXY == m_lastDragXY))
            return;
        m_dragThresholdReached = true;
        if (updateDragWindow())
            return;
        m_events.motion.emit();
    }

    static auto TIMER = std::chrono::high_resolution_clock::now(), MSTIMER = TIMER;

    const auto  DELTA     = Vector2D(mousePos.x - m_beginDragXY.x, mousePos.y - m_beginDragXY.y);
    const auto  TICKDELTA = Vector2D(mousePos.x - m_lastDragXY.x, mousePos.y - m_lastDragXY.y);

    static auto SNAPENABLED = CConfigValue<Config::INTEGER>("general:snap:enabled");

    const auto  TIMERDELTA    = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::high_resolution_clock::now() - TIMER).count();
    const auto  MSDELTA       = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::high_resolution_clock::now() - MSTIMER).count();
    const auto  MSMONITOR     = 1000.0 / (g_pHyprRenderer->m_mostHzMonitor ? g_pHyprRenderer->m_mostHzMonitor->m_refreshRate : 60.0);
    static int  totalMs       = 0;
    bool        canSkipUpdate = true;

    MSTIMER = std::chrono::high_resolution_clock::now();

    if (m_mouseMoveEventCount == 1)
        totalMs = 0;

    if (MSMONITOR > 16.0) {
        totalMs += MSDELTA < MSMONITOR ? MSDELTA : std::round(totalMs * 1.0 / m_mouseMoveEventCount);
        m_mouseMoveEventCount += 1;

        // check if time-window is enough to skip update on 60hz monitor
        canSkipUpdate = std::clamp(MSMONITOR - TIMERDELTA, 0.0, MSMONITOR) > totalMs * 1.0 / m_mouseMoveEventCount;
    }

    if ((abs(TICKDELTA.x) < 1.f && abs(TICKDELTA.y) < 1.f) || (TIMERDELTA < MSMONITOR && canSkipUpdate && (m_dragMode != MBIND_MOVE)))
        return;

    TIMER = std::chrono::high_resolution_clock::now();

    m_lastDragXY = mousePos;

    DRAGGINGTARGET->damageEntire();

    const auto MOTIONWINDOW = DRAGGINGTARGET->window();
    const bool TRACKMOTION  = validMapped(MOTIONWINDOW);
    CBox       previousFull;

    if (TRACKMOTION)
        previousFull = MOTIONWINDOW->getFullWindowBoundingBox();

    if (m_dragMode == MBIND_MOVE) {

        Vector2D newPos  = mousePos - m_dragHotspot;
        Vector2D newSize = DRAGGINGTARGET->position().size();

        if (*SNAPENABLED && !m_draggingTiled)
            g_layoutManager->performSnap(newPos, newSize, DRAGGINGTARGET, MBIND_MOVE, -1, m_beginDragSizeXY);

        newPos = newPos.round();

        DRAGGINGTARGET->setPositionGlobal({newPos, newSize});
        const auto RESTORE = s_maximizedRestoreWindow.lock();
        if (RESTORE && RESTORE == DRAGGINGTARGET->window() && RESTORE->sizeAnimation()->isBeingAnimated()) {
            const auto GOALSIZE = RESTORE->sizeAnimation()->goal();
            const auto CURRENT  = RESTORE->sizeAnimation()->value();
            if (GOALSIZE.x > 0 && GOALSIZE.y > 0) {
                const auto FRACTION = Vector2D{m_dragHotspot.x / GOALSIZE.x, m_dragHotspot.y / GOALSIZE.y}.clamp(Vector2D{0.F, 0.F}, Vector2D{1.F, 1.F});
                RESTORE->positionAnimation()->setValue(mousePos - FRACTION * CURRENT);
            } else
                DRAGGINGTARGET->warpPositionSize();
        } else {
            DRAGGINGTARGET->warpPositionSize();
        }
    } else if (isResizeMode(m_dragMode)) {
        if (DRAGGINGTARGET->floating()) {

            Vector2D MINSIZE = DRAGGINGTARGET->minSize().value_or(Vector2D{MIN_WINDOW_SIZE, MIN_WINDOW_SIZE});
            Vector2D MAXSIZE = DRAGGINGTARGET->maxSize().value_or(Math::VECTOR2D_MAX);

            Vector2D newSize = m_beginDragSizeXY;
            Vector2D newPos  = m_beginDragPositionXY;

            if (edgeRight(m_grabbedCorner))
                newSize.x += DELTA.x;
            else if (edgeLeft(m_grabbedCorner))
                newSize.x -= DELTA.x;

            if (edgeBottom(m_grabbedCorner))
                newSize.y += DELTA.y;
            else if (edgeTop(m_grabbedCorner))
                newSize.y -= DELTA.y;

            eMouseBindMode mode = m_dragMode;
            if (DRAGGINGTARGET->window() && DRAGGINGTARGET->window()->m_ruleApplicator->keepAspectRatio().valueOrDefault() && mode != MBIND_RESIZE_BLOCK_RATIO)
                mode = MBIND_RESIZE_FORCE_RATIO;

            if (m_beginDragSizeXY.x >= 1 && m_beginDragSizeXY.y >= 1 && mode == MBIND_RESIZE_FORCE_RATIO) {

                const float RATIO = m_beginDragSizeXY.y / m_beginDragSizeXY.x;

                if (MINSIZE.x * RATIO > MINSIZE.y)
                    MINSIZE = Vector2D(MINSIZE.x, MINSIZE.x * RATIO);
                else
                    MINSIZE = Vector2D(MINSIZE.y / RATIO, MINSIZE.y);

                if (MAXSIZE.x * RATIO < MAXSIZE.y)
                    MAXSIZE = Vector2D(MAXSIZE.x, MAXSIZE.x * RATIO);
                else
                    MAXSIZE = Vector2D(MAXSIZE.y / RATIO, MAXSIZE.y);

                if (newSize.x * RATIO > newSize.y)
                    newSize = Vector2D(newSize.x, newSize.x * RATIO);
                else
                    newSize = Vector2D(newSize.y / RATIO, newSize.y);
            }

            newSize = newSize.clamp(MINSIZE, MAXSIZE);

            if (edgeLeft(m_grabbedCorner))
                newPos.x += (m_beginDragSizeXY - newSize).x;
            if (edgeTop(m_grabbedCorner))
                newPos.y += (m_beginDragSizeXY - newSize).y;

            if (*SNAPENABLED) {
                g_layoutManager->performSnap(newPos, newSize, DRAGGINGTARGET, mode, m_grabbedCorner, m_beginDragSizeXY);
                newSize = newSize.clamp(MINSIZE, MAXSIZE);
            }

            CBox wb = {newPos, newSize};
            wb.round();

            if (showsCommittedSize(DRAGGINGTARGET)) {
                if (m_committedResize.target.lock() != DRAGGINGTARGET) {
                    finishCommittedResize();
                    m_committedResize.target = DRAGGINGTARGET;
                    m_committedResize.shown  = DRAGGINGTARGET->position();
                }

                m_committedResize.requested = wb;
                m_committedResize.corner    = m_grabbedCorner;

                const auto WINDOW = DRAGGINGTARGET->window();
                WINDOW->backend().configure(wb, WINDOW->m_monitor.lock());
                // A client that has already drawn this size gets no new commit.
                showCommittedSize(DRAGGINGTARGET);
            } else {
                DRAGGINGTARGET->setPositionGlobal(wb);
                DRAGGINGTARGET->warpPositionSize();
            }
        } else {
            auto movement = TICKDELTA;
            if (!m_exclusiveDeviceGrab && m_forcedGrabbedCorner) {
                if (m_grabbedCorner == CORNER_LEFT || m_grabbedCorner == CORNER_RIGHT)
                    movement.y = 0;
                else if (m_grabbedCorner == CORNER_TOP || m_grabbedCorner == CORNER_BOTTOM)
                    movement.x = 0;
            }
            g_layoutManager->resizeTarget(movement, DRAGGINGTARGET, m_grabbedCorner);
            DRAGGINGTARGET->warpPositionSize();
        }
    }

    if (TRACKMOTION)
        MOTIONWINDOW->effects().onPositionUpdate(previousFull, MOTIONWINDOW->getFullWindowBoundingBox(), Desktop::View::WINDOW_UPDATE_MOUSE);

    // get middle point
    Vector2D middle = DRAGGINGTARGET->position().middle();

    // and check its monitor
    const auto PMONITOR = State::monitorState()->query().vec(middle).run();

    if (PMONITOR && PMONITOR->m_activeWorkspace && DRAGGINGTARGET->floating() /* If we're resizing a tiled target, don't do this */) {
        const auto WS = PMONITOR->m_activeSpecialWorkspace ? PMONITOR->m_activeSpecialWorkspace : PMONITOR->m_activeWorkspace;
        DRAGGINGTARGET->assignToSpace(WS->space());
    }

    DRAGGINGTARGET->damageEntire();
    m_events.motion.emit();
}
