// Portions Copyright 2026 The Hollycast Authors

package com.hollycast.emulator;

final class SwappyDisplayMode {
    private boolean active;
    private int requestedModeId;
    private int appliedModeId;
    private int previousModeId;

    int setActive(boolean active, boolean preserveMode, int currentModeId) {
        this.active = active;
        // Swappy caches the mode it requested, so resume must restore it even
        // when the SDK makes no new request.
        if (!active && !preserveMode)
            requestedModeId = 0;
        return apply(active ? requestedModeId : 0, currentModeId);
    }

    int request(int modeId, int currentModeId) {
        if (!active)
            return currentModeId;
        requestedModeId = modeId;
        return apply(modeId, currentModeId);
    }

    private int apply(int modeId, int currentModeId) {
        int nextModeId = currentModeId;
        if (modeId != 0) {
            if (appliedModeId == 0 || currentModeId != appliedModeId)
                previousModeId = currentModeId;
            nextModeId = modeId;
        } else if (appliedModeId != 0 && currentModeId == appliedModeId) {
            nextModeId = previousModeId;
        }
        appliedModeId = modeId;
        return nextModeId;
    }
}
