// Portions Copyright 2026 The Hollycast Authors

package com.hollycast.emulator;

import org.junit.Test;

import static org.junit.Assert.assertEquals;

public class SwappyDisplayModeTest {
    @Test
    public void resumesCachedModeWithoutAnotherSdkRequest() {
        SwappyDisplayMode mode = new SwappyDisplayMode();
        assertEquals(0, mode.setActive(true, false, 0));
        assertEquals(2, mode.request(2, 0));
        assertEquals(0, mode.setActive(false, true, 2));
        assertEquals(0, mode.request(3, 0));
        assertEquals(2, mode.setActive(true, false, 0));
    }

    @Test
    public void restoresPreviousModeAndPreservesExternalChanges() {
        SwappyDisplayMode mode = new SwappyDisplayMode();
        mode.setActive(true, false, 1);
        assertEquals(2, mode.request(2, 1));
        assertEquals(1, mode.setActive(false, true, 2));
        assertEquals(2, mode.setActive(true, false, 1));
        assertEquals(3, mode.setActive(false, false, 3));
    }

    @Test
    public void discardsCachedModeWhenDetachedDuringBypass() {
        SwappyDisplayMode mode = new SwappyDisplayMode();
        mode.setActive(true, false, 0);
        mode.request(2, 0);
        mode.setActive(false, true, 2);
        assertEquals(0, mode.setActive(false, false, 0));
        assertEquals(0, mode.setActive(true, false, 0));
    }
}
