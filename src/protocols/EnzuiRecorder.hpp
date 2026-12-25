#pragma once

#include "ImageCaptureSource.hpp"
#include "WaylandProtocol.hpp"
#include "enzui-recorder-consent-v1.hpp"
#include "enzui-recorder-v1.hpp"
#include "../devices/IPointer.hpp"
#include "../helpers/time/Time.hpp"
#include "../managers/eventLoop/EventLoopTimer.hpp"

#include <deque>

enum eEnzuiPointerPlace : uint8_t {
    ENZUI_POINTER_OPEN,
    // The recorder's own controls: presses there are no part of the recording.
    ENZUI_POINTER_CONTROLS,
    // Neither presses, scrolls nor the pointer's position may be recorded.
    ENZUI_POINTER_PRIVATE,
};

struct SEnzuiPointerPlace {
    eEnzuiPointerPlace kind = ENZUI_POINTER_PRIVATE;
    PHLWINDOW          window;
};

// What the pointer is over, private when in doubt.
SEnzuiPointerPlace enzuiPointerPlace();

class CEnzuiRecorderSession;

class CEnzuiRecorder {
  public:
    CEnzuiRecorder(wl_client* client, uint32_t version, uint32_t id);
    ~CEnzuiRecorder();

    bool                      good();
    wl_client*                client();
    void                      press(uint32_t button);
    void                      scroll(wl_pointer_axis axis, double delta);

    std::string               m_session;
    bool                      m_held = false;
    WP<CEnzuiRecorder>        m_self;
    WP<CEnzuiRecorderSession> m_shared;

  private:
    struct SInput {
        Time::steady_tp at;
        Vector2D        place;
        // 0 for a scroll
        uint32_t button = 0;
        Vector2D scroll;
    };

    void add(uint32_t button, const Vector2D& scroll);
    void sendWaiting();

    // The pointer in pixels of the shared picture, unless nothing may be sent.
    std::optional<Vector2D> place();
    // Plugins load during the recording, so the first check is not enough.
    bool                 stillTrusted();

    Time::steady_tp      m_checked;
    bool                 m_refused = false;

    std::deque<SInput>   m_waiting;
    SP<CEventLoopTimer>  m_timer;

    SP<CEnzuiRecorderV1> m_resource;
};

class CEnzuiRecorderSession {
  public:
    CEnzuiRecorderSession(wl_client* client, uint32_t version, uint32_t id, WP<CEnzuiRecorder> recorder);

    bool                      good();

    WP<CEnzuiRecorderSession> m_self;
    WP<CEnzuiRecorder>        m_recorder;
    WP<CImageCaptureSource>   m_source;
    CBox                      m_part;
    bool                      m_held = false;

  private:
    SP<CEnzuiRecorderSessionV1> m_resource;
};

class CEnzuiRecorderProtocol : public IWaylandProtocol {
  public:
    using IWaylandProtocol::IWaylandProtocol;
    void bindManager(wl_client* client, void* data, uint32_t version, uint32_t id) override;

    void press(uint32_t button);
    void scroll(wl_pointer_axis axis, double delta);

  private:
    std::vector<SP<CEnzuiRecorder>> m_recorders;

    friend class CEnzuiRecorder;
    friend class CEnzuiRecorderConsentProtocol;
};

class CEnzuiRecorderConsentProtocol : public IWaylandProtocol {
  public:
    using IWaylandProtocol::IWaylandProtocol;
    void bindManager(wl_client* client, void* data, uint32_t version, uint32_t id) override;

  private:
    std::vector<SP<CEnzuiRecorderConsentV1>> m_managers;
    std::vector<SP<CEnzuiRecorderSession>>   m_sessions;

    friend class CEnzuiRecorderSession;
};

namespace PROTO {
    inline UP<CEnzuiRecorderProtocol>        enzuiRecorder;
    inline UP<CEnzuiRecorderConsentProtocol> enzuiRecorderConsent;
}
