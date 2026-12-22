package dev.phonecontrol;

import android.os.IBinder;
import java.lang.reflect.Method;

public final class DisplayPower {
    public static final int POWER_MODE_OFF = 0;
    public static final int POWER_MODE_NORMAL = 2;

    private static IBinder cachedToken;
    private static Method setDisplayPowerModeMethod;
    private static boolean initialized;
    private static boolean screenTurnedOff;

    private static synchronized void init() {
        if (initialized) return;
        initialized = true;
        try {
            Class<?> sc = Class.forName("android.view.SurfaceControl");
            setDisplayPowerModeMethod = sc.getMethod("setDisplayPowerMode", IBinder.class, int.class);

            // Android 14+ moved physical display lookup to com.android.server.display.DisplayControl
            try {
                dalvik.system.PathClassLoader cl = new dalvik.system.PathClassLoader(
                        "/system/framework/services.jar", ClassLoader.getSystemClassLoader());
                Class<?> dc = cl.loadClass("com.android.server.display.DisplayControl");
                Method loadLib = Runtime.class.getDeclaredMethod("loadLibrary0", Class.class, String.class);
                loadLib.setAccessible(true);
                loadLib.invoke(Runtime.getRuntime(), dc, "android_servers");
                long[] ids = (long[]) dc.getMethod("getPhysicalDisplayIds").invoke(null);
                if (ids != null && ids.length > 0) {
                    cachedToken = (IBinder) dc.getMethod("getPhysicalDisplayToken", long.class).invoke(null, ids[0]);
                }
            } catch (Throwable ignored) {
            }

            // Fallback for Android 10-13
            if (cachedToken == null) {
                try {
                    long[] ids = (long[]) sc.getMethod("getPhysicalDisplayIds").invoke(null);
                    if (ids != null && ids.length > 0) {
                        cachedToken = (IBinder) sc.getMethod("getPhysicalDisplayToken", long.class).invoke(null, ids[0]);
                    }
                } catch (Throwable ignored) {
                }
            }
            if (cachedToken == null) {
                try {
                    cachedToken = (IBinder) sc.getMethod("getInternalDisplayToken").invoke(null);
                } catch (Throwable ignored) {
                }
            }
        } catch (Throwable t) {
            System.err.println("[DisplayPower] init failed: " + t);
        }
    }

    public static synchronized boolean setPowerMode(boolean on) {
        init();
        if (cachedToken == null || setDisplayPowerModeMethod == null) {
            return false;
        }
        try {
            setDisplayPowerModeMethod.invoke(null, cachedToken, on ? POWER_MODE_NORMAL : POWER_MODE_OFF);
            screenTurnedOff = !on;
            return true;
        } catch (Throwable t) {
            System.err.println("[DisplayPower] setPowerMode failed: " + t);
            return false;
        }
    }

    public static synchronized void restoreIfOff() {
        if (screenTurnedOff) {
            setPowerMode(true);
        }
    }
}
