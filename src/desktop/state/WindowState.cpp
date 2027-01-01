#include "WindowState.hpp"
#include "../../event/EventBus.hpp"
#include "../../render/Renderer.hpp"
#include "../view/window/Window.hpp"
#include "../view/window/WindowFullscreenPolicy.hpp"
#include "../view/window/WindowPresentation.hpp"
#include "../../managers/fullscreen/FullscreenController.hpp"

#include <algorithm>
#include <ranges>

using namespace Desktop;

CWindowState::CWindowState() {
    m_listeners.viewCreate = Event::bus()->m_events.view.create.listen([this](PHLVIEW view) {
        const auto WINDOW = View::CWindow::fromView(view);
        if (!WINDOW)
            return;

        m_windows.emplace_back(WINDOW);
    });
}

void CWindowState::removeSafe(PHLWINDOW w) {
    std::erase_if(m_windows, [&w](auto& el) { return !el || el == w; });
}

const std::vector<PHLWINDOW>& CWindowState::windows() const {
    return m_windows;
}

CWindowQuery CWindowState::query() const {
    return CWindowQuery{*this};
}

bool CWindowState::groupsLocked() const {
    return m_groupsLocked;
}

void CWindowState::setGroupsLocked(bool locked) {
    m_groupsLocked = locked;
}

void CWindowState::raise(PHLWINDOW w) {
    moveToZ(w, true);
}

void CWindowState::lower(PHLWINDOW w) {
    moveToZ(w, false);
}

void CWindowState::swapOrder(PHLWINDOW a, PHLWINDOW b) {
    auto first = std::ranges::find(m_windows, a);
    auto second = std::ranges::find(m_windows, b);
    if (first == m_windows.end() || second == m_windows.end())
        return;
    std::iter_swap(first, second);
    if (a->m_monitor) g_pHyprRenderer->damageMonitor(a->m_monitor.lock());
    if (b->m_monitor) g_pHyprRenderer->damageMonitor(b->m_monitor.lock());
}

void CWindowState::moveToZ(PHLWINDOW w, bool top) {
    if (!View::validMapped(w) || m_windows.empty())
        return;

    w->fullscreenPolicy().setAllowedOverFullscreen(top);
    w->updateFullscreenInputState();
    *w->presentation().alpha(View::WINDOW_ALPHA_FULLSCREEN) = w->isBlockedByFullscreen() ? 0.F : 1.F;

    auto moveSingleToZ = [&](PHLWINDOW pw) -> void {
        if (top)
            moveToTop(pw);
        else
            moveToBottom(pw);

        if (pw->mapped())
            g_pHyprRenderer->damageMonitor(pw->m_monitor.lock());
    };

    std::vector<PHLWINDOW> toMove;

    auto                   collectTransientStack = [&](PHLWINDOW pw, auto&& collectTransientStack) -> void {
        if (top)
            toMove.emplace_back(pw);
        else
            toMove.insert(toMove.begin(), pw);

        for (auto const& other : m_windows) {
            if (other->mapped() && !other->isHidden() && other->backend().parent() == pw && other != pw && std::ranges::find(toMove, other) == toMove.end())
                collectTransientStack(other, collectTransientStack);
        }
    };

    collectTransientStack(w, collectTransientStack);
    // Keep mapped transients above a fullscreen parent when raising the parent.
    if (top && w->m_workspace && Fullscreen::controller()->getFullscreenWindow(w->m_workspace, true) == w) {
        for (auto const& other : m_windows) {
            if (other->m_workspace != w->m_workspace || !other->fullscreenPolicy().allowedOverFullscreen() || std::ranges::contains(toMove, other))
                continue;

            other->fullscreenPolicy().setAllowedOverFullscreen(false);
            other->updateFullscreenInputState();
            *other->presentation().alpha(View::WINDOW_ALPHA_FULLSCREEN) = other->isBlockedByFullscreen() ? 0.F : 1.F;
            g_pHyprRenderer->damageWindow(other);
        }
    }
    for (auto const& it : toMove) {
        if (it != (top ? m_windows.back() : m_windows.front()))
            moveSingleToZ(it);
    }
}

void CWindowState::moveToTop(PHLWINDOW w) {
    if (!w || m_windows.empty() || m_windows.back() == w)
        return;

    for (auto it = m_windows.begin(); it != m_windows.end(); ++it) {
        if (*it != w)
            continue;

        std::rotate(it, it + 1, m_windows.end());
        return;
    }
}

void CWindowState::moveToBottom(PHLWINDOW w) {
    if (!w || m_windows.empty() || m_windows.front() == w)
        return;

    for (auto it = m_windows.rbegin(); it != m_windows.rend(); ++it) {
        if (*it != w)
            continue;

        std::rotate(it, it + 1, m_windows.rend());
        return;
    }
}

void CWindowState::clear() {
    // Destroying a view runs hooks that may list views again, so they must
    // already be gone from the list.
    auto views = std::move(m_windows);
    m_windows.clear();
    views.clear();
}

UP<CWindowState>& Desktop::windowState() {
    static UP<CWindowState> state = makeUnique<CWindowState>();
    return state;
}
