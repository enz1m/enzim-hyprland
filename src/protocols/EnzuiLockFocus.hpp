#pragma once

#include "WaylandProtocol.hpp"
#include "enzui-lock-focus-v1.hpp"

class CEnzuiLockFocusProtocol : public IWaylandProtocol {
  public:
    using IWaylandProtocol::IWaylandProtocol;
    void bindManager(wl_client* client, void* data, uint32_t version, uint32_t id) override;

  private:
    void                               remove(CEnzuiLockFocusV1* resource);
    std::vector<UP<CEnzuiLockFocusV1>> m_resources;
};

namespace PROTO {
    inline UP<CEnzuiLockFocusProtocol> enzuiLockFocus;
}
