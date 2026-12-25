#pragma once

#include "../helpers/memory/Memory.hpp"
#include "../helpers/time/Time.hpp"
#include "../helpers/math/Math.hpp"
#include "../protocols/types/DataDevice.hpp"
#include <cstdint>
#include <hyprutils/os/FileDescriptor.hpp>
#include <string>
#include <vector>

struct wl_client;
class CWLSurfaceResource;
class CEventLoopTimer;
class CHeldSelection;

// Asks the desktop what a middle click in a text field pastes. The click itself is never
// delayed: only the clicked client's request for the primary selection is held, and it gets
// the selection as usual when the desktop does not answer in time.
class CMiddleClickPaste {
  public:
    static bool enabled();

    void        pressed(wl_client* client, const Vector2D& local);
    void        released();
    void        request(SP<IDataSource> selection, const std::string& mime, Hyprutils::OS::CFileDescriptor fd);
    // Whether the desktop opened something of its own for the click. Answering "no" afterwards
    // repeats the click, so that the client pastes after all. False when it came too late.
    bool answer(uint32_t id, bool opened);

    // The selection for a request from an X11 window, or null when it is not held.
    SP<IDataSource> heldForX11(uint32_t requestor);

  private:
    enum class eState : uint8_t {
        WAITING, // for the client to request text and the desktop to be asked
        ASKED,
        OPENED, // the client gets nothing
        PASTED, // the client gets the selection
    };

    struct SHeld {
        std::string                    mime;
        Hyprutils::OS::CFileDescriptor fd;
    };

    struct SClick {
        uint32_t               id = 0;
        WP<CWLSurfaceResource> surface;
        Vector2D               local;
        Time::steady_tp        time;
        bool                   opened = false;
    };

    void                arm(std::chrono::milliseconds timeout, void (CMiddleClickPaste::*step)());
    void                ask();
    void                paste();
    void                repeat();
    void                click();
    void                finish();

    SP<CHeldSelection>  m_selection;
    SP<CEventLoopTimer> m_timer;
    std::vector<SHeld>  m_held;
    SP<CEventLoopTimer> m_repeatTimer;
    SClick              m_click;
    SClick              m_asked;
    uint32_t            m_x11Client = 0;
    bool                m_x11       = false;
    eState              m_state     = eState::WAITING;
};

inline UP<CMiddleClickPaste> g_pMiddleClickPaste;
