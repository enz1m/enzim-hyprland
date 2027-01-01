#include "EnzuiRecorder.hpp"
#include "LayerShell.hpp"
#include "../desktop/rule/windowRule/WindowRuleApplicator.hpp"
#include "../desktop/state/ViewState.hpp"
#include "../desktop/state/WindowState.hpp"
#include "../desktop/view/window/Window.hpp"
#include "../desktop/view/window/WindowMetadata.hpp"
#include "../managers/EnzuiShellIds.hpp"
#include "../managers/SessionLockManager.hpp"
#include "../managers/eventLoop/EventLoopManager.hpp"
#include "../managers/input/InputManager.hpp"
#include "../render/Renderer.hpp"
#include "../state/MonitorState.hpp"

bool                              enzuiAllowsRecorder(const wl_client* client, bool known);

static constexpr std::string_view SESSION_PREFIX = "/org/freedesktop/portal/desktop/session/";

// A press that focuses a password field comes before the field says what it is.
static constexpr auto SETTLE = std::chrono::milliseconds(200);

// Parts of the Shell in which a press gives away no more than the picture does.
static bool openShellId(std::string_view id) {
    static constexpr std::array<std::string_view, 11> NAMES = {
        "ControlCenter", "Desktop", "Dock", "FileChooser", "Launcher", "NotificationCenter", "QuickSearch", "Settings", "Switcher", "WindowSpread", "WorkspaceOverview",
    };
    id.remove_prefix(std::string_view{"dev.enzim."}.size());
    return id.starts_with("SecondaryBar-") || std::ranges::find(NAMES, id) != NAMES.end();
}

static bool asksForSecrets(std::string id) {
    static constexpr std::array<std::string_view, 6> PROMPTS = {"askpass", "gcr-prompter", "kwallet", "lxqt-openssh", "pinentry", "polkit"};
    std::ranges::transform(id, id.begin(), [](unsigned char c) { return std::tolower(c); });
    return std::ranges::any_of(PROMPTS, [&](const auto& prompt) { return id.contains(prompt); });
}

static bool isPrivate(PHLWINDOW window) {
    const auto& RULES = window->m_ruleApplicator;
    if (RULES->noScreenShare().valueOrDefault() || RULES->stayFocused().valueOrDefault() || RULES->dimAround().valueOrDefault())
        return true;

    const auto& ID = window->metadata().appID();
    return asksForSecrets(ID) || (enzuiShellAppId(ID) && !openShellId(ID));
}

#ifdef ENZREMOTE_SHARED_DESKTOP
bool enzuiCanLend(PHLWINDOW window) {
    const auto& id = window->metadata().appID();
    return !id.empty() && id != "dev.enzim.Passwords" && id != ENZUI_RECORDER_CONTROLS && !enzuiShellAppId(id) && !isPrivate(window);
}
#endif

static bool secretInUse() {
    if (g_pSessionLockManager->isSessionLocked() || g_pSessionLockManager->forcesOpaqueLock())
        return true;
    auto* input = g_pInputManager->m_relay.getFocusedTextInput();
    return input && input->isSecret();
}

SEnzuiPointerPlace enzuiPointerPlace() {
    if (secretInUse())
        return {};

    // An open question keeps everything around it private too.
    for (auto const& w : Desktop::windowState()->windows()) {
        if (w->mapped() && !w->isHidden() && (w->m_ruleApplicator->stayFocused().valueOrDefault() || w->m_ruleApplicator->dimAround().valueOrDefault()) &&
            g_pHyprRenderer->shouldRenderWindow(w))
            return {};
    }

    const auto POS     = g_pInputManager->getMouseCoordsInternal();
    const auto MONITOR = State::monitorState()->query().vec(POS).run();
    if (!MONITOR || g_pInputManager->m_relay.popupFromCoords(POS))
        return {};

    const auto HIT = Desktop::viewState()->hitTest();
    if (HIT.windowAt(POS, Desktop::View::FOCUS_PRIORITY))
        return {};

    // On-screen keyboards and prompts of other desktops are layers.
    Vector2D local;
    PHLLS    layer;
    HIT.layerPopupSurfaceAt(POS, MONITOR, &local, &layer);
    for (const auto LEVEL : {ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, ZWLR_LAYER_SHELL_V1_LAYER_TOP}) {
        if (!layer)
            HIT.layerSurfaceAt(POS, &MONITOR->m_layerSurfaceLayers[LEVEL], &local, &layer);
    }
    if (layer)
        return {};

    const auto WINDOW = HIT.windowAt(POS, Desktop::View::RESERVED_EXTENTS | Desktop::View::INPUT_EXTENTS | Desktop::View::ALLOW_FLOATING);
    if (!WINDOW)
        return {.kind = ENZUI_POINTER_OPEN};
    if (isPrivate(WINDOW))
        return {};
    return {.kind = WINDOW->metadata().appID() == ENZUI_RECORDER_CONTROLS ? ENZUI_POINTER_CONTROLS : ENZUI_POINTER_OPEN, .window = WINDOW};
}

CEnzuiRecorder::CEnzuiRecorder(wl_client* client, uint32_t version, uint32_t id) : m_resource(makeShared<CEnzuiRecorderV1>(client, version, id)) {
    if UNLIKELY (!good())
        return;

    const auto REMOVE = [this](CEnzuiRecorderV1*) { std::erase_if(PROTO::enzuiRecorder->m_recorders, [this](const auto& other) { return other.get() == this; }); };
    m_resource->setDestroy(REMOVE);
    m_resource->setOnDestroy(REMOVE);

    m_resource->setAnnounce([this](CEnzuiRecorderV1* resource, const char* session) {
        const std::string_view NAME{session};
        if (!m_session.empty() || NAME.size() > 255 || !NAME.starts_with(SESSION_PREFIX) || !enzuiAllowsRecorder(resource->client(), false))
            return;
        m_session = NAME;
    });
    m_resource->setHold([this](CEnzuiRecorderV1*, uint32_t held) { m_held = held; });

    m_timer = makeShared<CEventLoopTimer>(std::nullopt, [this](SP<CEventLoopTimer>, void*) { sendWaiting(); }, nullptr);
    g_pEventLoopManager->addTimer(m_timer);
}

CEnzuiRecorder::~CEnzuiRecorder() {
    if (m_timer && g_pEventLoopManager)
        g_pEventLoopManager->removeTimer(m_timer);
}

bool CEnzuiRecorder::good() {
    return m_resource && m_resource->resource();
}

wl_client* CEnzuiRecorder::client() {
    return m_resource->client();
}

bool CEnzuiRecorder::stillTrusted() {
    const auto NOW = Time::steadyNow();
    if (!m_refused && NOW - m_checked > std::chrono::seconds(1)) {
        m_refused = !enzuiAllowsRecorder(client(), true);
        m_checked = NOW;
    }
    return !m_refused;
}

std::optional<Vector2D> CEnzuiRecorder::place() {
    const auto SHARED = m_shared.lock();
    const auto SOURCE = SHARED ? SHARED->m_source.lock() : nullptr;
    if (!SOURCE || m_held || SHARED->m_held)
        return std::nullopt;

    const auto WINDOW  = SOURCE->window();
    const auto MONITOR = WINDOW ? WINDOW->m_monitor.lock() : SOURCE->monitor();
    const auto POS     = g_pInputManager->getMouseCoordsInternal();
    CBox       box     = SOURCE->logicalBox();
    if (!SHARED->m_part.empty())
        box = SHARED->m_part.copy().translate(box.pos());
    if (!MONITOR || !box.containsPoint(POS))
        return std::nullopt;

    const auto PLACE = enzuiPointerPlace();
    if (PLACE.kind != ENZUI_POINTER_OPEN || (WINDOW && PLACE.window != WINDOW))
        return std::nullopt;

    if (!stillTrusted())
        return std::nullopt;

    return ((POS - box.pos()) * MONITOR->m_scale).round();
}

void CEnzuiRecorder::press(uint32_t button) {
    add(button, {});
}

void CEnzuiRecorder::scroll(wl_pointer_axis axis, double delta) {
    add(0, axis == WL_POINTER_AXIS_HORIZONTAL_SCROLL ? Vector2D{delta, 0.0} : Vector2D{0.0, delta});
}

void CEnzuiRecorder::add(uint32_t button, const Vector2D& scroll) {
    const auto PLACE = place();
    if (!PLACE)
        return;
    m_waiting.push_back({.at = Time::steadyNow(), .place = *PLACE, .button = button, .scroll = scroll});
    if (m_waiting.size() == 1)
        m_timer->updateTimeout(SETTLE);
}

void CEnzuiRecorder::sendWaiting() {
    const auto SHARED = m_shared.lock();
    if (secretInUse() || !SHARED || m_held || SHARED->m_held) {
        m_waiting.clear();
        return;
    }

    const auto NOW = Time::steadyNow();
    while (!m_waiting.empty() && NOW - m_waiting.front().at >= SETTLE) {
        const auto& INPUT      = m_waiting.front();
        const auto [SEC, NSEC] = Time::secNsec(INPUT.at);
        const auto HIGH        = sc<uint64_t>(SEC) >> 32;
        if (INPUT.button)
            m_resource->sendPress(HIGH, sc<uint32_t>(SEC), NSEC, INPUT.place.x, INPUT.place.y, INPUT.button);
        else
            m_resource->sendScroll(HIGH, sc<uint32_t>(SEC), NSEC, INPUT.place.x, INPUT.place.y, wl_fixed_from_double(INPUT.scroll.x), wl_fixed_from_double(INPUT.scroll.y));
        m_waiting.pop_front();
    }
    if (!m_waiting.empty())
        m_timer->updateTimeout(m_waiting.front().at + SETTLE - NOW);
}

CEnzuiRecorderSession::CEnzuiRecorderSession(wl_client* client, uint32_t version, uint32_t id, WP<CEnzuiRecorder> recorder) :
    m_recorder(recorder), m_resource(makeShared<CEnzuiRecorderSessionV1>(client, version, id)) {
    if UNLIKELY (!good())
        return;

    const auto REMOVE = [this](CEnzuiRecorderSessionV1*) { std::erase_if(PROTO::enzuiRecorderConsent->m_sessions, [this](const auto& other) { return other.get() == this; }); };
    m_resource->setDestroy(REMOVE);
    m_resource->setOnDestroy(REMOVE);

    m_resource->setShare([this](CEnzuiRecorderSessionV1*, wl_resource* source, int32_t x, int32_t y, int32_t width, int32_t height) {
        const auto RECORDER = m_recorder.lock();
        if (!RECORDER || RECORDER->m_shared || m_source || !enzuiAllowsRecorder(RECORDER->client(), false))
            return;
        m_source           = PROTO::imageCaptureSource->sourceFromResource(source);
        m_part             = width > 0 && height > 0 ? CBox{sc<double>(x), sc<double>(y), sc<double>(width), sc<double>(height)} : CBox{};
        RECORDER->m_shared = m_self;
    });
    m_resource->setHold([this](CEnzuiRecorderSessionV1*, uint32_t held) { m_held = held; });
    m_resource->sendKnown(!m_recorder.expired());
}

bool CEnzuiRecorderSession::good() {
    return m_resource && m_resource->resource();
}

void CEnzuiRecorderProtocol::bindManager(wl_client* client, void* data, uint32_t version, uint32_t id) {
    const auto RECORDER = m_recorders.emplace_back(makeShared<CEnzuiRecorder>(client, version, id));
    RECORDER->m_self    = RECORDER;
    if UNLIKELY (!RECORDER->good()) {
        m_recorders.pop_back();
        wl_client_post_no_memory(client);
    }
}

void CEnzuiRecorderProtocol::press(uint32_t button) {
    for (auto const& recorder : m_recorders)
        recorder->press(button);
}

void CEnzuiRecorderProtocol::scroll(wl_pointer_axis axis, double delta) {
    if (delta == 0)
        return;
    for (auto const& recorder : m_recorders)
        recorder->scroll(axis, delta);
}

void CEnzuiRecorderConsentProtocol::bindManager(wl_client* client, void* data, uint32_t version, uint32_t id) {
    const auto MANAGER = m_managers.emplace_back(makeShared<CEnzuiRecorderConsentV1>(client, version, id)).get();
    if UNLIKELY (!MANAGER->resource()) {
        m_managers.pop_back();
        wl_client_post_no_memory(client);
        return;
    }

    const auto REMOVE = [this](CEnzuiRecorderConsentV1* resource) { std::erase_if(m_managers, [&](const auto& other) { return other.get() == resource; }); };
    MANAGER->setDestroy(REMOVE);
    MANAGER->setOnDestroy(REMOVE);
    MANAGER->setGetSession([this](CEnzuiRecorderConsentV1* resource, uint32_t id, const char* session) {
        const auto&        RECORDERS = PROTO::enzuiRecorder->m_recorders;
        const auto         FOUND     = std::ranges::find_if(RECORDERS, [&](const auto& recorder) { return !recorder->m_session.empty() && recorder->m_session == session; });
        WP<CEnzuiRecorder> recorder;
        if (FOUND != RECORDERS.end())
            recorder = *FOUND;
        const auto SESSION = m_sessions.emplace_back(makeShared<CEnzuiRecorderSession>(resource->client(), resource->version(), id, recorder));
        SESSION->m_self    = SESSION;
        if UNLIKELY (!SESSION->good()) {
            m_sessions.pop_back();
            wl_client_post_no_memory(resource->client());
        }
    });
}
