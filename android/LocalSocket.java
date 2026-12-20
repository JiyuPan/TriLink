package io.trilink.usb;

import java.io.BufferedInputStream;
import java.io.ByteArrayOutputStream;
import java.io.Closeable;
import java.io.EOFException;
import java.io.IOException;
import java.io.OutputStream;
import java.net.InetAddress;
import java.net.InetSocketAddress;
import java.net.Proxy;
import java.net.Socket;
import java.net.SocketTimeoutException;
import java.nio.ByteBuffer;
import java.nio.charset.CharacterCodingException;
import java.nio.charset.StandardCharsets;
import java.security.MessageDigest;
import java.security.NoSuchAlgorithmException;
import java.security.SecureRandom;
import java.util.ArrayDeque;
import java.util.Base64;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;
import java.util.function.Consumer;

/** One reader (the session thread), one writer. Only the USB loopback endpoint is allowed. */
final class LocalSocket implements Closeable {
    private static final int TEXT = 1, BINARY = 2, CLOSE = 8, PING = 9, PONG = 10;
    private static final int MAX_PACKET = 3 * 1024 * 1024 - 1;
    private static final int IDLE_MS = 10000;
    private static final byte[] EMPTY = new byte[0];
    private static final long WRITE_TIMEOUT = TimeUnit.SECONDS.toNanos(10);

    public static final class Closed extends IOException {
        public final int code;
        public final String reason;

        private Closed(int code, String reason) {
            super("WebSocket close " + code);
            this.code = code;
            this.reason = reason;
        }
    }

    private static final class InvalidFrame extends IOException {
        final int status;
        InvalidFrame(int status) {
            super("Invalid WebSocket frame (" + status + ")");
            this.status = status;
        }
    }

    public volatile Consumer<byte[]> binary;
    private final Socket socket = new Socket(Proxy.NO_PROXY);
    private final SecureRandom random = new SecureRandom();
    private final BufferedInputStream in;
    private final OutputStream out;
    private final Object lock = new Object();
    private final ArrayDeque<byte[]> messages = new ArrayDeque<>();
    private final ArrayDeque<byte[]> audio = new ArrayDeque<>();
    private final ArrayDeque<byte[]> video = new ArrayDeque<>();
    private int videoBytes;
    private byte[] pong, closePacket;
    private boolean ping;
    private volatile boolean stopping;
    private volatile long writingSince;
    private final CountDownLatch closeSent = new CountDownLatch(1);
    private final CountDownLatch disconnected = new CountDownLatch(1);

    LocalSocket(int port) throws IOException {
        if (port < 1 || port > 65535) throw new IOException("Invalid port");
        try {
            InetAddress loopback = InetAddress.getByAddress(new byte[]{127, 0, 0, 1});
            socket.setTcpNoDelay(true);
            socket.setSendBufferSize(96 * 1024);
            socket.connect(new InetSocketAddress(loopback, port), 3000);
            socket.setSoTimeout(4000);
            in = new BufferedInputStream(socket.getInputStream(), 8192);
            out = socket.getOutputStream();
            handshake("127.0.0.1:" + port);
            socket.setSoTimeout(IDLE_MS);
            new Thread(this::writeLoop, "TriLink-WS").start();
        } catch (IOException | RuntimeException e) {
            close();
            throw e;
        }
    }

    private void handshake(String host) throws IOException {
        byte[] nonce = new byte[16];
        random.nextBytes(nonce);
        String key = Base64.getEncoder().encodeToString(nonce);
        String request = "GET /stream HTTP/1.1\r\nHost: " + host + "\r\nOrigin: http://" + host
                + "\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Key: " + key
                + "\r\nSec-WebSocket-Version: 13\r\n\r\n";
        out.write(request.getBytes(StandardCharsets.US_ASCII));
        String accept;
        try {
            MessageDigest digest = MessageDigest.getInstance("SHA-1");
            String challenge = key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
            accept = Base64.getEncoder().encodeToString(digest.digest(challenge.getBytes(StandardCharsets.US_ASCII)));
        } catch (NoSuchAlgorithmException e) {
            throw new IOException(e);
        }

        // Keep any first frame received along with the HTTP response in the same buffered stream.
        long start = System.nanoTime();
        byte[] header = new byte[8192];
        int n = 0;
        while (n < 4 || header[n - 4] != '\r' || header[n - 3] != '\n'
                || header[n - 2] != '\r' || header[n - 1] != '\n') {
            if (n == header.length || System.nanoTime() - start > 4000000000L)
                throw new IOException("WebSocket upgrade limit");
            header[n++] = (byte) octet();
        }
        String[] lines = new String(header, 0, n, StandardCharsets.ISO_8859_1).split("\r\n");
        if (lines.length == 0 || !lines[0].matches("HTTP/1\\.1 101( [^\\x00-\\x1F\\x7F]*)?"))
            throw new IOException("WebSocket upgrade refused");
        boolean upgrade = false, connection = false, verified = false;
        for (int i = 1; i < lines.length; i++) {
            String line = lines[i];
            int colon = line.indexOf(':');
            if (colon < 1 || !line.substring(0, colon).matches("[!#$%&'*+.^_`|~0-9A-Za-z-]+")
                    || !line.substring(colon + 1).matches("[^\\x00-\\x08\\x0A-\\x1F\\x7F]*"))
                throw new IOException("Invalid upgrade header");
            String name = line.substring(0, colon);
            String value = line.substring(colon + 1).trim();
            if (name.equalsIgnoreCase("Upgrade")) {
                if (!value.equalsIgnoreCase("websocket") || upgrade) throw new IOException("Invalid Upgrade");
                upgrade = true;
            } else if (name.equalsIgnoreCase("Connection")) {
                for (String token : value.split(",")) {
                    if (token.trim().equalsIgnoreCase("Upgrade")) connection = true;
                }
            } else if (name.equalsIgnoreCase("Sec-WebSocket-Accept")) {
                if (verified || !value.equals(accept)) throw new IOException("Invalid WebSocket accept");
                verified = true;
            } else if (name.equalsIgnoreCase("Sec-WebSocket-Extensions")
                    || name.equalsIgnoreCase("Sec-WebSocket-Protocol")) {
                throw new IOException("Unrequested WebSocket option");
            }
        }
        if (!upgrade || !connection || !verified) throw new IOException("Incomplete WebSocket upgrade");
    }

    boolean text(String text) {
        if (text == null || text.length() > 4096) return false;
        byte[] data = text.getBytes(StandardCharsets.UTF_8);
        synchronized (lock) {
            if (stopping || messages.size() >= 8) return false;
            messages.addLast(data);
            lock.notify();
            return true;
        }
    }

    /** On success the writer owns the packet. On rejection the encoder must resync at a key frame. */
    void discard(int kind) {
        synchronized(lock) {
            if(kind==4)audio.clear();
            else if(kind==2){video.clear();videoBytes=0;}
        }
    }

    boolean send(byte[] data) {
        if (data == null || data.length < 2 || data.length > MAX_PACKET) return false;
        synchronized (lock) {
            if (stopping) return false;
            if (data[0] == 4 && data.length == 961) {
                if (audio.size() >= 6) return false;
                audio.addLast(data);
            } else if (data[0] == 2 && data.length > 2) {
                // Permit one large IDR by itself. Never drop a previously accepted reference frame.
                if (video.size() >= 3 || (videoBytes != 0 && videoBytes + data.length > 1200000))
                    return false;
                videoBytes += data.length;
                video.addLast(data);
            } else return false;
            lock.notify();
            return true;
        }
    }

    private void writeLoop() {
        byte[] mask = new byte[4], chunk = new byte[32768];
        try {
            while (true) {
                int opcode;
                byte[] data;
                synchronized (lock) {
                    while (!stopping && pong == null && !ping && messages.isEmpty()
                            && audio.isEmpty() && video.isEmpty()) lock.wait();
                    if (stopping) {
                        if (closePacket == null) return;
                        opcode = CLOSE;
                        data = closePacket;
                    } else if (pong != null) {
                        opcode = PONG;
                        data = pong;
                        pong = null;
                    } else if (ping) {
                        opcode = PING;
                        data = EMPTY;
                        ping = false;
                    } else if (!messages.isEmpty()) {
                        opcode = TEXT;
                        data = messages.removeFirst();
                    } else if (!audio.isEmpty()) {
                        opcode = BINARY;
                        data = audio.removeFirst();
                    } else {
                        opcode = BINARY;
                        data = video.removeFirst();
                        videoBytes -= data.length;
                    }
                }
                writingSince = System.nanoTime();
                write(opcode, data, mask, chunk);
                writingSince = 0;
                if (opcode == CLOSE) {
                    closeSent.countDown();
                    return;
                }
            }
        } catch (InterruptedException e) {
            Thread.currentThread().interrupt();
            close();
        } catch (IOException | RuntimeException e) {
            close();
        }
    }

    private void write(int opcode, byte[] data, byte[] mask, byte[] buf) throws IOException {
        int n = data.length;
        int ext = n < 126 ? 0 : n <= 65535 ? 2 : 8;
        buf[0] = (byte) (128 | opcode);
        buf[1] = (byte) (128 | (ext == 0 ? n : ext == 2 ? 126 : 127));
        int p = 2;
        for (int i = ext - 1; i >= 0; i--) buf[p++] = (byte) ((long) n >>> (8 * i));
        random.nextBytes(mask);
        System.arraycopy(mask, 0, buf, p, 4);
        p += 4;
        int offset = 0;
        do {
            int end = Math.min(n, offset + buf.length - p);
            while (offset < end) {
                buf[p++] = (byte) (data[offset] ^ mask[offset & 3]);
                offset++;
            }
            out.write(buf, 0, p);
            p = 0;
        } while (offset < n);
    }

    private int octet() throws IOException {
        int b = in.read();
        if (b < 0) throw new EOFException();
        return b;
    }

    private int firstByte() throws IOException {
        long since = writingSince;
        if (since != 0 && System.nanoTime() - since > WRITE_TIMEOUT)
            throw new SocketTimeoutException("WebSocket write stalled");
        try {
            return octet();
        } catch (SocketTimeoutException idle) {
            // With only camera/mic active, aiohttp may never need to send regular messages.
            synchronized (lock) {
                if (stopping) throw idle;
                ping = true;
                lock.notify();
            }
            return octet();  // A second idle interval indicates a dead USB tunnel.
        }
    }

    private static String decode(byte[] data, int offset) throws InvalidFrame {
        try {
            return StandardCharsets.UTF_8.newDecoder()
                    .decode(ByteBuffer.wrap(data, offset, data.length - offset)).toString();
        } catch (CharacterCodingException invalid) {
            throw new InvalidFrame(1007);
        }
    }

    private static Closed peerClose(byte[] data) throws InvalidFrame {
        if (data.length == 0) return new Closed(1005, "");
        if (data.length == 1) throw new InvalidFrame(1002);
        int code = ((data[0] & 255) << 8) | (data[1] & 255);
        if (code < 1000 || code == 1004 || code == 1005 || code == 1006
                || (code > 1014 && code < 3000) || code >= 5000) throw new InvalidFrame(1002);
        return new Closed(code, decode(data, 2));
    }

    /** Return one text message. Dispatch binary packets and handle control frames in order. */
    String read() throws IOException {
        try {
            int kind = 0;
            ByteArrayOutputStream parts = null;
            while (true) {
                int first = firstByte(), second = octet(), opcode = first & 15;
                boolean fin = (first & 128) != 0;
                int length = second & 127;
                if ((first & 112) != 0 || (second & 128) != 0 || (opcode > BINARY && opcode < CLOSE)
                        || opcode > PONG || (opcode >= CLOSE && (!fin || length > 125))
                        || (opcode < CLOSE && (opcode == 0) != (parts != null))) throw new InvalidFrame(1002);
                if (length >= 126) {
                    int ext = length == 126 ? 2 : 8;
                    long n = 0;
                    for (int i = 0; i < ext; i++) n = (n << 8) | octet();
                    if (n < (ext == 2 ? 126 : 65536)) throw new InvalidFrame(1002);
                    if (n > MAX_PACKET) throw new InvalidFrame(1009);
                    length = (int) n;
                }
                if (opcode == 0 && length > MAX_PACKET - parts.size()) throw new InvalidFrame(1009);
                byte[] data = length == 0 ? EMPTY : new byte[length];
                for (int offset = 0; offset < length; ) {
                    int count = in.read(data, offset, length - offset);
                    if (count < 0) throw new EOFException();
                    offset += count;
                }
                if (opcode == CLOSE) {
                    Closed reason = peerClose(data);
                    finish(data, false);
                    throw reason;
                }
                if (opcode == PING) {
                    synchronized (lock) {
                        pong = data;
                        lock.notify();
                    }
                    continue;
                }
                if (opcode == PONG || stopping) continue;
                if (opcode != 0) kind = opcode;
                if (!fin || parts != null) {
                    if (parts == null) parts = new ByteArrayOutputStream(length);
                    parts.write(data, 0, length);
                    if (!fin) continue;
                    data = parts.toByteArray();
                    parts = null;
                }
                if (kind == TEXT) return decode(data, 0);
                Consumer<byte[]> receiver = binary;
                if (receiver != null) receiver.accept(data);
            }
        } catch (InvalidFrame e) {
            finish(status(e.status), false);
            throw e;
        } catch (IOException | RuntimeException e) {
            close();
            throw e;
        }
    }

    private static byte[] status(int code) {
        return new byte[]{(byte) (code >> 8), (byte) code};
    }

    void gracefulStop() {
        finish(status(1000), true);
    }

    private void finish(byte[] data, boolean waitForPeer) {
        synchronized (lock) {
            if (!stopping) {
                stopping = true;
                closePacket = data;
                lock.notify();
            }
        }
        try {
            (waitForPeer ? disconnected : closeSent).await(225, TimeUnit.MILLISECONDS);
        } catch (InterruptedException e) {
            Thread.currentThread().interrupt();
        } finally {
            close();
        }
    }

    @Override public void close() {
        synchronized (lock) {
            stopping = true;
            closePacket = pong = null;
            messages.clear();
            audio.clear();
            video.clear();
            lock.notify();
        }
        try {
            socket.close();
        } catch (IOException ignored) {
        } finally {
            disconnected.countDown();
            closeSent.countDown();
        }
    }
}
