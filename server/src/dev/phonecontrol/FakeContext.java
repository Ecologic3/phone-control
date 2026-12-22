package dev.phonecontrol;

import android.content.AttributionSource;
import android.content.Context;
import android.content.ContextWrapper;
import android.os.Build;
import android.os.Process;
import java.lang.reflect.Method;

public final class FakeContext extends ContextWrapper {
    public static final String PACKAGE_NAME = "com.android.shell";
    private static FakeContext instance;

    private FakeContext(Context base) {
        super(base);
    }

    public static synchronized FakeContext get() {
        if (instance == null) {
            try {
                Class<?> atCls = Class.forName("android.app.ActivityThread");
                Object at = atCls.getMethod("currentActivityThread").invoke(null);
                if (at == null) {
                    at = atCls.getMethod("systemMain").invoke(null);
                }
                Method getSysCtx = atCls.getMethod("getSystemContext");
                Context sysCtx = (Context) getSysCtx.invoke(at);
                instance = new FakeContext(sysCtx);
            } catch (Throwable t) {
                throw new RuntimeException("Failed to create FakeContext", t);
            }
        }
        return instance;
    }

    @Override
    public String getPackageName() {
        return PACKAGE_NAME;
    }

    @Override
    public String getOpPackageName() {
        return PACKAGE_NAME;
    }

    @Override
    public Context getApplicationContext() {
        return this;
    }

    @Override
    public AttributionSource getAttributionSource() {
        if (Build.VERSION.SDK_INT >= 31) {
            return new AttributionSource.Builder(Process.myUid())
                    .setPackageName(PACKAGE_NAME)
                    .build();
        }
        return super.getAttributionSource();
    }
}
