#include "MiddleClickPaste.hpp"
#include "SeatManager.hpp"
#include "SessionLockManager.hpp"
#include "eventLoop/EventLoopManager.hpp"
#include "eventLoop/EventLoopTimer.hpp"
#include "input/InputManager.hpp"
#include "../config/ConfigValue.hpp"
#include "../ipc/s2/S2.hpp"
#include "../protocols/PrimarySelection.hpp"
#include "../protocols/core/Compositor.hpp"
#include "../protocols/core/Seat.hpp"
#include "../xwayland/XWayland.hpp"
#include <algorithm>
#include <array>

using namespace Hyprutils::OS;
using namespace std::chrono_literals;

// Some toolkits paste on the release, a few milliseconds later.
constexpr auto RELEASE_WINDOW = 500ms;
// Longest press after which a release still pastes from the held selection.
constexpr auto PRESS_WINDOW = 5s;
// Time for the clicked field to tell whether it holds a password.
constexpr auto FIELD_WINDOW  = 15ms;
constexpr auto ANSWER_WINDOW = 200ms;
// GTK does not paste on the second click of a double click.
constexpr auto DOUBLE_CLICK = 500ms;

// GTK 4 reads only text/plain from Wayland. Without these names it does not paste, which would
// remove the text that is selected in the clicked field.
constexpr std::array NOTHING_SELECTED_MIMES = {"UTF8_STRING", "STRING", "TEXT"};

static bool          isText(const std::string& mime) {
    return mime.starts_with("text/plain") || std::ranges::find(NOTHING_SELECTED_MIMES, mime) != NOTHING_SELECTED_MIMES.end();
}

// The selection as offered for one middle click, or a plain text offer when nothing is selected.
class CHeldSelection : public IDataSource {
  public:
    CHeldSelection(SP<IDataSource> source) : m_source(source) {}

    std::vector<std::string> mimes() override {
        if (m_source)
            return m_source->mimes();
        return {NOTHING_SELECTED_MIMES.begin(), NOTHING_SELECTED_MIMES.end()};
    }
    void send(const std::string& mime, CFileDescriptor fd) override {
        g_pMiddleClickPaste->request(m_self.lock(), mime, std::move(fd));
    }
    void accepted(const std::string&) override {}
    void cancelled() override {}
    void error(uint32_t, const std::string&) override {}
    void forward(const std::string& mime, CFileDescriptor fd) {
        if (m_source)
            m_source->send(mime, std::move(fd));
    }

    WP<CHeldSelection> m_self;

  private:
    WP<IDataSource> m_source;
};

// Password fields never ask, nor do fields with selected text: GTK 4 replaces that with
// nothing when it gets nothing.
static bool fieldPastesDirectly() {
    const auto INPUT = g_pInputManager->m_relay.getFocusedTextInput();
    return INPUT && (INPUT->isSecret() || INPUT->hasSelection());
}

bool CMiddleClickPaste::enabled() {
    static auto PASK = CConfigValue<Config::INTEGER>("misc:middle_click_asks");
    return *PASK && CSeatManager::primarySelectionEnabled();
}

void CMiddleClickPaste::arm(std::chrono::milliseconds timeout, void (CMiddleClickPaste::*step)()) {
    if (m_timer)
        g_pEventLoopManager->removeTimer(m_timer);
    m_timer = makeShared<CEventLoopTimer>(timeout, [this, step](auto, auto) { (this->*step)(); }, nullptr);
    g_pEventLoopManager->addTimer(m_timer);
}

void CMiddleClickPaste::pressed(wl_client* client, const Vector2D& local) {
    if (m_selection) {
        paste();
        finish();
    }

    const auto FOCUS = g_pSeatManager->m_state.keyboardFocus.lock();
    if (!enabled() || !FOCUS || FOCUS->client() != client || g_pSessionLockManager->isSessionLocked())
        return;

    const auto SOURCE = g_pSeatManager->m_selection.currentPrimarySelection.lock();

#ifndef NO_XWAYLAND
    m_x11 = g_pXWayland && g_pXWayland->m_wm && g_pXWayland->m_server && client == g_pXWayland->m_server->m_xwaylandClient;
    if (m_x11) {
        m_x11Client = g_pXWayland->m_wm->clientOf(FOCUS);
        // X11 clients read each other's selection without the compositor.
        if (!m_x11Client || (SOURCE && SOURCE->type() == DATA_SOURCE_TYPE_X11))
            return;
        if (!SOURCE)
            g_pXWayland->m_wm->claimPrimarySelection();
    }
#endif

    m_selection         = makeShared<CHeldSelection>(SOURCE);
    m_selection->m_self = m_selection;
    m_state             = eState::WAITING;
    m_click             = {.id = m_click.id + 1, .surface = g_pSeatManager->m_state.pointerFocus, .local = local, .time = Time::steadyNow()};

    // Clients that keep a selection they have read ask again for a new offer.
    if (!m_x11)
        PROTO::primarySelection->setSelection(m_selection);
    arm(PRESS_WINDOW, &CMiddleClickPaste::finish);
}

void CMiddleClickPaste::released() {
    if (m_selection && m_held.empty())
        arm(RELEASE_WINDOW, &CMiddleClickPaste::finish);
}

SP<IDataSource> CMiddleClickPaste::heldForX11(uint32_t requestor) {
#ifndef NO_XWAYLAND
    if (m_selection && m_x11 && g_pXWayland->m_wm->clientOf(requestor) == m_x11Client)
        return m_selection;
#endif
    return nullptr;
}

void CMiddleClickPaste::request(SP<IDataSource> selection, const std::string& mime, CFileDescriptor fd) {
    if (!m_selection || selection != m_selection || m_state == eState::PASTED || !isText(mime)) {
        if (const auto HELD = dc<CHeldSelection*>(selection.get()))
            HELD->forward(mime, std::move(fd));
        return;
    }

    // A client that was answered with nothing may try another format.
    if (m_state == eState::OPENED)
        return;

    m_held.emplace_back(mime, std::move(fd));
    if (m_held.size() == 1)
        arm(FIELD_WINDOW, &CMiddleClickPaste::ask);
}

void CMiddleClickPaste::ask() {
    if (fieldPastesDirectly()) {
        paste();
        return;
    }

    m_state        = eState::ASKED;
    m_asked        = m_click;
    const auto POS = g_pInputManager->getMouseCoordsInternal();
    IPC::Socket2::sock()->postEvent({.event = "middleclickpaste", .data = std::format("{},{},{}", m_asked.id, sc<int>(POS.x), sc<int>(POS.y))});
    arm(ANSWER_WINDOW, &CMiddleClickPaste::paste);
}

bool CMiddleClickPaste::answer(uint32_t id, bool opened) {
    if (id != m_asked.id)
        return false;

    if (m_asked.opened && !opened) {
        m_asked.opened = false;
        repeat();
        return true;
    }

    if (!m_selection || m_state != eState::ASKED)
        return false;
    if (!opened) {
        paste();
        return true;
    }
    m_asked.opened = true;
    m_state        = eState::OPENED;
    m_held.clear();
    arm(RELEASE_WINDOW, &CMiddleClickPaste::finish);
    return true;
}

void CMiddleClickPaste::paste() {
    m_state = eState::PASTED;
    for (auto& held : std::exchange(m_held, {}))
        m_selection->forward(held.mime, std::move(held.fd));
    // Chromium drops what it is reading when the offer changes.
    arm(RELEASE_WINDOW, &CMiddleClickPaste::finish);
}

void CMiddleClickPaste::repeat() {
    const auto WAIT = std::max<Time::steady_dur>(m_asked.time + DOUBLE_CLICK - Time::steadyNow(), 20ms);
    m_repeatTimer   = makeShared<CEventLoopTimer>(
        WAIT,
        [this](auto self, auto) {
            g_pEventLoopManager->removeTimer(self);
            click();
        },
        nullptr);
    g_pEventLoopManager->addTimer(m_repeatTimer);
}

void CMiddleClickPaste::click() {
    m_repeatTimer.reset();
    // Another button would lose its release to the change of the pointer focus.
    if (!g_pInputManager->m_currentlyHeldButtons.empty()) {
        repeat();
        return;
    }
    if (m_selection) {
        paste();
        finish();
    }

    const auto SURFACE = m_asked.surface.lock();
    const auto FOCUS   = g_pSeatManager->m_state.keyboardFocus.lock();
    if (!SURFACE || !SURFACE->m_mapped || !FOCUS || FOCUS->client() != SURFACE->client())
        return;

    const auto NOW = Time::millis(Time::steadyNow());
    g_pSeatManager->setPointerFocus(SURFACE, m_asked.local);
    g_pSeatManager->sendPointerMotion(NOW, m_asked.local);
    g_pSeatManager->sendPointerFrame();
    g_pSeatManager->sendPointerButton(NOW, BTN_MIDDLE, WL_POINTER_BUTTON_STATE_PRESSED);
    g_pSeatManager->sendPointerFrame();
    g_pSeatManager->sendPointerButton(NOW, BTN_MIDDLE, WL_POINTER_BUTTON_STATE_RELEASED);
    g_pSeatManager->sendPointerFrame();
    g_pInputManager->simulateMouseMovement();
}

void CMiddleClickPaste::finish() {
    if (m_timer)
        g_pEventLoopManager->removeTimer(std::exchange(m_timer, nullptr));
    m_held.clear();
    m_selection.reset();
#ifndef NO_XWAYLAND
    if (m_x11) {
        if (g_pXWayland && g_pXWayland->m_wm && !g_pSeatManager->m_selection.currentPrimarySelection)
            g_pXWayland->m_wm->releasePrimarySelection();
        return;
    }
#endif
    PROTO::primarySelection->setSelection(g_pSeatManager->m_selection.currentPrimarySelection.lock());
}
