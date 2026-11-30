#include "EnzuiLockFocus.hpp"
#include "../managers/SessionLockManager.hpp"
#include "core/Compositor.hpp"

void CEnzuiLockFocusProtocol::bindManager(wl_client* client, void* data, uint32_t version, uint32_t id) {
    const auto RESOURCE = m_resources.emplace_back(makeUnique<CEnzuiLockFocusV1>(client, version, id)).get();
    if (!RESOURCE->resource()) {
        m_resources.pop_back();
        wl_client_post_no_memory(client);
        return;
    }
    RESOURCE->setDestroy([this](auto* resource) { remove(resource); });
    RESOURCE->setOnDestroy([this](auto* resource) { remove(resource); });
    RESOURCE->setSetKeyboardSurface([](auto* resource, wl_resource* surface) {
        if (wl_resource_get_client(surface) == resource->client())
            g_pSessionLockManager->preferKeyboardSurface(CWLSurfaceResource::fromResource(surface));
    });
}

void CEnzuiLockFocusProtocol::remove(CEnzuiLockFocusV1* resource) {
    std::erase_if(m_resources, [resource](const auto& other) { return other.get() == resource; });
}
