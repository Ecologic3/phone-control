package dev.phonecontrol;

import android.os.IBinder;
import android.os.SystemClock;
import android.view.InputDevice;
import android.view.InputEvent;
import android.view.KeyCharacterMap;
import android.view.KeyEvent;
import android.view.MotionEvent;
import java.lang.reflect.Method;

public final class InputController {
    private static final int INJECT_INPUT_EVENT_MODE_ASYNC = 0;
    private static final int MAX_POINTERS = 10;

    private final Object inputManager;
    private final Method injectMethod;
    private final Object powerManager;
    private final Method isInteractiveMethod;
    private final Object statusBarService;
    private final KeyCharacterMap keyCharMap;
    private final ClipboardSync clipboard;

    private static final class Pointer {
        boolean active;
        int id;
        float x;
        float y;
        float pressure;
    }

    private final Pointer[] pointers = new Pointer[MAX_POINTERS];
    private long touchDownTime;
    private volatile int displayWidth = 1080;
    private volatile int displayHeight = 2424;

    public InputController(ClipboardSync clipboard) {
        this.clipboard = clipboard;
        for (int i = 0; i < MAX_POINTERS; i++) {
            pointers[i] = new Pointer();
        }
        this.keyCharMap = KeyCharacterMap.load(KeyCharacterMap.VIRTUAL_KEYBOARD);

        Object im = null;
        Method inj = null;
        try {
            Class<?> imgCls = Class.forName("android.hardware.input.InputManagerGlobal");
            im = imgCls.getMethod("getInstance").invoke(null);
            inj = imgCls.getMethod("injectInputEvent", InputEvent.class, int.class);
        } catch (Throwable ignored) {
            try {
                Class<?> imCls = Class.forName("android.hardware.input.InputManager");
                im = imCls.getMethod("getInstance").invoke(null);
                inj = imCls.getMethod("injectInputEvent", InputEvent.class, int.class);
            } catch (Throwable t) {
                System.err.println("[Input] init failed: " + t);
            }
        }
        this.inputManager = im;
        this.injectMethod = inj;

        Object pm = null;
        Method interactive = null;
        try {
            Class<?> sm = Class.forName("android.os.ServiceManager");
            IBinder b = (IBinder) sm.getMethod("getService", String.class).invoke(null, "power");
            if (b != null) {
                Class<?> stub = Class.forName("android.os.IPowerManager$Stub");
                pm = stub.getMethod("asInterface", IBinder.class).invoke(null, b);
                interactive = pm.getClass().getMethod("isInteractive");
            }
        } catch (Throwable ignored) {
        }
        this.powerManager = pm;
        this.isInteractiveMethod = interactive;

        Object sb = null;
        try {
            Class<?> sm = Class.forName("android.os.ServiceManager");
            IBinder b = (IBinder) sm.getMethod("getService", String.class).invoke(null, "statusbar");
            if (b != null) {
                Class<?> stub = Class.forName("com.android.internal.statusbar.IStatusBarService$Stub");
                sb = stub.getMethod("asInterface", IBinder.class).invoke(null, b);
            }
        } catch (Throwable ignored) {
        }
        this.statusBarService = sb;
    }

    public void setDisplaySize(int w, int h) {
        if (w > 0 && h > 0) {
            this.displayWidth = w;
            this.displayHeight = h;
        }
    }

    public boolean isScreenOn() {
        if (powerManager == null || isInteractiveMethod == null) return true;
        try {
            return (Boolean) isInteractiveMethod.invoke(powerManager);
        } catch (Throwable t) {
            return true;
        }
    }

    public void wakeUpIfAsleep() {
        if (!isScreenOn()) {
            injectKeyClick(KeyEvent.KEYCODE_WAKEUP);
        }
    }

    public boolean injectEvent(InputEvent event) {
        if (inputManager == null || injectMethod == null) return false;
        try {
            return (Boolean) injectMethod.invoke(inputManager, event, INJECT_INPUT_EVENT_MODE_ASYNC);
        } catch (Throwable t) {
            return false;
        }
    }

    public synchronized void handleTouch(int action, int pointerId, int x, int y, int clientW, int clientH, float pressure) {
        if (clientW <= 0 || clientH <= 0) return;
        float scaledX = (x * (float) displayWidth) / clientW;
        float scaledY = (y * (float) displayHeight) / clientH;
        if (scaledX < 0) scaledX = 0;
        if (scaledY < 0) scaledY = 0;
        if (scaledX >= displayWidth) scaledX = displayWidth - 1;
        if (scaledY >= displayHeight) scaledY = displayHeight - 1;

        long now = SystemClock.uptimeMillis();
        boolean isDown = (action == MotionEvent.ACTION_DOWN || action == MotionEvent.ACTION_POINTER_DOWN);
        boolean isUp = (action == MotionEvent.ACTION_UP || action == MotionEvent.ACTION_POINTER_UP || action == MotionEvent.ACTION_CANCEL);

        int slot = findPointerSlot(pointerId);
        if (isDown) {
            wakeUpIfAsleep();
            if (slot < 0) {
                slot = findFreeSlot();
                if (slot < 0) return;
                pointers[slot].active = true;
                pointers[slot].id = pointerId;
            }
            pointers[slot].x = scaledX;
            pointers[slot].y = scaledY;
            pointers[slot].pressure = pressure > 0 ? pressure : 1.0f;
        } else {
            if (slot < 0) return;
            pointers[slot].x = scaledX;
            pointers[slot].y = scaledY;
            pointers[slot].pressure = isUp ? 0.0f : (pressure > 0 ? pressure : 1.0f);
        }

        // Gather active pointers
        int count = 0;
        int targetIndex = -1;
        for (int i = 0; i < MAX_POINTERS; i++) {
            if (pointers[i].active) {
                if (i == slot) targetIndex = count;
                count++;
            }
        }
        if (count == 0 || targetIndex < 0) return;

        MotionEvent.PointerProperties[] props = new MotionEvent.PointerProperties[count];
        MotionEvent.PointerCoords[] coords = new MotionEvent.PointerCoords[count];
        int idx = 0;
        for (int i = 0; i < MAX_POINTERS; i++) {
            if (!pointers[i].active) continue;
            MotionEvent.PointerProperties pp = new MotionEvent.PointerProperties();
            pp.id = pointers[i].id;
            pp.toolType = MotionEvent.TOOL_TYPE_FINGER;
            props[idx] = pp;

            MotionEvent.PointerCoords pc = new MotionEvent.PointerCoords();
            pc.x = pointers[i].x;
            pc.y = pointers[i].y;
            pc.pressure = pointers[i].pressure;
            pc.size = 0.1f;
            coords[idx] = pc;
            idx++;
        }

        int finalAction;
        if (isDown) {
            if (count == 1) {
                touchDownTime = now;
                finalAction = MotionEvent.ACTION_DOWN;
            } else {
                finalAction = MotionEvent.ACTION_POINTER_DOWN | (targetIndex << MotionEvent.ACTION_POINTER_INDEX_SHIFT);
            }
        } else if (action == MotionEvent.ACTION_CANCEL) {
            finalAction = MotionEvent.ACTION_CANCEL;
        } else if (isUp) {
            if (count == 1) {
                finalAction = MotionEvent.ACTION_UP;
            } else {
                finalAction = MotionEvent.ACTION_POINTER_UP | (targetIndex << MotionEvent.ACTION_POINTER_INDEX_SHIFT);
            }
        } else {
            finalAction = MotionEvent.ACTION_MOVE;
        }

        MotionEvent ev = MotionEvent.obtain(
                touchDownTime, now, finalAction, count, props, coords,
                0, 0, 1.0f, 1.0f, 0, 0, InputDevice.SOURCE_TOUCHSCREEN, 0);
        injectEvent(ev);
        ev.recycle();

        if (action == MotionEvent.ACTION_CANCEL) {
            for (int i = 0; i < MAX_POINTERS; i++) pointers[i].active = false;
        } else if (isUp) {
            pointers[slot].active = false;
        }
    }

    public void handleScroll(int x, int y, int clientW, int clientH, float hScroll, float vScroll) {
        if (clientW <= 0 || clientH <= 0) return;
        float scaledX = (x * (float) displayWidth) / clientW;
        float scaledY = (y * (float) displayHeight) / clientH;
        long now = SystemClock.uptimeMillis();

        MotionEvent.PointerProperties[] props = new MotionEvent.PointerProperties[1];
        props[0] = new MotionEvent.PointerProperties();
        props[0].id = 0;
        props[0].toolType = MotionEvent.TOOL_TYPE_MOUSE;

        MotionEvent.PointerCoords[] coords = new MotionEvent.PointerCoords[1];
        coords[0] = new MotionEvent.PointerCoords();
        coords[0].x = scaledX;
        coords[0].y = scaledY;
        coords[0].setAxisValue(MotionEvent.AXIS_HSCROLL, hScroll);
        coords[0].setAxisValue(MotionEvent.AXIS_VSCROLL, vScroll);

        MotionEvent ev = MotionEvent.obtain(
                now, now, MotionEvent.ACTION_SCROLL, 1, props, coords,
                0, 0, 1.0f, 1.0f, 0, 0, InputDevice.SOURCE_MOUSE, 0);
        injectEvent(ev);
        ev.recycle();
    }

    public void handleKey(int action, int keycode, int repeat, int metastate) {
        long now = SystemClock.uptimeMillis();
        KeyEvent ev = new KeyEvent(now, now, action, keycode, repeat, metastate,
                KeyCharacterMap.VIRTUAL_KEYBOARD, 0, 0, InputDevice.SOURCE_KEYBOARD);
        injectEvent(ev);
    }

    public void injectKeyClick(int keycode) {
        handleKey(KeyEvent.ACTION_DOWN, keycode, 0, 0);
        handleKey(KeyEvent.ACTION_UP, keycode, 0, 0);
    }

    public void handleText(String text) {
        if (text == null || text.isEmpty()) return;
        char[] chars = text.toCharArray();
        KeyEvent[] events = keyCharMap.getEvents(chars);
        if (events != null) {
            for (KeyEvent ev : events) {
                injectEvent(ev);
            }
            return;
        }
        // Fallback for non-ASCII / Unicode (e.g. Slovak diacritics): set clipboard and Ctrl+V paste
        if (clipboard != null && clipboard.setText(text)) {
            injectPaste();
        }
    }

    public void injectPaste() {
        long now = SystemClock.uptimeMillis();
        KeyEvent down = new KeyEvent(now, now, KeyEvent.ACTION_DOWN, KeyEvent.KEYCODE_V, 0,
                KeyEvent.META_CTRL_ON | KeyEvent.META_CTRL_LEFT_ON,
                KeyCharacterMap.VIRTUAL_KEYBOARD, 0, 0, InputDevice.SOURCE_KEYBOARD);
        KeyEvent up = new KeyEvent(now, now, KeyEvent.ACTION_UP, KeyEvent.KEYCODE_V, 0,
                KeyEvent.META_CTRL_ON | KeyEvent.META_CTRL_LEFT_ON,
                KeyCharacterMap.VIRTUAL_KEYBOARD, 0, 0, InputDevice.SOURCE_KEYBOARD);
        injectEvent(down);
        injectEvent(up);
    }

    public void expandNotifications() {
        if (statusBarService == null) return;
        try {
            statusBarService.getClass().getMethod("expandNotificationsPanel").invoke(statusBarService);
        } catch (Throwable ignored) {
        }
    }

    public void collapsePanels() {
        if (statusBarService == null) return;
        try {
            statusBarService.getClass().getMethod("collapsePanels").invoke(statusBarService);
        } catch (Throwable ignored) {
        }
    }

    private int findPointerSlot(int id) {
        for (int i = 0; i < MAX_POINTERS; i++) {
            if (pointers[i].active && pointers[i].id == id) return i;
        }
        return -1;
    }

    private int findFreeSlot() {
        for (int i = 0; i < MAX_POINTERS; i++) {
            if (!pointers[i].active) return i;
        }
        return -1;
    }
}
