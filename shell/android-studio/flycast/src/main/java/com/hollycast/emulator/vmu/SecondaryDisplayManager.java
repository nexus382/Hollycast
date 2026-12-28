// Portions Copyright 2026 The Hollycast Authors
package com.hollycast.emulator.vmu;

import android.app.Activity;
import android.content.Context;
import android.hardware.display.DisplayManager;
import android.os.Handler;
import android.os.Looper;
import android.util.Log;
import android.view.Display;
import android.view.WindowManager;

/**
 * Shows the VMU screen of controller A on a secondary display (such as the
 * bottom screen of dual-screen handhelds) when one is available, a game is
 * loaded and the option is enabled.
 * All methods must be called on the UI thread.
 */
public final class SecondaryDisplayManager implements DisplayManager.DisplayListener
{
    // VMU in controller port A, expansion slot 1
    private static final int VMU_ID = 0;

    private final Activity activity;
    private final DisplayManager displayManager;
    private final Handler handler = new Handler(Looper.getMainLooper());
    private VmuPresentation presentation;
    private boolean started = false;
    private boolean listening;
    private int scaleMode = -1;

    public SecondaryDisplayManager(Activity activity)
    {
        this.activity = activity;
        this.displayManager = (DisplayManager) activity.getSystemService(Context.DISPLAY_SERVICE);
    }

    public void start()
    {
        started = true;
        update();
    }

    public void stop()
    {
        started = false;
        update();
    }

    public void setScaleMode(int mode)
    {
        scaleMode = mode;
        update();
    }

    private void update()
    {
        if (!started || scaleMode < 0 || displayManager == null || activity.isFinishing()) {
            if (listening) {
                displayManager.unregisterDisplayListener(this);
                listening = false;
            }
            dismiss();
            return;
        }
        if (!listening) {
            displayManager.registerDisplayListener(this, handler);
            listening = true;
        }
        Display display = findSecondaryDisplay();
        if (presentation != null && (display == null || presentation.getDisplay().getDisplayId() != display.getDisplayId()))
            dismiss();
        if (display == null)
            return;
        if (presentation != null) {
            presentation.setScaleMode(scaleMode);
            return;
        }

        try {
            VmuPresentation next = new VmuPresentation(activity, display, VMU_ID);
            next.setScaleMode(scaleMode);
            next.setOnDismissListener(dialog -> {
                // Android can dismiss a Presentation itself when display metrics change.
                if (presentation == dialog) {
                    presentation = null;
                    update();
                }
            });
            next.show();
            presentation = next;
        } catch (WindowManager.InvalidDisplayException | WindowManager.BadTokenException | SecurityException e) {
            Log.w("hollycast", "Cannot show VMU screen on secondary display", e);
        }
    }

    private Display findSecondaryDisplay()
    {
        int gameDisplay = activity.getWindowManager().getDefaultDisplay().getDisplayId();
        for (Display display : displayManager.getDisplays(DisplayManager.DISPLAY_CATEGORY_PRESENTATION))
            if (canPresent(display, gameDisplay))
                return display;
        // Some handhelds don't flag their built-in second screen as a presentation display.
        for (Display display : displayManager.getDisplays())
            if (canPresent(display, gameDisplay))
                return display;
        return null;
    }

    private static boolean canPresent(Display display, int gameDisplay)
    {
        return display.isValid() && display.getDisplayId() != Display.DEFAULT_DISPLAY
                && display.getDisplayId() != gameDisplay && (display.getFlags() & Display.FLAG_PRIVATE) == 0;
    }

    private void dismiss()
    {
        if (presentation != null) {
            VmuPresentation old = presentation;
            presentation = null;
            old.dismiss();
        }
    }

    @Override
    public void onDisplayAdded(int displayId) {
        update();
    }

    @Override
    public void onDisplayRemoved(int displayId) {
        update();
    }

    @Override
    public void onDisplayChanged(int displayId) {
        update();
    }
}
