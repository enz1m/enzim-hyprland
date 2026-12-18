#pragma once

namespace ScanoutColor {
    // With manual HDR the compositor owns the signal, including the interval
    // between clearing the connector metadata and restoring the SDR profile.
    constexpr bool needsComposition(bool autoHDR, bool configuredHDR, bool signallingHDR, bool clearingHDR, bool surfaceHDR) {
        return !autoHDR && (configuredHDR || signallingHDR || clearingHDR || surfaceHDR);
    }
}
