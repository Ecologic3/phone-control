package dev.phonecontrol;

import android.net.LocalServerSocket;
import android.net.LocalSocket;
import android.os.Build;
import android.os.Looper;
import java.io.BufferedInputStream;
import java.io.BufferedOutputStream;
import java.io.DataInputStream;
import java.io.DataOutputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.InetSocketAddress;
import java.net.ServerSocket;
import java.net.Socket;
import java.nio.ByteBuffer;
import java.nio.charset.StandardCharsets;
import java.security.MessageDigest;
import java.security.SecureRandom;
import javax.crypto.Mac;
import javax.crypto.spec.SecretKeySpec;

public final class Server {
    private static final byte[] MAGIC = { 'P', 'H', 'C', '1' };
    private static final int FLAG_AUTH_REQUIRED = 1;

    // Server -> Client message types
    private static final int MSG_VIDEO_CONFIG = 0x01;
    private static final int MSG_VIDEO_PACKET = 0x02;
    private static final int MSG_AUDIO_CONFIG = 0x03;
    private static final int MSG_AUDIO_PACKET = 0x04;
    private static final int MSG_CLIPBOARD    = 0x05;
    private static final int MSG_DEVICE_INFO  = 0x06;
    private static final int MSG_SCREEN_STATE = 0x07;

    // Client -> Server message types
    private static final int CMD_TOUCH            = 0x10;
    private static final int CMD_SCROLL           = 0x11;
    private static final int CMD_KEY              = 0x12;
    private static final int CMD_TEXT             = 0x13;
    private static final int CMD_SET_CLIPBOARD    = 0x14;
    private static final int CMD_SET_SCREEN_POWER = 0x15;
    private static final int CMD_ACTION           = 0x16;
    private static final int CMD_STOP_DAEMON      = 0x17;

    private static volatile boolean daemonRunning = true;

    public static void main(String[] args) {
        try {
            Looper.prepareMainLooper();
            FakeContext.get();
        } catch (Throwable t) {
            System.err.println("[Server] Looper/FakeContext init warning: " + t);
        }

        boolean daemon = false;
        String socketName = "phonecontrol";
        int tcpPort = 27189;
        String tokenFile = null;

        for (int i = 0; i < args.length; i++) {
            switch (args[i]) {
                case "--daemon":
                    daemon = true;
                    break;
                case "--socket":
                    if (i + 1 < args.length) socketName = args[++i];
                    break;
                case "--port":
                    if (i + 1 < args.length) tcpPort = Integer.parseInt(args[++i]);
                    break;
                case "--token-file":
                    if (i + 1 < args.length) tokenFile = args[++i];
                    break;
                default:
                    break;
            }
        }

        Runtime.getRuntime().addShutdownHook(new Thread(DisplayPower::restoreAll));

        try {
            if (daemon) {
                byte[] token = readToken(tokenFile);
                runTcpDaemon(tcpPort, token);
            } else {
                runLocalOnce(socketName);
            }
        } catch (Throwable t) {
            System.err.println("[Server] fatal: " + t);
            t.printStackTrace(System.err);
            System.exit(1);
        } finally {
            DisplayPower.restoreAll();
        }
        System.exit(0);
    }

    private static byte[] readToken(String path) throws IOException {
        if (path == null) {
            throw new IllegalArgumentException("--daemon requires --token-file");
        }
        File f = new File(path);
        byte[] data = new byte[(int) f.length()];
        try (FileInputStream fis = new FileInputStream(f)) {
            int off = 0;
            while (off < data.length) {
                int n = fis.read(data, off, data.length - off);
                if (n < 0) break;
                off += n;
            }
        }
        String trimmed = new String(data, StandardCharsets.UTF_8).trim();
        if (trimmed.length() < 16) {
            throw new IllegalArgumentException("Auth token too short");
        }
        return trimmed.getBytes(StandardCharsets.UTF_8);
    }

    private static void runLocalOnce(String socketName) throws IOException {
        try (LocalServerSocket server = new LocalServerSocket(socketName)) {
            System.out.println("READY localabstract:" + socketName);
            System.out.flush();
            try (LocalSocket client = server.accept()) {
                handleSession(client.getInputStream(), client.getOutputStream(), null, false);
            }
        }
    }

    private static void runTcpDaemon(int port, byte[] token) throws IOException {
        try (ServerSocket server = new ServerSocket()) {
            server.setReuseAddress(true);
            server.bind(new InetSocketAddress("0.0.0.0", port));
            System.out.println("READY tcp:" + port);
            System.out.flush();

            while (daemonRunning) {
                try (Socket client = server.accept()) {
                    client.setTcpNoDelay(true);
                    client.setSendBufferSize(256 * 1024);
                    client.setReceiveBufferSize(64 * 1024);
                    handleSession(client.getInputStream(), client.getOutputStream(), token, true);
                } catch (IOException ioe) {
                    if (daemonRunning) {
                        System.err.println("[Daemon] client error: " + ioe.getMessage());
                    }
                } finally {
                    DisplayPower.restoreAll();
                }
            }
        }
    }

    private static void handleSession(InputStream rawIn, OutputStream rawOut, byte[] authToken, boolean isDaemon) throws IOException {
        DataInputStream in = new DataInputStream(new BufferedInputStream(rawIn, 64 * 1024));
        DataOutputStream out = new DataOutputStream(new BufferedOutputStream(rawOut, 256 * 1024));
        final Object writeLock = new Object();

        // 1. Handshake challenge
        byte[] nonce = new byte[32];
        new SecureRandom().nextBytes(nonce);
        int handshakeFlags = (authToken != null) ? FLAG_AUTH_REQUIRED : 0;

        out.write(MAGIC);
        out.writeInt(handshakeFlags);
        out.write(nonce);
        out.flush();

        byte[] clientProof = new byte[32];
        in.readFully(clientProof);
        if (authToken != null) {
            byte[] expected = hmacSha256(authToken, nonce);
            if (!MessageDigest.isEqual(expected, clientProof)) {
                out.writeByte(1); // AUTH_FAILED
                out.flush();
                System.err.println("[Server] auth rejected");
                return;
            }
        }
        out.writeByte(0); // AUTH_OK
        out.flush();

        // 2. Read Session Config (20 bytes)
        int maxSize = in.readInt();
        int bitrate = in.readInt();
        int fps = in.readUnsignedShort();
        int videoCodec = in.readUnsignedByte();
        int audioMode = in.readUnsignedByte();
        int sessionFlags = in.readInt();
        /* int reserved = */ in.readInt();

        // Send device model info
        sendDeviceInfo(out, writeLock);

        final byte[][] copyBufHolder = { new byte[64 * 1024] };

        ClipboardSync clipboard = new ClipboardSync(text -> {
            try {
                byte[] utf8 = ClipboardSync.toUtf8(text);
                synchronized (writeLock) {
                    out.writeByte(MSG_CLIPBOARD);
                    out.writeInt(utf8.length);
                    out.write(utf8);
                    out.flush();
                }
            } catch (IOException ignored) {
            }
        });
        InputController input = new InputController(clipboard);

        // Wake sleeping phone so initial frame streams immediately
        boolean wokeOnStart = !input.isScreenOn();
        if (wokeOnStart) {
            input.wakeUpIfAsleep();
        }

        final boolean autoScreenOff = (sessionFlags & 1) != 0;
        final boolean[] manualOverride = { false };
        final boolean[] manualWantOff = { false };
        final boolean[] sessionAlive = { true };

        if (autoScreenOff) {
            DisplayPower.enableStayAwake();
        }

        Thread screenPowerThread = new Thread(() -> {
            if (wokeOnStart) {
                try { Thread.sleep(400); } catch (InterruptedException ignored) { return; }
            }
            boolean lastSentState = !DisplayPower.isScreenOff();
            boolean prevLocked = DisplayPower.isKeyguardLocked();
            boolean prevInteractive = input.isScreenOn();
            long unlockGraceUntil = 0;

            while (sessionAlive[0]) {
                try {
                    boolean locked = DisplayPower.isKeyguardLocked();
                    boolean interactive = input.isScreenOn();

                    // Give Android a brief settle window after unlock or wake before blanking the panel
                    if ((prevLocked && !locked) || (!prevInteractive && interactive)) {
                        unlockGraceUntil = System.currentTimeMillis() + 300;
                    }
                    prevLocked = locked;
                    prevInteractive = interactive;

                    boolean wantOff;
                    if (manualOverride[0]) {
                        wantOff = manualWantOff[0];
                    } else if (autoScreenOff) {
                        // Keep physical OLED on while locked so fingerprint/PIN unlock stays visible
                        wantOff = !locked && interactive;
                    } else {
                        wantOff = false;
                    }

                    long now = System.currentTimeMillis();
                    if (wantOff && !DisplayPower.isScreenOff() && now >= unlockGraceUntil) {
                        if (DisplayPower.setPowerMode(false)) {
                            sendScreenState(out, writeLock, false);
                            lastSentState = false;
                        }
                    } else if (!wantOff && DisplayPower.isScreenOff()) {
                        if (DisplayPower.setPowerMode(true)) {
                            sendScreenState(out, writeLock, true);
                            lastSentState = true;
                        }
                    } else if (lastSentState == DisplayPower.isScreenOff()) {
                        boolean curOn = !DisplayPower.isScreenOff();
                        sendScreenState(out, writeLock, curOn);
                        lastSentState = curOn;
                    }

                    Thread.sleep(200);
                } catch (InterruptedException e) {
                    break;
                } catch (IOException ioe) {
                    break;
                } catch (Throwable ignored) {
                }
            }
        }, "pc-screen-power");
        screenPowerThread.setDaemon(true);
        screenPowerThread.start();

        VideoStreamer video = new VideoStreamer(videoCodec, maxSize, bitrate, fps, new VideoStreamer.PacketSink() {
            @Override
            public void onVideoConfig(int codec, int width, int height, int rotation) throws IOException {
                synchronized (writeLock) {
                    out.writeByte(MSG_VIDEO_CONFIG);
                    out.writeInt(6);
                    out.writeByte(codec);
                    out.writeShort(width);
                    out.writeShort(height);
                    out.writeByte(rotation);
                    out.flush();
                }
            }

            @Override
            public void onVideoPacket(long ptsUs, int flags, ByteBuffer data, int offset, int size) throws IOException {
                synchronized (writeLock) {
                    out.writeByte(MSG_VIDEO_PACKET);
                    out.writeInt(9 + size);
                    out.writeLong(ptsUs);
                    out.writeByte(flags);
                    writeByteBuffer(out, data, offset, size, copyBufHolder);
                    out.flush();
                }
            }
        }, input);

        AudioStreamer audio = new AudioStreamer(audioMode, new AudioStreamer.PacketSink() {
            @Override
            public void onAudioConfig(int codec, int sampleRate, int channels) throws IOException {
                synchronized (writeLock) {
                    out.writeByte(MSG_AUDIO_CONFIG);
                    out.writeInt(6);
                    out.writeByte(codec);
                    out.writeInt(sampleRate);
                    out.writeByte(channels);
                    out.flush();
                }
            }

            @Override
            public void onAudioPacket(long ptsUs, ByteBuffer data, int offset, int size) throws IOException {
                synchronized (writeLock) {
                    out.writeByte(MSG_AUDIO_PACKET);
                    out.writeInt(8 + size);
                    out.writeLong(ptsUs);
                    writeByteBuffer(out, data, offset, size, copyBufHolder);
                    out.flush();
                }
            }
        });

        clipboard.start();
        video.start();
        audio.start();

        try {
            // 3. Control loop (Client -> Server)
            while (true) {
                int msgType = in.read();
                if (msgType < 0) break;
                int len = in.readInt();
                if (len < 0 || len > 1024 * 1024) break;
                byte[] payload = new byte[len];
                if (len > 0) in.readFully(payload);

                ByteBuffer bb = ByteBuffer.wrap(payload);
                switch (msgType) {
                    case CMD_TOUCH:
                        if (len >= 12) {
                            int action = bb.get() & 0xFF;
                            int pointerId = bb.get() & 0xFF;
                            int x = bb.getShort() & 0xFFFF;
                            int y = bb.getShort() & 0xFFFF;
                            int sw = bb.getShort() & 0xFFFF;
                            int sh = bb.getShort() & 0xFFFF;
                            float pressure = (bb.getShort() & 0xFFFF) / 65535.0f;
                            input.handleTouch(action, pointerId, x, y, sw, sh, pressure);
                        }
                        break;
                    case CMD_SCROLL:
                        if (len >= 12) {
                            int x = bb.getShort() & 0xFFFF;
                            int y = bb.getShort() & 0xFFFF;
                            int sw = bb.getShort() & 0xFFFF;
                            int sh = bb.getShort() & 0xFFFF;
                            float hScroll = bb.getShort() / 100.0f;
                            float vScroll = bb.getShort() / 100.0f;
                            input.handleScroll(x, y, sw, sh, hScroll, vScroll);
                        }
                        break;
                    case CMD_KEY:
                        if (len >= 11) {
                            int action = bb.get() & 0xFF;
                            int keycode = bb.getInt();
                            int repeat = bb.getShort() & 0xFFFF;
                            int meta = bb.getInt();
                            input.handleKey(action, keycode, repeat, meta);
                        }
                        break;
                    case CMD_TEXT:
                        if (len > 0) {
                            input.handleText(new String(payload, StandardCharsets.UTF_8));
                        }
                        break;
                    case CMD_SET_CLIPBOARD:
                        if (len >= 1) {
                            boolean paste = (payload[0] != 0);
                            String text = new String(payload, 1, len - 1, StandardCharsets.UTF_8);
                            clipboard.setText(text);
                            if (paste) {
                                input.injectPaste();
                            }
                        }
                        break;
                    case CMD_SET_SCREEN_POWER:
                        if (len >= 1) {
                            boolean on = (payload[0] != 0);
                            manualOverride[0] = true;
                            manualWantOff[0] = !on;
                            if (DisplayPower.setPowerMode(on)) {
                                sendScreenState(out, writeLock, on);
                            }
                        }
                        break;
                    case CMD_ACTION:
                        if (len >= 1) {
                            int act = payload[0] & 0xFF;
                            if (act == 1) input.expandNotifications();
                            else if (act == 2) input.collapsePanels();
                            else if (act == 4) video.requestKeyFrame();
                            else if (act == 5) input.wakeUpIfAsleep();
                        }
                        break;
                    case CMD_STOP_DAEMON:
                        if (isDaemon) {
                            daemonRunning = false;
                        }
                        return;
                    default:
                        break;
                }
            }
        } finally {
            sessionAlive[0] = false;
            screenPowerThread.interrupt();
            DisplayPower.restoreAll();
            audio.stop();
            video.stop();
            clipboard.stop();
        }
    }

    private static void sendScreenState(DataOutputStream out, Object writeLock, boolean on) throws IOException {
        synchronized (writeLock) {
            out.writeByte(MSG_SCREEN_STATE);
            out.writeInt(1);
            out.writeByte(on ? 1 : 0);
            out.flush();
        }
    }

    private static void sendDeviceInfo(DataOutputStream out, Object writeLock) throws IOException {
        String name = Build.MODEL != null && !Build.MODEL.isEmpty() ? Build.MODEL : "Android";
        byte[] nameBytes = name.getBytes(StandardCharsets.UTF_8);
        int n = Math.min(nameBytes.length, 255);
        synchronized (writeLock) {
            out.writeByte(MSG_DEVICE_INFO);
            out.writeInt(1 + n);
            out.writeByte(n);
            out.write(nameBytes, 0, n);
            out.flush();
        }
    }

    private static void writeByteBuffer(DataOutputStream out, ByteBuffer buf, int offset, int size, byte[][] scratch) throws IOException {
        if (buf.hasArray()) {
            out.write(buf.array(), buf.arrayOffset() + offset, size);
            return;
        }
        if (scratch[0].length < size) {
            scratch[0] = new byte[Math.max(size, scratch[0].length * 2)];
        }
        ByteBuffer dup = buf.duplicate();
        dup.position(offset);
        dup.limit(offset + size);
        dup.get(scratch[0], 0, size);
        out.write(scratch[0], 0, size);
    }

    private static byte[] hmacSha256(byte[] key, byte[] data) {
        try {
            Mac mac = Mac.getInstance("HmacSHA256");
            mac.init(new SecretKeySpec(key, "HmacSHA256"));
            return mac.doFinal(data);
        } catch (Throwable t) {
            throw new RuntimeException("HMAC-SHA256 failed", t);
        }
    }
}
