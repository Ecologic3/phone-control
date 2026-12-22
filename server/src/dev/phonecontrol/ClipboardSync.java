package dev.phonecontrol;

import android.content.ClipData;
import android.os.IBinder;
import java.lang.reflect.Method;
import java.nio.charset.StandardCharsets;

public final class ClipboardSync {
    public interface Listener {
        void onClipboardChanged(String text);
    }

    private final Object clipboardService;
    private final Listener listener;
    private volatile boolean running;
    private volatile String lastText = "";
    private Thread pollThread;

    public ClipboardSync(Listener listener) {
        this.listener = listener;
        Object svc = null;
        try {
            Class<?> sm = Class.forName("android.os.ServiceManager");
            IBinder binder = (IBinder) sm.getMethod("getService", String.class).invoke(null, "clipboard");
            if (binder != null) {
                Class<?> stub = Class.forName("android.content.IClipboard$Stub");
                svc = stub.getMethod("asInterface", IBinder.class).invoke(null, binder);
            }
        } catch (Throwable t) {
            System.err.println("[Clipboard] init failed: " + t);
        }
        this.clipboardService = svc;
    }

    public void start() {
        if (clipboardService == null) return;
        running = true;
        lastText = getText();
        if (lastText == null) lastText = "";
        // Lightweight polling avoids Binder IOnPrimaryClipChangedListener signature churn across Android 11-17
        pollThread = new Thread(() -> {
            while (running) {
                try {
                    Thread.sleep(350);
                    String current = getText();
                    if (current != null && !current.isEmpty() && !current.equals(lastText)) {
                        lastText = current;
                        if (listener != null) {
                            listener.onClipboardChanged(current);
                        }
                    }
                } catch (InterruptedException e) {
                    break;
                } catch (Throwable ignored) {
                }
            }
        }, "pc-clipboard");
        pollThread.setDaemon(true);
        pollThread.start();
    }

    public void stop() {
        running = false;
        if (pollThread != null) {
            pollThread.interrupt();
        }
    }

    public String getText() {
        if (clipboardService == null) return null;
        try {
            ClipData clip = invokeGetPrimaryClip();
            if (clip == null || clip.getItemCount() == 0) return null;
            CharSequence cs = clip.getItemAt(0).getText();
            return cs != null ? cs.toString() : null;
        } catch (Throwable t) {
            return null;
        }
    }

    public boolean setText(String text) {
        if (clipboardService == null || text == null) return false;
        try {
            lastText = text;
            ClipData clip = ClipData.newPlainText("phone-control", text);
            return invokeSetPrimaryClip(clip);
        } catch (Throwable t) {
            System.err.println("[Clipboard] setText failed: " + t);
            return false;
        }
    }

    private ClipData invokeGetPrimaryClip() throws Throwable {
        Class<?> cls = clipboardService.getClass();
        // Try Android 14+ (String pkg, String attributionTag, int userId, int deviceId)
        try {
            Method m = cls.getMethod("getPrimaryClip", String.class, String.class, int.class, int.class);
            return (ClipData) m.invoke(clipboardService, FakeContext.PACKAGE_NAME, null, 0, 0);
        } catch (NoSuchMethodException ignored) {
        }
        // Android 12-13 (String pkg, String attributionTag, int userId)
        try {
            Method m = cls.getMethod("getPrimaryClip", String.class, String.class, int.class);
            return (ClipData) m.invoke(clipboardService, FakeContext.PACKAGE_NAME, null, 0);
        } catch (NoSuchMethodException ignored) {
        }
        // Android 10-11 (String pkg, int userId)
        Method m = cls.getMethod("getPrimaryClip", String.class, int.class);
        return (ClipData) m.invoke(clipboardService, FakeContext.PACKAGE_NAME, 0);
    }

    private boolean invokeSetPrimaryClip(ClipData clip) throws Throwable {
        Class<?> cls = clipboardService.getClass();
        // Android 14+
        try {
            Method m = cls.getMethod("setPrimaryClip", ClipData.class, String.class, String.class, int.class, int.class);
            m.invoke(clipboardService, clip, FakeContext.PACKAGE_NAME, null, 0, 0);
            return true;
        } catch (NoSuchMethodException ignored) {
        }
        // Android 12-13
        try {
            Method m = cls.getMethod("setPrimaryClip", ClipData.class, String.class, String.class, int.class);
            m.invoke(clipboardService, clip, FakeContext.PACKAGE_NAME, null, 0);
            return true;
        } catch (NoSuchMethodException ignored) {
        }
        // Android 10-11
        Method m = cls.getMethod("setPrimaryClip", ClipData.class, String.class, int.class);
        m.invoke(clipboardService, clip, FakeContext.PACKAGE_NAME, 0);
        return true;
    }

    public static byte[] toUtf8(String s) {
        return s.getBytes(StandardCharsets.UTF_8);
    }
}
