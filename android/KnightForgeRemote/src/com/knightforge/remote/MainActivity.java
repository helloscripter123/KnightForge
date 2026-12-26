package com.knightforge.remote;

import android.app.Activity;
import android.graphics.Bitmap;
import android.graphics.BitmapFactory;
import android.graphics.Color;
import android.graphics.Typeface;
import android.os.Build;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.os.SystemClock;
import android.util.Log;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.MotionEvent;
import android.view.View;
import android.view.WindowManager;
import android.widget.FrameLayout;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.TextView;

import java.io.ByteArrayOutputStream;
import java.io.EOFException;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.DatagramPacket;
import java.net.DatagramSocket;
import java.net.InetAddress;
import java.net.InetSocketAddress;
import java.net.InterfaceAddress;
import java.net.NetworkInterface;
import java.net.Socket;
import java.net.SocketTimeoutException;
import java.nio.charset.StandardCharsets;
import java.security.SecureRandom;
import java.util.ArrayList;
import java.util.Enumeration;
import java.util.LinkedHashSet;
import java.util.List;
import java.util.Locale;
import java.util.Set;
import java.util.concurrent.BlockingQueue;
import java.util.concurrent.LinkedBlockingQueue;
import java.util.concurrent.TimeUnit;

/**
 * KnightForge Remote — companion app for the LightTouch (KnightForge) iPhone
 * emulator on the PC. Shows a 6-digit code, finds the PC on the local network
 * by UDP broadcast, connects over TCP, then displays the live emulator screen
 * (JPEG frames) and forwards touches / Back (= iPhone Home) to it.
 *
 * Protocol (all LAN, plain TCP 47611 / UDP 47610):
 *   phone -> broadcast UDP :47610   "KF1 DISCOVER <code>\n"   (every ~1.2 s)
 *   PC -> phone unicast UDP         "KF1 HOST 47611\n"
 *   phone -> PC TCP                 "KF1 HELLO <code> <name>\n"
 *   PC -> phone TCP                 "KF1 OK\n"                (once PC user entered this code)
 *   PC -> phone TCP                 4-byte BE len + 1-byte type + payload
 *                                     type 1 = JPEG frame, type 2 = heartbeat (len 1)
 *   phone -> PC TCP                 "KF1 T <phase> <x> <y>\n" (x,y normalized 0..1)
 *                                   "KF1 HOME\n"
 */
public class MainActivity extends Activity {
    private static final String TAG = "KFRemote";
    private static final int UDP_PORT = 47610;
    private static final int TCP_PORT = 47611;
    private static final int ST_DISCOVER = 0, ST_CONNECTING = 1, ST_WAIT_PC = 2, ST_STREAM = 3;

    private final Handler ui = new Handler(Looper.getMainLooper());
    private volatile boolean running = true;
    private volatile Socket socket;
    // Outgoing lines are queued from the UI thread and written by a dedicated
    // writer thread: network I/O on the main thread throws NetworkOnMainThreadException.
    private final BlockingQueue<String> outQueue = new LinkedBlockingQueue<String>();
    private String pairCode = "000000";

    private FrameLayout root;
    private LinearLayout pairingView;
    private TextView codeView;
    private TextView statusView;
    private ImageView screenView;
    private LinearLayout remoteBar;
    private TextView remoteStatusView;
    private volatile boolean hasFrame = false;
    private volatile boolean frameQueued = false;
    private Bitmap lastBitmap;
    private long lastMoveSentAt = 0L;
    private float lastMoveX = -1f, lastMoveY = -1f;
    private List<InetAddress> cachedTargets;
    private long cachedTargetsAt = 0L;

    // ------------------------------------------------------------------ UI --

    private int dp(float v) {
        return (int) (v * getResources().getDisplayMetrics().density + 0.5f);
    }

    private LinearLayout.LayoutParams matchWrap() {
        return new LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT,
                LinearLayout.LayoutParams.WRAP_CONTENT);
    }

    private View spacer(int h) {
        View v = new View(this);
        v.setLayoutParams(new LinearLayout.LayoutParams(1, dp(h)));
        return v;
    }

    private void buildUi() {
        root = new FrameLayout(this);
        root.setBackgroundColor(Color.BLACK);

        screenView = new ImageView(this);
        screenView.setBackgroundColor(Color.BLACK);
        screenView.setScaleType(ImageView.ScaleType.FIT_CENTER);
        screenView.setVisibility(View.GONE);
        screenView.setOnTouchListener(new View.OnTouchListener() {
            @Override
            public boolean onTouch(View v, MotionEvent ev) {
                return handleScreenTouch(v, ev);
            }
        });
        root.addView(screenView, new FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.MATCH_PARENT, FrameLayout.LayoutParams.MATCH_PARENT));

        pairingView = new LinearLayout(this);
        pairingView.setOrientation(LinearLayout.VERTICAL);
        pairingView.setGravity(Gravity.CENTER_HORIZONTAL);
        pairingView.setPadding(dp(26), dp(42), dp(26), dp(26));

        TextView title = new TextView(this);
        title.setText("KnightForge Remote");
        title.setTextColor(Color.WHITE);
        title.setTextSize(TypedValue.COMPLEX_UNIT_SP, 22);
        title.setTypeface(Typeface.DEFAULT_BOLD);
        title.setLetterSpacing(0.04f);
        title.setGravity(Gravity.CENTER);
        pairingView.addView(title, matchWrap());

        pairingView.addView(spacer(46));

        TextView codeHint = new TextView(this);
        codeHint.setText("КОД ПОДКЛЮЧЕНИЯ");
        codeHint.setTextColor(0xFF8A8A8A);
        codeHint.setTextSize(TypedValue.COMPLEX_UNIT_SP, 13);
        codeHint.setLetterSpacing(0.18f);
        codeHint.setGravity(Gravity.CENTER);
        pairingView.addView(codeHint, matchWrap());

        pairingView.addView(spacer(4));

        codeView = new TextView(this);
        codeView.setTextColor(Color.WHITE);
        codeView.setTextSize(TypedValue.COMPLEX_UNIT_SP, 54);
        codeView.setTypeface(Typeface.create(Typeface.SANS_SERIF, Typeface.BOLD));
        codeView.setLetterSpacing(0.12f);
        codeView.setGravity(Gravity.CENTER);
        codeView.setIncludeFontPadding(false);
        pairingView.addView(codeView, matchWrap());

        pairingView.addView(spacer(22));

        statusView = new TextView(this);
        statusView.setTextColor(0xFFD0D0D0);
        statusView.setTextSize(TypedValue.COMPLEX_UNIT_SP, 15);
        statusView.setGravity(Gravity.CENTER);
        statusView.setLineSpacing(0, 1.15f);
        pairingView.addView(statusView, matchWrap());

        View weight = new View(this);
        weight.setLayoutParams(new LinearLayout.LayoutParams(1, 0, 1f));
        pairingView.addView(weight);

        TextView hint = new TextView(this);
        hint.setText("Введите этот код в окне LightTouch на компьютере.\n"
                + "Затем выберите карточку iPhone и нажмите «Запустить» —\n"
                + "экран эмулятора появится здесь, касания будут работать.\n\n"
                + "Кнопка «Назад» на телефоне = кнопка «Домой» на iPhone.");
        hint.setTextColor(0xFF7A7A7A);
        hint.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12);
        hint.setGravity(Gravity.CENTER);
        hint.setLineSpacing(0, 1.25f);
        pairingView.addView(hint, matchWrap());

        root.addView(pairingView, new FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.MATCH_PARENT, FrameLayout.LayoutParams.MATCH_PARENT));

        remoteBar = new LinearLayout(this);
        remoteBar.setOrientation(LinearLayout.HORIZONTAL);
        remoteBar.setGravity(Gravity.CENTER_VERTICAL);
        remoteBar.setPadding(dp(14), dp(4), dp(4), dp(4));
        remoteBar.setVisibility(View.GONE);

        remoteStatusView = new TextView(this);
        remoteStatusView.setTextColor(0xFF9A9A9A);
        remoteStatusView.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12);
        remoteStatusView.setText("Подключено");
        remoteBar.addView(remoteStatusView, new LinearLayout.LayoutParams(0,
                LinearLayout.LayoutParams.WRAP_CONTENT, 1f));

        TextView exitBtn = new TextView(this);
        exitBtn.setText("Выйти");
        exitBtn.setTextColor(Color.WHITE);
        exitBtn.setTextSize(TypedValue.COMPLEX_UNIT_SP, 13);
        exitBtn.setPadding(dp(16), dp(10), dp(16), dp(10));
        exitBtn.setOnClickListener(new View.OnClickListener() {
            @Override
            public void onClick(View v) {
                finish();
            }
        });
        remoteBar.addView(exitBtn);

        FrameLayout.LayoutParams rlp = new FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.MATCH_PARENT, FrameLayout.LayoutParams.WRAP_CONTENT, Gravity.TOP);
        root.addView(remoteBar, rlp);

        setContentView(root);
    }

    private void applyImmersive() {
        View decor = getWindow().getDecorView();
        decor.setSystemUiVisibility(View.SYSTEM_UI_FLAG_LAYOUT_STABLE
                | View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION
                | View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN
                | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION
                | View.SYSTEM_UI_FLAG_FULLSCREEN
                | View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY);
    }

    @Override
    public void onWindowFocusChanged(boolean hasFocus) {
        super.onWindowFocusChanged(hasFocus);
        if (hasFocus) applyImmersive();
    }

    private String prettyCode() {
        return pairCode.substring(0, 3) + " " + pairCode.substring(3);
    }

    private void setState(final int st, final String text) {
        ui.post(new Runnable() {
            @Override
            public void run() {
                applyState(st, text);
            }
        });
    }

    private void applyState(int st, String text) {
        if (st == ST_STREAM) return;
        pairingView.setVisibility(View.VISIBLE);
        screenView.setVisibility(View.GONE);
        remoteBar.setVisibility(View.GONE);
        hasFrame = false;
        if (text != null) statusView.setText(text);
    }

    private void showRemoteWaiting() {
        pairingView.setVisibility(View.GONE);
        screenView.setVisibility(View.VISIBLE);
        remoteBar.setVisibility(View.VISIBLE);
        remoteStatusView.setText("Подключено · ожидание экрана эмулятора…");
    }

    private void onFrame(final Bitmap bmp) {
        if (bmp == null) return;
        boolean first = !hasFrame;
        hasFrame = true;
        // The previous bitmap is left to the garbage collector: recycling it here
        // can race with the render thread that is still drawing the last frame.
        lastBitmap = bmp;
        screenView.setImageBitmap(bmp);
        if (first) {
            remoteStatusView.setText("Экран iPhone · касания работают · «Назад» = Home");
        }
    }

    @Override
    public void onBackPressed() {
        if (screenView.getVisibility() == View.VISIBLE) {
            sendLine("KF1 HOME\n");
            return;
        }
        super.onBackPressed();
    }

    // --------------------------------------------------------------- touch --

    private boolean handleScreenTouch(View v, MotionEvent ev) {
        try {
            return handleScreenTouchInner(v, ev);
        } catch (Throwable t) {
            // Never let an input event take the whole app down.
            Log.e(TAG, "touch: " + t);
            return true;
        }
    }

    private boolean handleScreenTouchInner(View v, MotionEvent ev) {
        if (!hasFrame || lastBitmap == null) return true;
        int action = ev.getActionMasked();
        int phase;
        switch (action) {
            case MotionEvent.ACTION_DOWN: phase = 0; break;
            case MotionEvent.ACTION_MOVE: phase = 1; break;
            case MotionEvent.ACTION_UP: phase = 2; break;
            case MotionEvent.ACTION_CANCEL: phase = 2; break;
            default: return true;
        }
        float vw = v.getWidth(), vh = v.getHeight();
        if (vw <= 0 || vh <= 0) return true;
        float bw = lastBitmap.getWidth(), bh = lastBitmap.getHeight();
        if (bw <= 0 || bh <= 0) return true;
        float scale = Math.min(vw / bw, vh / bh);
        float dw = bw * scale, dh = bh * scale;
        float dx = (vw - dw) / 2f, dy = (vh - dh) / 2f;
        float x = (ev.getX() - dx) / dw;
        float y = (ev.getY() - dy) / dh;
        if (phase != 2 && (x < -0.08f || x > 1.08f || y < -0.08f || y > 1.08f)) return true;
        x = Math.max(0f, Math.min(1f, x));
        y = Math.max(0f, Math.min(1f, y));
        if (phase == 0) {
            lastMoveSentAt = 0L;
            lastMoveX = x;
            lastMoveY = y;
        } else if (phase == 1) {
            // Touch panels report 60-120 moves per second; forwarding all of
            // them wastes phone CPU and socket writes. 16 ms / 0.2% is plenty.
            long now = SystemClock.uptimeMillis();
            if (now - lastMoveSentAt < 16L ||
                    (Math.abs(x - lastMoveX) < 0.002f && Math.abs(y - lastMoveY) < 0.002f)) {
                return true;
            }
            lastMoveSentAt = now;
            lastMoveX = x;
            lastMoveY = y;
        } else {
            lastMoveSentAt = 0L;
        }
        sendLine(String.format(Locale.US, "KF1 T %d %.4f %.4f\n", phase, x, y));
        return true;
    }

    // Called from the UI thread (touch / Back): only queues the line, never blocks.
    private void sendLine(String line) {
        Socket s = socket;
        if (s == null || s.isClosed()) return;
        if (outQueue.size() < 256) outQueue.offer(line);
    }

    // Drains outQueue onto the socket on a background thread.
    private void startWriter(final Socket s) {
        Thread t = new Thread(new Runnable() {
            @Override
            public void run() {
                try {
                    OutputStream os = s.getOutputStream();
                    while (running && socket == s && !s.isClosed()) {
                        String line = outQueue.poll(200, TimeUnit.MILLISECONDS);
                        if (line == null) continue;
                        os.write(line.getBytes(StandardCharsets.UTF_8));
                        os.flush();
                    }
                } catch (Exception e) {
                    Log.d(TAG, "writer: " + e);
                    try { s.close(); } catch (IOException ignored) {}
                }
            }
        }, "kf-writer");
        t.setDaemon(true);
        t.start();
    }

    // ------------------------------------------------------------- network --

    private static String deviceName() {
        String n = (Build.MANUFACTURER + " " + Build.MODEL).trim();
        StringBuilder sb = new StringBuilder();
        for (int i = 0; i < n.length() && sb.length() < 40; i++) {
            char c = n.charAt(i);
            if (c == ' ' || c == '\t') sb.append('_');
            else if (c >= 32 && c != '\n' && c != '\r') sb.append(c);
        }
        return sb.length() == 0 ? "Android" : sb.toString();
    }

    private static void sleepQuiet(long ms) {
        try { Thread.sleep(ms); } catch (InterruptedException ignored) {}
    }

    private List<InetAddress> broadcastTargets() {
        long now = SystemClock.elapsedRealtime();
        if (cachedTargets != null && now - cachedTargetsAt < 15000L) return cachedTargets;
        Set<InetAddress> out = new LinkedHashSet<InetAddress>();
        try { out.add(InetAddress.getByName("255.255.255.255")); } catch (Exception ignored) {}
        try {
            Enumeration<NetworkInterface> ifs = NetworkInterface.getNetworkInterfaces();
            while (ifs != null && ifs.hasMoreElements()) {
                NetworkInterface ni = ifs.nextElement();
                if (ni.isLoopback() || !ni.isUp()) continue;
                for (InterfaceAddress ia : ni.getInterfaceAddresses()) {
                    InetAddress b = ia.getBroadcast();
                    if (b != null) out.add(b);
                }
            }
        } catch (Exception ignored) {}
        cachedTargets = new ArrayList<InetAddress>(out);
        cachedTargetsAt = now;
        return cachedTargets;
    }

    private void startNetLoop() {
        Thread t = new Thread(new Runnable() {
            @Override
            public void run() {
                netLoop();
            }
        }, "kf-net");
        t.setDaemon(true);
        t.start();
    }

    private InetAddress discoverPc() throws IOException {
        DatagramSocket udp = new DatagramSocket();
        try {
            udp.setBroadcast(true);
            udp.setSoTimeout(250);
            byte[] msg = ("KF1 DISCOVER " + pairCode + "\n").getBytes(StandardCharsets.UTF_8);
            long lastSend = 0;
            byte[] buf = new byte[256];
            DatagramPacket p = new DatagramPacket(buf, buf.length);
            while (running) {
                long now = SystemClock.elapsedRealtime();
                if (lastSend == 0 || now - lastSend >= 1200) {
                    lastSend = now;
                    for (InetAddress t : broadcastTargets()) {
                        try {
                            udp.send(new DatagramPacket(msg, msg.length, t, UDP_PORT));
                        } catch (IOException ignored) {}
                    }
                }
                p.setLength(buf.length);
                try {
                    udp.receive(p);
                    String s = new String(p.getData(), p.getOffset(), p.getLength(), StandardCharsets.UTF_8).trim();
                    if (s.startsWith("KF1 HOST")) return p.getAddress();
                } catch (SocketTimeoutException ignored) {}
            }
        } finally {
            udp.close();
        }
        return null;
    }

    private void netLoop() {
        while (running) {
            Socket s = null;
            try {
                InetAddress pc = discoverPc();
                if (pc == null || !running) break;
                setState(ST_CONNECTING, "Компьютер найден (" + pc.getHostAddress() + ")\nПодключение…");
                s = new Socket();
                s.connect(new InetSocketAddress(pc, TCP_PORT), 5000);
                s.setTcpNoDelay(true);
                s.setKeepAlive(true);
                socket = s;
                OutputStream os = s.getOutputStream();
                os.write(("KF1 HELLO " + pairCode + " " + deviceName() + "\n").getBytes(StandardCharsets.UTF_8));
                os.flush();
                startWriter(s);
                setState(ST_WAIT_PC, "Компьютер найден. Ожидание подтверждения…\nВведите код "
                        + prettyCode() + " в окне LightTouch на ПК.");
                InputStream in = s.getInputStream();
                String reply = readLine(in, 512);
                if (reply == null) throw new IOException("соединение закрыто ПК");
                if (!reply.startsWith("KF1 OK")) throw new IOException("ответ ПК: " + reply);
                setState(ST_STREAM, "");
                ui.post(new Runnable() {
                    @Override
                    public void run() {
                        showRemoteWaiting();
                    }
                });
                streamLoop(s, in);
                throw new IOException("поток завершён");
            } catch (Exception e) {
                Log.d(TAG, "net: " + e);
            } finally {
                if (socket == s) socket = null;
                outQueue.clear();
                try { if (s != null) s.close(); } catch (IOException ignored) {}
            }
            if (!running) break;
            setState(ST_DISCOVER, "Соединение с ПК потеряно · переподключение…");
            sleepQuiet(700);
            if (running) {
                setState(ST_DISCOVER, "Поиск компьютера в локальной сети…\n"
                        + "Откройте LightTouch на ПК и подключитесь к той же Wi-Fi сети.");
            }
        }
    }

    private static String readLine(InputStream in, int max) throws IOException {
        ByteArrayOutputStream bo = new ByteArrayOutputStream();
        while (bo.size() <= max) {
            int b = in.read();
            if (b < 0) {
                return bo.size() == 0 ? null : new String(bo.toByteArray(), StandardCharsets.UTF_8).trim();
            }
            if (b == '\n') break;
            if (b != '\r') bo.write(b);
        }
        return new String(bo.toByteArray(), StandardCharsets.UTF_8).trim();
    }

    private static void readFully(InputStream in, byte[] buf, int off, int len) throws IOException {
        while (len > 0) {
            int n = in.read(buf, off, len);
            if (n < 0) throw new EOFException();
            off += n;
            len -= n;
        }
    }

    private void streamLoop(Socket s, InputStream in) throws IOException {
        s.setSoTimeout(6000);
        long lastData = SystemClock.elapsedRealtime();
        byte[] hdr = new byte[4];
        byte[] data = new byte[65536];
        byte[] skip = new byte[4096];
        BitmapFactory.Options opts = new BitmapFactory.Options();
        // Frames already arrive at the emulator's native 640x1136. Without
        // inScaled=false some Android versions rescale the JPEG to display
        // density, allocating a much bigger bitmap and wasting CPU/GPU.
        opts.inScaled = false;
        opts.inDither = false;
        opts.inPreferredConfig = Bitmap.Config.RGB_565;
        while (running) {
            int b0;
            try {
                b0 = in.read();
            } catch (SocketTimeoutException te) {
                if (SystemClock.elapsedRealtime() - lastData > 16000) throw new IOException("нет данных от ПК");
                continue;
            }
            if (b0 < 0) throw new EOFException();
            readFully(in, hdr, 0, 4);
            int len = ((b0 & 0xff) << 24) | ((hdr[0] & 0xff) << 16) | ((hdr[1] & 0xff) << 8) | (hdr[2] & 0xff);
            int type = hdr[3] & 0xff;
            if (len < 1 || len > 4000000) throw new IOException("неверный размер пакета: " + len);
            int payload = len - 1;
            lastData = SystemClock.elapsedRealtime();
            if (type == 1) {
                if (payload > data.length) data = new byte[payload];
                readFully(in, data, 0, payload);
                // Skip a frame if the previous one has not reached the screen yet.
                if (frameQueued) continue;
                frameQueued = true;
                final Bitmap bmp = BitmapFactory.decodeByteArray(data, 0, payload, opts);
                if (bmp != null) {
                    ui.post(new Runnable() {
                        @Override
                        public void run() {
                            frameQueued = false;
                            onFrame(bmp);
                        }
                    });
                } else {
                    frameQueued = false;
                }
            } else {
                int left = payload;
                while (left > 0) {
                    int n = in.read(skip, 0, Math.min(left, skip.length));
                    if (n < 0) throw new EOFException();
                    left -= n;
                }
            }
        }
    }

    // ------------------------------------------------------------- lifecycle --

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        try {
            getWindow().setStatusBarColor(Color.BLACK);
            getWindow().setNavigationBarColor(Color.BLACK);
        } catch (Exception ignored) {}
        pairCode = String.format(Locale.US, "%06d", new SecureRandom().nextInt(1000000));
        buildUi();
        codeView.setText(prettyCode());
        applyImmersive();
        statusView.setText("Поиск компьютера в локальной сети…\n"
                + "Откройте LightTouch на ПК и подключитесь к той же Wi-Fi сети.");
        startNetLoop();
    }

    @Override
    protected void onDestroy() {
        running = false;
        Socket s = socket;
        socket = null;
        outQueue.clear();
        if (s != null) {
            try { s.close(); } catch (IOException ignored) {}
        }
        ui.removeCallbacksAndMessages(null);
        if (lastBitmap != null) {
            try { lastBitmap.recycle(); } catch (Exception ignored) {}
            lastBitmap = null;
        }
        super.onDestroy();
    }
}
