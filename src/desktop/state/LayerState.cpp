#include "LayerState.hpp"
#include "../../event/EventBus.hpp"
#include "../view/LayerSurface.hpp"

#include <algorithm>

using namespace Desktop;

CLayerState::CLayerState() {
    m_listeners.viewCreate = Event::bus()->m_events.view.create.listen([this](PHLVIEW view) {
        const auto LAYER = View::CLayerSurface::fromView(view);
        if (!LAYER)
            return;

        m_layers.emplace_back(LAYER);
    });
}

const std::vector<PHLLS>& CLayerState::layers() const {
    return m_layers;
}

void CLayerState::removeSafe(PHLLS ls) {
    std::erase_if(m_layers, [&ls](auto& el) { return !el || el == ls; });
}

void CLayerState::clear() {
    // Destroying a view runs hooks that may list views again, so they must
    // already be gone from the list.
    auto views = std::move(m_layers);
    m_layers.clear();
    views.clear();
}

UP<CLayerState>& Desktop::layerState() {
    static UP<CLayerState> state = makeUnique<CLayerState>();
    return state;
}
