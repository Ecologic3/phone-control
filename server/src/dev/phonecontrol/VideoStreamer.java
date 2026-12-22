package dev.phonecontrol;

import android.content.Context;
import android.hardware.display.DisplayManager;
import android.hardware.display.VirtualDisplay;
import android.media.MediaCodec;
import android.media.MediaCodecInfo;
import android.media.MediaFormat;
import android.os.Bundle;
import android.os.IBinder;
import android.view.Surface;
import java.io.IOException;
import java.lang.reflect.Method;
import java.nio.ByteBuffer;
import java.util.concurrent.atomic.AtomicBoolean;

public final class VideoStreamer {
    public static final int CODEC_H264 = 0;
    public static final int CODEC_HEVC = 1;

    public interface PacketSink {
        void onVideoConfig(int codec, int width, int height, int rotation) throws IOException;
        void onVideoPacket(long ptsUs, int flags, ByteBuffer data, int offset, int size) throws IOException;
    }

    private final int codecType;
    private final int maxSize;
    private final int bitrate;
    private final int fps;
    private final PacketSink sink;
    private final InputController input;

    private volatile boolean running;
    private final AtomicBoolean resetRequested = new AtomicBoolean(false);
    private volatile MediaCodec activeCodec;
    private Thread videoThread;
    private Thread rotationPollThread;

    private Object dmg;
    private Method getDisplayInfoMethod;

    public VideoStreamer(int codecType, int maxSize, int bitrate, int fps, PacketSink sink, InputController input) {
        this.codecType = codecType;
        this.maxSize = maxSize;
        this.bitrate = bitrate > 0 ? bitrate : 16_000_000;
        this.fps = fps > 0 ? fps : 120;
        this.sink = sink;
        this.input = input;

        try {
            Class<?> dmgCls = Class.forName("android.hardware.display.DisplayManagerGlobal");
            this.dmg = dmgCls.getMethod("getInstance").invoke(null);
            this.getDisplayInfoMethod = dmgCls.getMethod("getDisplayInfo", int.class);
        } catch (Throwable t) {
            throw new RuntimeException("DisplayManagerGlobal unavailable", t);
        }
    }

    public static final class DisplayMetricsInfo {
        public final int width;
        public final int height;
        public final int rotation;
        public final int density;

        public DisplayMetricsInfo(int width, int height, int rotation, int density) {
            this.width = width;
            this.height = height;
            this.rotation = rotation;
            this.density = density;
        }
    }

    public DisplayMetricsInfo getDisplayInfo() {
        try {
            Object di = getDisplayInfoMethod.invoke(dmg, 0);
            int w = di.getClass().getField("logicalWidth").getInt(di);
            int h = di.getClass().getField("logicalHeight").getInt(di);
            int rot = di.getClass().getField("rotation").getInt(di);
            int dpi = 420;
            try {
                dpi = di.getClass().getField("logicalDensityDpi").getInt(di);
            } catch (Throwable ignored) {
            }
            return new DisplayMetricsInfo(w, h, rot, dpi);
        } catch (Throwable t) {
            return new DisplayMetricsInfo(1080, 2400, 0, 420);
        }
    }

    public void start() {
        running = true;
        videoThread = new Thread(this::runLoop, "pc-video");
        videoThread.start();
    }

    public void stop() {
        running = false;
        resetRequested.set(true);
        if (rotationPollThread != null) rotationPollThread.interrupt();
        if (videoThread != null) videoThread.interrupt();
        try {
            if (videoThread != null) videoThread.join(1500);
        } catch (InterruptedException ignored) {
        }
    }

    public void requestKeyFrame() {
        MediaCodec c = activeCodec;
        if (c != null) {
            try {
                Bundle params = new Bundle();
                params.putInt(MediaCodec.PARAMETER_KEY_REQUEST_SYNC_FRAME, 0);
                c.setParameters(params);
            } catch (Throwable ignored) {
            }
        }
    }

    private void runLoop() {
        final int[] currentRot = { -1 };
        final int[] currentW = { 0 };
        final int[] currentH = { 0 };

        rotationPollThread = new Thread(() -> {
            while (running) {
                try {
                    Thread.sleep(200);
                    DisplayMetricsInfo info = getDisplayInfo();
                    if (currentRot[0] != -1 && (info.rotation != currentRot[0]
                            || info.width != currentW[0] || info.height != currentH[0])) {
                        resetRequested.set(true);
                    }
                } catch (InterruptedException e) {
                    break;
                } catch (Throwable ignored) {
                }
            }
        }, "pc-rot-watch");
        rotationPollThread.setDaemon(true);
        rotationPollThread.start();

        String mime = (codecType == CODEC_HEVC) ? "video/hevc" : "video/avc";

        while (running) {
            resetRequested.set(false);
            DisplayMetricsInfo info = getDisplayInfo();
            currentRot[0] = info.rotation;
            currentW[0] = info.width;
            currentH[0] = info.height;

            int encW = info.width;
            int encH = info.height;
            if (maxSize > 0 && Math.max(encW, encH) > maxSize) {
                if (encW >= encH) {
                    encH = (int) ((long) encH * maxSize / encW);
                    encW = maxSize;
                } else {
                    encW = (int) ((long) encW * maxSize / encH);
                    encH = maxSize;
                }
            }
            // Hardware encoders require multiples of 8
            encW = (encW & ~7);
            encH = (encH & ~7);
            if (encW < 16) encW = 16;
            if (encH < 16) encH = 16;

            input.setDisplaySize(info.width, info.height);

            MediaCodec codec = null;
            VirtualDisplay vd = null;
            Surface surface = null;
            try {
                sink.onVideoConfig(codecType, encW, encH, info.rotation);

                codec = configureEncoder(mime, encW, encH);
                surface = codec.createInputSurface();
                codec.start();
                activeCodec = codec;

                vd = createVirtualDisplay(encW, encH, info.density, surface);
                if (vd == null) {
                    throw new RuntimeException("Failed to create VirtualDisplay");
                }

                MediaCodec.BufferInfo bufInfo = new MediaCodec.BufferInfo();
                while (running && !resetRequested.get()) {
                    int outIdx = codec.dequeueOutputBuffer(bufInfo, 50_000);
                    if (outIdx >= 0) {
                        try {
                            if (bufInfo.size > 0) {
                                ByteBuffer buf = codec.getOutputBuffer(outIdx);
                                if (buf != null) {
                                    int pktFlags = 0;
                                    if ((bufInfo.flags & MediaCodec.BUFFER_FLAG_CODEC_CONFIG) != 0) {
                                        pktFlags |= 1;
                                    }
                                    if ((bufInfo.flags & MediaCodec.BUFFER_FLAG_KEY_FRAME) != 0) {
                                        pktFlags |= 2;
                                    }
                                    sink.onVideoPacket(bufInfo.presentationTimeUs, pktFlags, buf, bufInfo.offset, bufInfo.size);
                                }
                            }
                        } finally {
                            codec.releaseOutputBuffer(outIdx, false);
                        }
                    } else if (outIdx == MediaCodec.INFO_TRY_AGAIN_LATER) {
                        // Normal when screen is completely static
                    }
                }
            } catch (IOException ioe) {
                // Socket closed - end streaming cleanly
                running = false;
            } catch (Throwable t) {
                System.err.println("[Video] encoder loop error: " + t);
                if (!running) break;
                try {
                    Thread.sleep(250);
                } catch (InterruptedException ie) {
                    break;
                }
            } finally {
                activeCodec = null;
                if (vd != null) {
                    try { vd.release(); } catch (Throwable ignored) {}
                }
                if (codec != null) {
                    try { codec.stop(); } catch (Throwable ignored) {}
                    try { codec.release(); } catch (Throwable ignored) {}
                }
                if (surface != null) {
                    try { surface.release(); } catch (Throwable ignored) {}
                }
            }
        }
    }

    private MediaCodec configureEncoder(String mime, int w, int h) throws IOException {
        // First try full low-latency configuration (120fps operating rate, 0 B-frames, low-latency mode)
        MediaCodec codec = MediaCodec.createEncoderByType(mime);
        try {
            MediaFormat fmt = buildFormat(mime, w, h, true);
            codec.configure(fmt, null, null, MediaCodec.CONFIGURE_FLAG_ENCODE);
            return codec;
        } catch (Throwable t) {
            codec.release();
            // Retry with conservative base format if encoder rejects optional low-latency keys
            codec = MediaCodec.createEncoderByType(mime);
            MediaFormat fmt = buildFormat(mime, w, h, false);
            codec.configure(fmt, null, null, MediaCodec.CONFIGURE_FLAG_ENCODE);
            return codec;
        }
    }

    private MediaFormat buildFormat(String mime, int w, int h, boolean lowLatencyExtras) {
        MediaFormat fmt = MediaFormat.createVideoFormat(mime, w, h);
        fmt.setInteger(MediaFormat.KEY_COLOR_FORMAT, MediaCodecInfo.CodecCapabilities.COLOR_FormatSurface);
        fmt.setInteger(MediaFormat.KEY_BIT_RATE, bitrate);
        fmt.setInteger(MediaFormat.KEY_FRAME_RATE, fps);
        fmt.setInteger(MediaFormat.KEY_I_FRAME_INTERVAL, 5);
        fmt.setLong(MediaFormat.KEY_REPEAT_PREVIOUS_FRAME_AFTER, 100_000); // 100ms
        if (lowLatencyExtras) {
            fmt.setInteger(MediaFormat.KEY_MAX_B_FRAMES, 0);
            fmt.setInteger(MediaFormat.KEY_PRIORITY, 0); // realtime
            fmt.setInteger(MediaFormat.KEY_OPERATING_RATE, fps);
            fmt.setInteger(MediaFormat.KEY_LATENCY, 1);
            fmt.setInteger("low-latency", 1);
        }
        return fmt;
    }

    private VirtualDisplay createVirtualDisplay(int w, int h, int density, Surface surface) {
        // Path 1: Android 13-17 VirtualDisplayConfig with explicit 120Hz requested refresh rate
        try {
            Class<?> vdcbCls = Class.forName("android.hardware.display.VirtualDisplayConfig$Builder");
            Object builder = vdcbCls.getConstructor(String.class, int.class, int.class, int.class)
                    .newInstance("phone-control", w, h, density > 0 ? density : 320);
            vdcbCls.getMethod("setSurface", Surface.class).invoke(builder, surface);
            vdcbCls.getMethod("setDisplayIdToMirror", int.class).invoke(builder, 0);
            try {
                vdcbCls.getMethod("setRequestedRefreshRate", float.class).invoke(builder, (float) fps);
            } catch (NoSuchMethodException ignored) {
            }
            vdcbCls.getMethod("setFlags", int.class).invoke(builder, DisplayManager.VIRTUAL_DISPLAY_FLAG_AUTO_MIRROR);
            Object vdc = vdcbCls.getMethod("build").invoke(builder);

            Class<?> dmgCls = Class.forName("android.hardware.display.DisplayManagerGlobal");
            Method cvd = dmgCls.getMethod("createVirtualDisplay",
                    Context.class,
                    Class.forName("android.media.projection.MediaProjection"),
                    Class.forName("android.hardware.display.VirtualDisplayConfig"),
                    VirtualDisplay.Callback.class,
                    java.util.concurrent.Executor.class);
            VirtualDisplay vd = (VirtualDisplay) cvd.invoke(dmg, FakeContext.get(), null, vdc, null, null);
            if (vd != null) return vd;
        } catch (Throwable t) {
            System.err.println("[Video] VirtualDisplayConfig path failed, trying static fallback: " + t);
        }

        // Path 2: Static DisplayManager.createVirtualDisplay fallback
        try {
            Method m = DisplayManager.class.getMethod("createVirtualDisplay",
                    String.class, int.class, int.class, int.class, Surface.class);
            return (VirtualDisplay) m.invoke(null, "phone-control", w, h, 0, surface);
        } catch (Throwable t) {
            System.err.println("[Video] Static createVirtualDisplay failed: " + t);
            return null;
        }
    }
}
