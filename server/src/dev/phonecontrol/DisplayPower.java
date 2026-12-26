package dev.phonecontrol;

import android.app.KeyguardManager;
import android.content.Context;
import android.os.BatteryManager;
import android.os.IBinder;
import java.io.BufferedReader;
import java.io.InputStreamReader;
import java.lang.reflect.Method;
import java.util.ArrayList;
import java.util.List;

public final class DisplayPower {
    public static final int POWER_MODE_OFF = 0;
    public static final int POWER_MODE_NORMAL = 2;

    private static final int STAY_ON_ALL_PLUGGED =
            BatteryManager.BATTERY_PLUGGED_AC
            | BatteryManager.BATTERY_PLUGGED_USB
            | BatteryManager.BATTERY_PLUGGED_WIRELESS;

    private static final List<IBinder> displayTokens = new ArrayList<>();
    private static Method setDisplayPowerModeMethod;
    private static Object windowManager;
    private static Method isKeyguardLockedMethod;
    private static boolean initialized;
    private static boolean screenTurnedOff;

    private static boolean stayAwakeModified;
    private static int prevStayOnValue;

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
                if (ids != null) {
                    Method getTok = dc.getMethod("getPhysicalDisplayToken", long.class);
                    for (long id : ids) {
                        IBinder tok = (IBinder) getTok.invoke(null, id);
                        if (tok != null) displayTokens.add(tok);
                    }
                }
            } catch (Throwable ignored) {
            }

            // Fallback for Android 10-13
            if (displayTokens.isEmpty()) {
                try {
                    long[] ids = (long[]) sc.getMethod("getPhysicalDisplayIds").invoke(null);
                    if (ids != null) {
                        Method getTok = sc.getMethod("getPhysicalDisplayToken", long.class);
                        for (long id : ids) {
                            IBinder tok = (IBinder) getTok.invoke(null, id);
                            if (tok != null) displayTokens.add(tok);
                        }
                    }
                } catch (Throwable ignored) {
                }
            }
            if (displayTokens.isEmpty()) {
                try {
                    IBinder tok = (IBinder) sc.getMethod("getInternalDisplayToken").invoke(null);
                    if (tok != null) displayTokens.add(tok);
                } catch (Throwable ignored) {
                }
            }
        } catch (Throwable t) {
            System.err.println("[DisplayPower] init failed: " + t);
        }

        try {
            Class<?> sm = Class.forName("android.os.ServiceManager");
            IBinder wb = (IBinder) sm.getMethod("getService", String.class).invoke(null, "window");
            if (wb != null) {
                Class<?> stub = Class.forName("android.view.IWindowManager$Stub");
                windowManager = stub.getMethod("asInterface", IBinder.class).invoke(null, wb);
                isKeyguardLockedMethod = windowManager.getClass().getMethod("isKeyguardLocked");
            }
        } catch (Throwable ignored) {
        }
    }

    public static boolean isKeyguardLocked() {
        init();
        if (windowManager != null && isKeyguardLockedMethod != null) {
            try {
                return (Boolean) isKeyguardLockedMethod.invoke(windowManager);
            } catch (Throwable ignored) {
            }
        }
        try {
            KeyguardManager km = (KeyguardManager) FakeContext.get().getSystemService(Context.KEYGUARD_SERVICE);
            if (km != null) return km.isKeyguardLocked();
        } catch (Throwable ignored) {
        }
        return false;
    }

    public static synchronized boolean isScreenOff() {
        return screenTurnedOff;
    }

    public static synchronized boolean setPowerMode(boolean on) {
        init();
        if (displayTokens.isEmpty() || setDisplayPowerModeMethod == null) {
            return false;
        }
        boolean anyOk = false;
        int mode = on ? POWER_MODE_NORMAL : POWER_MODE_OFF;
        for (IBinder tok : displayTokens) {
            try {
                setDisplayPowerModeMethod.invoke(null, tok, mode);
                anyOk = true;
            } catch (Throwable t) {
                System.err.println("[DisplayPower] setPowerMode failed: " + t);
            }
        }
        if (anyOk) {
            screenTurnedOff = !on;
        }
        return anyOk;
    }

    private static String runSettingsCmd(String... args) {
        try {
            Process p = new ProcessBuilder(args).redirectErrorStream(true).start();
            StringBuilder sb = new StringBuilder();
            try (BufferedReader br = new BufferedReader(new InputStreamReader(p.getInputStream()))) {
                String line;
                while ((line = br.readLine()) != null) {
                    if (sb.length() > 0) sb.append('\n');
                    sb.append(line.trim());
                }
            }
            p.waitFor();
            return p.exitValue() == 0 ? sb.toString().trim() : null;
        } catch (Throwable t) {
            return null;
        }
    }

    public static synchronized void enableStayAwake() {
        if (stayAwakeModified) return;
        try {
            String cur = runSettingsCmd("/system/bin/settings", "get", "global", "stay_on_while_plugged_in");
            int val = 0;
            if (cur != null && !cur.isEmpty() && !cur.equals("null")) {
                val = Integer.parseInt(cur);
            }
            prevStayOnValue = val;
            if (prevStayOnValue != STAY_ON_ALL_PLUGGED) {
                if (runSettingsCmd("/system/bin/settings", "put", "global", "stay_on_while_plugged_in",
                        String.valueOf(STAY_ON_ALL_PLUGGED)) != null) {
                    stayAwakeModified = true;
                }
            }
        } catch (Throwable t) {
            System.err.println("[DisplayPower] enableStayAwake failed: " + t);
        }
    }

    public static synchronized void restoreStayAwake() {
        if (!stayAwakeModified) return;
        stayAwakeModified = false;
        try {
            runSettingsCmd("/system/bin/settings", "put", "global", "stay_on_while_plugged_in",
                    String.valueOf(prevStayOnValue));
        } catch (Throwable ignored) {
        }
    }

    public static synchronized void restoreAll() {
        restoreStayAwake();
        if (screenTurnedOff) {
            setPowerMode(true);
        }
    }
}
