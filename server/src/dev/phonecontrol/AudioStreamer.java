package dev.phonecontrol;

import android.content.Context;
import android.media.AudioAttributes;
import android.media.AudioFormat;
import android.media.AudioManager;
import android.media.AudioRecord;
import android.media.MediaCodec;
import android.media.MediaFormat;
import java.io.IOException;
import java.lang.reflect.Method;
import java.nio.ByteBuffer;

public final class AudioStreamer {
    public static final int AUDIO_OFF = 0;
    public static final int AUDIO_OPUS = 1;
    public static final int AUDIO_PCM16 = 2;

    private static final int SAMPLE_RATE = 48000;
    private static final int CHANNELS = 2;
    private static final int FRAME_MS = 20;
    private static final int FRAME_BYTES = (SAMPLE_RATE / 1000) * FRAME_MS * CHANNELS * 2; // 3840 bytes
    // Alarms, ringtones, notifications and calls are left out so they keep playing on the phone.
    private static final int[] CAPTURED_USAGES = {
            AudioAttributes.USAGE_UNKNOWN,
            AudioAttributes.USAGE_MEDIA,
            AudioAttributes.USAGE_GAME,
            AudioAttributes.USAGE_ASSISTANT,
            AudioAttributes.USAGE_ASSISTANCE_ACCESSIBILITY,
            AudioAttributes.USAGE_ASSISTANCE_NAVIGATION_GUIDANCE,
    };

    public interface PacketSink {
        void onAudioConfig(int codec, int sampleRate, int channels) throws IOException;
        void onAudioPacket(long ptsUs, ByteBuffer data, int offset, int size) throws IOException;
    }

    private final int requestedMode;
    private final PacketSink sink;
    private volatile boolean running;
    private Thread feedThread;
    private Thread drainThread;
    private Object audioPolicy;

    public AudioStreamer(int mode, PacketSink sink) {
        this.requestedMode = mode;
        this.sink = sink;
    }

    public void start() {
        if (requestedMode == AUDIO_OFF) return;
        running = true;
        feedThread = new Thread(this::runCapture, "pc-audio");
        feedThread.start();
    }

    public void stop() {
        running = false;
        if (feedThread != null) feedThread.interrupt();
        if (drainThread != null) drainThread.interrupt();
        try {
            if (feedThread != null) feedThread.join(1000);
            if (drainThread != null) drainThread.join(1000);
        } catch (InterruptedException ignored) {
        }
    }

    // Loopback policy mix: matching playback is diverted here at unity gain, before the phone's media volume
    // and mute are applied, so the phone's volume state is never touched. Android drops the mix if we die.
    private AudioRecord createAudioRecord() throws Throwable {
        Class<?> ruleCls = Class.forName("android.media.audiopolicy.AudioMixingRule");
        Class<?> ruleBuilderCls = Class.forName("android.media.audiopolicy.AudioMixingRule$Builder");
        Class<?> mixCls = Class.forName("android.media.audiopolicy.AudioMix");
        Class<?> mixBuilderCls = Class.forName("android.media.audiopolicy.AudioMix$Builder");
        Class<?> policyCls = Class.forName("android.media.audiopolicy.AudioPolicy");
        Class<?> policyBuilderCls = Class.forName("android.media.audiopolicy.AudioPolicy$Builder");

        Object ruleBuilder = ruleBuilderCls.getConstructor().newInstance();
        ruleBuilderCls.getMethod("setTargetMixRole", int.class)
                .invoke(ruleBuilder, ruleCls.getField("MIX_ROLE_PLAYERS").getInt(null));
        int matchUsage = ruleCls.getField("RULE_MATCH_ATTRIBUTE_USAGE").getInt(null);
        Method addMixRule = ruleBuilderCls.getMethod("addMixRule", int.class, Object.class);
        for (int usage : CAPTURED_USAGES) {
            addMixRule.invoke(ruleBuilder, matchUsage, new AudioAttributes.Builder().setUsage(usage).build());
        }
        Object rule = ruleBuilderCls.getMethod("build").invoke(ruleBuilder);

        AudioFormat af = new AudioFormat.Builder()
                .setEncoding(AudioFormat.ENCODING_PCM_16BIT)
                .setSampleRate(SAMPLE_RATE)
                .setChannelMask(AudioFormat.CHANNEL_IN_STEREO)
                .build();
        Object mixBuilder = mixBuilderCls.getConstructor(ruleCls).newInstance(rule);
        mixBuilderCls.getMethod("setFormat", AudioFormat.class).invoke(mixBuilder, af);
        mixBuilderCls.getMethod("setRouteFlags", int.class)
                .invoke(mixBuilder, mixCls.getField("ROUTE_FLAG_LOOP_BACK").getInt(null));
        Object mix = mixBuilderCls.getMethod("build").invoke(mixBuilder);

        Object policyBuilder = policyBuilderCls.getConstructor(Context.class).newInstance(FakeContext.get());
        policyBuilderCls.getMethod("addMix", mixCls).invoke(policyBuilder, mix);
        Object policy = policyBuilderCls.getMethod("build").invoke(policyBuilder);

        Method register = AudioManager.class.getDeclaredMethod("registerAudioPolicyStatic", policyCls);
        register.setAccessible(true);
        int status = (int) register.invoke(null, policy);
        if (status != 0) {
            throw new IllegalStateException("registerAudioPolicy failed: " + status);
        }
        audioPolicy = policy;

        AudioRecord ar;
        try {
            AudioRecord.Builder arb = new AudioRecord.Builder();
            if (android.os.Build.VERSION.SDK_INT >= 31) {
                arb.setContext(FakeContext.get());
            }
            ar = (AudioRecord) policyCls
                    .getMethod("createAudioRecordSink", mixCls, AudioRecord.Builder.class)
                    .invoke(policy, mix, arb);
        } catch (NoSuchMethodException e) {
            ar = (AudioRecord) policyCls
                    .getMethod("createAudioRecordSink", mixCls)
                    .invoke(policy, mix);
        }
        if (ar == null || ar.getState() != AudioRecord.STATE_INITIALIZED) {
            if (ar != null) ar.release();
            throw new IllegalStateException("AudioRecord failed to initialize");
        }
        return ar;
    }

    private void unregisterAudioPolicy() {
        if (audioPolicy == null) return;
        try {
            Method unregister = AudioManager.class.getDeclaredMethod("unregisterAudioPolicyAsyncStatic",
                    Class.forName("android.media.audiopolicy.AudioPolicy"));
            unregister.setAccessible(true);
            unregister.invoke(null, audioPolicy);
        } catch (Throwable t) {
            System.err.println("[Audio] unregisterAudioPolicy failed: " + t);
        }
        audioPolicy = null;
    }

    private void runCapture() {
        AudioRecord ar = null;
        MediaCodec opusCodec = null;
        try {
            ar = createAudioRecord();
            int actualMode = requestedMode;

            if (actualMode == AUDIO_OPUS) {
                try {
                    opusCodec = MediaCodec.createEncoderByType("audio/opus");
                    MediaFormat fmt = MediaFormat.createAudioFormat("audio/opus", SAMPLE_RATE, CHANNELS);
                    fmt.setInteger(MediaFormat.KEY_BIT_RATE, 128_000);
                    fmt.setInteger(MediaFormat.KEY_MAX_INPUT_SIZE, FRAME_BYTES * 2);
                    opusCodec.configure(fmt, null, null, MediaCodec.CONFIGURE_FLAG_ENCODE);
                    opusCodec.start();
                } catch (Throwable t) {
                    System.err.println("[Audio] Opus encoder unavailable, falling back to PCM16: " + t);
                    if (opusCodec != null) {
                        try { opusCodec.release(); } catch (Throwable ignored) {}
                        opusCodec = null;
                    }
                    actualMode = AUDIO_PCM16;
                }
            }

            sink.onAudioConfig(actualMode, SAMPLE_RATE, CHANNELS);
            ar.startRecording();

            if (actualMode == AUDIO_PCM16 || opusCodec == null) {
                runPcmLoop(ar);
            } else {
                runOpusLoop(ar, opusCodec);
            }
        } catch (IOException ioe) {
            running = false;
        } catch (Throwable t) {
            System.err.println("[Audio] capture failed: " + t);
        } finally {
            if (ar != null) {
                try { ar.stop(); } catch (Throwable ignored) {}
                try { ar.release(); } catch (Throwable ignored) {}
            }
            if (opusCodec != null) {
                try { opusCodec.stop(); } catch (Throwable ignored) {}
                try { opusCodec.release(); } catch (Throwable ignored) {}
            }
            unregisterAudioPolicy();
        }
    }

    private void runPcmLoop(AudioRecord ar) throws IOException {
        byte[] pcm = new byte[FRAME_BYTES];
        ByteBuffer wrap = ByteBuffer.wrap(pcm);
        long ptsUs = 0;
        while (running) {
            int got = readFully(ar, pcm, FRAME_BYTES);
            if (got <= 0) break;
            sink.onAudioPacket(ptsUs, wrap, 0, got);
            ptsUs += FRAME_MS * 1000L;
        }
    }

    private void runOpusLoop(AudioRecord ar, final MediaCodec codec) {
        drainThread = new Thread(() -> {
            MediaCodec.BufferInfo info = new MediaCodec.BufferInfo();
            while (running) {
                try {
                    int outIdx = codec.dequeueOutputBuffer(info, 50_000);
                    if (outIdx >= 0) {
                        try {
                            boolean isConfig = (info.flags & MediaCodec.BUFFER_FLAG_CODEC_CONFIG) != 0;
                            if (!isConfig && info.size > 0) {
                                ByteBuffer out = codec.getOutputBuffer(outIdx);
                                if (out != null) {
                                    sink.onAudioPacket(info.presentationTimeUs, out, info.offset, info.size);
                                }
                            }
                        } finally {
                            codec.releaseOutputBuffer(outIdx, false);
                        }
                    }
                } catch (IOException ioe) {
                    running = false;
                    break;
                } catch (Throwable t) {
                    if (running) System.err.println("[Audio] drain error: " + t);
                    break;
                }
            }
        }, "pc-audio-drain");
        drainThread.setDaemon(true);
        drainThread.start();

        byte[] pcm = new byte[FRAME_BYTES];
        long ptsUs = 0;
        while (running) {
            int got = readFully(ar, pcm, FRAME_BYTES);
            if (got <= 0) break;
            try {
                int inIdx = codec.dequeueInputBuffer(50_000);
                if (inIdx >= 0) {
                    ByteBuffer in = codec.getInputBuffer(inIdx);
                    if (in != null) {
                        in.clear();
                        in.put(pcm, 0, got);
                        codec.queueInputBuffer(inIdx, 0, got, ptsUs, 0);
                        ptsUs += FRAME_MS * 1000L;
                    }
                }
            } catch (Throwable t) {
                if (running) System.err.println("[Audio] feed error: " + t);
                break;
            }
        }
        if (drainThread != null) {
            drainThread.interrupt();
            try { drainThread.join(500); } catch (InterruptedException ignored) {}
        }
    }

    private int readFully(AudioRecord ar, byte[] buf, int len) {
        int off = 0;
        while (running && off < len) {
            int n = ar.read(buf, off, len - off);
            if (n < 0) return n;
            off += n;
        }
        return off;
    }
}
