#include "MonitorCopyPassElement.hpp"
#include "../OpenGL.hpp"
#include "../Renderer.hpp"

std::vector<UP<IPassElement>> CMonitorCopyPassElement::draw() {
    auto& data = g_pHyprRenderer->m_renderData;
    data.currentWindow.reset();
    data.surface.reset();
    data.clipBox = {};
    Render::GL::g_pHyprOpenGL->copyForMirror({{}, data.pMonitor->m_transformedSize});
    return {};
}

bool CMonitorCopyPassElement::needsLiveBlur() {
    return false;
}

bool CMonitorCopyPassElement::needsPrecomputeBlur() {
    return false;
}

bool CMonitorCopyPassElement::undiscardable() {
    return true;
}

bool CMonitorCopyPassElement::copiesBelow() {
    return true;
}
