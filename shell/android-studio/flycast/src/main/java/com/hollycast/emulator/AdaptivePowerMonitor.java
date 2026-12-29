// Portions Copyright 2026 The Hollycast Authors

package com.hollycast.emulator;

import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.os.Build;
import android.os.PowerManager;
import android.util.Log;

import androidx.annotation.RequiresApi;

// Activity transitions and both PowerManager callbacks run on the main thread.
final class AdaptivePowerMonitor extends BroadcastReceiver {
    private static int visibleActivities;
    private static AdaptivePowerMonitor active;

    private final PowerManager power;
    private boolean registered;
    private boolean powerSave;
    private int thermalPressure;
    private Runnable removeThermalListener;

    private AdaptivePowerMonitor(PowerManager power) {
        this.power = power;
    }

    static void start(Context app) {
        if (++visibleActivities != 1)
            return;
        PowerManager power = (PowerManager) app.getSystemService(Context.POWER_SERVICE);
        if (power == null)
            return;
        active = new AdaptivePowerMonitor(power);
        try {
            app.registerReceiver(active, new IntentFilter(PowerManager.ACTION_POWER_SAVE_MODE_CHANGED));
            active.registered = true;
        } catch (RuntimeException e) {
            Log.w("hollycast", "Cannot monitor battery saver", e);
        }
        active.readPowerSave();
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
            try {
                ThermalApi.listen(active);
            } catch (RuntimeException e) {
                Log.w("hollycast", "Cannot read thermal status", e);
            }
        }
    }

    static void stop(Context app) {
        if (--visibleActivities != 0 || active == null)
            return;
        AdaptivePowerMonitor monitor = active;
        active = null;
        setPressure(0);
        if (monitor.registered)
            app.unregisterReceiver(monitor);
        if (monitor.removeThermalListener != null) {
            try {
                monitor.removeThermalListener.run();
            } catch (RuntimeException e) {
                Log.w("hollycast", "Cannot remove thermal listener", e);
            }
        }
    }

    @Override
    public void onReceive(Context context, Intent intent) {
        if (this == active && PowerManager.ACTION_POWER_SAVE_MODE_CHANGED.equals(intent.getAction()))
            readPowerSave();
    }

    private void readPowerSave() {
        try {
            powerSave = power.isPowerSaveMode();
        } catch (RuntimeException e) {
            Log.w("hollycast", "Cannot read battery saver", e);
            powerSave = false;
        }
        publish();
    }

    private void publish() {
        setPressure(Math.max(thermalPressure, powerSave ? 1 : 0));
    }

    private static native void setPressure(int pressure);

    // Keep references to the listener interface out of classes loaded before Android 10.
    @RequiresApi(Build.VERSION_CODES.Q)
    private static final class ThermalApi {
        static void listen(AdaptivePowerMonitor monitor) {
            PowerManager.OnThermalStatusChangedListener listener = status -> {
                // The main queue can still contain callbacks from a previous visible session.
                if (monitor != active)
                    return;
                monitor.thermalPressure = status >= PowerManager.THERMAL_STATUS_SEVERE ? 2
                        : status >= PowerManager.THERMAL_STATUS_MODERATE ? 1 : 0;
                monitor.publish();
            };
            monitor.power.addThermalStatusListener(listener);
            monitor.removeThermalListener = () -> monitor.power.removeThermalStatusListener(listener);
            listener.onThermalStatusChanged(monitor.power.getCurrentThermalStatus());
        }
    }
}
