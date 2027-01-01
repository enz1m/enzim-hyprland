#include "ProtocolManager.hpp"
#include "EnzuiShellIds.hpp"
#ifdef ENZREMOTE_SHARED_DESKTOP
#include "RemoteDesktop.hpp"
#endif

#include "../config/ConfigValue.hpp"

#include "../protocols/TearingControl.hpp"
#include "../protocols/FractionalScale.hpp"
#include "../protocols/XDGOutput.hpp"
#include "../protocols/CursorShape.hpp"
#include "../protocols/IdleInhibit.hpp"
#include "../protocols/RelativePointer.hpp"
#include "../protocols/XDGDecoration.hpp"
#include "../protocols/AlphaModifier.hpp"
#include "../protocols/GammaControl.hpp"
#include "../protocols/ForeignToplevel.hpp"
#include "../protocols/PointerGestures.hpp"
#include "../protocols/ForeignToplevelWlr.hpp"
#include "../protocols/ShortcutsInhibit.hpp"
#include "../protocols/TextInputV3.hpp"
#include "../protocols/PointerConstraints.hpp"
#include "../protocols/OutputPower.hpp"
#include "../protocols/XDGActivation.hpp"
#include "../protocols/IdleNotify.hpp"
#include "../protocols/LockNotify.hpp"
#include "../protocols/SessionLock.hpp"
#include "../protocols/InputMethodV2.hpp"
#include "../protocols/EnzuiLockFocus.hpp"
#include "../protocols/EnzuiRecorder.hpp"
#include "../protocols/EnzuiTextCommit.hpp"
#include "enzui-assistant-input-v1.hpp"
#include "../protocols/VirtualKeyboard.hpp"
#include "../protocols/VirtualPointer.hpp"
#include "../protocols/OutputManagement.hpp"
#include "../protocols/ServerDecorationKDE.hpp"
#include "../protocols/FocusGrab.hpp"
#include "../protocols/Tablet.hpp"
#include "../protocols/LayerShell.hpp"
#include "../protocols/PresentationTime.hpp"
#include "../protocols/XDGShell.hpp"
#include "../protocols/DataDeviceWlr.hpp"
#include "../protocols/PrimarySelection.hpp"
#include "../protocols/XWaylandShell.hpp"
#include "../protocols/Viewporter.hpp"
#include "../protocols/MesaDRM.hpp"
#include "../protocols/LinuxDMABUF.hpp"
#include "../protocols/DRMLease.hpp"
#include "../protocols/DRMSyncobj.hpp"
#include "../protocols/Screencopy.hpp"
#include "../protocols/ToplevelExport.hpp"
#include "../protocols/ToplevelMapping.hpp"
#include "../protocols/TextInputV1.hpp"
#include "../protocols/GlobalShortcuts.hpp"
#include "../protocols/XDGDialog.hpp"
#include "../protocols/SinglePixel.hpp"
#include "../protocols/SecurityContext.hpp"
#include "../protocols/CTMControl.hpp"
#include "../protocols/InputCapture.hpp"
#include "../protocols/HyprlandSurface.hpp"
#include "../protocols/ImageCaptureSource.hpp"
#include "../protocols/ImageCopyCapture.hpp"
#include "../protocols/BackgroundEffect.hpp"
#include "../protocols/core/Seat.hpp"
#include "../protocols/core/DataDevice.hpp"
#include "../protocols/core/Compositor.hpp"
#include "../protocols/core/Subcompositor.hpp"
#include "../protocols/core/Output.hpp"
#include "../protocols/core/Shm.hpp"
#include "../protocols/ColorManagement.hpp"
#include "../protocols/ContentType.hpp"
#include "../protocols/XDGTag.hpp"
#include "../protocols/XDGBell.hpp"
#include "../protocols/Hotkey.hpp"
#include "../protocols/ExtWorkspace.hpp"
#include "../protocols/ExtDataDevice.hpp"
#include "../protocols/PointerWarp.hpp"
#include "../protocols/Fifo.hpp"
#include "../protocols/CommitTiming.hpp"
#include "../protocols/XDGForeignV2.hpp"

#include "../output/Monitor.hpp"
#include "../state/MonitorState.hpp"
#include "../desktop/view/LayerSurface.hpp"
#include "../ipc/s2/S2.hpp"
#include "../event/EventBus.hpp"
#include "../render/Renderer.hpp"
#include "../Compositor.hpp"
#include "content-type-v1.hpp"

#include <aquamarine/buffer/Buffer.hpp>
#include <xf86drm.h>
#include <aquamarine/backend/Backend.hpp>
#include <hyprutils/memory/UniquePtr.hpp>

// ********************************************************************************************
// * IMPORTANT: make sure to .reset() any protocol UP's you create! (put reset in destructor) *
// * otherwise Hyprland might crash when exiting.                                             *
// ********************************************************************************************

// Retire the old wl_output global for `name` before a new one takes its map slot.
// It must NOT be destroyed while clients still hold resources bound to it: destroying
// them server-side makes each client's in-flight wl_output.release an "invalid object"
// protocol error, fatally disconnecting every bound client (mass client kill on a fast
// monitor unplug/replug, e.g. a power blip on an external screen).
static void retireOutputGlobal(const std::string& name) {
    if (!PROTO::outputs.contains(name))
        return;

    auto old = PROTO::outputs.at(name);
    PROTO::outputs.erase(name);

    if (!old->isDefunct())
        old->remove();

    if (old->hasBoundResources())
        PROTO::defunctOutputs.emplace_back(old);
}

void CProtocolManager::onMonitorModeChange(PHLMONITOR pMonitor) {
    const bool ISMIRROR = pMonitor->isMirror();

    // onModeChanged we check if the current mirror status matches the global.
    // mirrored outputs should have their global removed, as they are not physical parts of the
    // layout.

    if (ISMIRROR && PROTO::outputs.contains(pMonitor->m_name))
        PROTO::outputs.at(pMonitor->m_name)->remove();
    else if (!ISMIRROR && (!PROTO::outputs.contains(pMonitor->m_name) || PROTO::outputs.at(pMonitor->m_name)->isDefunct())) {
        retireOutputGlobal(pMonitor->m_name);
        auto p = PROTO::outputs.emplace(pMonitor->m_name,
                                        makeShared<CWLOutputProtocol>(&wl_output_interface, 4, std::format("WLOutput ({})", pMonitor->m_name), pMonitor->m_self.lock()));
        p.first->second->m_self = p.first->second;
    }

    if (PROTO::colorManagement && g_pCompositor->shouldChangePreferredImageDescription()) {
        LOG(Log::ERR, "FIXME: color management protocol is enabled, need a preferred image description id");
        PROTO::colorManagement->onImagePreferredChanged(0);
    }
}

namespace EnzuiAdmission {
    void bindAssistantInput(wl_client* client, uint32_t version, uint32_t id);
}

class CEnzuiAssistantInputProtocol : public IWaylandProtocol {
  public:
    using IWaylandProtocol::IWaylandProtocol;
    void bindManager(wl_client* client, void*, uint32_t version, uint32_t id) override {
        EnzuiAdmission::bindAssistantInput(client, version, id);
    }
};

static UP<CEnzuiAssistantInputProtocol> assistantInputProtocol;

CProtocolManager::CProtocolManager() {

    static const auto PENABLECM = CConfigValue<Config::INTEGER>("render:cm_enabled");
    static const auto PDEBUGCM  = CConfigValue<Config::INTEGER>("debug:full_cm_proto");
    static const auto PCMV1_2   = CConfigValue<Config::INTEGER>("experimental:wp_cm_1_2");
    static const auto PENABLECT = CConfigValue<Config::INTEGER>("render:commit_timing_enabled");

    // Outputs are a bit dumb, we have to agree.
    static auto P = Event::bus()->m_events.monitor.added.listen([this](PHLMONITOR M) {
        // ignore mirrored outputs. I don't think this will ever be hit as mirrors are applied after
        // this event is emitted iirc.
        if (M->isMirror())
            return;

        retireOutputGlobal(M->m_name);

        auto ref = makeShared<CWLOutputProtocol>(&wl_output_interface, 4, std::format("WLOutput ({})", M->m_name), M->m_self.lock());
        PROTO::outputs.emplace(M->m_name, ref);
        ref->m_self = ref;

        m_modeChangeListeners[M->m_name] = M->m_events.modeChanged.listen([this, M] { onMonitorModeChange(M); });
    });

    static auto P2 = Event::bus()->m_events.monitor.removed.listen([this](PHLMONITOR M) {
        if (!PROTO::outputs.contains(M->m_name))
            return;
        PROTO::outputs.at(M->m_name)->remove();
        m_modeChangeListeners.erase(M->m_name);
    });

    // Core
    PROTO::seat          = makeUnique<CWLSeatProtocol>(&wl_seat_interface, 9, "WLSeat");
    PROTO::data          = makeUnique<CWLDataDeviceProtocol>(&wl_data_device_manager_interface, 3, "WLDataDevice");
    PROTO::compositor    = makeUnique<CWLCompositorProtocol>(&wl_compositor_interface, 6, "WLCompositor");
    PROTO::subcompositor = makeUnique<CWLSubcompositorProtocol>(&wl_subcompositor_interface, 1, "WLSubcompositor");
    PROTO::shm           = makeUnique<CWLSHMProtocol>(&wl_shm_interface, 2, "WLSHM");

    // Extensions
    PROTO::viewport            = makeUnique<CViewporterProtocol>(&wp_viewporter_interface, 1, "Viewporter");
    PROTO::tearing             = makeUnique<CTearingControlProtocol>(&wp_tearing_control_manager_v1_interface, 1, "TearingControl");
    PROTO::fractional          = makeUnique<CFractionalScaleProtocol>(&wp_fractional_scale_manager_v1_interface, 1, "FractionalScale");
    PROTO::xdgOutput           = makeUnique<CXDGOutputProtocol>(&zxdg_output_manager_v1_interface, 3, "XDGOutput");
    PROTO::cursorShape         = makeUnique<CCursorShapeProtocol>(&wp_cursor_shape_manager_v1_interface, 2, "CursorShape");
    PROTO::idleInhibit         = makeUnique<CIdleInhibitProtocol>(&zwp_idle_inhibit_manager_v1_interface, 1, "IdleInhibit");
    PROTO::relativePointer     = makeUnique<CRelativePointerProtocol>(&zwp_relative_pointer_manager_v1_interface, 1, "RelativePointer");
    PROTO::xdgDecoration       = makeUnique<CXDGDecorationProtocol>(&zxdg_decoration_manager_v1_interface, 2, "XDGDecoration");
    PROTO::alphaModifier       = makeUnique<CAlphaModifierProtocol>(&wp_alpha_modifier_v1_interface, 1, "AlphaModifier");
    PROTO::gamma               = makeUnique<CGammaControlProtocol>(&zwlr_gamma_control_manager_v1_interface, 1, "GammaControl");
    PROTO::foreignToplevel     = makeUnique<CForeignToplevelProtocol>(&ext_foreign_toplevel_list_v1_interface, 1, "ForeignToplevel");
    PROTO::pointerGestures     = makeUnique<CPointerGesturesProtocol>(&zwp_pointer_gestures_v1_interface, 3, "PointerGestures");
    PROTO::foreignToplevelWlr  = makeUnique<CForeignToplevelWlrProtocol>(&zwlr_foreign_toplevel_manager_v1_interface, 3, "ForeignToplevelWlr");
    PROTO::shortcutsInhibit    = makeUnique<CKeyboardShortcutsInhibitProtocol>(&zwp_keyboard_shortcuts_inhibit_manager_v1_interface, 1, "ShortcutsInhibit");
    PROTO::textInputV1         = makeUnique<CTextInputV1Protocol>(&zwp_text_input_manager_v1_interface, 1, "TextInputV1");
    PROTO::textInputV3         = makeUnique<CTextInputV3Protocol>(&zwp_text_input_manager_v3_interface, 1, "TextInputV3");
    PROTO::constraints         = makeUnique<CPointerConstraintsProtocol>(&zwp_pointer_constraints_v1_interface, 1, "PointerConstraints");
    PROTO::outputPower         = makeUnique<COutputPowerProtocol>(&zwlr_output_power_manager_v1_interface, 1, "OutputPower");
    PROTO::activation          = makeUnique<CXDGActivationProtocol>(&xdg_activation_v1_interface, 1, "XDGActivation");
    PROTO::idle                = makeUnique<CIdleNotifyProtocol>(&ext_idle_notifier_v1_interface, 2, "IdleNotify");
    PROTO::lockNotify          = makeUnique<CLockNotifyProtocol>(&hyprland_lock_notifier_v1_interface, 1, "IdleNotify");
    PROTO::sessionLock         = makeUnique<CSessionLockProtocol>(&ext_session_lock_manager_v1_interface, 1, "SessionLock");
    PROTO::enzuiLockFocus      = makeUnique<CEnzuiLockFocusProtocol>(&enzui_lock_focus_v1_interface, 1, "EnzuiLockFocus");
    PROTO::ime                 = makeUnique<CInputMethodV2Protocol>(&zwp_input_method_manager_v2_interface, 1, "IMEv2");
    assistantInputProtocol     = makeUnique<CEnzuiAssistantInputProtocol>(&enzui_assistant_input_v1_interface, 2, "EnzuiAssistantInput");
    PROTO::enzuiTextCommit     = makeUnique<CEnzuiTextCommitProtocol>(&enzui_text_commit_v1_interface, 1, "EnzuiTextCommit");
    PROTO::enzuiRecorder        = makeUnique<CEnzuiRecorderProtocol>(&enzui_recorder_v1_interface, 1, "EnzuiRecorder");
    PROTO::enzuiRecorderConsent = makeUnique<CEnzuiRecorderConsentProtocol>(&enzui_recorder_consent_v1_interface, 1, "EnzuiRecorderConsent");
    PROTO::virtualKeyboard     = makeUnique<CVirtualKeyboardProtocol>(&zwp_virtual_keyboard_manager_v1_interface, 1, "VirtualKeyboard");
    PROTO::virtualPointer      = makeUnique<CVirtualPointerProtocol>(&zwlr_virtual_pointer_manager_v1_interface, 2, "VirtualPointer");
    PROTO::outputManagement    = makeUnique<COutputManagementProtocol>(&zwlr_output_manager_v1_interface, 4, "OutputManagement");
    PROTO::serverDecorationKDE = makeUnique<CServerDecorationKDEProtocol>(&org_kde_kwin_server_decoration_manager_interface, 1, "ServerDecorationKDE");
    PROTO::focusGrab           = makeUnique<CFocusGrabProtocol>(&hyprland_focus_grab_manager_v1_interface, 1, "FocusGrab");
    PROTO::tablet              = makeUnique<CTabletV2Protocol>(&zwp_tablet_manager_v2_interface, 1, "TabletV2");
    PROTO::layerShell          = makeUnique<CLayerShellProtocol>(&zwlr_layer_shell_v1_interface, 5, "LayerShell");
    PROTO::presentation        = makeUnique<CPresentationProtocol>(&wp_presentation_interface, 2, "Presentation");
    PROTO::xdgShell            = makeUnique<CXDGShellProtocol>(&xdg_wm_base_interface, 7, "XDGShell");
    PROTO::dataWlr             = makeUnique<CDataDeviceWLRProtocol>(&zwlr_data_control_manager_v1_interface, 2, "DataDeviceWlr");
    PROTO::primarySelection    = makeUnique<CPrimarySelectionProtocol>(&zwp_primary_selection_device_manager_v1_interface, 1, "PrimarySelection");
    PROTO::xwaylandShell       = makeUnique<CXWaylandShellProtocol>(&xwayland_shell_v1_interface, 1, "XWaylandShell");
    PROTO::toplevelMapping     = makeUnique<CToplevelMappingProtocol>(&hyprland_toplevel_mapping_manager_v1_interface, 1, "ToplevelMapping");
    PROTO::globalShortcuts     = makeUnique<CGlobalShortcutsProtocol>(&hyprland_global_shortcuts_manager_v1_interface, 1, "GlobalShortcuts");
    PROTO::xdgDialog           = makeUnique<CXDGDialogProtocol>(&xdg_wm_dialog_v1_interface, 1, "XDGDialog");
    PROTO::singlePixel         = makeUnique<CSinglePixelProtocol>(&wp_single_pixel_buffer_manager_v1_interface, 1, "SinglePixel");
    PROTO::securityContext     = makeUnique<CSecurityContextProtocol>(&wp_security_context_manager_v1_interface, 1, "SecurityContext");
    PROTO::ctm                 = makeUnique<CHyprlandCTMControlProtocol>(&hyprland_ctm_control_manager_v1_interface, 2, "CTMControl");
    PROTO::inputCapture        = makeUnique<CInputCaptureProtocol>(&hyprland_input_capture_manager_v1_interface, 1, "InputCapture");
    PROTO::hyprlandSurface     = makeUnique<CHyprlandSurfaceProtocol>(&hyprland_surface_manager_v1_interface, 2, "HyprlandSurface");
    PROTO::contentType         = makeUnique<CContentTypeProtocol>(&wp_content_type_manager_v1_interface, 1, "ContentType");
    PROTO::xdgTag              = makeUnique<CXDGToplevelTagProtocol>(&xdg_toplevel_tag_manager_v1_interface, 1, "XDGTag");
    PROTO::xdgBell             = makeUnique<CXDGSystemBellProtocol>(&xdg_system_bell_v1_interface, 1, "XDGBell");
    PROTO::hotkey              = makeUnique<CHotkeyProtocol>(&vicinae_hotkey_manager_v1_interface, 1, "Hotkey");
    PROTO::extWorkspace        = makeUnique<CExtWorkspaceProtocol>(&ext_workspace_manager_v1_interface, 1, "ExtWorkspace");
    PROTO::extDataDevice       = makeUnique<CExtDataDeviceProtocol>(&ext_data_control_manager_v1_interface, 1, "ExtDataDevice");
    PROTO::pointerWarp         = makeUnique<CPointerWarpProtocol>(&wp_pointer_warp_v1_interface, 1, "PointerWarp");
    PROTO::fifo                = makeUnique<CFifoProtocol>(&wp_fifo_manager_v1_interface, 1, "Fifo");
    PROTO::xdgForeignExporter  = makeUnique<CXDGForeignExporterProtocolV2>(&zxdg_exporter_v2_interface, 1, "XDGForeignExporter");
    PROTO::xdgForeignImporter  = makeUnique<CXDGForeignImporterProtocolV2>(&zxdg_importer_v2_interface, 1, "XDGForeignImporter");
    PROTO::backgroundEffect    = makeUnique<CBackgroundEffectProtocol>(&ext_background_effect_manager_v1_interface, 1, "BackgroundEffect");

    if (*PENABLECT)
        PROTO::commitTiming = makeUnique<CCommitTimingProtocol>(&wp_commit_timing_manager_v1_interface, 1, "CommitTiming");

    // Screensharing Protocols
    PROTO::screencopy         = makeUnique<CScreencopyProtocol>(&zwlr_screencopy_manager_v1_interface, 3, "Screencopy");
    PROTO::toplevelExport     = makeUnique<CToplevelExportProtocol>(&hyprland_toplevel_export_manager_v1_interface, 2, "ToplevelExport");
    PROTO::imageCaptureSource = makeUnique<CImageCaptureSourceProtocol>(); // ctor inits actual protos, output and toplevel
    PROTO::imageCopyCapture   = makeUnique<CImageCopyCaptureProtocol>(&ext_image_copy_capture_manager_v1_interface, 1, "ImageCopyCapture");

    if (*PENABLECM)
        PROTO::colorManagement = makeUnique<CColorManagementProtocol>(&wp_color_manager_v1_interface, *PCMV1_2 ? 3 : 1, "ColorManagement", *PDEBUGCM);

    // ! please read the top of this file before adding another protocol

    for (auto const& b : g_pCompositor->m_aqBackend->getImplementations()) {
        if (b->type() != Aquamarine::AQ_BACKEND_DRM)
            continue;

        auto lease = makeShared<CDRMLeaseProtocol>(&wp_drm_lease_device_v1_interface, 1, "DRMLease", b);
        if (lease->good())
            PROTO::lease.emplace(lease->getDeviceName(), lease);
        else
            lease.reset();

        if (g_pHyprRenderer->explicitSyncSupported() && !PROTO::sync) {
            if (g_pCompositor->supportsDrmSyncobjTimeline()) {
                PROTO::sync = makeUnique<CDRMSyncobjProtocol>(&wp_linux_drm_syncobj_manager_v1_interface, 1, "DRMSyncobj");
                LOG(Log::DEBUG, "DRM Syncobj Timeline support detected, enabling explicit sync protocol");
            } else
                LOG(Log::WARN, "DRM Syncobj Timeline not supported, skipping explicit sync protocol");
        }
    }

    if (!g_pHyprRenderer->getDRMFormats().empty()) {
        PROTO::mesaDRM  = makeUnique<CMesaDRMProtocol>(&wl_drm_interface, 2, "MesaDRM");
        PROTO::linuxDma = makeUnique<CLinuxDMABufV1Protocol>(&zwp_linux_dmabuf_v1_interface, 5, "LinuxDMABUF");
    } else
        LOG(Log::WARN, "ProtocolManager: Not binding linux-dmabuf and MesaDRM: DMABUF not available");
}

CProtocolManager::~CProtocolManager() {
    // this is dumb but i don't want to replace all 600 PROTO with the right thing

    // Output
    PROTO::outputs.clear();
    PROTO::defunctOutputs.clear();

    // Core
    PROTO::seat.reset();
    PROTO::data.reset();
    PROTO::compositor.reset();
    PROTO::subcompositor.reset();
    PROTO::shm.reset();

    // Extensions
    PROTO::viewport.reset();
    PROTO::tearing.reset();
    PROTO::fractional.reset();
    PROTO::xdgOutput.reset();
    PROTO::cursorShape.reset();
    PROTO::idleInhibit.reset();
    PROTO::relativePointer.reset();
    PROTO::xdgDecoration.reset();
    PROTO::alphaModifier.reset();
    PROTO::gamma.reset();
    PROTO::foreignToplevel.reset();
    PROTO::pointerGestures.reset();
    PROTO::foreignToplevelWlr.reset();
    PROTO::shortcutsInhibit.reset();
    PROTO::textInputV1.reset();
    PROTO::textInputV3.reset();
    PROTO::constraints.reset();
    PROTO::outputPower.reset();
    PROTO::activation.reset();
    PROTO::idle.reset();
    PROTO::lockNotify.reset();
    PROTO::enzuiLockFocus.reset();
    PROTO::sessionLock.reset();
    PROTO::ime.reset();
    assistantInputProtocol.reset();
    PROTO::enzuiTextCommit.reset();
    PROTO::enzuiRecorderConsent.reset();
    PROTO::enzuiRecorder.reset();
    PROTO::virtualKeyboard.reset();
    PROTO::virtualPointer.reset();
    PROTO::outputManagement.reset();
    PROTO::serverDecorationKDE.reset();
    PROTO::focusGrab.reset();
    PROTO::tablet.reset();
    PROTO::layerShell.reset();
    PROTO::presentation.reset();
    PROTO::xdgShell.reset();
    PROTO::dataWlr.reset();
    PROTO::primarySelection.reset();
    PROTO::xwaylandShell.reset();
    PROTO::screencopy.reset();
    PROTO::toplevelExport.reset();
    PROTO::toplevelMapping.reset();
    PROTO::globalShortcuts.reset();
    PROTO::xdgDialog.reset();
    PROTO::singlePixel.reset();
    PROTO::securityContext.reset();
    PROTO::ctm.reset();
    PROTO::inputCapture.reset();
    PROTO::hyprlandSurface.reset();
    PROTO::contentType.reset();
    PROTO::colorManagement.reset();
    PROTO::xdgTag.reset();
    PROTO::xdgBell.reset();
    PROTO::hotkey.reset();
    PROTO::extWorkspace.reset();
    PROTO::extDataDevice.reset();
    PROTO::pointerWarp.reset();
    PROTO::fifo.reset();
    PROTO::xdgForeignExporter.reset();
    PROTO::xdgForeignImporter.reset();
    PROTO::commitTiming.reset();
    PROTO::imageCaptureSource.reset();
    PROTO::backgroundEffect.reset();

    for (auto& [_, lease] : PROTO::lease) {
        lease.reset();
    }
    PROTO::sync.reset();
    PROTO::mesaDRM.reset();
    PROTO::linuxDma.reset();
}

bool CProtocolManager::isGlobalPrivileged(const wl_global* global) {
    if (!global)
        return false;

    for (auto& [k, v] : PROTO::outputs) {
        if (global == v->getGlobal())
            return false;
    }

    // this is a static whitelist of allowed protocols,
    // outputs are dynamic so we checked them above
    // clang-format off
    static const std::vector<wl_global*> ALLOWED_WHITELIST = {
        PROTO::seat->getGlobal(),
        PROTO::data->getGlobal(),
        PROTO::compositor->getGlobal(),
        PROTO::subcompositor->getGlobal(),
        PROTO::shm->getGlobal(),
        PROTO::viewport->getGlobal(),
        // Output names, logical positions and sizes: what wl_output already
        // tells a sandboxed client, in the form toolkits use for scaling.
        PROTO::xdgOutput->getGlobal(),
        PROTO::tearing->getGlobal(),
        PROTO::fractional->getGlobal(),
        PROTO::cursorShape->getGlobal(),
        PROTO::idleInhibit->getGlobal(),
        PROTO::relativePointer->getGlobal(),
        PROTO::xdgDecoration->getGlobal(),
        PROTO::alphaModifier->getGlobal(),
        PROTO::pointerGestures->getGlobal(),
        PROTO::shortcutsInhibit->getGlobal(),
        PROTO::textInputV1->getGlobal(),
        PROTO::textInputV3->getGlobal(),
        PROTO::constraints->getGlobal(),
        PROTO::activation->getGlobal(),
        PROTO::idle->getGlobal(),
        PROTO::serverDecorationKDE->getGlobal(),
        PROTO::tablet->getGlobal(),
        PROTO::presentation->getGlobal(),
        PROTO::xdgShell->getGlobal(),
        PROTO::xdgDialog->getGlobal(),
        PROTO::singlePixel->getGlobal(),
        PROTO::primarySelection->getGlobal(),
		PROTO::hyprlandSurface->getGlobal(),
		PROTO::xdgTag->getGlobal(),
		PROTO::xdgBell->getGlobal(),
        PROTO::fifo->getGlobal(),
        PROTO::commitTiming->getGlobal(),
        PROTO::xdgForeignExporter->getGlobal(),
        PROTO::xdgForeignImporter->getGlobal(),
        PROTO::backgroundEffect->getGlobal(),
        PROTO::sync     ? PROTO::sync->getGlobal()      : nullptr,
        PROTO::mesaDRM  ? PROTO::mesaDRM->getGlobal()   : nullptr,
        PROTO::linuxDma ? PROTO::linuxDma->getGlobal()  : nullptr,
	PROTO::colorManagement ? PROTO::colorManagement->getGlobal() : nullptr,
    };
    // clang-format on

    return std::ranges::find(ALLOWED_WHITELIST, global) == ALLOWED_WHITELIST.end();
}

// Enforced admission binds capture and input grants to verified processes.
// Locking revokes capture helpers and suspends the remote-desktop portal.
#include "SessionLockManager.hpp"
#include "SeatManager.hpp"
#include "input/InputManager.hpp"
#include "../desktop/state/FocusState.hpp"
#include "../ipc/s1/S1.hpp"
#include <sys/stat.h>
#include <dirent.h>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <unordered_map>
#include <array>
#include <charconv>
#include <optional>
#include <utility>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/sysmacros.h>
#include <linux/netlink.h>
#include <linux/openat2.h>
#include <linux/rtnetlink.h>
#include <linux/sock_diag.h>
#include <linux/unix_diag.h>
#include <sched.h>
#include <hyprutils/os/FileDescriptor.hpp>
#ifdef USES_SYSTEMD
#include <systemd/sd-bus.h>
#include <systemd/sd-login.h>
#endif

namespace EnzuiAdmission {
    using Hyprutils::OS::CFileDescriptor;

    static const std::string& setting(const char* name) {
        static const std::unordered_map<std::string, std::string> STARTUP = [] {
            std::unordered_map<std::string, std::string> values;
            for (const auto* key : {"ENZUI_PRIVILEGED_CLIENTS", "ENZUI_SHELL_EXE", "ENZUI_SHELL_LAUNCHER_PID", "ENZUI_SHELL_LAUNCHER_START", "ENZUI_SHELL_LAUNCHER_FD",
                                    "ENZUI_PORTAL_EXES", "ENZUI_PORTAL_INPUT_EXES", "ENZUI_PORTAL_HELPER_EXES", "ENZUI_DEV_PRIVILEGED_EXES", "ENZUI_CONTROL_EXES", "ENZUI_IME_EXES",
                                    "ENZUI_TEXT_COMMIT_EXES", "ENZUI_RECORDER_EXES", "ENZUI_LOCK_EXE", "LD_LIBRARY_PATH"})
                values.emplace(key, getenv(key) ? getenv(key) : "");
            return values;
        }();
        return STARTUP.at(name);
    }

    static bool pidfdAlive(int fd) {
        pollfd interest{.fd = fd, .events = POLLIN};
        return fd >= 0 && poll(&interest, 1, 0) == 0;
    }

    struct SPeer {
        pid_t pid = 0;
        CFileDescriptor handle;
    };

    static SPeer peer(int fd) {
        ucred credentials{};
        socklen_t size = sizeof(credentials);
        if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &credentials, &size) || size != sizeof(credentials) || credentials.pid <= 0 || credentials.uid != getuid())
            return {};
        int handle = -1;
        size = sizeof(handle);
        if (getsockopt(fd, SOL_SOCKET, SO_PEERPIDFD, &handle, &size))
            return {};
        CFileDescriptor owned(handle);
        if (size != sizeof(handle) || fcntl(handle, F_SETFD, FD_CLOEXEC) || !pidfdAlive(handle))
            return {};
        return {.pid = credentials.pid, .handle = std::move(owned)};
    }

    static thread_local const SPeer* controlPeer = nullptr;

    enum eKind : uint8_t {
        KIND_CAPTURE       = 1,
        KIND_INPUT         = 2,
        KIND_INPUT_METHOD  = 4,
        KIND_INPUT_CAPTURE = 8,
        KIND_TEXT_COMMIT    = 16,
    };

    struct SProc {
        pid_t              ppid  = 0;
        unsigned long long start = 0;
    };

    struct SIntent {
        pid_t                                 shell = 0;
        unsigned long long                    shellStart = 0;
        dev_t                                 dev   = 0;
        ino_t                                 ino   = 0;
        uint8_t                               kinds = 0;
        std::chrono::steady_clock::time_point deadline;
    };

    struct SAdmitted {
        wl_listener destroy;
        uint8_t     kinds = 0;
        bool             portalInput = false;
        int         peerHandle = -1;
        wl_event_source* exitSource = nullptr;
        wl_client*  client = nullptr;
    };

    static std::vector<SIntent>                          intents;
    static std::unordered_map<const wl_client*, SAdmitted*> admitted;
    static pid_t                                         shellPid   = 0;
    static unsigned long long                            shellStart = 0;
    static CFileDescriptor                               shellHandle;
    static std::string                                      assistantGeneration;
    static std::string                                      assistantSession;
    static pid_t                                            assistantOwner      = 0;
    static unsigned long long                               assistantOwnerStart = 0;
    static std::vector<UP<CEnzuiAssistantInputV1>>          assistantBindings;
    static CEnzuiAssistantInputV1*                          assistantRoute = nullptr;
    static WP<CVirtualPointerV1Resource>                    assistantPointer;
    static WP<CVirtualKeyboardV1Resource>                   assistantKeyboard;
    static wl_event_source*                                 assistantCloseTimer = nullptr;
    static dev_t                                         shellDevice = 0;
    static ino_t                                         shellInode = 0;

    static bool enforcing() {
        return setting("ENZUI_PRIVILEGED_CLIENTS") == "enforce";
    }

    static uint8_t kindOf(const wl_global* global) {
        const auto* interface = wl_global_get_interface(global);
        if (!interface || !interface->name)
            return 0;
        const std::string_view name{interface->name};
        if (name == "zwlr_screencopy_manager_v1" || name == "hyprland_toplevel_export_manager_v1" || name == "ext_image_copy_capture_manager_v1" ||
            name == "ext_output_image_capture_source_manager_v1" || name == "ext_foreign_toplevel_image_capture_source_manager_v1")
            return KIND_CAPTURE;
        if (name == "zwlr_virtual_pointer_manager_v1")
            return KIND_INPUT;
        if (name == "zwp_virtual_keyboard_manager_v1")
            return KIND_INPUT | KIND_INPUT_METHOD;
        if (name == "zwp_input_method_manager_v2")
            return KIND_INPUT_METHOD;
        if (name == "enzui_text_commit_v1")
            return KIND_TEXT_COMMIT;
        if (name == "hyprland_input_capture_manager_v1")
            return KIND_INPUT_CAPTURE;
        return 0;
    }

    static bool readProc(pid_t pid, SProc& out) {
        std::ifstream stream("/proc/" + std::to_string(pid) + "/stat");
        std::string   text((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>());
        const auto    close = text.rfind(')');
        if (close == std::string::npos)
            return false;
        std::istringstream fields(text.substr(close + 1));
        std::string        field;
        for (int index = 0; fields >> field; ++index) {
            if (index == 0 && (field == "Z" || field == "X"))
                return false;
            if (index == 1)
                out.ppid = std::atoi(field.c_str());
            if (index == 19) {
                out.start = std::strtoull(field.c_str(), nullptr, 10);
                return true;
            }
        }
        return false;
    }

    static bool alive(pid_t pid, unsigned long long start) {
        SProc proc;
        return pid > 0 && readProc(pid, proc) && proc.start == start;
    }

    static bool injected(pid_t pid);
    static bool exeIs(pid_t pid, const std::string& path);
    static bool inode(const std::string& path, dev_t& dev, ino_t& ino);

    template <typename T> static bool number(const std::string& text, T& value) {
        if (text.empty() || text.size() > 20)
            return false;
        const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
        return result.ec == std::errc{} && result.ptr == text.data() + text.size() && value > 0;
    }

    struct SLauncher {
        pid_t pid = 0;
        unsigned long long start = 0;
        CFileDescriptor handle;
    };

    static const SLauncher& launcher() {
        static const SLauncher VERIFIED = [] {
            SLauncher result;
            int inherited = -1;
            if (!number(setting("ENZUI_SHELL_LAUNCHER_PID"), result.pid) || !number(setting("ENZUI_SHELL_LAUNCHER_START"), result.start) ||
                !number(setting("ENZUI_SHELL_LAUNCHER_FD"), inherited) || inherited < 3)
                return SLauncher{};
            // The inherited capability pins the supervisor across PID reuse.
            std::ifstream info("/proc/self/fdinfo/" + std::to_string(inherited));
            std::string line;
            pid_t target = 0;
            while (std::getline(info, line)) {
                if (line.starts_with("Pid:")) {
                    std::istringstream fields(line.substr(4));
                    fields >> target;
                }
            }
            if (target != result.pid || syscall(SYS_pidfd_send_signal, inherited, 0, nullptr, 0) || !pidfdAlive(inherited))
                return SLauncher{};
            result.handle = CFileDescriptor(fcntl(inherited, F_DUPFD_CLOEXEC, 3));
            close(inherited);
            unsetenv("ENZUI_SHELL_LAUNCHER_FD");
            struct stat owner{};
            if (!result.handle.isValid() || stat(("/proc/" + std::to_string(result.pid)).c_str(), &owner) || owner.st_uid != getuid() || !alive(result.pid, result.start))
                return SLauncher{};
            return result;
        }();
        return VERIFIED;
    }

    static bool claimShell(pid_t pid, unsigned long long start, int peerHandle) {
        const auto& parent = launcher();
        SProc proc;
        if (!pidfdAlive(parent.handle.get()) || !readProc(pid, proc) || proc.start != start || proc.ppid != parent.pid || !alive(parent.pid, parent.start) ||
            injected(pid) || !pidfdAlive(peerHandle))
            return false;
        dev_t device = 0;
        ino_t image = 0;
        if (!inode("/proc/" + std::to_string(pid) + "/exe", device, image))
            return false;
        if (shellPid && pidfdAlive(shellHandle.get()))
            return pid == shellPid && start == shellStart && device == shellDevice && image == shellInode;
        if (setting("ENZUI_SHELL_EXE").empty() || !exeIs(pid, setting("ENZUI_SHELL_EXE")))
            return false;
        CFileDescriptor handle(fcntl(peerHandle, F_DUPFD_CLOEXEC, 3));
        if (!handle.isValid() || !pidfdAlive(handle.get()))
            return false;
        intents.clear();
        shellPid   = pid;
        shellStart = start;
        shellHandle = std::move(handle);
        shellDevice = device;
        shellInode = image;
        return true;
    }

    static bool inode(const std::string& path, dev_t& dev, ino_t& ino) {
        struct stat st {};
        if (stat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode))
            return false;
        dev = st.st_dev;
        ino = st.st_ino;
        return true;
    }

    static bool exeIs(pid_t pid, const std::string& path) {
        dev_t exeDev = 0, pathDev = 0;
        ino_t exeIno = 0, pathIno = 0;
        return inode("/proc/" + std::to_string(pid) + "/exe", exeDev, exeIno) && inode(path, pathDev, pathIno) && exeDev == pathDev && exeIno == pathIno;
    }

    static bool exeInList(pid_t pid, const char* variable) {
        const auto& value = setting(variable);
        if (value.empty())
            return false;
        std::stringstream list(value);
        std::string       path;
        while (std::getline(list, path, ':')) {
            if (!path.empty() && path.front() == '/' && exeIs(pid, path))
                return true;
        }
        return false;
    }

    static const CFileDescriptor& sessionSettingsImage() {
        static const CFileDescriptor IMAGE = [] {
            std::stringstream list(setting("ENZUI_CONTROL_EXES"));
            const auto        settings = std::filesystem::path(setting("ENZUI_SHELL_EXE")).parent_path() / "enzimos-settings";
            std::string       path;
            while (std::getline(list, path, ':')) {
                if (settings.is_absolute() && path == settings.native())
                    return CFileDescriptor(open(path.c_str(), O_PATH | O_CLOEXEC));
            }
            return CFileDescriptor{};
        }();
        return IMAGE;
    }

    // Admit the portal only if it owns its name on the compositor's session bus.
    static bool portalOnSessionBus(pid_t pid) {
#ifdef USES_SYSTEMD
        static constexpr std::array NAMES  = {"org.freedesktop.impl.portal.desktop.hyprland", "org.freedesktop.impl.portal.desktop.enzuiremote"};
        sd_bus*                     opened = nullptr;
        if (sd_bus_open_user(&opened) < 0) {
            LOG(Log::ERR, "enzUI admission: session bus unavailable");
            return false;
        }
        const std::unique_ptr<sd_bus, decltype(&sd_bus_flush_close_unref)> bus(opened, sd_bus_flush_close_unref);
        sd_bus_set_method_call_timeout(bus.get(), 500 * 1000);
        for (const auto* name : NAMES) {
            sd_bus_message* received = nullptr;
            const int       result =
                sd_bus_call_method(bus.get(), "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "GetConnectionUnixProcessID", nullptr, &received, "s", name);
            const std::unique_ptr<sd_bus_message, decltype(&sd_bus_message_unref)> reply(received, sd_bus_message_unref);
            uint32_t                                                               owner = 0;
            if (result >= 0 && sd_bus_message_read(reply.get(), "u", &owner) >= 0 && owner == sc<uint32_t>(pid))
                return true;
        }
#endif
        return false;
    }

    // Loader overrides can execute untrusted code inside an approved binary.
    static bool injected(pid_t pid) {
        std::ifstream stream("/proc/" + std::to_string(pid) + "/environ");
        std::string   entry;
        const auto    mine = std::string{"LD_LIBRARY_PATH="} + setting("LD_LIBRARY_PATH");
        while (std::getline(stream, entry, '\0')) {
            if ((entry.starts_with("LD_PRELOAD=") || entry.starts_with("LD_AUDIT=")) && entry.find('=') + 1 < entry.size())
                return true;
            if (entry.starts_with("LD_LIBRARY_PATH=") && entry != mine && entry.size() > 16)
                return true;
        }
        return !stream.eof();
    }

    static std::string cgroupOf(pid_t pid) {
        std::ifstream stream("/proc/" + std::to_string(pid) + "/cgroup");
        std::string   line;
        while (std::getline(stream, line)) {
            if (line.starts_with("0::"))
                return line.substr(3);
        }
        return "";
    }

    static bool rootOwned(const struct stat& st) {
        return st.st_uid == 0 && !(st.st_mode & (S_IWGRP | S_IWOTH));
    }

    // Grants live in a public root-owned directory separate from private OS state.
    static uint8_t granted(pid_t pid, uid_t uid) {
        static const char* DIRECTORY = "/run/enzimos-compositor-grants";
        struct stat        directory {};
        if (lstat(DIRECTORY, &directory) != 0 || !S_ISDIR(directory.st_mode) || !rootOwned(directory))
            return 0;
        const auto group = cgroupOf(pid);
        if (group.empty())
            return 0;
        uint8_t kinds = 0;
        DIR*    listing = opendir(DIRECTORY);
        if (!listing)
            return 0;
        for (int count = 0; const auto* entry = readdir(listing); ++count) {
            const std::string name{entry->d_name};
            if (count > 64)
                break;
            if (!name.ends_with(".grant"))
                continue;
            const auto  path = std::string{DIRECTORY} + "/" + name;
            struct stat file {};
            if (lstat(path.c_str(), &file) != 0 || !S_ISREG(file.st_mode) || !rootOwned(file) || file.st_nlink != 1 || file.st_size > 4096)
                continue;
            std::ifstream stream(path);
            std::string   line, cgroup;
            long long     grantUid   = -1;
            uint8_t       grantKinds = 0;
            while (std::getline(stream, line)) {
                if (line.starts_with("uid="))
                    grantUid = std::atoll(line.c_str() + 4);
                else if (line.starts_with("cgroup="))
                    cgroup = line.substr(7);
                else if (line.starts_with("kinds=")) {
                    if (line.find("capture") != std::string::npos)
                        grantKinds |= KIND_CAPTURE;
                    if (line.find("input") != std::string::npos)
                        grantKinds |= KIND_INPUT;
                }
            }
            if (grantUid == (long long)uid && cgroup.starts_with("/system.slice/") && (group == cgroup || group.starts_with(cgroup + "/")))
                kinds |= grantKinds;
        }
        closedir(listing);
        return kinds;
    }

    static void forget(wl_listener* listener, void*) {
        SAdmitted* entry = wl_container_of(listener, entry, destroy);
        if (entry->exitSource)
            wl_event_source_remove(entry->exitSource);
        if (entry->peerHandle >= 0)
            close(entry->peerHandle);
        std::erase_if(admitted, [entry](const auto& pair) { return pair.second == entry; });
        wl_list_remove(&listener->link);
        delete entry;
    }

    static int peerExited(int, uint32_t, void* data) {
        if (!assistantGeneration.empty() && !pidfdAlive(shellHandle.get()))
            enzuiRevokeAssistantControl();
        wl_client_destroy(static_cast<SAdmitted*>(data)->client);
        return 0;
    }

    static uint8_t decide(const wl_client* client) {
        if (const auto known = admitted.find(client); known != admitted.end())
            return pidfdAlive(known->second->peerHandle) ? known->second->kinds : 0;
        auto owner = peer(wl_client_get_fd(const_cast<wl_client*>(client)));
        const auto pid = owner.pid;
        SProc proc;
        if (pid <= 0 || !readProc(pid, proc))
            return 0;
        uint8_t kinds = 0;
        bool    portalInput = false;
        if (claimShell(pid, proc.start, owner.handle.get()))
            kinds |= KIND_INPUT;
        if (!injected(pid)) {
            if (exeInList(pid, "ENZUI_PORTAL_EXES") && portalOnSessionBus(pid))
                kinds |= KIND_CAPTURE | KIND_INPUT_CAPTURE;
            if (exeInList(pid, "ENZUI_DEV_PRIVILEGED_EXES"))
                kinds |= KIND_CAPTURE | KIND_INPUT | KIND_INPUT_METHOD | KIND_INPUT_CAPTURE;
            if (exeInList(pid, "ENZUI_IME_EXES"))
                kinds |= KIND_INPUT_METHOD;
            if (exeInList(pid, "ENZUI_TEXT_COMMIT_EXES"))
                kinds |= KIND_TEXT_COMMIT;
            portalInput = exeInList(pid, "ENZUI_PORTAL_INPUT_EXES") && portalOnSessionBus(pid);
            if (portalInput)
                kinds |= KIND_INPUT;
            if (exeInList(pid, "ENZUI_PORTAL_HELPER_EXES") && exeInList(proc.ppid, "ENZUI_PORTAL_EXES") && !injected(proc.ppid) && portalOnSessionBus(proc.ppid))
                kinds |= KIND_CAPTURE;
            const auto now = std::chrono::steady_clock::now();
            std::erase_if(intents, [now](const auto& intent) {
                return now > intent.deadline || intent.shell != shellPid || intent.shellStart != shellStart || !pidfdAlive(shellHandle.get());
            });
            dev_t exeDev = 0;
            ino_t exeIno = 0;
            if (inode("/proc/" + std::to_string(pid) + "/exe", exeDev, exeIno)) {
                for (auto it = intents.begin(); it != intents.end(); ++it) {
                    if (proc.ppid == it->shell && exeDev == it->dev && exeIno == it->ino) {
                        kinds |= it->kinds;
                        intents.erase(it);
                        break;
                    }
                }
            }
        }
        kinds |= granted(pid, getuid());
        SProc finalProc;
        if (!pidfdAlive(owner.handle.get()) || !readProc(pid, finalProc) || finalProc.start != proc.start || finalProc.ppid != proc.ppid)
            return 0;
        if (kinds) {
            auto* entry            = new SAdmitted;
            entry->kinds           = kinds;
            entry->portalInput     = portalInput;
            entry->client          = const_cast<wl_client*>(client);
            entry->peerHandle      = fcntl(owner.handle.get(), F_DUPFD_CLOEXEC, 3);
            if (entry->peerHandle >= 0)
                entry->exitSource = wl_event_loop_add_fd(g_pCompositor->m_wlEventLoop, entry->peerHandle, WL_EVENT_READABLE, peerExited, entry);
            if (!entry->exitSource) {
                if (entry->peerHandle >= 0)
                    close(entry->peerHandle);
                delete entry;
                return 0;
            }
            entry->destroy.notify  = forget;
            wl_client_add_destroy_listener(const_cast<wl_client*>(client), &entry->destroy);
            admitted[client] = entry;
            LOG(Log::DEBUG, "enzUI admission: pid {} admitted for {}", pid, (int)kinds);
        }
        return kinds;
    }

    static bool isShell(const wl_client* client) {
        auto owner = peer(wl_client_get_fd(const_cast<wl_client*>(client)));
        SProc proc;
        return owner.pid > 0 && readProc(owner.pid, proc) && claimShell(owner.pid, proc.start, owner.handle.get());
    }

    static bool unchanged(const SPeer& owner, const SProc& proc) {
        SProc current;
        return pidfdAlive(owner.handle.get()) && readProc(owner.pid, current) && current.start == proc.start && current.ppid == proc.ppid;
    }

    // The supervisor's own control commands come from itself or its descendants
    // outside the shell's and the compositor's process trees.
    static bool supervised(pid_t pid, SProc proc) {
        const auto& parent = launcher();
        if (!parent.pid || !pidfdAlive(parent.handle.get()) || !alive(parent.pid, parent.start))
            return false;
        if (pid == parent.pid)
            return proc.start == parent.start;
        for (int depth = 0; depth < 4; ++depth) {
            if (proc.ppid == parent.pid)
                return true;
            const pid_t ancestor = proc.ppid;
            SProc       next;
            if (ancestor <= 1 || ancestor == shellPid || ancestor == getpid() || !readProc(ancestor, next) || next.start > proc.start ||
                exeIs(ancestor, setting("ENZUI_SHELL_EXE")))
                return false;
            proc = next;
        }
        return false;
    }

    static bool controlAllowed(const SPeer& owner) {
        SProc proc;
        if (owner.pid <= 0 || !readProc(owner.pid, proc))
            return false;
        const bool allowed = claimShell(owner.pid, proc.start, owner.handle.get()) || supervised(owner.pid, proc) ||
            (!injected(owner.pid) && (exeInList(owner.pid, "ENZUI_CONTROL_EXES") || exeInList(owner.pid, "ENZUI_DEV_PRIVILEGED_EXES")));
        return allowed && unchanged(owner, proc);
    }

#ifdef ENZREMOTE_SHARED_DESKTOP
    bool phoneLinkController(int fd) {
#ifdef USES_SYSTEMD
        auto  owner = peer(fd);
        SProc proc;
        if (owner.pid <= 0 || !readProc(owner.pid, proc) || !exeIs(owner.pid, "/usr/libexec/enzimos-phone-link/phone-link-signaling") || injected(owner.pid))
            return false;
        char* unit = nullptr;
        if (sd_pid_get_user_unit(owner.pid, &unit) < 0)
            return false;
        const bool service = std::string_view(unit) == "enzimos-phone-link.service";
        free(unit);
        return service && unchanged(owner, proc);
#else
        return false;
#endif
    }

    bool phoneLinkInput(int fd, pid_t controller) {
        auto owner = peer(fd);
        SProc helper, worker;
        return controller > 0 && owner.pid > 0 && readProc(owner.pid, helper) && readProc(helper.ppid, worker) && worker.ppid == controller &&
            exeIs(helper.ppid, "/usr/libexec/enzimos-phone-link/phone-link-webrtc-server") && unchanged(owner, helper);
    }

    unsigned long long phoneLinkSession() {
        if (!g_pSessionLockManager || g_pSessionLockManager->isSessionLocked() || g_pSessionLockManager->forcesOpaqueLock() ||
            g_pSessionLockManager->sleepCoverGeneration() || !pidfdAlive(shellHandle.get()))
            return 0;
        return shellStart;
    }
#endif

    static bool settingsSignOutAllowed(const SPeer& owner) {
        SProc proc;
        if (owner.pid <= 0 || !readProc(owner.pid, proc) || injected(owner.pid) || !g_pSessionLockManager || g_pSessionLockManager->isSessionLocked())
            return false;
        struct stat image {};
        dev_t device = 0;
        ino_t executable = 0;
        return fstat(sessionSettingsImage().get(), &image) == 0 && S_ISREG(image.st_mode) &&
            inode("/proc/" + std::to_string(owner.pid) + "/exe", device, executable) && device == image.st_dev && executable == image.st_ino &&
            unchanged(owner, proc);
    }

    static bool shellBinary(pid_t pid) {
        const auto& shell = setting("ENZUI_SHELL_EXE");
        const auto  slash = shell.rfind('/');
        if (slash == std::string::npos || slash == 0)
            return false;
        std::error_code error;
        const auto      image = std::filesystem::read_symlink("/proc/" + std::to_string(pid) + "/exe", error).filename().string();
        return !error && !image.empty() && exeIs(pid, shell.substr(0, slash + 1) + image);
    }

    static bool appIdAllowed(const wl_client* client) {
        if (!client)
            return false;
        auto  owner = peer(wl_client_get_fd(const_cast<wl_client*>(client)));
        SProc proc;
        if (owner.pid <= 0 || !readProc(owner.pid, proc))
            return false;
        const bool allowed = claimShell(owner.pid, proc.start, owner.handle.get()) || (!injected(owner.pid) && shellBinary(owner.pid));
        return allowed && unchanged(owner, proc);
    }

    static bool recorder(const wl_client* client) {
        if (!client)
            return false;
        auto  owner = peer(wl_client_get_fd(const_cast<wl_client*>(client)));
        SProc proc;
        return owner.pid > 0 && readProc(owner.pid, proc) && !injected(owner.pid) && exeInList(owner.pid, "ENZUI_RECORDER_EXES") && unchanged(owner, proc);
    }

    // Reads only what the kernel already holds in memory, so a file system that does not answer cannot stall the desktop.
    static bool cachedFile(int root, const std::string& path, struct statx& file) {
        open_how how{};
        how.flags   = O_PATH | O_CLOEXEC;
        how.resolve = RESOLVE_CACHED | RESOLVE_IN_ROOT | RESOLVE_NO_SYMLINKS;
        for (int attempt = 0; attempt < 3; ++attempt) {
            const CFileDescriptor FOUND{sc<int>(syscall(SYS_openat2, root, path.c_str(), &how, sizeof(how)))};
            if (FOUND.isValid())
                return !statx(FOUND.get(), "", AT_EMPTY_PATH | AT_STATX_DONT_SYNC, STATX_BASIC_STATS, &file) && S_ISREG(file.stx_mode);
            if (errno != EAGAIN)
                return false;
        }
        return false;
    }

    // Plugins and libraries from places that ordinary programs can write to would act as the recorder.
    static bool runsOnlySystemCode(pid_t pid) {
        const auto            PROC = "/proc/" + std::to_string(pid);
        const CFileDescriptor ROOT{open((PROC + "/root").c_str(), O_PATH | O_DIRECTORY | O_CLOEXEC)};
        std::ifstream         status(PROC + "/status"), maps(PROC + "/maps");
        std::string           line, volume;
        bool                  untraced = false;
        while (std::getline(status, line)) {
            if (line.starts_with("TracerPid:"))
                untraced = line.find_first_not_of(" \t", 10) == line.size() - 1 && line.back() == '0';
        }

        struct stat image{};
        if (!untraced || !ROOT.isValid() || stat((PROC + "/exe").c_str(), &image) != 0)
            return false;

        struct SMapping {
            std::string permissions, device, path;
            ino_t       ino = 0;
        };
        std::vector<SMapping> mappings;
        while (std::getline(maps, line)) {
            std::istringstream fields(line);
            std::string        range, offset;
            SMapping           mapping;
            fields >> range >> mapping.permissions >> offset >> mapping.device >> mapping.ino >> std::ws;
            std::getline(fields, mapping.path);
            if (volume.empty() && mapping.ino == image.st_ino)
                volume = mapping.device;
            mappings.emplace_back(std::move(mapping));
        }

        for (const auto& [permissions, device, path, ino] : mappings) {
            if (permissions.size() < 4 || permissions[2] != 'x' || !path.starts_with('/'))
                continue;
            // Code generators share a nameless file with themselves. The loader maps libraries privately.
            if (permissions[3] == 's' && (path.starts_with("/memfd:") || path.ends_with(" (deleted)")))
                continue;
            // Mounts that a person can make report any owner they like.
            struct statx file{};
            if (device != volume || !cachedFile(ROOT.get(), path, file) || makedev(file.stx_dev_major, file.stx_dev_minor) != image.st_dev || file.stx_ino != ino ||
                file.stx_uid != 0 || (file.stx_mode & (S_IWGRP | S_IWOTH))) {
                LOG(Log::DEBUG, "enzUI admission: the recorder runs {}, which is no system file", path);
                return false;
            }
        }
        return !volume.empty();
    }

    // Sockets are only listed inside the network namespace of the program that connected. Runs in a forked child.
    static uint32_t otherEnd(int process, uint32_t socketInode) {
        setns(process, CLONE_NEWUSER | CLONE_NEWNET);
        const int NETLINK = socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC, NETLINK_SOCK_DIAG);
        struct {
            nlmsghdr      header;
            unix_diag_req body;
        } request{};
        request.header.nlmsg_len     = sizeof(request);
        request.header.nlmsg_type    = SOCK_DIAG_BY_FAMILY;
        request.header.nlmsg_flags   = NLM_F_REQUEST;
        request.body.sdiag_family    = AF_UNIX;
        request.body.udiag_states    = ~0U;
        request.body.udiag_ino       = socketInode;
        request.body.udiag_show      = UDIAG_SHOW_PEER;
        request.body.udiag_cookie[0] = request.body.udiag_cookie[1] = ~0U;
        alignas(nlmsghdr) std::array<char, 4096> answer;
        if (NETLINK < 0 || send(NETLINK, &request, sizeof(request), 0) != sizeof(request))
            return 0;
        const auto  SIZE   = recv(NETLINK, answer.data(), answer.size(), 0);
        const auto* header = rc<const nlmsghdr*>(answer.data());
        if (SIZE <= 0 || !NLMSG_OK(header, SIZE) || header->nlmsg_type != SOCK_DIAG_BY_FAMILY || header->nlmsg_len < NLMSG_LENGTH(sizeof(unix_diag_msg)))
            return 0;
        const auto* message = sc<const unix_diag_msg*>(NLMSG_DATA(header));
        int         left    = header->nlmsg_len - NLMSG_LENGTH(sizeof(*message));
        for (const auto* field = rc<const rtattr*>(message + 1); RTA_OK(field, left); field = RTA_NEXT(field, left)) {
            if (field->rta_type == UNIX_DIAG_PEER)
                return *sc<const uint32_t*>(RTA_DATA(field));
        }
        return 0;
    }

    // The kernel names whoever connected, even after that program became another one and left the connection with a child.
    // Descriptors that close on exec can only have been opened by the program that runs now.
    static bool openedConnection(const wl_client* client, const SPeer& owner) {
        const auto    PROC = "/proc/" + std::to_string(owner.pid);
        std::ifstream environment(PROC + "/environ");
        std::string   entry;
        while (std::getline(environment, entry, '\0')) {
            if (entry.starts_with("WAYLAND_SOCKET="))
                return false;
        }

        struct stat connection{};
        int         ends[2];
        if (!environment.eof() || fstat(wl_client_get_fd(const_cast<wl_client*>(client)), &connection) || pipe2(ends, O_CLOEXEC))
            return false;
        const CFileDescriptor RESULT{ends[0]};
        CFileDescriptor       answer{ends[1]};
        const auto            CHILD = fork();
        if (CHILD == 0) {
            const auto OTHER = otherEnd(owner.handle.get(), connection.st_ino);
            _exit(write(answer.get(), &OTHER, sizeof(OTHER)) != sizeof(OTHER));
        }
        answer.reset();
        uint32_t other = 0;
        if (CHILD < 0)
            return false;
        const bool ANSWERED = TEMP_FAILURE_RETRY(read(RESULT.get(), &other, sizeof(other))) == sizeof(other);
        if (!ANSWERED || other == 0)
            return false;

        const auto      WANTED = "socket:[" + std::to_string(other) + "]";
        bool            found  = false;
        std::error_code error;
        for (std::filesystem::directory_iterator entries(PROC + "/fd", error), end; !error && entries != end; entries.increment(error)) {
            std::error_code gone;
            if (std::filesystem::read_symlink(entries->path(), gone) != WANTED)
                continue;
            std::ifstream info(PROC + "/fdinfo/" + entries->path().filename().string());
            std::string   name, flags;
            while (info >> name && name != "flags:")
                info.ignore(std::numeric_limits<std::streamsize>::max(), '\n');
            if (!(info >> flags) || !(std::strtoul(flags.c_str(), nullptr, 8) & O_CLOEXEC))
                return false;
            found = true;
        }
        return found && !error;
    }

    static bool sharingPortal(const wl_client* client) {
        auto  owner = peer(wl_client_get_fd(const_cast<wl_client*>(client)));
        SProc proc;
        return owner.pid > 0 && readProc(owner.pid, proc) && exeInList(owner.pid, "ENZUI_PORTAL_EXES") && !injected(owner.pid) && portalOnSessionBus(owner.pid) &&
            unchanged(owner, proc);
    }

    static constexpr size_t WRITING_SELECTION_LIMIT = 4096;
    static constexpr size_t WRITING_RESULT_LIMIT    = 8192;

    struct SWritingSelection {
        WP<CWLSurfaceResource> surface;
        WP<CTextInputV3>       input;
        WP<IDataSource>        primary;
        std::string            surrounding;
        std::optional<CBox>    cursorBox;
        uint32_t               cursor = 0;
        uint32_t               anchor = 0;
        uint64_t               token  = 0;
        std::optional<size_t>  primaryAnchor;
    };

    static SWritingSelection      writingSelection;
    static uint64_t               writingToken = 0;
    static WP<CWLSurfaceResource> writingPrimarySurface;
    static WP<CTextInputV3>       writingPrimaryInput;
    static CHyprSignalListener    writingPrimaryChanged;

    static bool              privateField(const SP<CTextInputV3>& input) {
        if (!input)
            return false;
        const auto& type = input->m_current.contentType;
        return (type.hint & (ZWP_TEXT_INPUT_V3_CONTENT_HINT_HIDDEN_TEXT | ZWP_TEXT_INPUT_V3_CONTENT_HINT_SENSITIVE_DATA)) ||
            type.purpose == ZWP_TEXT_INPUT_V3_CONTENT_PURPOSE_PASSWORD || type.purpose == ZWP_TEXT_INPUT_V3_CONTENT_PURPOSE_PIN;
    }

    static wl_client* primaryOwner(const SP<IDataSource>& source) {
        if (const auto primary = dynamic_cast<CPrimarySelectionSource*>(source.get()); primary && primary->m_device)
            return primary->m_device->client();
        if (const auto ext = dynamic_cast<CExtDataSource*>(source.get()); ext && ext->m_device)
            return ext->m_device->client();
        if (const auto wlr = dynamic_cast<CWLRDataSource*>(source.get()); wlr && wlr->m_device)
            return wlr->m_device->client();
        return nullptr;
    }

    static void trackWritingPrimary() {
        writingPrimaryChanged = g_pSeatManager->m_events.setPrimarySelection.listen([] {
            writingPrimarySurface.reset();
            writingPrimaryInput.reset();
            const auto source  = g_pSeatManager->m_selection.currentPrimarySelection.lock();
            const auto surface = Desktop::focusState()->surface();
            if (!g_pInputManager || !surface || !dynamic_cast<CPrimarySelectionSource*>(source.get()) || primaryOwner(source) != surface->client())
                return;
            const auto field = g_pInputManager->m_relay.getFocusedTextInput();
            if (!field)
                return;
            writingPrimarySurface = surface;
            writingPrimaryInput   = field->writingInput();
        });
    }

    static std::optional<CBox> cursorBox(const SP<CTextInputV3>& input) {
        const auto& box = input->m_current.box;
        return box.updated ? std::optional<CBox>{box.cursorBox} : std::nullopt;
    }

    static std::optional<std::string> writingText(std::string_view encoded, size_t limit) {
        if (encoded.empty() || encoded.size() % 2 || encoded.size() > limit * 2)
            return std::nullopt;
        std::string text;
        text.reserve(encoded.size() / 2);
        for (size_t i = 0; i < encoded.size(); i += 2) {
            unsigned int byte   = 0;
            const auto   end    = encoded.data() + i + 2;
            const auto   parsed = std::from_chars(end - 2, end, byte, 16);
            if (parsed.ec != std::errc{} || parsed.ptr != end || byte == 0)
                return std::nullopt;
            text += sc<char>(byte);
        }
        return text;
    }

    static std::optional<size_t> primaryAnchorAtCursor(std::string_view surrounding, size_t cursor, std::string_view primary) {
        if (cursor > surrounding.size())
            return std::nullopt;
        // GTK can publish PRIMARY while text-input still reports equal cursor and anchor offsets.
        const bool before = surrounding.substr(0, cursor).ends_with(primary);
        const bool after  = surrounding.substr(cursor).starts_with(primary);
        if (before == after)
            return std::nullopt;
        return before ? cursor - primary.size() : cursor + primary.size();
    }

    static std::string writingCommand(std::string_view action, std::string_view args) {
        if (!g_pInputManager || !g_pInputManager->m_relay.imeAllowed()) {
            writingSelection = {};
            return "error: locked session";
        }
        const auto surface = Desktop::focusState()->surface();
        const auto field   = g_pInputManager->m_relay.getFocusedTextInput();
        const auto input   = field ? field->writingInput() : SP<CTextInputV3>{};
        const auto primary = g_pSeatManager->m_selection.currentPrimarySelection.lock();
        if (action == "capture") {
            writingSelection = {};
            if (!surface || privateField(input))
                return "empty";
            if (input) {
                const auto& text  = input->m_current.surrounding;
                const auto  begin = std::min(text.cursor, text.anchor);
                const auto  end   = std::max(text.cursor, text.anchor);
                if (text.updated && end <= text.text.size() && begin < end && text.text.size() <= WRITING_SELECTION_LIMIT) {
                    const auto token = ++writingToken;
                    auto       reply = std::format("selection {}\n{}", token, text.text.substr(begin, end - begin));
                    writingSelection = {surface, input, {}, text.text, cursorBox(input), text.cursor, text.anchor, token};
                    return reply;
                }
            }
            if (primaryOwner(primary) != surface->client())
                return "empty";
            const auto token = ++writingToken;
            writingSelection = {surface, {}, primary, {}, {}, 0, 0, token};
            if (input && input == writingPrimaryInput.lock() && surface == writingPrimarySurface.lock() && input->m_current.contentType.updated) {
                const auto& text = input->m_current.surrounding;
                if (text.updated && text.cursor == text.anchor && text.text.size() <= WRITING_SELECTION_LIMIT && cursorBox(input))
                    writingSelection = {surface, input, primary, text.text, cursorBox(input), text.cursor, text.anchor, token};
            }
            return std::format("primary {}", token);
        }

        const auto split = args.find(' ');
        uint64_t   token = 0;
        if (!number(std::string{args.substr(0, split)}, token) || !token || token != writingSelection.token)
            return "stale";
        if (action == "cancel") {
            writingSelection = {};
            return "ok";
        }
        if (!surface || surface != writingSelection.surface.lock() || privateField(input)) {
            writingSelection = {};
            return "stale";
        }
        const auto& captured = writingSelection;
        const auto  source   = captured.primary.lock();
        if (action == "verify-primary") {
            if (!source || source != primary) {
                writingSelection = {};
                return "stale";
            }
            if (const auto selected = split == std::string_view::npos ? std::nullopt : writingText(args.substr(split + 1), WRITING_SELECTION_LIMIT); selected && input &&
                input == captured.input.lock() && input->m_current.surrounding.updated && input->m_current.surrounding.text == captured.surrounding &&
                input->m_current.surrounding.cursor == captured.cursor && input->m_current.surrounding.anchor == captured.anchor && cursorBox(input) == captured.cursorBox) {
                if (auto anchor = primaryAnchorAtCursor(captured.surrounding, captured.cursor, *selected)) {
                    writingSelection.primaryAnchor = anchor;
                    return "editable";
                }
            }
            writingSelection = {};
            return "ok";
        }
        if (action != "replace" || split == std::string_view::npos)
            return "error: invalid writing request";
        if (!input || !input->m_current.surrounding.updated)
            return "pending";
        const auto  saved = std::exchange(writingSelection, {});
        const auto& text  = input->m_current.surrounding;
        const bool  anchorMatches = text.anchor == saved.anchor || text.anchor == saved.primaryAnchor;
        if (input != saved.input.lock() || text.cursor != saved.cursor || !anchorMatches || text.text != saved.surrounding ||
            (saved.cursorBox && saved.cursorBox != cursorBox(input)) ||
            (saved.cursor == saved.anchor && (!input->m_current.contentType.updated || !saved.primaryAnchor || !source || source != primary)))
            return "stale";
        const auto replacement = writingText(args.substr(split + 1), WRITING_RESULT_LIMIT);
        if (!replacement)
            return "error: invalid replacement";
        return field->commitText(*replacement, false) ? "ok" : "stale";
    }

    static std::string writing(const IPC::Socket1::SRequest& request) {
        SProc proc;
        if (!controlPeer || request.pid != controlPeer->pid || !readProc(request.pid, proc) || !claimShell(request.pid, proc.start, controlPeer->handle.get()) ||
            !unchanged(*controlPeer, proc))
            return "error: not the registered shell";
        const std::string_view command = request.command;
        if (!command.starts_with("enzuiwriting "))
            return "error: invalid writing request";
        const auto payload = command.substr(sizeof("enzuiwriting ") - 1);
        const auto split   = payload.find(' ');
        return writingCommand(payload.substr(0, split), split == std::string_view::npos ? std::string_view{} : payload.substr(split + 1));
    }

    static bool indicatorVisible() {
        const auto& monitors = State::monitorState()->monitors();
        return !monitors.empty() && std::ranges::all_of(monitors, [](const auto& monitor) {
            return std::ranges::any_of(monitor->m_layerSurfaceLayers[ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY],
                                       [](const auto& layer) { return layer && layer->m_namespace == ENZUI_ASSISTANT_INDICATOR && layer->mapped() && layer->acceptsInput(); });
        });
    }

    static bool portalInputClient(const wl_client* client) {
        const auto entry = admitted.find(client);
        return entry != admitted.end() && entry->second->portalInput && pidfdAlive(entry->second->peerHandle);
    }

    static void stopAssistantDevices() {
        if (auto pointer = std::exchange(assistantPointer, {}).lock())
            pointer->revoke();
        if (auto keyboard = std::exchange(assistantKeyboard, {}).lock())
            keyboard->revoke();
    }

    static void removeAssistantBinding(CEnzuiAssistantInputV1* resource) {
        if (assistantRoute == resource) {
            assistantRoute = nullptr;
            if (auto* timer = std::exchange(assistantCloseTimer, nullptr))
                wl_event_source_remove(timer);
            stopAssistantDevices();
            enzuiRevokeAssistantControl();
        }
        std::erase_if(assistantBindings, [resource](const auto& binding) { return binding.get() == resource; });
    }

    static bool pendingAssistantSession(const wl_client* client, std::string_view session) {
        return portalInputClient(client) && !assistantRoute && !assistantGeneration.empty() && assistantSession == session && assistantOwner == shellPid &&
            assistantOwnerStart == shellStart && pidfdAlive(shellHandle.get()) && !g_pSessionLockManager->isSessionLocked();
    }

    void bindAssistantInput(wl_client* client, uint32_t version, uint32_t id) {
        const auto binding = assistantBindings.emplace_back(makeUnique<CEnzuiAssistantInputV1>(client, version, id)).get();
        if (!binding->resource()) {
            assistantBindings.pop_back();
            wl_client_post_no_memory(client);
            return;
        }
        binding->setDestroy(removeAssistantBinding);
        binding->setOnDestroy(removeAssistantBinding);
        binding->setVerifySession(
            [](CEnzuiAssistantInputV1* resource, const char* session) { resource->sendSessionVerified(pendingAssistantSession(resource->client(), session)); });
        binding->setAttach([](CEnzuiAssistantInputV1* resource, const char* session, uint32_t pointerId, uint32_t keyboardId) {
            auto* client = resource->client();
            if (!pendingAssistantSession(client, session) || !indicatorVisible()) {
                resource->sendAttached(0);
                return;
            }

            const auto pointer  = PROTO::virtualPointer->device(client, pointerId);
            const auto keyboard = PROTO::virtualKeyboard->device(client, keyboardId);
            if (!pointer || !keyboard) {
                resource->sendAttached(0);
                return;
            }

            pointer->setAssistantScoped();
            keyboard->setAssistantScoped();
            assistantRoute    = resource;
            assistantPointer  = pointer;
            assistantKeyboard = keyboard;
            resource->sendAttached(1);
        });
    }

    static std::string assistantCommand(std::istringstream& words, const std::string& action) {
        std::string generation, session, extra;
        if (!(words >> generation) || generation.size() != 32 || generation.find_first_not_of("0123456789abcdef") != std::string::npos)
            return "error: invalid assistant control generation";
        if (action == "arm" && (!(words >> session) || !session.starts_with("/org/freedesktop/portal/desktop/session/") || !session.ends_with("/enzui_assistant_" + generation)))
            return "error: invalid assistant portal session";
        if (words >> extra)
            return "error: unexpected assistant control arguments";
        if (action == "disarm") {
            if (assistantGeneration == generation)
                enzuiRevokeAssistantControl();
            return "ok";
        }
        if (g_pSessionLockManager->isSessionLocked())
            return "error: session locked";
        if (action == "arm" && (assistantOwner != shellPid || assistantOwnerStart != shellStart))
            enzuiRevokeAssistantControl();
        if (action == "arm" && !assistantRoute && assistantGeneration.empty()) {
            assistantOwner      = shellPid;
            assistantOwnerStart = shellStart;
            assistantGeneration = generation;
            assistantSession    = session;
            return "ok";
        }
        if (assistantGeneration != generation)
            return "error: assistant control revoked";
        if (action == "pending" || (action == "visible" && indicatorVisible()) || (action == "scoped" && assistantRoute && indicatorVisible()))
            return "ok";
        return "error: assistant indicator or input route unavailable";
    }

    static std::string command(const IPC::Socket1::SRequest& request) {
        const pid_t pid = request.pid;
        SProc       proc;
        if (!controlPeer || controlPeer->pid != pid || !readProc(pid, proc) || !claimShell(pid, proc.start, controlPeer->handle.get()))
            return "error: not the registered shell";
        std::istringstream words(request.command);
        std::string        verb, action;
        words >> verb >> action;
        if (verb == "enzuiassistant")
            return assistantCommand(words, action);
        if (action != "intent")
            return "error: unknown request";
        std::string kindsText, path;
        long long   ttl = 0;
        words >> kindsText >> path >> ttl;
        SIntent intent;
        intent.shell      = pid;
        intent.shellStart = proc.start;
        if (kindsText == "capture" || kindsText == "capture,input")
            intent.kinds |= KIND_CAPTURE;
        if (kindsText == "input" || kindsText == "capture,input")
            intent.kinds |= KIND_INPUT;
        std::string extra;
        if (!intent.kinds || path.empty() || path.front() != '/' || !inode(path, intent.dev, intent.ino) || ttl < 100 || ttl > 10000 || intents.size() >= 16 || words >> extra)
            return "error: invalid intent";
        if (!pidfdAlive(controlPeer->handle.get()) || !pidfdAlive(launcher().handle.get()))
            return "error: peer exited";
        intent.deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(ttl);
        intents.push_back(intent);
        return "ok";
    }
}

IPC::Socket1::SResponse enzuiDispatchControlPeer(int fd, std::string request, pid_t pid,
    const std::function<IPC::Socket1::SResponse(std::string&&, pid_t)>& handler) {
    if (!EnzuiAdmission::enforcing())
        return handler(std::move(request), pid);
    auto owner = EnzuiAdmission::peer(fd);
    // Deferred replies cannot use the borrowed identity of this request.
    struct SScope {
        const EnzuiAdmission::SPeer* previous;
        ~SScope() { EnzuiAdmission::controlPeer = previous; }
    } scope{std::exchange(EnzuiAdmission::controlPeer, &owner)};
    return handler(std::move(request), owner.pid == pid ? pid : 0);
}

bool enzuiAllowsLocker(const wl_client* client) {
    if (!g_pSessionLockManager || !g_pSessionLockManager->managedLock())
        return true;

    auto                  owner = EnzuiAdmission::peer(wl_client_get_fd(const_cast<wl_client*>(client)));
    EnzuiAdmission::SProc proc;
    if (owner.pid <= 0 || !EnzuiAdmission::readProc(owner.pid, proc) || EnzuiAdmission::injected(owner.pid) ||
        !EnzuiAdmission::exeIs(owner.pid, EnzuiAdmission::setting("ENZUI_LOCK_EXE")))
        return false;

    // The registered Shell supplies the locker environment, including its authentication bus.
    if (!EnzuiAdmission::enforcing())
        return false;

    EnzuiAdmission::SProc          parent;
    Hyprutils::OS::CFileDescriptor handle(sc<int>(syscall(SYS_pidfd_open, proc.ppid, 0)));
    return EnzuiAdmission::readProc(proc.ppid, parent) && EnzuiAdmission::claimShell(proc.ppid, parent.start, handle.get()) && EnzuiAdmission::unchanged(owner, proc);
}

bool enzuiAllowsTextCommit(const wl_client* client) {
    return EnzuiAdmission::decide(client) & EnzuiAdmission::KIND_TEXT_COMMIT;
}

static bool enzuiLockBlocks(const wl_client* client) {
    return g_pSessionLockManager && g_pSessionLockManager->isSessionLocked() && !EnzuiAdmission::isShell(client);
}

bool enzuiAssistantInputEnabled() {
    return !EnzuiAdmission::assistantGeneration.empty() && EnzuiAdmission::assistantOwner == EnzuiAdmission::shellPid &&
        EnzuiAdmission::assistantOwnerStart == EnzuiAdmission::shellStart && EnzuiAdmission::pidfdAlive(EnzuiAdmission::shellHandle.get());
}

bool enzuiAllowsVirtualPointerEvents(const wl_client* client) {
    return !EnzuiAdmission::enforcing() || !enzuiLockBlocks(client);
}

bool enzuiAllowsVirtualKeyboardEvents(const wl_client* client) {
    if (!EnzuiAdmission::enforcing())
        return true;
    if (enzuiLockBlocks(client))
        return false;

    const auto KINDS = EnzuiAdmission::decide(client);
    if (KINDS & EnzuiAdmission::KIND_INPUT)
        return true;
    if (!(KINDS & EnzuiAdmission::KIND_INPUT_METHOD))
        return false;

    const auto& RELAY = g_pInputManager->m_relay;
    const auto IME = RELAY.m_inputMethod.lock();
    return IME && IME->grabClient() == client;
}

bool enzuiAllowsRecorder(const wl_client* client, bool known) {
    if (!EnzuiAdmission::enforcing() || !EnzuiAdmission::recorder(client))
        return false;
    const auto OWNER = EnzuiAdmission::peer(wl_client_get_fd(const_cast<wl_client*>(client)));
    return OWNER.pid > 0 && EnzuiAdmission::runsOnlySystemCode(OWNER.pid) && (known || EnzuiAdmission::openedConnection(client, OWNER)) &&
        EnzuiAdmission::pidfdAlive(OWNER.handle.get());
}

#ifdef ENZREMOTE_SHARED_DESKTOP
// The service starts the media worker, which runs the portal helper and its private backend.
static bool phoneLinkPortal(const wl_client* client) {
    using namespace EnzuiAdmission;
    auto  owner = peer(wl_client_get_fd(const_cast<wl_client*>(client)));
    SProc proc, helper, worker;
    return owner.pid > 0 && readProc(owner.pid, proc) && exeIs(owner.pid, "/usr/lib/xdg-desktop-portal-hyprland") && !injected(owner.pid) &&
        readProc(proc.ppid, helper) && readProc(helper.ppid, worker) && exeIs(helper.ppid, "/usr/libexec/enzimos-phone-link/phone-link-webrtc-server") &&
        Enzremote::desktop->captureParent(worker.ppid) && unchanged(owner, proc);
}

bool enzuiNeedsLoan(const wl_client* client) {
    return EnzuiAdmission::enforcing() && !(EnzuiAdmission::decide(client) & EnzuiAdmission::KIND_CAPTURE);
}
#endif

bool enzuiAllowsGlobal(const wl_client* client, const wl_global* global) {
    const auto* INTERFACE = wl_global_get_interface(global);
#ifdef ENZREMOTE_SHARED_DESKTOP
    if (Enzremote::desktop && INTERFACE && std::string_view(INTERFACE->name) == "zwlr_screencopy_manager_v1" && phoneLinkPortal(client))
        return true;
    if (Enzremote::desktop && INTERFACE && std::string_view(INTERFACE->name) == "hyprland_toplevel_export_manager_v1" && !enzuiLockBlocks(client)) {
        auto                  owner = EnzuiAdmission::peer(wl_client_get_fd(const_cast<wl_client*>(client)));
        EnzuiAdmission::SProc proc;
        if (owner.pid > 0 && EnzuiAdmission::readProc(owner.pid, proc) && Enzremote::desktop->snapshotParent(proc.ppid) &&
            EnzuiAdmission::exeIs(owner.pid, "/usr/lib/enzimos-desktop/bin/window-snapshot") && !EnzuiAdmission::injected(owner.pid) && EnzuiAdmission::unchanged(owner, proc))
            return true;
    }
#endif
    if (INTERFACE == &enzui_recorder_v1_interface)
        return enzuiAllowsRecorder(client, false);
    if (INTERFACE == &enzui_recorder_consent_v1_interface)
        return EnzuiAdmission::enforcing() && EnzuiAdmission::sharingPortal(client);
    if (wl_global_get_interface(global) == &enzui_assistant_input_v1_interface) {
        EnzuiAdmission::decide(client);
        return EnzuiAdmission::portalInputClient(client);
    }
    auto kind = EnzuiAdmission::kindOf(global);
    if (kind == EnzuiAdmission::KIND_TEXT_COMMIT)
        return enzuiAllowsTextCommit(client);
    if (!EnzuiAdmission::enforcing() || !kind)
        return true;
    // Fcitx5 needs both globals at startup even when the seat is locked.
    if (enzuiLockBlocks(client))
        kind &= EnzuiAdmission::KIND_INPUT_METHOD;
    return kind && (EnzuiAdmission::decide(client) & kind);
}

bool enzuiAllowsControl(std::string_view command, bool refresh) {
    if (!EnzuiAdmission::enforcing() || !EnzuiAdmission::controlPeer)
        return true;
    if (EnzuiAdmission::controlAllowed(*EnzuiAdmission::controlPeer))
        return true;
    if (!refresh && command == "dispatch hl.dsp.exit()" && EnzuiAdmission::settingsSignOutAllowed(*EnzuiAdmission::controlPeer))
        return true;
    LOG(Log::DEBUG, "enzUI admission: refused a control request from pid {}", EnzuiAdmission::controlPeer->pid);
    return false;
}

std::string enzuiAdmitAppId(const wl_client* client, std::string id) {
    const bool RECORDER = id == ENZUI_RECORDER_CONTROLS;
    if (!EnzuiAdmission::enforcing() || (!RECORDER && !enzuiShellAppId(id)) || (RECORDER ? EnzuiAdmission::recorder(client) : EnzuiAdmission::appIdAllowed(client)))
        return id;
    LOG(Log::DEBUG, "enzUI admission: ignoring the shell application id {} from an unverified client", id);
    return "";
}

bool enzuiAllowsAssistantIndicator(const wl_client* client) {
    return EnzuiAdmission::enforcing() && EnzuiAdmission::isShell(client);
}

bool enzuiRevokeAssistantControl() {
    if (EnzuiAdmission::assistantGeneration.empty())
        return false;
    const auto generation = std::exchange(EnzuiAdmission::assistantGeneration, {});
    EnzuiAdmission::assistantSession.clear();
    EnzuiAdmission::stopAssistantDevices();
    if (auto* route = EnzuiAdmission::assistantRoute) {
        route->sendRevoked();
        const auto disconnect = [](void* data) {
            auto* binding = static_cast<CEnzuiAssistantInputV1*>(data);
            LOG(Log::WARN, "enzUI Assistant: portal session close timed out, disconnecting its Wayland route");
            wl_client_destroy(binding->client());
            return 0;
        };
        auto*& timer = EnzuiAdmission::assistantCloseTimer;
        timer        = wl_event_loop_add_timer(g_pCompositor->m_wlEventLoop, disconnect, route);
        if (!timer || wl_event_source_timer_update(timer, 500) < 0)
            disconnect(route);
    }
    IPC::Socket2::sock()->postEvent({.event = "enzuiassistantrevoked", .data = generation});
    return true;
}

void enzuiRevokePrivileged() {
    if (!EnzuiAdmission::enforcing())
        return;
    EnzuiAdmission::writingSelection = {};
    std::vector<wl_client*> revoked;
    for (const auto& [client, entry] : EnzuiAdmission::admitted) {
        if (EnzuiAdmission::portalInputClient(client)) {
            PROTO::virtualKeyboard->releaseForClient(client);
            PROTO::virtualPointer->releaseForClient(client);
            continue;
        }
        if ((entry->kinds & ~(EnzuiAdmission::KIND_INPUT_METHOD | EnzuiAdmission::KIND_TEXT_COMMIT)) && !EnzuiAdmission::isShell(client))
            revoked.push_back(const_cast<wl_client*>(client));
    }
    for (auto* client : revoked) {
        LOG(Log::DEBUG, "enzUI admission: session locked, disconnecting a capture or input client");
        wl_client_destroy(client);
    }
}

void enzuiRegisterAdmissionCommand() {
    if (!EnzuiAdmission::enforcing() || !IPC::Socket1::sock())
        return;
    (void)EnzuiAdmission::launcher();
    // Keep the Settings image from session startup available for sign-out after a package upgrade.
    (void)EnzuiAdmission::sessionSettingsImage();
    EnzuiAdmission::trackWritingPrimary();
    IPC::Socket1::sock()->registerCommand(IPC::Socket1::SCommand{
        .name    = "enzuiwriting",
        .match   = IPC::Socket1::COMMAND_MATCH_PREFIX,
        .handler = [](const IPC::Socket1::SRequest& request) -> IPC::Socket1::SResponse { return EnzuiAdmission::writing(request); },
    });
    IPC::Socket1::sock()->registerCommand(IPC::Socket1::SCommand{
        .name    = "enzuiassistant",
        .match   = IPC::Socket1::COMMAND_MATCH_PREFIX,
        .handler = [](const IPC::Socket1::SRequest& request) -> IPC::Socket1::SResponse { return EnzuiAdmission::command(request); },
    });
    IPC::Socket1::sock()->registerCommand(IPC::Socket1::SCommand{
        .name    = "enzuiadmit",
        .match   = IPC::Socket1::COMMAND_MATCH_PREFIX,
        .handler = [](const IPC::Socket1::SRequest& request) -> IPC::Socket1::SResponse { return EnzuiAdmission::command(request); },
    });
}
