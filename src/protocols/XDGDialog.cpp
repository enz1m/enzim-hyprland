#include "XDGDialog.hpp"
#include "XDGShell.hpp"
#include "../desktop/view/WLSurface.hpp"
#include "../Compositor.hpp"
#include "../desktop/state/WindowState.hpp"
#include "../layout/space/Space.hpp"
#include "../layout/target/Target.hpp"
#include "../workspace/HLWorkspace.hpp"
#include <algorithm>

CXDGDialogV1Resource::CXDGDialogV1Resource(SP<CXdgDialogV1> resource_, SP<CXDGToplevelResource> toplevel_) : m_resource(resource_), m_toplevel(toplevel_) {
    if UNLIKELY (!good())
        return;

    m_resource->setDestroy([this](CXdgDialogV1* r) { PROTO::xdgDialog->destroyResource(this); });
    m_resource->setOnDestroy([this](CXdgDialogV1* r) { PROTO::xdgDialog->destroyResource(this); });

    m_resource->setSetModal([this](CXdgDialogV1* r) {
        if (modal)
            return;
        modal = true;
        updateWindow();
    });

    m_resource->setUnsetModal([this](CXdgDialogV1* r) {
        modal = false;
        updateWindow();
    });
}

void CXDGDialogV1Resource::updateWindow() {
    if UNLIKELY (!m_toplevel || !m_toplevel->m_parent || !m_toplevel->m_parent->m_owner)
        return;

    const auto HLSURFACE = Desktop::View::CWLSurface::fromResource(m_toplevel->m_parent->m_owner->m_surface.lock());
    if UNLIKELY (!HLSURFACE)
        return;

    const auto WINDOW = Desktop::View::CWindow::fromView(HLSURFACE->view());

    if UNLIKELY (!WINDOW)
        return;

    WINDOW->m_ruleApplicator->propertiesChanged(Desktop::Rule::RULE_PROP_MODAL);

    const auto CHILD = m_toplevel->m_window.lock();
    if (!modal || !Desktop::View::validMapped(CHILD) || !CHILD->isFloating() || !WINDOW->m_workspace || CHILD->m_workspace != WINDOW->m_workspace)
        return;

    Desktop::windowState()->raise(CHILD);
    if (!CHILD->m_ruleApplicator->static_.center.value_or(false))
        return;

    const auto TARGET   = CHILD->layoutTarget();
    const auto AREA     = CHILD->m_workspace->space()->workArea(true);
    const auto PARENT   = WINDOW->geometricBox(Desktop::View::IGeometric::GEOMETRIC_GOAL);
    const auto SIZE     = TARGET->position().size();
    const auto CENTERED = PARENT.middle() - SIZE / 2.F;
    const auto X        = std::clamp(CENTERED.x, AREA.x, AREA.x + std::max(0.0, AREA.w - SIZE.x));
    const auto Y        = std::clamp(CENTERED.y, AREA.y, AREA.y + std::max(0.0, AREA.h - SIZE.y));

    TARGET->setPositionGlobal(CBox{{X, Y}, SIZE});
}

bool CXDGDialogV1Resource::good() {
    return m_resource->resource();
}

CXDGWmDialogManagerResource::CXDGWmDialogManagerResource(SP<CXdgWmDialogV1> resource_) : m_resource(resource_) {
    if UNLIKELY (!good())
        return;

    m_resource->setDestroy([this](CXdgWmDialogV1* r) { PROTO::xdgDialog->destroyResource(this); });
    m_resource->setOnDestroy([this](CXdgWmDialogV1* r) { PROTO::xdgDialog->destroyResource(this); });

    m_resource->setGetXdgDialog([](CXdgWmDialogV1* r, uint32_t id, wl_resource* toplevel) {
        auto tl = CXDGToplevelResource::fromResource(toplevel);
        if UNLIKELY (!tl) {
            r->error(-1, "Toplevel inert");
            return;
        }

        const auto RESOURCE = PROTO::xdgDialog->m_dialogs.emplace_back(makeShared<CXDGDialogV1Resource>(makeShared<CXdgDialogV1>(r->client(), r->version(), id), tl));

        if UNLIKELY (!RESOURCE->good()) {
            r->noMemory();
            return;
        }

        tl->m_dialog = RESOURCE;
    });
}

bool CXDGWmDialogManagerResource::good() {
    return m_resource->resource();
}

CXDGDialogProtocol::CXDGDialogProtocol(const wl_interface* iface, const int& ver, const std::string& name) : IWaylandProtocol(iface, ver, name) {
    ;
}

void CXDGDialogProtocol::bindManager(wl_client* client, void* data, uint32_t ver, uint32_t id) {
    const auto RESOURCE = m_managers.emplace_back(makeShared<CXDGWmDialogManagerResource>(makeShared<CXdgWmDialogV1>(client, ver, id)));

    if UNLIKELY (!RESOURCE->good()) {
        wl_client_post_no_memory(client);
        return;
    }
}

void CXDGDialogProtocol::destroyResource(CXDGWmDialogManagerResource* res) {
    std::erase_if(m_managers, [&](const auto& other) { return other.get() == res; });
}

void CXDGDialogProtocol::destroyResource(CXDGDialogV1Resource* res) {
    std::erase_if(m_dialogs, [&](const auto& other) { return other.get() == res; });
}
