#include "state/workspace/Resolver.hpp"
#include <unistd.h>
#include <src/includes.hpp>
#include <sstream>
#include <any>
#include <cmath>
#include <vector>

#define private public
#include <src/managers/input/InputManager.hpp>
#include <src/pointer/PointerManager.hpp>
#include <src/pointer/PointerController.hpp>
#include <src/managers/SeatManager.hpp>
#include <src/managers/SessionLockManager.hpp>
#include <src/managers/input/trackpad/TrackpadGestures.hpp>
#include <src/output/Monitor.hpp>
#include <src/desktop/rule/windowRule/WindowRuleEffectContainer.hpp>
#include <src/desktop/rule/layerRule/LayerRuleEffectContainer.hpp>
#include <src/desktop/rule/windowRule/WindowRuleApplicator.hpp>
#include <src/desktop/view/LayerSurface.hpp>
#include <src/desktop/view/window/WindowFullscreenPolicy.hpp>
#include <src/desktop/view/window/WindowPresentation.hpp>
#include <src/desktop/state/ViewState.hpp>
#include <src/desktop/state/WindowState.hpp>
#include <src/workspace/HLWorkspace.hpp>
#include <src/layout/target/Target.hpp>
#include <src/keybinds/Key.hpp>
#include <src/Compositor.hpp>
#include <src/managers/eventLoop/EventLoopManager.hpp>
#include <src/render/Renderer.hpp>
#include <src/desktop/state/FocusState.hpp>
#include <src/state/MonitorState.hpp>
#include <src/state/workspace/State.hpp>
#include <src/layout/LayoutManager.hpp>
#include <src/event/EventBus.hpp>
#include <src/layout/supplementary/DragController.hpp>
#include <src/managers/fullscreen/FullscreenController.hpp>
#undef private

#include <hyprutils/utils/ScopeGuard.hpp>
#include <hyprutils/string/Numeric.hpp>
#include <hyprutils/string/VarList.hpp>
using namespace Hyprutils::Utils;
using namespace Hyprutils::String;

extern "C" {
#include <lua.h>
#include <lauxlib.h>
}

#include "globals.hpp"

// Do NOT change this function.
APICALL EXPORT std::string PLUGIN_API_VERSION() {
    return HYPRLAND_API_VERSION;
}

static SDispatchResult test(std::string in) {
    return {.success = true};
}

// Trigger a snap move event for the active window
static SDispatchResult snapMove(std::string in) {
    const auto PLASTWINDOW = Desktop::focusState()->window();
    if (!PLASTWINDOW->isFloating())
        return {.success = false, .error = "Window must be floating"};

    Vector2D pos  = PLASTWINDOW->position(Desktop::View::IGeometric::GEOMETRIC_GOAL);
    Vector2D size = PLASTWINDOW->size(Desktop::View::IGeometric::GEOMETRIC_GOAL);

    g_layoutManager->performSnap(pos, size, PLASTWINDOW->layoutTarget(), MBIND_MOVE, -1, size);

    PLASTWINDOW->layoutTarget()->setPositionGlobal(CBox{pos, size});

    return {};
}

static PHLWINDOW windowByClass(const std::string& cls) {
    for (const auto& window : Desktop::windowState()->windows()) {
        if (window->metadata().appID() == cls)
            return window;
    }

    return nullptr;
}

static SDispatchResult expectWindowAtWorkspace(const std::string& workspaceSelector, const Vector2D& pos, const std::string& expectedClass, const std::string& ignoreClass) {
    const auto WORKSPACE = State::Workspace::state()->find(State::Workspace::resolver()->getWorkspaceTargetFromString(workspaceSelector));
    if (!WORKSPACE)
        return {.success = false, .error = std::format("No workspace matching '{}'", workspaceSelector)};

    const auto IGNORE = ignoreClass.empty() ? nullptr : windowByClass(ignoreClass);
    if (!ignoreClass.empty() && !IGNORE)
        return {.success = false, .error = std::format("No window with class '{}' to ignore", ignoreClass)};

    const auto WINDOW =
        Desktop::viewState()->hitTest().windowAtWorkspace(pos, WORKSPACE, Desktop::View::RESERVED_EXTENTS | Desktop::View::INPUT_EXTENTS | Desktop::View::ALLOW_FLOATING, IGNORE);

    if (!WINDOW)
        return {.success = false, .error = std::format("Expected window '{}', got no window", expectedClass)};
    if (WINDOW->metadata().appID() != expectedClass)
        return {.success = false, .error = std::format("Expected window '{}', got '{}'", expectedClass, WINDOW->metadata().appID())};

    return {};
}

static SDispatchResult expectWorkspaceRenameEvent(const std::string& workspaceSelector, const std::string& name) {
    const auto WORKSPACE = State::Workspace::state()->find(State::Workspace::resolver()->getWorkspaceTargetFromString(workspaceSelector));
    if (!WORKSPACE)
        return {.success = false, .error = std::format("No workspace matching '{}'", workspaceSelector)};

    size_t          eventCount = 0;
    PHLWORKSPACEREF eventWorkspace;
    std::string     eventName;
    const auto      LISTENER = Event::bus()->m_events.workspace.renamed.listen([&](PHLWORKSPACEREF workspace) {
        ++eventCount;
        eventWorkspace = workspace;
        if (const auto WORKSPACE = workspace.lock())
            eventName = WORKSPACE->m_name;
    });

    WORKSPACE->rename(name);

    if (eventCount != 1)
        return {.success = false, .error = std::format("Expected one workspace rename event, got {}", eventCount)};
    if (eventWorkspace.lock() != WORKSPACE)
        return {.success = false, .error = "Workspace rename event carried the wrong workspace"};
    if (eventName != name)
        return {.success = false, .error = std::format("Workspace rename event observed name '{}', expected '{}'", eventName, name)};

    return {};
}

static SDispatchResult testDragLifecycle(const std::string& cls) {
    const auto WINDOW = windowByClass(cls);
    if (!WINDOW)
        return {.success = false, .error = std::format("No window with class '{}'", cls)};

    const auto TARGET = WINDOW->layoutTarget();
    if (!TARGET)
        return {.success = false, .error = "Window has no layout target"};

    const auto& CONTROLLER = g_layoutManager->dragController();
    if (CONTROLLER->target())
        return {.success = false, .error = "A drag is already active"};

    std::vector<std::string> events;
    bool                     motionHadTarget = false;
    bool                     endedWasReset   = false;
    const auto               MOTION_LISTENER = CONTROLLER->m_events.motion.listen([&] {
        events.emplace_back("motion");
        motionHadTarget = !!CONTROLLER->target();
    });
    const auto               ENDED_LISTENER  = CONTROLLER->m_events.ended.listen([&] {
        events.emplace_back("ended");
        endedWasReset = !CONTROLLER->target() && CONTROLLER->mode() == MBIND_INVALID;
    });

    const auto               START = TARGET->position().middle();
    Pointer::pointerController()->warpTo(START, true);
    g_layoutManager->beginDragTarget(TARGET, MBIND_MOVE);
    g_layoutManager->moveMouse(START + Vector2D{100, 100});
    const bool ENDED       = g_layoutManager->endDragTarget();
    const bool ENDED_AGAIN = g_layoutManager->endDragTarget();

    if (!ENDED || ENDED_AGAIN)
        return {.success = false, .error = std::format("Unexpected drag end results: first {}, second {}", ENDED, ENDED_AGAIN)};
    if (events != std::vector<std::string>{"motion", "ended"})
        return {.success = false, .error = std::format("Expected one motion and one ended event, got {} total events", events.size())};
    if (!motionHadTarget)
        return {.success = false, .error = "Drag motion event fired without an active target"};
    if (!endedWasReset)
        return {.success = false, .error = "Drag ended event fired before state was reset"};

    return {};
}

// Perform a full move-drag of the window with the given class and drop it at (x, y).
static SDispatchResult dragWindow(std::string in) {
    CVarList2 data(std::move(in));

    if (data.size() < 3)
        return {.success = false, .error = "invalid input"};

    const std::string cls = std::string{data[0]};

    double            x;
    double            y;
    try {
        x = std::stod(std::string{data[1]});
        y = std::stod(std::string{data[2]});
    } catch (...) { return {.success = false, .error = "invalid input"}; }

    for (const auto& window : Desktop::windowState()->windows()) {
        if (window->metadata().appID() != cls)
            continue;

        const auto target = window->layoutTarget();
        if (!target)
            return {.success = false, .error = "Window has no layout target"};

        Pointer::pointerController()->warpTo({x, y}, true);
        g_layoutManager->beginDragTarget(target, MBIND_MOVE);
        g_layoutManager->endDragTarget();

        return {};
    }

    return {.success = false, .error = std::format("No window with class '{}'", cls)};
}

class CTestKeyboard : public IKeyboard {
  public:
    static SP<CTestKeyboard> create(bool isVirtual) {
        auto keeb           = SP<CTestKeyboard>(new CTestKeyboard());
        keeb->m_self        = keeb;
        keeb->m_isVirtual   = isVirtual;
        keeb->m_shareStates = !isVirtual;
        keeb->m_hlName      = "test-keyboard";
        keeb->m_deviceName  = "test-keyboard";
        return keeb;
    }

    virtual bool isVirtual() const {
        return m_isVirtual;
    }

    virtual SP<Aquamarine::IKeyboard> aq() {
        return nullptr;
    }

    void sendKey(uint32_t key, bool pressed) {
        auto event = IKeyboard::SKeyEvent{
            .timeMs  = sc<uint32_t>(Time::millis(Time::steadyNow())),
            .keycode = key,
            .state   = pressed ? WL_KEYBOARD_KEY_STATE_PRESSED : WL_KEYBOARD_KEY_STATE_RELEASED,
        };
        updatePressed(event.keycode, pressed);
        m_keyboardEvents.key.emit(event);
    }

    void setMods(uint32_t depressed, uint32_t latched, uint32_t locked, uint32_t group) {
        updateModifiers(depressed, latched, locked, group);
    }

    void destroy() {
        m_events.destroy.emit();
    }

  private:
    bool m_isVirtual = false;
};

class CTestMouse : public IPointer {
  public:
    static SP<CTestMouse> create(bool isVirtual) {
        auto maus          = SP<CTestMouse>(new CTestMouse());
        maus->m_self       = maus;
        maus->m_isVirtual  = isVirtual;
        maus->m_deviceName = "test-mouse";
        maus->m_hlName     = "test-mouse";
        return maus;
    }

    virtual bool isVirtual() const {
        return m_isVirtual;
    }

    virtual SP<Aquamarine::IPointer> aq() {
        return nullptr;
    }

    void destroy() {
        m_events.destroy.emit();
    }

  private:
    bool m_isVirtual = false;
};

class CTestTouch : public ITouch {
  public:
    bool isVirtual() const override {
        return true;
    }

    SP<Aquamarine::ITouch> aq() override {
        return nullptr;
    }
};

static SDispatchResult testTitleBarTouch() {
    const auto WINDOW = Desktop::focusState()->window();
    if (!WINDOW || !WINDOW->isFloating() || !WINDOW->presentation().titleBarShown())
        return {.success = false, .error = "Expected a floating window with a title bar"};

    const auto TOUCH = makeShared<CTestTouch>();
    const auto MONITOR = WINDOW->m_monitor.lock();
    TOUCH->m_boundOutput = MONITOR->m_name;
    const auto NORMALIZE = [&](const Vector2D& point) { return (point - MONITOR->m_position) / MONITOR->m_size; };
    const auto POS = WINDOW->position(Desktop::View::IGeometric::GEOMETRIC_CURRENT);
    const auto BAR = POS + Vector2D{WINDOW->size(Desktop::View::IGeometric::GEOMETRIC_CURRENT).x / 2, -22.0};
    const auto END = BAR + Vector2D{80, 50};
    const int  LOCKS = g_pSeatManager->m_touchLocks;
    const auto& DRAG = g_layoutManager->dragController();

    g_pInputManager->onTouchDown({.timeMs = 10, .touchID = 1, .pos = NORMALIZE(BAR), .device = TOUCH});
    g_pInputManager->onTouchMove({.timeMs = 20, .touchID = 1, .pos = NORMALIZE(BAR + Vector2D{2, 0})}, TOUCH);
    const bool SMALL_MOTION_WAS_DRAG = !!DRAG->target();
    g_pInputManager->onTouchMove({.timeMs = 30, .touchID = 1, .pos = NORMALIZE(END)}, TOUCH);
    const bool MOVING = DRAG->target() == WINDOW->layoutTarget();
    g_pInputManager->onTouchUp({.timeMs = 40, .touchID = 1}, TOUCH);
    const auto MOVED = WINDOW->position(Desktop::View::IGeometric::GEOMETRIC_GOAL);

    if (g_pSeatManager->m_touchLocks != LOCKS) {
        g_pSeatManager->sendTouchCancel();
        return {.success = false, .error = "The seat received a title bar touch"};
    }
    if (SMALL_MOTION_WAS_DRAG || !MOVING || DRAG->target() || (MOVED - POS).distance(END - BAR) > 2)
        return {.success = false,
                .error = std::format("Touch drag state before crossing={}, after crossing={}, after release={}, movement {}, expected {}",
                                     SMALL_MOTION_WAS_DRAG, MOVING, !!DRAG->target(), MOVED - POS, END - BAR)};

    const auto CONTENT = MOVED + Vector2D{50, 50};
    const auto MOVED_BAR = BAR + (MOVED - POS);
    g_pInputManager->onTouchDown({.timeMs = 50, .touchID = 2, .pos = NORMALIZE(CONTENT), .device = TOUCH});
    const bool CLIENT_DOWN = g_pSeatManager->m_state.touchFocus == WINDOW->wlSurface()->resource() && g_pSeatManager->m_touchLocks == LOCKS + 1;
    g_pInputManager->onTouchMove({.timeMs = 60, .touchID = 2, .pos = NORMALIZE(MOVED_BAR)}, TOUCH);
    g_pInputManager->onTouchUp({.timeMs = 70, .touchID = 2}, TOUCH);
    const bool CLIENT_UP = g_pSeatManager->m_touchLocks == LOCKS;
    if (!CLIENT_UP)
        g_pSeatManager->sendTouchCancel();
    if (!CLIENT_DOWN || !CLIENT_UP || DRAG->target())
        return {.success = false, .error = "Client touch lost its ownership at the title bar"};

    const auto TAP = [&](const Vector2D& pos, uint32_t time) {
        g_pInputManager->onTouchDown({.timeMs = time, .touchID = 1, .pos = NORMALIZE(pos), .device = TOUCH});
        g_pInputManager->onTouchUp({.timeMs = time + 20, .touchID = 1}, TOUCH);
    };
    TAP(MOVED_BAR, 1000);
    TAP(MOVED_BAR, 1100);
    if (!Fullscreen::controller()->isFullscreen(WINDOW, Fullscreen::FSMODE_MAXIMIZED))
        return {.success = false, .error = "Two title bar taps did not maximize the window"};

    const auto MAXIMIZED_BAR = WINDOW->position(Desktop::View::IGeometric::GEOMETRIC_CURRENT) +
        Vector2D{WINDOW->size(Desktop::View::IGeometric::GEOMETRIC_CURRENT).x / 2, -22.0};
    TAP(MAXIMIZED_BAR, 2000);
    TAP(MAXIMIZED_BAR, 2100);
    if (Fullscreen::controller()->isFullscreen(WINDOW) || WINDOW->position(Desktop::View::IGeometric::GEOMETRIC_GOAL).distance(MOVED) > 2)
        return {.success = false, .error = "Two title bar taps did not restore the floating position"};

    return {};
}

class CTestTablet : public Aquamarine::ITablet {
  public:
    const std::string& getName() override {
        static const std::string NAME = "test-tablet";
        return NAME;
    }
};

class CTestPen : public Aquamarine::ITabletTool {
  public:
    const std::string& getName() override {
        static const std::string NAME = "test-pen";
        return NAME;
    }
};

static SDispatchResult testTitleBarPen() {
    const auto WINDOW = Desktop::focusState()->window();
    if (!WINDOW || !WINDOW->presentation().titleBarShown())
        return {.success = false, .error = "Expected a window with a title bar"};

    const auto MONITOR = WINDOW->m_monitor.lock();
    const auto POS = WINDOW->position(Desktop::View::IGeometric::GEOMETRIC_CURRENT);
    const auto BAR = POS + Vector2D{WINDOW->size(Desktop::View::IGeometric::GEOMETRIC_CURRENT).x / 2, -22.0};
    const auto CONTENT = POS + Vector2D{50, 50};
    const auto NORMALIZE = [&](const Vector2D& point) { return (point - MONITOR->m_position) / MONITOR->m_size; };

    const auto DEVICE = makeShared<CTestTablet>();
    const auto TABLET = CTablet::create(DEVICE);
    TABLET->m_boundOutput = MONITOR->m_name;
    const auto PEN = makeShared<CTestPen>();
    PEN->type = Aquamarine::ITabletTool::AQ_TABLET_TOOL_TYPE_PEN;
    const auto TOOL = g_pInputManager->ensureTabletToolPresent(PEN);

    g_pInputManager->onTabletProximity({.tool = PEN, .tablet = TABLET, .timeMs = 10, .proximity = NORMALIZE(BAR), .in = true});
    g_pInputManager->onTabletTip({.tool = PEN, .tablet = TABLET, .timeMs = 20, .tip = NORMALIZE(BAR), .in = true});
    const bool BAR_DELIVERED = TOOL->m_isDown || TOOL->getSurface();
    g_pInputManager->onTabletTip({.tool = PEN, .tablet = TABLET, .timeMs = 30, .tip = NORMALIZE(CONTENT), .in = false});

    g_pInputManager->onTabletTip({.tool = PEN, .tablet = TABLET, .timeMs = 40, .tip = NORMALIZE(CONTENT), .in = true});
    const bool CLIENT_DOWN = TOOL->m_isDown && TOOL->getSurface() == WINDOW->wlSurface()->resource();
    g_pInputManager->onTabletTip({.tool = PEN, .tablet = TABLET, .timeMs = 50, .tip = NORMALIZE(BAR), .in = false});
    const bool CLIENT_UP = !TOOL->m_isDown && TOOL->getSurface() == WINDOW->wlSurface()->resource();
    g_pInputManager->onTabletProximity({.tool = PEN, .tablet = TABLET, .timeMs = 60, .proximity = NORMALIZE(BAR), .in = false});
    DEVICE->events.destroy.emit();
    PEN->events.destroy.emit();

    if (BAR_DELIVERED || !CLIENT_DOWN || !CLIENT_UP)
        return {.success = false, .error = "Pen tip was delivered to the wrong owner"};
    return {};
}

static SDispatchResult testPrivateLockInput() {
    const auto WINDOW = Desktop::focusState()->window();
    if (!WINDOW || g_pSessionLockManager->isSessionLocked())
        return {.success = false, .error = "Expected a focused desktop window in an unlocked session"};

    const auto MONITOR    = WINDOW->m_monitor.lock();
    const auto SURFACE    = WINDOW->wlSurface()->resource();
    const auto POINT      = WINDOW->geometricBox(Desktop::View::IGeometric::GEOMETRIC_CURRENT).middle();
    const auto POS        = (POINT - MONITOR->m_position) / MONITOR->m_size;
    const auto TOUCH      = makeShared<CTestTouch>();
    const auto DEVICE     = makeShared<CTestTablet>();
    const auto TABLET     = CTablet::create(DEVICE);
    TABLET->m_boundOutput = MONITOR->m_name;
    const auto PEN        = makeShared<CTestPen>();
    PEN->type             = Aquamarine::ITabletTool::AQ_TABLET_TOOL_TYPE_PEN;
    const auto  TOOL      = g_pInputManager->ensureTabletToolPresent(PEN);
    CScopeGuard cleanup([&] {
        DEVICE->events.destroy.emit();
        PEN->events.destroy.emit();
    });

    g_pInputManager->onTouchDown({.timeMs = 10, .touchID = 1, .pos = POS, .device = TOUCH});
    g_pInputManager->onTabletProximity({.tool = PEN, .tablet = TABLET, .timeMs = 11, .proximity = POS, .in = true});
    g_pInputManager->onTabletTip({.tool = PEN, .tablet = TABLET, .timeMs = 12, .tip = POS, .in = true});
    if (g_pSeatManager->m_state.touchFocus != SURFACE || TOOL->getSurface() != SURFACE || !TOOL->m_isDown)
        return {.success = false, .error = "Desktop did not own the touch and pen before locking"};

    g_pSessionLockManager->armSleepCover();
    if (g_pInputManager->m_touchData.touchFocusSurface || TOOL->getSurface() || TOOL->m_isDown || g_pSeatManager->m_touchLocks)
        return {.success = false, .error = "A desktop contact survived lock entry"};

    auto grab        = makeShared<CSeatGrab>();
    grab->m_keyboard = true;
    grab->m_pointer  = true;
    grab->add(SURFACE);
    g_pSeatManager->setGrab(grab);
    g_pSeatManager->setKeyboardFocus(SURFACE);
    g_pSeatManager->setPointerFocus(SURFACE, {});
    g_pSeatManager->sendTouchDown(SURFACE, 20, 2, {});
    g_pInputManager->onTouchDown({.timeMs = 21, .touchID = 3, .pos = POS, .device = TOUCH});
    g_pInputManager->onTabletAxis({.tool = PEN, .tablet = TABLET, .timeMs = 22, .updatedAxes = CTablet::HID_TABLET_TOOL_AXIS_PRESSURE, .pressure = 0.5});
    g_pInputManager->onTabletTip({.tool = PEN, .tablet = TABLET, .timeMs = 23, .tip = POS, .in = true});

    if (g_pSeatManager->m_seatGrab || g_pSeatManager->m_state.keyboardFocus || g_pSeatManager->m_state.pointerFocus || g_pSeatManager->m_state.touchFocus || TOOL->getSurface())
        return {.success = false, .error = "Desktop gained an input target with the private cover active"};

    return {};
}

class CRecoveryTestOutput : public Aquamarine::IOutput {
  public:
    explicit CRecoveryTestOutput(SP<Aquamarine::IOutput> original) : m_original(std::move(original)) {
        swapchain      = m_original->swapchain;
        privateScanout = true;
        state->setEnabled(true);
    }

    bool commit() override {
        if (!privateFrameSerial || !privateFrame)
            return false;
        scanoutDisabled = false;
        return true;
    }

    bool disableForPrivacy() override {
        ++disableAttempts;
        scanoutDisabled = true;
        return true;
    }

    bool test() override {
        return true;
    }
    bool pendingPageFlip() override {
        return false;
    }
    bool pendingIdleFrame() override {
        return false;
    }
    SP<Aquamarine::IBackendImplementation> getBackend() override {
        return m_original->getBackend();
    }
    std::vector<Aquamarine::SDRMFormat> getRenderFormats() override {
        return m_original->getRenderFormats();
    }

    unsigned disableAttempts = 0;

  private:
    SP<Aquamarine::IOutput> m_original;
};

static SDispatchResult testPrivatePresentationRecovery() {
    auto& locks = g_pSessionLockManager;
    auto& state = State::monitorState();
    if (state->monitors().size() < 2 || locks->forcesOpaqueLock())
        return {.success = false, .error = "Recovery test requires two unlocked outputs"};

    auto       all        = state->m_realMonitors;
    const auto A          = state->monitors().at(0);
    const auto B          = state->monitors().at(1);
    const auto ORIGINAL_A = A->m_output;
    const auto ORIGINAL_B = B->m_output;
    const auto GPU_A      = makeShared<CRecoveryTestOutput>(ORIGINAL_A);
    const auto GPU_B      = makeShared<CRecoveryTestOutput>(ORIGINAL_B);
    const auto BUFFER_A   = ORIGINAL_A->swapchain->next(nullptr);
    const auto BUFFER_B   = ORIGINAL_B->swapchain->next(nullptr);
    ORIGINAL_A->swapchain->rollback();
    ORIGINAL_B->swapchain->rollback();
    if (!BUFFER_A || !BUFFER_B)
        return {.success = false, .error = "Could not acquire recovery test buffers"};

    const bool  DPMS_A  = A->m_dpmsStatus;
    const bool  DPMS_B  = B->m_dpmsStatus;
    const bool  HEALTHY = locks->m_logindHealthy;
    const auto  DELAY   = locks->m_privateRecoveryDelay;
    CScopeGuard restore([&] {
        locks->m_sleepCover           = false;
        locks->m_preparingForSleep    = false;
        locks->m_logindHealthy        = HEALTHY;
        locks->m_privateRecoveryDelay = DELAY;
        locks->m_privateOutputRecovery.reset();
        A->m_output     = ORIGINAL_A;
        B->m_output     = ORIGINAL_B;
        A->m_dpmsStatus = DPMS_A;
        B->m_dpmsStatus = DPMS_B;
        A->invalidatePrivatePresentation();
        B->invalidatePrivatePresentation();
        state->m_realMonitors = std::move(all);
    });
    state->m_realMonitors = {A, B};
    locks->m_sleepCover   = true;
    A->m_output           = GPU_A;
    B->m_output           = GPU_B;
    A->m_dpmsStatus       = false;
    B->m_dpmsStatus       = false;

    const auto submit = [](const auto& monitor, const auto& buffer) {
        monitor->m_output->state->setBuffer(buffer);
        return monitor->m_state.commitPrivateFrame(monitor->m_privateEpoch, buffer);
    };
    A->invalidatePrivatePresentation();
    B->invalidatePrivatePresentation();
    GPU_B->scanoutDisabled = true;
    if (!submit(A, BUFFER_A) || !submit(B, BUFFER_B) || A->m_privateFrameSubmittedAt || !B->m_privateFrameSubmittedAt)
        return {.success = false, .error = "Only a submission from a confirmed off output should receive grace"};

    locks->recoverPrivateOutputs();
    if (!A->privateOrOff() || B->privateOrOff() || locks->privateOutputFailed())
        return {.success = false, .error = "A successful blank must leave the other output pending"};

    if (!submit(A, BUFFER_A) || !A->m_privateFrameSubmittedAt)
        return {.success = false, .error = "Could not submit a private frame on the blanked output"};

    const auto FIRST = A->m_privateFrameSubmittedAt;
    if (!submit(A, BUFFER_A) || A->m_privateFrameSubmittedAt != FIRST)
        return {.success = false, .error = "A second frame extended the first submission's grace period"};

    const auto OLD_A             = A->m_privateEpoch;
    const auto OLD_B             = B->m_privateEpoch;
    A->m_privateFrameSubmittedAt = std::chrono::steady_clock::now() - DELAY * 2;
    locks->recoverPrivateOutputs();
    if (A->m_privateEpoch != OLD_A || B->m_privateEpoch != OLD_B || !A->m_privateFeedbackDispatchUntil)
        return {.success = false, .error = "Recovery discarded staggered feedback before the backend could dispatch it"};

    ORIGINAL_A->events.privatePresented.emit(OLD_A);
    if (!A->privateOrOff())
        return {.success = false, .error = "The queued feedback did not confirm the first output"};

    ORIGINAL_B->events.scanoutInvalidated.emit();
    ORIGINAL_B->events.privatePresented.emit(OLD_B);
    if (B->privateOrOff() || B->m_privateFrameSubmittedAt)
        return {.success = false, .error = "Invalidation accepted stale feedback or retained its grace"};

    GPU_B->scanoutDisabled = true;
    if (!submit(B, BUFFER_B))
        return {.success = false, .error = "Could not submit after invalidation"};
    B->m_privateFrameSubmittedAt = std::chrono::steady_clock::now() - DELAY * 2;
    locks->recoverPrivateOutputs();
    if (!B->m_privateFeedbackDispatchUntil)
        return {.success = false, .error = "The backend did not get a chance to dispatch expired feedback"};
    B->m_privateFeedbackDispatchUntil = std::chrono::steady_clock::now();
    locks->recoverPrivateOutputs();
    if (!B->privateOrOff() || GPU_B->disableAttempts != 1)
        return {.success = false, .error = "Missing feedback kept the output awake after the bounded retry"};

    locks->setSleepInhibitorLimit(600'000);
    locks->setPreparingForSleep(true);
    const auto START    = locks->m_sleepPreparationStarted;
    const auto DEADLINE = START + locks->m_privateRecoveryDelay;
    locks->setPreparingForSleep(true);
    if (locks->m_sleepPreparationStarted != START || locks->m_privateRecoveryAt > DEADLINE)
        return {.success = false, .error = "A repeated sleep notification moved the blanking deadline"};

    for (int i = 0; i < 4; ++i) {
        ORIGINAL_B->events.scanoutInvalidated.emit();
        GPU_B->scanoutDisabled = true;
        if (!submit(B, BUFFER_B) || locks->m_privateRecoveryAt > DEADLINE)
            return {.success = false, .error = "A new scanout epoch moved the sleep deadline"};
    }

    locks->m_sleepPreparationStarted -= locks->m_privateRecoveryDelay;
    locks->recoverPrivateOutputs();
    if (GPU_A->disableAttempts != 1 || GPU_B->disableAttempts != 2 || !locks->sleepCoverReady() || locks->privateOutputFailed())
        return {.success = false, .error = "The sleep deadline did not blank an output with missing feedback"};

    return {};
}

static SDispatchResult testRetainedSleepScanout() {
    const auto& monitors = State::monitorState()->monitors();
    if (monitors.empty() || g_pSessionLockManager->forcesOpaqueLock())
        return {.success = false, .error = "Retention test requires an unlocked monitor"};

    const auto  MONITOR  = monitors.front();
    const auto  ORIGINAL = MONITOR->m_output;
    const auto  OUTPUT   = makeShared<CRecoveryTestOutput>(ORIGINAL);
    const auto  NAME     = MONITOR->m_name;
    const auto  DPMS     = MONITOR->m_dpmsStatus;
    CScopeGuard restore([&] {
        MONITOR->m_output     = ORIGINAL;
        MONITOR->m_name       = NAME;
        MONITOR->m_dpmsStatus = DPMS;
        MONITOR->invalidatePrivatePresentation();
    });

    MONITOR->m_output     = OUTPUT;
    MONITOR->m_name       = "eDP-1";
    MONITOR->m_dpmsStatus = true;
    MONITOR->invalidatePrivatePresentation();

    const auto canRetain = [&] { return MONITOR->canRetainPrivateScanoutForSleep(true, true); };
    if (canRetain())
        return {.success = false, .error = "Unconfirmed scanout can be retained"};

    const auto EPOCH = MONITOR->m_privateEpoch;
    ORIGINAL->events.privatePresented.emit(EPOCH);
    if (!canRetain())
        return {.success = false, .error = "Confirmed private eDP scanout could not be retained"};

    if (MONITOR->canRetainPrivateScanoutForSleep(true, false) || MONITOR->canRetainPrivateScanoutForSleep(false, true))
        return {.success = false, .error = "Retention bypassed the locker or physical DRM condition"};

    MONITOR->m_name = "DP-1";
    if (canRetain())
        return {.success = false, .error = "An external output can be retained"};
    MONITOR->m_name = "eDP-1";

    OUTPUT->scanoutDisabled = true;
    if (canRetain())
        return {.success = false, .error = "Blanked scanout can be retained"};
    OUTPUT->scanoutDisabled = false;
    OUTPUT->privateScanout  = false;
    if (canRetain())
        return {.success = false, .error = "A desktop frame can be retained"};
    OUTPUT->privateScanout = true;

    MONITOR->invalidatePrivatePresentation();
    ORIGINAL->events.privatePresented.emit(EPOCH);
    if (canRetain())
        return {.success = false, .error = "Stale presentation feedback can authorize retention"};

    return {};
}

class CRetentionTestDrmBackend : public Aquamarine::IBackendImplementation {
  public:
    explicit CRetentionTestDrmBackend(SP<Aquamarine::IBackendImplementation> backend) : m_backend(std::move(backend)) {}
    Aquamarine::eBackendType type() override {
        return Aquamarine::AQ_BACKEND_DRM;
    }
    bool start() override {
        return m_backend->start();
    }
    std::vector<SP<Aquamarine::SPollFD>> pollFDs() override {
        return m_backend->pollFDs();
    }
    int drmFD() override {
        return m_backend->drmFD();
    }
    bool dispatchEvents() override {
        return m_backend->dispatchEvents();
    }
    uint32_t capabilities() override {
        return m_backend->capabilities();
    }
    void onReady() override {
        m_backend->onReady();
    }
    std::vector<Aquamarine::SDRMFormat> getRenderFormats() override {
        return m_backend->getRenderFormats();
    }
    std::vector<Aquamarine::SDRMFormat> getCursorFormats() override {
        return m_backend->getCursorFormats();
    }
    bool createOutput(const std::string& name) override {
        return m_backend->createOutput(name);
    }
    SP<Aquamarine::IAllocator> preferredAllocator() override {
        return m_backend->preferredAllocator();
    }
    std::vector<SP<Aquamarine::IAllocator>> getAllocators() override {
        return m_backend->getAllocators();
    }
    WP<Aquamarine::IBackendImplementation> getPrimary() override {
        return m_backend->getPrimary();
    }
    int drmRenderNodeFD() override {
        return m_backend->drmRenderNodeFD();
    }
    SP<Aquamarine::IBackendImplementation> m_backend;
};

class CRetentionTestOutput : public CRecoveryTestOutput {
  public:
    CRetentionTestOutput(SP<Aquamarine::IOutput> original, SP<Aquamarine::IBackendImplementation> backend) : CRecoveryTestOutput(original), m_drmBackend(std::move(backend)) {}
    SP<Aquamarine::IBackendImplementation> getBackend() override {
        return m_drmBackend;
    }
    bool commit() override {
        ++commits;
        return CRecoveryTestOutput::commit();
    }
    SP<Aquamarine::IBackendImplementation> m_drmBackend;
    unsigned                               commits = 0;
};

static SDispatchResult testRetainedSleepDpms() {
    auto&       locks    = g_pSessionLockManager;
    const auto& monitors = State::monitorState()->monitors();
    if (monitors.empty() || locks->forcesOpaqueLock())
        return {.success = false, .error = "DPMS test requires an unlocked monitor"};

    const auto MONITOR     = monitors.front();
    const auto ORIGINAL    = MONITOR->m_output;
    const auto OUTPUT      = makeShared<CRetentionTestOutput>(ORIGINAL, makeShared<CRetentionTestDrmBackend>(ORIGINAL->getBackend()));
    const auto NAME        = MONITOR->m_name;
    const auto DPMS        = MONITOR->m_dpmsStatus;
    const auto OPACITY     = MONITOR->m_dpmsBlackOpacity->value();
    const auto snapshotEnv = [](const char* name) -> std::optional<std::string> {
        if (const auto value = getenv(name))
            return value;
        return std::nullopt;
    };
    const auto  MANAGED       = snapshotEnv("ENZUI_MANAGED_LOCK");
    const auto  KEEP          = snapshotEnv("ENZUI_SLEEP_KEEP_INTERNAL_SCANOUT");
    auto        originalLocks = std::move(locks);
    CScopeGuard restore([&] {
        const auto restoreEnv = [](const char* name, const std::optional<std::string>& value) {
            if (value)
                setenv(name, value->c_str(), 1);
            else
                unsetenv(name);
        };
        restoreEnv("ENZUI_MANAGED_LOCK", MANAGED);
        restoreEnv("ENZUI_SLEEP_KEEP_INTERNAL_SCANOUT", KEEP);
        if (locks->m_resumeDrmRecheck)
            locks->m_resumeDrmRecheck->cancel();
        locks = std::move(originalLocks);
        if (MONITOR->m_dpmsRetryTimer)
            g_pEventLoopManager->removeTimer(std::exchange(MONITOR->m_dpmsRetryTimer, nullptr));
        MONITOR->m_dpmsBlackOpacity->setCallbackOnEnd(nullptr);
        MONITOR->m_dpmsBlackOpacity->setValueAndWarp(OPACITY);
        MONITOR->m_output     = ORIGINAL;
        MONITOR->m_name       = NAME;
        MONITOR->m_dpmsStatus = DPMS;
        MONITOR->invalidatePrivatePresentation();
    });
    setenv("ENZUI_MANAGED_LOCK", "1", 1);
    setenv("ENZUI_SLEEP_KEEP_INTERNAL_SCANOUT", "1", 1);
    locks                      = makeUnique<CSessionLockManager>();
    locks->m_sleepCover        = true;
    locks->m_preparingForSleep = true;
    const auto arm             = [&] {
        MONITOR->m_dpmsBlackOpacity->setCallbackOnEnd(nullptr);
        MONITOR->m_dpmsBlackOpacity->setValueAndWarp(0.F);
        MONITOR->m_output       = OUTPUT;
        MONITOR->m_name         = "eDP-1";
        MONITOR->m_dpmsStatus   = true;
        OUTPUT->scanoutDisabled = false;
        MONITOR->invalidatePrivatePresentation();
        ORIGINAL->events.privatePresented.emit(MONITOR->m_privateEpoch);
    };

    arm();
    if (!MONITOR->canRetainPrivateScanoutForSleep(OUTPUT->getBackend()->type() == Aquamarine::AQ_BACKEND_DRM, true))
        return {.success = false, .error = "Test requires a confirmed private eDP frame"};
    MONITOR->setDPMS(false);
    if (MONITOR->m_dpmsStatus)
        return {.success = false, .error = "DPMS retained without a mapped lock surface"};

    arm();
    setenv("ENZUI_SLEEP_KEEP_INTERNAL_SCANOUT", "true", 1);
    MONITOR->setDPMS(false);
    if (MONITOR->m_dpmsStatus)
        return {.success = false, .error = "DPMS retained with an invalid opt-in"};
    setenv("ENZUI_SLEEP_KEEP_INTERNAL_SCANOUT", "1", 1);

    arm();
    locks->m_sleepPreparationStarted = std::chrono::steady_clock::now() - locks->m_privateRecoveryDelay;
    ORIGINAL->events.scanoutInvalidated.emit();
    if (MONITOR->privateOrOff())
        return {.success = false, .error = "Invalidation left the presentation proof in place"};
    locks->recoverPrivateOutputs();
    if (OUTPUT->disableAttempts != 1 || !OUTPUT->scanoutDisabled || !MONITOR->privateOrOff())
        return {.success = false, .error = "Recovery did not blank retained scanout after invalidation"};
    const auto COMMITS = OUTPUT->commits;
    MONITOR->m_damage.damageEntire();
    g_pHyprRenderer->renderMonitor(MONITOR, true);
    if (OUTPUT->commits != COMMITS || !OUTPUT->scanoutDisabled)
        return {.success = false, .error = "Rendering re-enabled a blanked output during sleep preparation"};

    arm();
    const auto EPOCH  = MONITOR->m_privateEpoch;
    const auto RESUME = std::chrono::steady_clock::now();
    locks->armPrivateOutputRecovery(RESUME);
    locks->setPreparingForSleep(false);
    ORIGINAL->events.privatePresented.emit(EPOCH);
    if (!MONITOR->m_dpmsStatus || MONITOR->m_privateEpoch == EPOCH || MONITOR->privateOrOff() || !locks->m_privateOutputRecovery ||
        locks->m_privateRecoveryAt < RESUME + locks->m_privateRecoveryDelay)
        return {.success = false, .error = "Resume accepted stale proof or failed to arm fresh recovery"};
    locks->recoverPrivateOutputs();
    if (OUTPUT->disableAttempts != 2 || !MONITOR->privateOrOff())
        return {.success = false, .error = "Recovery did not blank resumed output with missing feedback"};

    return {};
}

class CKeyboardEventRecorder : public IKeyboardEventHandler {
  public:
    struct SEvent {
        uint32_t              keycode = 0;
        wl_keyboard_key_state state   = WL_KEYBOARD_KEY_STATE_RELEASED;
    };

    virtual void onKeyboardKey(const IKeyboard::SKeyEvent& event, SP<IKeyboard>) override {
        m_events.emplace_back(SEvent{
            .keycode = event.keycode,
            .state   = event.state,
        });
    }

    std::vector<SEvent> m_events;
};

struct SPinchScaleEvents {
    size_t             beginCount = 0;
    size_t             endCount   = 0;
    float              beginScale = 0.F;
    float              endScale   = 0.F;
    std::vector<float> updateScales;
};

class CPinchScaleRecorder : public ITrackpadGesture {
  public:
    CPinchScaleRecorder(SP<SPinchScaleEvents> events) : m_events(std::move(events)) {
        ;
    }

    virtual void begin(const STrackpadGestureBegin& event) override {
        ++m_events->beginCount;
        m_events->beginScale = event.scale;
        ITrackpadGesture::begin(event);
    }

    virtual void update(const STrackpadGestureUpdate& event) override {
        m_events->updateScales.emplace_back(event.scale);
    }

    virtual void end(const STrackpadGestureEnd& event) override {
        ++m_events->endCount;
        m_events->endScale = event.scale;
    }

  private:
    SP<SPinchScaleEvents> m_events;
};

SP<CTestMouse>             g_mouse;
SP<CTestKeyboard>          g_keyboard;
SP<CTestKeyboard>          g_keyboard2;
SP<CKeyboardEventRecorder> g_keyboardEventRecorder;

static SDispatchResult     registerKeyboardEventRecorder(std::string in) {
    if (!g_keyboardEventRecorder)
        g_keyboardEventRecorder = makeShared<CKeyboardEventRecorder>();
    else
        g_pSeatManager->m_keyboardEventHandlers.remove(g_keyboardEventRecorder);

    g_keyboardEventRecorder->m_events.clear();
    g_pSeatManager->m_keyboardEventHandlers.push(g_keyboardEventRecorder);
    return {};
}

static SDispatchResult testPinchDeltaScale(float scale) {
    constexpr size_t                    FINGERS         = 42;
    constexpr eTrackpadGestureDirection DIRECTION       = TRACKPAD_GESTURE_DIR_PINCH;
    constexpr bool                      DISABLE_INHIBIT = true;

    if (g_pTrackpadGestures->m_activeGesture)
        return {.success = false, .error = "A trackpad gesture is already active"};

    const auto  OLD_MODS = g_pInputManager->m_lastMods;
    CScopeGuard RESTORE_MODS([OLD_MODS] { g_pInputManager->m_lastMods = OLD_MODS; });
    g_pInputManager->m_lastMods = Input::HL_MODIFIER_NONE;

    const auto EVENTS = makeShared<SPinchScaleEvents>();
    const auto ADDED  = g_pTrackpadGestures->addGesture(makeUnique<CPinchScaleRecorder>(EVENTS), FINGERS, DIRECTION, Input::HL_MODIFIER_NONE, scale, DISABLE_INHIBIT);
    if (!ADDED)
        return {.success = false, .error = ADDED.error()};

    g_pTrackpadGestures->gestureBegin(IPointer::SPinchBeginEvent{.fingers = FINGERS});
    g_pTrackpadGestures->gestureUpdate(IPointer::SPinchUpdateEvent{.fingers = FINGERS, .scale = 1.2});
    g_pTrackpadGestures->gestureUpdate(IPointer::SPinchUpdateEvent{.fingers = FINGERS, .scale = 1.4});
    g_pTrackpadGestures->gestureEnd(IPointer::SPinchEndEvent{.cancelled = true});

    const auto REMOVED = g_pTrackpadGestures->removeGesture(FINGERS, DIRECTION, Input::HL_MODIFIER_NONE, scale, DISABLE_INHIBIT);
    if (!REMOVED)
        return {.success = false, .error = REMOVED.error()};

    const auto SCALE_MATCHES = [scale](float actual) { return std::abs(actual - scale) < 0.001F; };
    if (EVENTS->beginCount != 1 || EVENTS->updateScales.size() != 2 || EVENTS->endCount != 1)
        return {.success = false,
                .error   = std::format("Unexpected pinch callback counts: begin {}, update {}, end {}", EVENTS->beginCount, EVENTS->updateScales.size(), EVENTS->endCount)};
    if (!SCALE_MATCHES(EVENTS->beginScale) || !std::ranges::all_of(EVENTS->updateScales, SCALE_MATCHES) || !SCALE_MATCHES(EVENTS->endScale))
        return {.success = false, .error = std::format("Configured pinch scale {} was not propagated to every callback", scale)};

    return {};
}

static SDispatchResult removeKeyboardEventRecorder(std::string in) {
    if (g_keyboardEventRecorder)
        g_pSeatManager->m_keyboardEventHandlers.remove(g_keyboardEventRecorder);

    return {};
}

static SDispatchResult expectKeyboardEvents(const std::vector<CKeyboardEventRecorder::SEvent>& expected) {
    if (!g_keyboardEventRecorder)
        return {.success = false, .error = "Keyboard event recorder has not been registered"};

    if (g_keyboardEventRecorder->m_events.size() != expected.size())
        return {.success = false, .error = std::format("Expected {} keyboard events, recorded {}", expected.size(), g_keyboardEventRecorder->m_events.size())};

    for (size_t i = 0; i < expected.size(); ++i) {
        const auto& ACTUAL = g_keyboardEventRecorder->m_events[i];
        if (ACTUAL.keycode == expected[i].keycode && ACTUAL.state == expected[i].state)
            continue;

        return {.success = false,
                .error   = std::format("Keyboard event {}: expected keycode {} state {}, recorded keycode {} state {}", i, expected[i].keycode, sc<uint32_t>(expected[i].state),
                                       ACTUAL.keycode, sc<uint32_t>(ACTUAL.state))};
    }

    return {};
}

static SDispatchResult pressAlt(std::string in) {
    g_pInputManager->m_lastMods = in == "1" ? Input::HL_MODIFIER_ALT : Input::HL_MODIFIER_NONE;

    return {.success = true};
}

static SDispatchResult simulateGesture(std::string in) {
    CVarList data(in);

    uint32_t fingers = 3;
    try {
        fingers = std::stoul(data[1]);
    } catch (...) { return {.success = false}; }

    if (data[0] == "down") {
        g_pTrackpadGestures->gestureBegin(IPointer::SSwipeBeginEvent{});
        g_pTrackpadGestures->gestureUpdate(IPointer::SSwipeUpdateEvent{.fingers = fingers, .delta = {0, 300}});
        g_pTrackpadGestures->gestureEnd(IPointer::SSwipeEndEvent{});
    } else if (data[0] == "up") {
        g_pTrackpadGestures->gestureBegin(IPointer::SSwipeBeginEvent{});
        g_pTrackpadGestures->gestureUpdate(IPointer::SSwipeUpdateEvent{.fingers = fingers, .delta = {0, -300}});
        g_pTrackpadGestures->gestureEnd(IPointer::SSwipeEndEvent{});
    } else if (data[0] == "left") {
        g_pTrackpadGestures->gestureBegin(IPointer::SSwipeBeginEvent{});
        g_pTrackpadGestures->gestureUpdate(IPointer::SSwipeUpdateEvent{.fingers = fingers, .delta = {-300, 0}});
        g_pTrackpadGestures->gestureEnd(IPointer::SSwipeEndEvent{});
    } else {
        g_pTrackpadGestures->gestureBegin(IPointer::SSwipeBeginEvent{});
        g_pTrackpadGestures->gestureUpdate(IPointer::SSwipeUpdateEvent{.fingers = fingers, .delta = {300, 0}});
        g_pTrackpadGestures->gestureEnd(IPointer::SSwipeEndEvent{});
    }

    return {.success = true};
}

static SDispatchResult pinchUpdate(std::string in) {
    CVarList data(in);
    uint32_t fingers = 2;
    double   scale   = 1.0;
    Vector2D delta   = {};
    double   rotation{};

    if (data.size() < 2)
        return {.success = false, .error = "invalid input"};

    if (const auto n = strToNumber<uint32_t>(data[0]); n)
        fingers = n.value();
    else
        return {.success = false, .error = "invalid input"};

    if (const auto n = strToNumber<double>(data[1]); n)
        scale = n.value();
    else
        return {.success = false, .error = "invalid input"};

    if (data.size() > 2) {
        if (const auto n = strToNumber<double>(data[2]); n)
            delta.x = n.value();
        else
            return {.success = false, .error = "invalid input"};
    }

    if (data.size() > 3) {
        if (const auto n = strToNumber<double>(data[3]); n)
            delta.y = n.value();
        else
            return {.success = false, .error = "invalid input"};
    }

    if (data.size() > 4) {
        if (const auto n = strToNumber<double>(data[4]); n)
            rotation = n.value();
        else
            return {.success = false, .error = "invalid input"};
    }

    g_pTrackpadGestures->gestureUpdate(IPointer::SPinchUpdateEvent{
        .fingers  = fingers,
        .delta    = delta,
        .scale    = scale,
        .rotation = rotation,
    });

    return {};
}

static SDispatchResult pinchEnd(std::string in) {
    g_pTrackpadGestures->gestureEnd(IPointer::SPinchEndEvent{});

    return {};
}

static SDispatchResult expectCursorZoom(std::string in) {
    CVarList data(in);
    float    expected = 1.F;
    float    delta    = 0.01F;

    if (data.size() < 1)
        return {.success = false, .error = "invalid input"};

    if (const auto n = strToNumber<float>(data[0]); n)
        expected = n.value();
    else
        return {.success = false, .error = "invalid input"};

    if (data.size() > 1) {
        if (const auto n = strToNumber<float>(data[1]); n)
            delta = n.value();
        else
            return {.success = false, .error = "invalid input"};
    }

    const auto PMONITOR = State::monitorState()->query().vec(Pointer::mgr()->untransformedPosition()).run();

    if (!PMONITOR)
        return {.success = false, .error = "No monitor under cursor"};

    const auto actual = PMONITOR->m_cursorZoom->value();

    if (std::abs(actual - expected) > delta)
        return {.success = false, .error = std::format("Expected cursor zoom {} ± {}, got {}", expected, delta, actual)};

    return {};
}

static SDispatchResult vkb(std::string in) {
    auto tkb0 = CTestKeyboard::create(false);
    auto tkb1 = CTestKeyboard::create(false);
    auto vkb0 = CTestKeyboard::create(true);

    g_pInputManager->newKeyboard(tkb0);
    g_pInputManager->newKeyboard(tkb1);
    g_pInputManager->newKeyboard(vkb0);

    CScopeGuard    x([&] {
        tkb0->destroy();
        tkb1->destroy();
        vkb0->destroy();
    });

    const auto&    PRESSED = g_pInputManager->getKeysFromAllKBs();
    const uint32_t TESTKEY = 1;

    tkb0->sendKey(TESTKEY, true);
    if (!std::ranges::contains(PRESSED, TESTKEY)) {
        return {
            .success = false,
            .error   = "Expected pressed key not found",
        };
    }

    tkb1->sendKey(TESTKEY, true);
    tkb0->sendKey(TESTKEY, false);
    if (!std::ranges::contains(PRESSED, TESTKEY)) {
        return {
            .success = false,
            .error   = "Expected pressed key not found (kb share state)",
        };
    }

    vkb0->sendKey(TESTKEY, true);
    tkb1->sendKey(TESTKEY, false);
    if (std::ranges::contains(PRESSED, TESTKEY)) {
        return {
            .success = false,
            .error   = "Expected released key found in pressed (vkb no share state)",
        };
    }

    return {};
}

static SDispatchResult scroll(std::string in) {
    double by;
    try {
        by = std::stod(in);
    } catch (...) { return SDispatchResult{.success = false, .error = "invalid input"}; }

    LOG(Log::DEBUG, "tester: scrolling by {}", by);

    g_mouse->m_pointerEvents.axis.emit(IPointer::SAxisEvent{
        .delta         = by,
        .deltaDiscrete = 120,
        .mouse         = true,
    });

    return {};
}

static SDispatchResult click(std::string in) {
    CVarList2 data(std::move(in));

    uint32_t  button;
    bool      pressed;
    try {
        button  = std::stoul(std::string{data[0]});
        pressed = std::stoul(std::string{data[1]}) == 1;
    } catch (...) { return {.success = false, .error = "invalid input"}; }

    LOG(Log::DEBUG, "tester: mouse button {} state {}", button, pressed);

    g_mouse->m_pointerEvents.button.emit(IPointer::SButtonEvent{
        .timeMs = sc<uint32_t>(Time::millis(Time::steadyNow())),
        .button = button,
        .state  = pressed ? WL_POINTER_BUTTON_STATE_PRESSED : WL_POINTER_BUTTON_STATE_RELEASED,
        .mouse  = true,
    });

    return {};
}

static SDispatchResult keybind(std::string in) {
    CVarList2 data(std::move(in));
    // 0 = release, 1 = press
    bool press;
    // See src/devices/IKeyboard.hpp : eKeyboardModifiers for modifier bitmasks
    // 0 = none, eKeyboardModifiers is shifted to start at 1
    uint32_t modifier;
    // keycode
    uint32_t key;
    try {
        press    = std::stoul(std::string{data[0]}) == 1;
        modifier = std::stoul(std::string{data[1]});
        key      = std::stoul(std::string{data[2]}) - 8; // xkb offset
    } catch (...) { return {.success = false, .error = "invalid input"}; }

    Input::ModifierMask modifierMask = Input::HL_MODIFIER_NONE;
    if (modifier > 0)
        modifierMask = sc<Input::ModifierMask>(1 << (modifier - 1));
    g_pInputManager->m_lastMods = modifierMask;
    g_keyboard->sendKey(key, press);

    return {};
}

static SDispatchResult keybind2(std::string in) {
    CVarList2 data(std::move(in));
    bool      press;
    uint32_t  modifier;
    uint32_t  key;
    try {
        press    = std::stoul(std::string{data[0]}) == 1;
        modifier = std::stoul(std::string{data[1]});
        key      = std::stoul(std::string{data[2]}) - 8;
    } catch (...) { return {.success = false, .error = "invalid input"}; }

    Input::ModifierMask modifierMask = Input::HL_MODIFIER_NONE;
    if (modifier > 0)
        modifierMask = sc<Input::ModifierMask>(1 << (modifier - 1));
    g_pInputManager->m_lastMods = modifierMask;
    g_keyboard2->sendKey(key, press);

    return {};
}

static SDispatchResult keybindModmask(std::string in) {
    CVarList2 data(std::move(in));
    // 0 = release, 1 = press
    bool press;
    // See src/devices/IKeyboard.hpp : eKeyboardModifiers for modifier bitmasks
    // 0 = none, eKeyboardModifiers is shifted to start at 1
    uint32_t modifierMask;
    // keycode
    uint32_t key;
    try {
        press        = std::stoul(std::string{data[0]}) == 1;
        modifierMask = std::stoul(std::string{data[1]});
        key          = std::stoul(std::string{data[2]}) - 8; // xkb offset
    } catch (...) { return {.success = false, .error = "invalid input"}; }

    g_pInputManager->m_lastMods = g_pInputManager->xkbModsToHyprland(g_keyboard, modifierMask);
    g_keyboard->setMods(modifierMask, 0, 0, 0);
    g_keyboard->sendKey(key, press);

    return {};
}

static SDispatchResult setMods(std::string in) {
    CVarList2 data(std::move(in));
    try {
        uint32_t          kbIndex   = std::stoul(std::string{data[0]});
        uint32_t          depressed = std::stoul(std::string{data[1]});
        uint32_t          latched   = std::stoul(std::string{data[2]});
        uint32_t          locked    = std::stoul(std::string{data[3]});
        uint32_t          group     = std::stoul(std::string{data[4]});

        SP<CTestKeyboard> kb = (kbIndex == 0) ? g_keyboard : g_keyboard2;
        kb->setMods(depressed, latched, locked, group);
    } catch (...) { return {.success = false, .error = "invalid input"}; }

    return {};
}

static SDispatchResult nullfocus(std::string in) {
    g_pSeatManager->setKeyboardFocus(nullptr);
    return {};
}

static SDispatchResult clearSurfaceFocus(std::string in) {
    Desktop::focusState()->m_focusSurface.reset();
    return {};
}

static SDispatchResult checkKeyboardFocusWindow(std::string in) {
    const auto KBSURF = g_pSeatManager->m_state.keyboardFocus.lock();
    if (!KBSURF)
        return {.success = false, .error = "No keyboard focus"};

    const auto PWINDOW = Desktop::focusState()->window();
    if (!PWINDOW)
        return {.success = false, .error = "Keyboard focus surface is not a window"};

    if (PWINDOW->metadata().appID() != in)
        return {.success = false, .error = std::format("Keyboard focus window class is '{}', expected '{}'", PWINDOW->metadata().appID(), in)};

    return {};
}

static Desktop::Rule::CWindowRuleEffectContainer::storageType windowRuleIDX = 0;

//
static SDispatchResult addWindowRule(std::string in) {
    windowRuleIDX = Desktop::Rule::windowEffects()->registerEffect("plugin_rule");

    if (Desktop::Rule::windowEffects()->registerEffect("plugin_rule") != windowRuleIDX)
        return {.success = false, .error = "re-registering returned a different id?"};
    return {};
}

static SDispatchResult checkWindowRule(std::string in) {
    const auto PLASTWINDOW = Desktop::focusState()->window();

    if (!PLASTWINDOW)
        return {.success = false, .error = "No window"};

    if (!PLASTWINDOW->m_ruleApplicator->m_otherProps.props.contains(windowRuleIDX))
        return {.success = false, .error = "No rule"};

    if (PLASTWINDOW->m_ruleApplicator->m_otherProps.props[windowRuleIDX]->effect != "effect")
        return {.success = false, .error = "Effect isn't \"effect\""};

    return {};
}

static Desktop::Rule::CLayerRuleEffectContainer::storageType layerRuleIDX = 0;

static SDispatchResult                                       addLayerRule(std::string in) {
    layerRuleIDX = Desktop::Rule::layerEffects()->registerEffect("plugin_rule");

    if (Desktop::Rule::layerEffects()->registerEffect("plugin_rule") != layerRuleIDX)
        return {.success = false, .error = "re-registering returned a different id?"};
    return {};
}

static SDispatchResult checkLayerRule(std::string in) {
    if (Desktop::layerState()->layers().size() != 3)
        return {.success = false, .error = "Layers under test not here"};

    for (const auto& layer : Desktop::layerState()->layers()) {
        if (layer->m_namespace == "rule-layer") {

            if (!layer->m_ruleApplicator->m_otherProps.props.contains(layerRuleIDX))
                return {.success = false, .error = "No rule"};

            if (layer->m_ruleApplicator->m_otherProps.props[layerRuleIDX]->effect != "effect")
                return {.success = false, .error = "Effect isn't \"effect\""};

        } else if (layer->m_namespace == "norule-layer") {

            if (layer->m_ruleApplicator->m_otherProps.props.contains(layerRuleIDX))
                return {.success = false, .error = "Rule even though it shouldn't"};

        } else
            return {.success = false, .error = "Unrecognized layer"};
    }

    return {};
}

static SDispatchResult checkPointerFocusLayer(std::string in) {
    const auto POINTERSURF = g_pSeatManager->m_state.pointerFocus.lock();

    if (!POINTERSURF)
        return {.success = false, .error = "No pointer focus"};

    const auto HLSURF = Desktop::View::CWLSurface::fromResource(POINTERSURF);
    const auto VIEW   = HLSURF ? HLSURF->view() : nullptr;
    const auto LAYER  = Desktop::View::CLayerSurface::fromView(VIEW);

    if (!LAYER) {
        const auto WINDOW = Desktop::viewState()->query().type(Desktop::View::VIEW_TYPE_WINDOW).surface(POINTERSURF).runWindow();
        if (WINDOW)
            return {.success = false, .error = std::format("Pointer focus is a window surface with class '{}'", WINDOW->metadata().appID())};

        return {.success = false, .error = std::format("Pointer focus is not a layer surface, view type is {}", VIEW ? sc<int>(VIEW->type()) : -1)};
    }

    if (LAYER->m_namespace != in)
        return {.success = false, .error = std::format("Pointer focus layer namespace is '{}', expected '{}'", LAYER->m_namespace, in)};

    return {};
}

static SDispatchResult setPointerFocusLayer(std::string in) {
    for (const auto& layer : Desktop::layerState()->layers()) {
        if (layer->m_namespace != in)
            continue;

        const auto SURFACE = layer->wlSurface() ? layer->wlSurface()->resource() : nullptr;
        if (!SURFACE)
            return {.success = false, .error = std::format("Layer '{}' has no surface", in)};

        const auto LOCAL = layer->m_geometry.size() / 2.0;

        g_pSeatManager->setPointerFocus(SURFACE, LOCAL);
        g_pSeatManager->sendPointerMotion(Time::millis(Time::steadyNow()), LOCAL);
        return {};
    }

    return {.success = false, .error = std::format("No layer with namespace '{}'", in)};
}

static SDispatchResult softFocusWindowByClass(std::string in) {
    for (const auto& window : Desktop::windowState()->windows()) {
        if (window->metadata().appID() != in)
            continue;

        Desktop::focusState()->rawWindowFocus(window, Desktop::FOCUS_REASON_FFM);
        return {};
    }

    return {.success = false, .error = std::format("No window with class '{}'", in)};
}

static SDispatchResult floatingFocusOnFullscreen(std::string in) {
    const auto PLASTWINDOW = Desktop::focusState()->window();

    if (!PLASTWINDOW)
        return {.success = false, .error = "No window"};

    if (!PLASTWINDOW->isFloating())
        return {.success = false, .error = "Window must be floating"};

    if (PLASTWINDOW->presentation().alphaTotalGoal() != 1.F)
        return {.success = false, .error = "floating window doesnt restore it opacity when focused on fullscreen workspace"};

    if (!PLASTWINDOW->fullscreenPolicy().allowedOverFullscreen())
        return {.success = false, .error = "floating window doesnt get flagged as allowedOverFullscreen"};

    return {};
}

static SDispatchResult expectWorkspaceLifecycleState(std::string monitorName) {
    const auto MONITOR = std::ranges::find(State::monitorState()->monitors(), monitorName, &Monitor::CMonitor::m_name);
    if (MONITOR == State::monitorState()->monitors().end() || !(*MONITOR)->m_activeWorkspace)
        return {.success = false, .error = std::format("Monitor '{}' has no active workspace", monitorName)};

    const auto WORKSPACE = (*MONITOR)->m_activeWorkspace;
    if (!WORKSPACE->visible())
        return {.success = false, .error = "Active lifecycle workspace is not visible"};
    if (WORKSPACE->m_alpha->value() != 1.F || WORKSPACE->m_alpha->goal() != 1.F)
        return {.success = false, .error = "Active lifecycle workspace alpha is not instantly IN"};
    if (WORKSPACE->m_renderOffset->value() != Vector2D{} || WORKSPACE->m_renderOffset->goal() != Vector2D{})
        return {.success = false, .error = "Active lifecycle workspace offset is not instantly IN"};

    return {};
}

static SDispatchResult expectNoMaximizeEcho(std::string in) {
    const auto WINDOW = Desktop::focusState()->window();
    if (!WINDOW)
        return {.success = false, .error = "No window"};

    if (WINDOW->fullscreenPolicy().consumeExpectedMaximizeEcho(true))
        return {.success = false, .error = "Window has a stale maximize echo expectation"};

    return {};
}

static int luaResult(lua_State* L, const SDispatchResult& result) {
    if (result.success)
        return 0;

    lua_pushstring(L, result.error.empty() ? "plugin function failed" : result.error.c_str());
    return lua_error(L);
}

static int luaTest(lua_State* L) {
    return luaResult(L, ::test(""));
}

static int luaSnapMove(lua_State* L) {
    return luaResult(L, ::snapMove(""));
}

static int luaDragWindow(lua_State* L) {
    const auto cls = std::string{luaL_checkstring(L, 1)};
    const auto x   = (double)luaL_checknumber(L, 2);
    const auto y   = (double)luaL_checknumber(L, 3);
    return luaResult(L, ::dragWindow(std::format("{},{},{}", cls, x, y)));
}

static int luaExpectWindowAtWorkspace(lua_State* L) {
    const auto WORKSPACE = std::string{luaL_checkstring(L, 1)};
    const auto POS       = Vector2D{luaL_checknumber(L, 2), luaL_checknumber(L, 3)};
    const auto EXPECTED  = std::string{luaL_checkstring(L, 4)};
    const auto IGNORE    = lua_gettop(L) > 4 ? std::string{luaL_checkstring(L, 5)} : std::string{};
    return luaResult(L, ::expectWindowAtWorkspace(WORKSPACE, POS, EXPECTED, IGNORE));
}

static int luaExpectWorkspaceRenameEvent(lua_State* L) {
    return luaResult(L, ::expectWorkspaceRenameEvent(luaL_checkstring(L, 1), luaL_checkstring(L, 2)));
}

static int luaTestDragLifecycle(lua_State* L) {
    return luaResult(L, ::testDragLifecycle(luaL_checkstring(L, 1)));
}

static int luaTestPinchDeltaScale(lua_State* L) {
    return luaResult(L, ::testPinchDeltaScale(luaL_checknumber(L, 1)));
}

static int luaVkb(lua_State* L) {
    return luaResult(L, ::vkb(""));
}

static int luaAlt(lua_State* L) {
    return luaResult(L, ::pressAlt(std::to_string((int)luaL_checkinteger(L, 1))));
}

static int luaGesture(lua_State* L) {
    const auto direction = std::string{luaL_checkstring(L, 1)};
    const auto fingers   = (int)luaL_optinteger(L, 2, 3);
    return luaResult(L, ::simulateGesture(std::format("{},{}", direction, fingers)));
}

static int luaPinchUpdate(lua_State* L) {
    std::string in = std::format("{},{}", (int)luaL_checkinteger(L, 1), (double)luaL_checknumber(L, 2));

    if (lua_gettop(L) > 2)
        in += std::format(",{}", (double)luaL_checknumber(L, 3));
    if (lua_gettop(L) > 3)
        in += std::format(",{}", (double)luaL_checknumber(L, 4));
    if (lua_gettop(L) > 4)
        in += std::format(",{}", (double)luaL_checknumber(L, 5));

    return luaResult(L, ::pinchUpdate(in));
}

static int luaPinchEnd(lua_State* L) {
    return luaResult(L, ::pinchEnd(""));
}

static int luaExpectCursorZoom(lua_State* L) {
    const auto expected = (double)luaL_checknumber(L, 1);

    if (lua_gettop(L) > 1)
        return luaResult(L, ::expectCursorZoom(std::format("{},{}", expected, (double)luaL_checknumber(L, 2))));

    return luaResult(L, ::expectCursorZoom(std::format("{}", expected)));
}

static int luaScroll(lua_State* L) {
    return luaResult(L, ::scroll(std::to_string((double)luaL_checknumber(L, 1))));
}

static int luaClick(lua_State* L) {
    const auto button  = (int)luaL_checkinteger(L, 1);
    const auto pressed = (int)luaL_checkinteger(L, 2);
    return luaResult(L, ::click(std::format("{},{}", button, pressed)));
}

static int luaTouch(lua_State* L) {
    static uint32_t time  = 0;
    static auto     TOUCH = [] {
        g_pSeatManager->updateCapabilities(WL_SEAT_CAPABILITY_POINTER | WL_SEAT_CAPABILITY_KEYBOARD | WL_SEAT_CAPABILITY_TOUCH);
        return makeShared<CTestTouch>();
    }();

    const std::string ACTION  = luaL_checkstring(L, 1);
    const auto        MONITOR = Desktop::focusState()->monitor();
    const Vector2D    POS     = (Vector2D{luaL_checknumber(L, 2), luaL_checknumber(L, 3)} - MONITOR->m_position) / MONITOR->m_size;
    TOUCH->m_boundOutput      = MONITOR->m_name;
    time += 10;

    if (ACTION == "down")
        g_pInputManager->onTouchDown({.timeMs = time, .touchID = 1, .pos = POS, .device = TOUCH});
    else if (ACTION == "motion")
        g_pInputManager->onTouchMove({.timeMs = time, .touchID = 1, .pos = POS}, TOUCH);
    else if (ACTION == "up")
        g_pInputManager->onTouchUp({.timeMs = time, .touchID = 1}, TOUCH);
    return luaResult(L, {});
}

static int luaKeybind(lua_State* L) {
    const auto press    = (int)luaL_checkinteger(L, 1);
    const auto modifier = (int)luaL_checkinteger(L, 2);
    const auto key      = (int)luaL_checkinteger(L, 3);
    return luaResult(L, ::keybind(std::format("{},{},{}", press, modifier, key)));
}

static int luaKeybind2(lua_State* L) {
    const auto press    = (int)luaL_checkinteger(L, 1);
    const auto modifier = (int)luaL_checkinteger(L, 2);
    const auto key      = (int)luaL_checkinteger(L, 3);
    return luaResult(L, ::keybind2(std::format("{},{},{}", press, modifier, key)));
}

static int luaKeybindMask(lua_State* L) {
    const auto press        = (int)luaL_checkinteger(L, 1);
    const auto modifierMask = (int)luaL_checkinteger(L, 2);
    const auto key          = (int)luaL_checkinteger(L, 3);
    return luaResult(L, ::keybindModmask(std::format("{},{},{}", press, modifierMask, key)));
}

static int luaSetMods(lua_State* L) {
    const auto kbIndex   = (int)luaL_checkinteger(L, 1);
    const auto depressed = (int)luaL_checkinteger(L, 2);
    const auto latched   = (int)luaL_checkinteger(L, 3);
    const auto locked    = (int)luaL_checkinteger(L, 4);
    const auto group     = (int)luaL_checkinteger(L, 5);
    return luaResult(L, ::setMods(std::format("{},{},{},{},{}", kbIndex, depressed, latched, locked, group)));
}

static int luaRegisterKeyboardEventRecorder(lua_State* L) {
    return luaResult(L, ::registerKeyboardEventRecorder(""));
}

static int luaRemoveKeyboardEventRecorder(lua_State* L) {
    return luaResult(L, ::removeKeyboardEventRecorder(""));
}

static int luaExpectKeyboardEvents(lua_State* L) {
    const int ARGS = lua_gettop(L);
    if (ARGS % 2 != 0)
        return luaL_error(L, "expected keycode/state pairs");

    std::vector<CKeyboardEventRecorder::SEvent> expected;
    expected.reserve(ARGS / 2);
    for (int i = 1; i <= ARGS; i += 2) {
        expected.emplace_back(CKeyboardEventRecorder::SEvent{
            .keycode = sc<uint32_t>(luaL_checkinteger(L, i)),
            .state   = sc<wl_keyboard_key_state>(luaL_checkinteger(L, i + 1)),
        });
    }

    return luaResult(L, ::expectKeyboardEvents(expected));
}

static int luaNullfocus(lua_State* L) {
    return luaResult(L, ::nullfocus(""));
}

static int luaClearSurfaceFocus(lua_State* L) {
    return luaResult(L, ::clearSurfaceFocus(""));
}

static int luaCheckKeyboardFocusWindow(lua_State* L) {
    return luaResult(L, ::checkKeyboardFocusWindow(luaL_checkstring(L, 1)));
}

static int luaAddWindowRule(lua_State* L) {
    return luaResult(L, ::addWindowRule(""));
}

static int luaCheckWindowRule(lua_State* L) {
    return luaResult(L, ::checkWindowRule(""));
}

static int luaAddLayerRule(lua_State* L) {
    return luaResult(L, ::addLayerRule(""));
}

static int luaCheckLayerRule(lua_State* L) {
    return luaResult(L, ::checkLayerRule(""));
}

static int luaCheckPointerFocusLayer(lua_State* L) {
    return luaResult(L, ::checkPointerFocusLayer(luaL_checkstring(L, 1)));
}

static int luaSetPointerFocusLayer(lua_State* L) {
    return luaResult(L, ::setPointerFocusLayer(luaL_checkstring(L, 1)));
}

static int luaSoftFocusWindowByClass(lua_State* L) {
    return luaResult(L, ::softFocusWindowByClass(luaL_checkstring(L, 1)));
}

static int luaFloatingFocusOnFullscreen(lua_State* L) {
    return luaResult(L, ::floatingFocusOnFullscreen(""));
}

static int luaExpectWorkspaceLifecycleState(lua_State* L) {
    return luaResult(L, ::expectWorkspaceLifecycleState(luaL_checkstring(L, 1)));
}

static int luaExpectNoMaximizeEcho(lua_State* L) {
    return luaResult(L, ::expectNoMaximizeEcho(""));
}

APICALL EXPORT PLUGIN_DESCRIPTION_INFO PLUGIN_INIT(HANDLE handle) {
    PHANDLE = handle;

    auto addLuaFn = [](const std::string& name, PLUGIN_LUA_FN fn) {
        if (!HyprlandAPI::addLuaFunction(PHANDLE, "test", name, fn))
            LOG(Log::ERR, "hyprtester plugin: failed to register hl.plugin.test.{}", name);
    };

    addLuaFn("test", ::luaTest);
    addLuaFn("snapmove", ::luaSnapMove);
    addLuaFn("drag_window", ::luaDragWindow);
    addLuaFn("expect_window_at_workspace", ::luaExpectWindowAtWorkspace);
    addLuaFn("expect_workspace_rename_event", ::luaExpectWorkspaceRenameEvent);
    addLuaFn("test_drag_lifecycle", ::luaTestDragLifecycle);
    addLuaFn("test_title_bar_touch", [](lua_State* L) { return luaResult(L, ::testTitleBarTouch()); });
    addLuaFn("test_title_bar_pen", [](lua_State* L) { return luaResult(L, ::testTitleBarPen()); });
    addLuaFn("test_private_lock_input", [](lua_State* L) { return luaResult(L, ::testPrivateLockInput()); });
    addLuaFn("test_private_presentation_recovery", [](lua_State* L) { return luaResult(L, ::testPrivatePresentationRecovery()); });
    addLuaFn("test_retained_sleep_dpms", [](lua_State* L) { return luaResult(L, ::testRetainedSleepDpms()); });
    addLuaFn("test_retained_sleep_scanout", [](lua_State* L) { return luaResult(L, ::testRetainedSleepScanout()); });
    addLuaFn("test_pinch_delta_scale", ::luaTestPinchDeltaScale);
    addLuaFn("vkb", ::luaVkb);
    addLuaFn("alt", ::luaAlt);
    addLuaFn("gesture", ::luaGesture);
    addLuaFn("pinch_update", ::luaPinchUpdate);
    addLuaFn("pinch_end", ::luaPinchEnd);
    addLuaFn("expect_cursor_zoom", ::luaExpectCursorZoom);
    addLuaFn("scroll", ::luaScroll);
    addLuaFn("click", ::luaClick);
    addLuaFn("touch", ::luaTouch);
    addLuaFn("keybind", ::luaKeybind);
    addLuaFn("keybind2", ::luaKeybind2);
    addLuaFn("keybind_modmask", ::luaKeybindMask);
    addLuaFn("set_mods", ::luaSetMods);
    addLuaFn("register_keyboard_event_recorder", ::luaRegisterKeyboardEventRecorder);
    addLuaFn("remove_keyboard_event_recorder", ::luaRemoveKeyboardEventRecorder);
    addLuaFn("expect_keyboard_events", ::luaExpectKeyboardEvents);
    addLuaFn("nullfocus", ::luaNullfocus);
    addLuaFn("clear_surface_focus", ::luaClearSurfaceFocus);
    addLuaFn("check_keyboard_focus_window", ::luaCheckKeyboardFocusWindow);
    addLuaFn("add_window_rule", ::luaAddWindowRule);
    addLuaFn("check_window_rule", ::luaCheckWindowRule);
    addLuaFn("add_layer_rule", ::luaAddLayerRule);
    addLuaFn("check_layer_rule", ::luaCheckLayerRule);
    addLuaFn("check_pointer_focus_layer", ::luaCheckPointerFocusLayer);
    addLuaFn("set_pointer_focus_layer", ::luaSetPointerFocusLayer);
    addLuaFn("window_soft_focus", ::luaSoftFocusWindowByClass);
    addLuaFn("floating_focus_on_fullscreen", ::luaFloatingFocusOnFullscreen);
    addLuaFn("expect_workspace_lifecycle_state", ::luaExpectWorkspaceLifecycleState);
    addLuaFn("expect_no_maximize_echo", ::luaExpectNoMaximizeEcho);

    // init mouse
    g_mouse = CTestMouse::create(false);
    g_pInputManager->newMouse(g_mouse);

    // init keyboard
    g_keyboard = CTestKeyboard::create(false);
    g_pInputManager->newKeyboard(g_keyboard);

    // init keyboard2
    g_keyboard2 = CTestKeyboard::create(false);
    g_pInputManager->newKeyboard(g_keyboard2);

    return {"hyprtestplugin", "hyprtestplugin", "Vaxry", "1.0"};
}

APICALL EXPORT void PLUGIN_EXIT() {
    removeKeyboardEventRecorder("");
    g_keyboardEventRecorder.reset();
    g_mouse->destroy();
    g_mouse.reset();
    g_keyboard->destroy();
    g_keyboard.reset();
    g_keyboard2->destroy();
    g_keyboard2.reset();
}
