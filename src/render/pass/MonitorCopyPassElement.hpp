#pragma once
#include "PassElement.hpp"

// Copies the monitor for captures and mirrors, before the software cursor is drawn on it.
class CMonitorCopyPassElement : public IPassElement {
  public:
    virtual ~CMonitorCopyPassElement() = default;

    virtual std::vector<UP<IPassElement>> draw();
    virtual bool                          needsLiveBlur();
    virtual bool                          needsPrecomputeBlur();
    virtual bool                          undiscardable();
    virtual bool                          copiesBelow();

    virtual const char*                   passName() {
        return "CMonitorCopyPassElement";
    }

    virtual ePassElementType type() {
        return EK_CUSTOM;
    }
};
