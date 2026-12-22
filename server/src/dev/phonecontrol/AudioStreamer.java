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
    private static final int REMOTE_SUBMIX = 8;

    public interface PacketSink {
        void onAudioConfig(int codec, int sampleRate, int channels) throws IOException;
        void onAudioPacket(long ptsUs, ByteBuffer data, int offset, int size) throws IOException;
    }

    private final int requestedMode;
    private final PacketSink sink;
    private volatile boolean running;
    private Thread feedThread;
    private Thread drainThread;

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

    private AudioRecord createAudioRecord() throws Throwable {
        AudioAttributes.Builder ab = new AudioAttributes.Builder();
        Method sip = AudioAttributes.Builder.class.getMethod("setInternalCapturePreset", int.class);
        sip.invoke(ab, REMOTE_SUBMIX);
        AudioAttributes attrs = ab.build();

        AudioFormat af = new AudioFormat.Builder()
                .setEncoding(AudioFormat.ENCODING_PCM_16BIT)
                .setSampleRate(SAMPLE_RATE)
                .setChannelMask(AudioFormat.CHANNEL_IN_STEREO)
                .build();

        int minBuf = AudioRecord.getMinBufferSize(SAMPLE_RATE, AudioFormat.CHANNEL_IN_STEREO, AudioFormat.ENCODING_PCM_16BIT);
        int bufSize = Math.max(minBuf * 2, FRAME_BYTES * 4);

        AudioRecord.Builder arb = new AudioRecord.Builder()
                .setAudioFormat(af)
                .setBufferSizeInBytes(bufSize);
        AudioRecord.Builder.class.getMethod("setAudioAttributes", AudioAttributes.class).invoke(arb, attrs);
        AudioRecord.Builder.class.getMethod("setContext", Context.class).invoke(arb, FakeContext.get());
        AudioRecord ar = arb.build();
        if (ar.getState() != AudioRecord.STATE_INITIALIZED) {
            ar.release();
            throw new IllegalStateException("AudioRecord failed to initialize");
        }
        return ar;
    }

    private void runCapture() {
        AudioRecord ar = null;
        MediaCodec opusCodec = null;
        AudioManager am = null;
        boolean wasMuted = false;
        boolean touchedMute = false;
        try {
            try {
                am = (AudioManager) FakeContext.get().getSystemService(Context.AUDIO_SERVICE);
                if (am != null) {
                    wasMuted = am.isStreamMute(AudioManager.STREAM_MUSIC);
                }
            } catch (Throwable ignored) {
            }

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

            // Android keeps a separate, persisted volume index for remote_submix that often starts at 0/muted.
            // Only rescue that silent state with a moderate default; any level the user picked (phone volume
            // keys or Alt+Up/Down while mirroring) is left alone. Max index is unity gain, ~2.5 dB per step.
            if (am != null) {
                try {
                    Thread.sleep(150);
                    int curVol = am.getStreamVolume(AudioManager.STREAM_MUSIC);
                    int maxVol = am.getStreamMaxVolume(AudioManager.STREAM_MUSIC);
                    boolean curMuted = am.isStreamMute(AudioManager.STREAM_MUSIC);
                    if (curMuted) {
                        am.adjustStreamVolume(AudioManager.STREAM_MUSIC, AudioManager.ADJUST_UNMUTE, 0);
                        touchedMute = true;
                    }
                    if (curVol == 0 && maxVol > 0) {
                        am.setStreamVolume(AudioManager.STREAM_MUSIC, (maxVol * 3) / 5, 0);
                    }
                } catch (Throwable ignored) {
                }
            }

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
            if (am != null && wasMuted && touchedMute) {
                try {
                    Thread.sleep(150);
                    am.adjustStreamVolume(AudioManager.STREAM_MUSIC, AudioManager.ADJUST_MUTE, 0);
                } catch (Throwable ignored) {
                }
            }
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
