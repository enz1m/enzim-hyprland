#include "../../render/OpenGL.hpp"
#include "ScreenshareManager.hpp"
#include "../../render/Renderer.hpp"
#include "../../Compositor.hpp"
#include "../../desktop/view/window/Window.hpp"
#include "../../protocols/core/Seat.hpp"
#include "../../state/MonitorState.hpp"
#include "../SessionLockManager.hpp"

using namespace Screenshare;

CScreenshareManager::CScreenshareManager() {
    ;
}

void CScreenshareManager::suspendCapture() {
    auto pending = std::exchange(m_pendingFrames, {});
    // Client-owned DMA buffers must have no queued desktop writes past this transition.
    if (const auto gl = g_pHyprRenderer->glBackend()) {
        gl->makeEGLCurrent();
        glFinish();
    }

    for (const auto& session : m_sessions) {
        if (session) {
            session->m_tempFB.reset();
            session->screenshareEvents(false);
        }
    }

    for (const auto& frame : pending) {
        if (!frame)
            continue;
        frame->m_submission.release();
        if (frame->done())
            continue;
        frame->m_failed = true;
        if (auto callback = std::exchange(frame->m_callback, {}))
            callback(RESULT_NOT_COPIED);
    }
}

void CScreenshareManager::onOutputCommit(PHLMONITOR monitor, const CRegion& damage) {
    std::erase_if(m_sessions, [](const auto& session) { return session.expired(); });

    for (const auto& session : m_sessions) {
        if (!session || session->m_stopped || session->monitor() != monitor)
            continue;

        const bool frameWaiting = std::ranges::any_of(
            m_pendingFrames, [&](const WP<CScreenshareFrame>& frame) { return !frame.expired() && frame->m_shared && !frame->done() && frame->m_session == session; });
        session->m_undeliveredDamage.onOutputCommit(damage, frameWaiting);
    }

    std::ranges::for_each(m_pendingFrames, [&](WP<CScreenshareFrame>& frame) {
        if (frame.expired() || !frame->m_shared || frame->done())
            return;

        if (frame->m_session->monitor() != monitor || g_pSessionLockManager->isSessionLocked() || g_pSessionLockManager->forcesOpaqueLock())
            return;

        if (frame->m_session->m_type == SHARE_WINDOW) {
            CBox geometry = frame->m_session->m_window->geometricBox(Desktop::View::IGeometric::GEOMETRIC_CURRENT);
            if (geometry.intersection({monitor->m_position, monitor->m_size}).empty())
                return;
        }

        frame->copy();
    });

    std::erase_if(m_pendingFrames, [&](const WP<CScreenshareFrame>& frame) { return frame.expired() || frame->done(); });
}

UP<CScreenshareSession> CScreenshareManager::newSession(wl_client* client, PHLMONITOR monitor) {
    if UNLIKELY (!CCaptureTarget::available(monitor, *State::monitorState())) {
        LOG(Log::ERR, "Client requested sharing of a monitor that is gone");
        return nullptr;
    }

    UP<CScreenshareSession> session = UP<CScreenshareSession>(new CScreenshareSession(monitor, client));

    session->m_self = session;
    m_sessions.emplace_back(session);

    return session;
}

UP<CScreenshareSession> CScreenshareManager::newSession(wl_client* client, PHLMONITOR monitor, CBox captureRegion) {
    if UNLIKELY (!CCaptureTarget::available(monitor, *State::monitorState())) {
        LOG(Log::ERR, "Client requested sharing of a monitor that is gone");
        return nullptr;
    }

    UP<CScreenshareSession> session = UP<CScreenshareSession>(new CScreenshareSession(monitor, captureRegion, client));

    session->m_self = session;
    m_sessions.emplace_back(session);

    return session;
}

UP<CScreenshareSession> CScreenshareManager::newSession(wl_client* client, PHLWINDOW window) {
    if UNLIKELY (!window || !window->mapped()) {
        LOG(Log::ERR, "Client requested sharing of window that is gone or not shareable!");
        return nullptr;
    }

    UP<CScreenshareSession> session = UP<CScreenshareSession>(new CScreenshareSession(window, client));

    if UNLIKELY (!session->isActive()) {
        LOG(Log::ERR, "Screenshare session stopped during setup, not sharing");
        return nullptr;
    }

    session->m_self = session;
    m_sessions.emplace_back(session);

    return session;
}

UP<CCursorshareSession> CScreenshareManager::newCursorSession(wl_client* client, WP<CWLPointerResource> pointer) {
    if (g_pSessionLockManager->isSessionLocked() || g_pSessionLockManager->forcesOpaqueLock())
        return nullptr;

    UP<CCursorshareSession> session = UP<CCursorshareSession>(new CCursorshareSession(client, pointer));

    session->m_self = session;
    m_cursorSessions.emplace_back(session);

    return session;
}

WP<CScreenshareSession> CScreenshareManager::getManagedSession(wl_client* client, PHLMONITOR monitor) {
    return getManagedSession(SHARE_MONITOR, client, monitor, nullptr, {});
}

WP<CScreenshareSession> CScreenshareManager::getManagedSession(wl_client* client, PHLMONITOR monitor, CBox captureBox) {

    return getManagedSession(SHARE_REGION, client, monitor, nullptr, captureBox);
}

WP<CScreenshareSession> CScreenshareManager::getManagedSession(wl_client* client, PHLWINDOW window, bool titleBar) {
    return getManagedSession(SHARE_WINDOW, client, nullptr, window, {}, titleBar);
}

WP<CScreenshareSession> CScreenshareManager::getManagedSession(eScreenshareType type, wl_client* client, PHLMONITOR monitor, PHLWINDOW window, CBox captureBox, bool titleBar) {
    if (type == SHARE_NONE || (type != SHARE_WINDOW && !CCaptureTarget::available(monitor, *State::monitorState())))
        return {};

    if UNLIKELY (type == SHARE_WINDOW && (!window || !window->mapped())) {
        LOG(Log::ERR, "Client requested sharing of window that is gone or not shareable!");
        return {};
    }

    auto it = std::ranges::find_if(m_managedSessions, [&](const auto& session) {
        if (session->m_session->m_client != client || session->m_session->m_type != type)
            return false;

        switch (type) {
            case SHARE_MONITOR: return session->m_session->m_monitor == monitor;
            case SHARE_WINDOW: return session->m_session->m_window == window && session->m_session->m_titleBar == titleBar;
            case SHARE_REGION: return session->m_session->m_monitor == monitor && session->m_session->m_captureBox == captureBox;
            case SHARE_NONE:
            default: return false;
        }

        return false;
    });

    if (it == m_managedSessions.end()) {
        UP<CScreenshareSession> session;
        switch (type) {
            case SHARE_MONITOR: session = UP<CScreenshareSession>(new CScreenshareSession(monitor, client)); break;
            case SHARE_WINDOW: session = UP<CScreenshareSession>(new CScreenshareSession(window, client, titleBar)); break;
            case SHARE_REGION: session = UP<CScreenshareSession>(new CScreenshareSession(monitor, captureBox, client)); break;
            case SHARE_NONE:
            default: return {};
        }

        if UNLIKELY (!session->isActive()) {
            LOG(Log::ERR, "Screenshare session stopped during setup, not sharing");
            return {};
        }

        session->m_self = session;
        m_sessions.emplace_back(session);

        it = m_managedSessions.emplace(m_managedSessions.end(), makeUnique<SManagedSession>(std::move(session)));

        auto& managed            = *it;
        managed->stoppedListener = managed->m_session->m_events.stopped.listen([managed = WP<SManagedSession>(managed)]() {
            if (!managed)
                return;

            const auto& session = managed->m_session;
            std::erase_if(Screenshare::mgr()->m_managedSessions, [&session](const auto& s) { return s && s->m_session.get() == session.get(); });
        });
    }

    return (*it)->m_session;
}

bool CScreenshareManager::isOutputBeingSSd(PHLMONITOR monitor) {
    return std::ranges::any_of(m_sessions, [monitor](const auto& s) {
        if (!s)
            return false;
        return s->isActive() && (s->m_type == SHARE_MONITOR || s->m_type == SHARE_REGION) && s->m_monitor == monitor;
    });
}

bool CScreenshareManager::outputNeedsCopyFB(PHLMONITOR monitor) {
    return m_blockers->hasSubmissions() && outputCopyFBState(monitor).needsCopyFB();
}

CScreenshareManager::SOutputCopyFBState CScreenshareManager::outputCopyFBState(PHLMONITOR monitor) {
    SOutputCopyFBState state;

    for (const auto& session : m_sessions) {
        if (!session || !session->isActive() || (session->m_type != SHARE_MONITOR && session->m_type != SHARE_REGION) || session->m_monitor != monitor)
            continue;

        state.activeSessions++;
        if (session->m_capture->sharing())
            state.sharingSessions++;

        if (session->m_type == SHARE_MONITOR)
            state.monitorSessions++;
        else if (session->m_type == SHARE_REGION)
            state.regionSessions++;
    }

    for (const auto& frame : m_pendingFrames) {
        if (!frame || frame->done() || !frame->m_shared || frame->m_session->monitor() != monitor)
            continue;

        if (frame->m_session->m_type == SHARE_MONITOR) {
            state.pendingFrames++;
            state.pendingMonitorFrames++;
        } else if (frame->m_session->m_type == SHARE_REGION) {
            state.pendingFrames++;
            state.pendingRegionFrames++;
        } else if (frame->m_session->m_type == SHARE_WINDOW) {
            state.pendingFrames++;
            state.pendingWindowFrames++;
        }
    }

    return state;
}

CScreenshareManager::SManagedSession::SManagedSession(UP<CScreenshareSession>&& session) : m_session(std::move(session)) {
    // a new client can get a freed client's address and inherit its managed session.
    // stop on client destroy so that we never inherit a stale one, as it won't block DS.
    wl_list_init(&clientDestroyListener.link);
    clientDestroyListener.notify = [](wl_listener* listener, void* data) {
        SManagedSession* managed = wl_container_of(listener, managed, clientDestroyListener);
        wl_list_remove(&listener->link);
        wl_list_init(&listener->link);
        managed->m_session->stop();
    };

    if (m_session->m_client)
        wl_client_add_destroy_listener(m_session->m_client, &clientDestroyListener);
}

CScreenshareManager::SManagedSession::~SManagedSession() {
    wl_list_remove(&clientDestroyListener.link);
}
