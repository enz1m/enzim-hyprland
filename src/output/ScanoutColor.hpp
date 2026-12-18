#pragma once

namespace ScanoutColor {
    // With manual HDR the compositor owns the signal, including the interval
    // between clearing the connector metadata and restoring the SDR profile.
    constexpr bool needsComposition(bool autoHDR, bool configuredHDR, bool signallingHDR, bool clearingHDR, bool surfaceHDR) {
        return !autoHDR && (configuredHDR || signallingHDR || clearingHDR || surfaceHDR);
    }

    // Lock frames intentionally skip fullscreen surface policy. A trial reset
    // must clear both connector properties without consulting any client.
    inline void stageSDRReset(auto& state, bool srgb, bool tenBit, int hdrOverride, int wideOverride) {
        if (!srgb || tenBit || hdrOverride != 1 || wideOverride != 1)
            return;

        state.setHDRMetadata({});
        state.setWideColorGamut(false);
    }
}
