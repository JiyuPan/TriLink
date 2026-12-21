package io.trilink.usb;

import android.app.*;
import android.content.Intent;
import android.content.pm.ServiceInfo;
import android.os.*;
import org.json.JSONObject;
import java.io.IOException;
import java.util.concurrent.*;
import static android.os.SystemClock.elapsedRealtime;

/** A foreground session exists only for a request from the authorized USB host. */
public final class BridgeService extends Service {
    static volatile String title = "等待电脑连接";
    static volatile String detail = "插入 USB 数据线，在电脑打开 TriLink，选择需要的功能并连接。";
    static volatile Runnable listener;
    private static volatile BridgeService current;
    private static final Handler main = new Handler(Looper.getMainLooper());
    private static final String STOP = "io.trilink.usb.STOP";
    private volatile boolean stopped;
    private volatile LocalSocket link;
    private volatile String notice = "";
    private PowerManager.WakeLock wake;
    private Thread worker;
    private boolean probe;
    private String channels;
    private String resume = "";
    private final PlaybackLevel playback = new PlaybackLevel();
    private final CountDownLatch cancel = new CountDownLatch(1);

    // Replace this object for every pairing and every new connection. Only the UI edits keep.
    static final class Screen {
        final long pairingUntil;
        boolean keep;
        Screen(long pairingUntil) { this.pairingUntil = pairingUntil; }
    }
    private volatile Screen screen;
    static Screen screen() {
        BridgeService service = current;
        return service != null && !service.stopped ? service.screen : null;
    }

    static boolean active() { return current != null; }
    static void show(String head, String text) {
        title = head;
        detail = text;
        main.post(() -> { Runnable r = listener; if (r != null) r.run(); });
    }
    static void stopCurrent() {
        BridgeService service = current;
        if (service != null) service.stopLink();
    }
    private void stopLink() {
        if (stopped) return;
        stopped = true;
        cancel.countDown();
        LocalSocket open = link;
        if (open != null) new Thread(open::gracefulStop, "TriLink-stop").start();
    }
    @Override public IBinder onBind(Intent intent) { return null; }
    @Override public int onStartCommand(Intent intent, int flags, int startId) {
        if (intent == null || STOP.equals(intent.getAction())) {
            if (worker == null) stopSelf(); else stopLink();
            return START_NOT_STICKY;
        }
        if (worker != null) return START_NOT_STICKY;
        try {
            JSONObject cfg = new JSONObject(intent.getStringExtra("data"));
            probe = cfg.optBoolean("probe");
            if (probe) cfg.put("mic",false).put("speaker",false).put("camera",false);
            channels = (cfg.optBoolean("speaker") ? "电脑声音  " : "")
                    + (cfg.optBoolean("mic") ? "麦克风  " : "")
                    + (cfg.optBoolean("camera") ? "摄像头" : "");
            current = this;
            if (!probe) {
                NotificationManager mgr = getSystemService(NotificationManager.class);
                mgr.createNotificationChannel(new NotificationChannel("usb", "USB 连接", NotificationManager.IMPORTANCE_LOW));
                Notification n = notification("等待电脑确认");
                if (Build.VERSION.SDK_INT >= 30) {
                    int mask = (cfg.optBoolean("mic") ? ServiceInfo.FOREGROUND_SERVICE_TYPE_MICROPHONE : 0)
                            | (cfg.optBoolean("speaker") ? ServiceInfo.FOREGROUND_SERVICE_TYPE_MEDIA_PLAYBACK : 0)
                            | (cfg.optBoolean("camera") ? ServiceInfo.FOREGROUND_SERVICE_TYPE_CAMERA : 0);
                    startForeground(1,n,mask);
                } else startForeground(1,n);
                wake = getSystemService(PowerManager.class).newWakeLock(PowerManager.PARTIAL_WAKE_LOCK,"TriLink:USB");
            }
            worker = new Thread(() -> run(cfg),"TriLink-session");
            worker.start();
            show("正在连接", probe ? "仅测试配对，不启用音视频。" : channels);
        } catch (Exception e) {
            current = null;
            show("启动失败","请确认手机权限并在解锁后重试。");
            stopSelf();
        }
        return START_NOT_STICKY;
    }
    private Notification notification(String status) {
        PendingIntent open = PendingIntent.getActivity(this,0,new Intent(this,MainActivity.class),PendingIntent.FLAG_IMMUTABLE);
        PendingIntent stop = PendingIntent.getService(this,1,new Intent(this,BridgeService.class).setAction(STOP),PendingIntent.FLAG_IMMUTABLE);
        return new Notification.Builder(this,"usb").setSmallIcon(android.R.drawable.stat_sys_upload_done)
            .setContentTitle("TriLink · " + status).setContentText(channels).setContentIntent(open)
            .setOngoing(true).setOnlyAlertOnce(true).setVisibility(Notification.VISIBILITY_PRIVATE)
            .addAction(new Notification.Action.Builder(null,"断开",stop).build()).build();
    }
    private void update(String head,String text) {
        if (current != this || stopped) return;
        show(head,text);
        if (!probe) try {
            getSystemService(NotificationManager.class).notify(1,notification(head));
        } catch (SecurityException ignored) {}
    }
    private void run(JSONObject cfg) {
        String done = "请在电脑上重新连接。";
        long until = 0;
        int delay = 1;
        try {
            while (!stopped) {
                try (LocalSocket socket = new LocalSocket(cfg.getInt("port"))) {
                    if (stopped) break;
                    link = socket;
                    session(cfg, socket);
                    break;
                } catch (LocalSocket.Closed e) {
                    if (!("busy".equals(e.reason) && !resume.isEmpty())) {
                        if ("invalid".equals(e.reason)) done = "配对已过期，请在电脑上重新发起。";
                        break;
                    }
                } catch (IOException e) {
                    if (resume.isEmpty()) { done = "请检查 USB 数据线和电脑控制台。"; break; }
                } finally {
                    screen = null;
                    link = null;
                }
                if (stopped) break;
                if (until == 0 || recovered) {
                    recovered = false;
                    until = elapsedRealtime() + 120000;
                    delay = 1;
                    update("正在重连","已暂停传输，正在等待原电脑恢复 USB 连接。");
                }
                if (elapsedRealtime() >= until || cancel.await(delay,TimeUnit.SECONDS)) break;
                delay = Math.min(5,delay * 2);
            }
        } catch (Exception ignored) {
            done = "设备或连接异常，请在电脑上重新连接。";
        } finally {
            String message = done;
            main.post(() -> {
                if (current != this) return;
                current = null;
                if (wake != null && wake.isHeld()) wake.release();
                stopForeground(STOP_FOREGROUND_REMOVE);
                stopSelf();
                show("已断开",message);
            });
        }
    }
    private boolean recovered;
    private void session(JSONObject cfg, LocalSocket ws) throws Exception {
        JSONObject opt = new JSONObject();
        for (String k : new String[]{"camera","mic","speaker","hd"}) opt.put(k,cfg.optBoolean(k));
        JSONObject hello = new JSONObject().put("token",cfg.getString("token")).put("opt",opt)
            .put("native",true).put("channelsV",1).put("waitAudio",true).put("resume",resume);
        if (!ws.text(hello.toString())) throw new IOException();
        JSONObject msg = new JSONObject(ws.read());
        if ("wait".equals(msg.optString("type"))) {
            screen = new Screen(elapsedRealtime() + 60_000);
            update("配对码 " + msg.getString("pair"),probe ? "仅测试配对，不启用音视频。" :
                channels + "\n请在电脑核对配对码并同意连接。");
            msg = new JSONObject(ws.read());
        }
        if (stopped || !"ready".equals(msg.optString("type")) ||
            !cfg.getString("proof").equals(msg.getString("proof"))) return;
        resume = msg.getString("resume");
        if (resume.isEmpty()) return;
        recovered = true;
        if (wake != null && !wake.isHeld()) wake.acquire();
        cfg.put("meterOnly",msg.optBoolean("meterOnly"));
        cfg.put("muted",msg.optBoolean("muted",cfg.optBoolean("muted")));
        notice = cfg.optBoolean("denied") ? "未授权的通道已跳过，请在系统设置中允许后再开启。" : "";
        screen = probe ? null : new Screen(0);
        update(probe ? "配对测试通过" : "已连接",probe ? "未启用音视频。" : channels + "\n可息屏播放，电脑断开后自动停止。");
        ScheduledExecutorService tick = Executors.newSingleThreadScheduledExecutor();
        try (MediaSet media = new MediaSet(cfg,ws)) {
            media.apply(cfg);
            tick.scheduleWithFixedDelay(media::report,0,1000,TimeUnit.MILLISECONDS);
            while (!stopped) {
                JSONObject event = new JSONObject(ws.read());
                String type = event.optString("type");
                if ("channels".equals(type) && !probe) {
                    media.switchTo(event);
                } else media.control(event);
            }
        } finally {
            tick.shutdownNow();
        }
    }

    // A permission request belongs to the visible Activity, never a background service.
    private volatile MediaSet waiting;
    static String[] needed() {
        BridgeService service=current;
        MediaSet m=service==null ? null : service.waiting;
        return m==null ? null : m.permissions();
    }
    static void granted() {
        BridgeService service=current;
        MediaSet m=service==null ? null : service.waiting;
        if (m!=null) new Thread(m::finishSwitch,"TriLink-change").start();
    }
    private final class MediaSet implements AutoCloseable {
        private final JSONObject cfg;
        private final LocalSocket ws;
        private JSONObject pending;
        private AudioBridge player, recorder;
        private int volumeAck;
        private CameraSender video;
        private boolean closed;
        private long deadline;
        MediaSet(JSONObject config, LocalSocket socket) { cfg=config; ws=socket; }
        private void foreground(JSONObject next) {
            if (Build.VERSION.SDK_INT >= 30) {
                int mask=(next.optBoolean("mic") ? ServiceInfo.FOREGROUND_SERVICE_TYPE_MICROPHONE : 0)
                        |(next.optBoolean("speaker") ? ServiceInfo.FOREGROUND_SERVICE_TYPE_MEDIA_PLAYBACK : 0)
                        |(next.optBoolean("camera") ? ServiceInfo.FOREGROUND_SERVICE_TYPE_CAMERA : 0);
                startForeground(1,notification("已连接"),mask);
            }
        }
        private void apply(JSONObject next) throws Exception {
            boolean cam=next.optBoolean("camera"), mic=next.optBoolean("mic"), play=next.optBoolean("speaker");
            if (video!=null && !cam) { video.close(); video=null; ws.discard(2); }
            if (player!=null && !play) { ws.binary=null; player.close(); player=null; }
            if (recorder!=null && !mic) { recorder.close(); recorder=null; ws.discard(4); }
            if (play && player==null) {
                volumeAck=0;
                player=new AudioBridge(BridgeService.this, ws, next, s -> notice=s, playback);
                ws.binary=player::receive;
                player.start();
            }
            if (mic && recorder==null) {
                recorder=new AudioBridge(BridgeService.this, ws, next, s -> notice=s, null);
                recorder.start();
            }
            if (cam && video==null) {
                video=new CameraSender(BridgeService.this,ws,next,s -> notice=s);
                video.start();
            }
        }
        synchronized String[] permissions() {
            if (pending==null || closed || stopped) return null;
            java.util.ArrayList<String> result=new java.util.ArrayList<>();
            if (pending.optBoolean("camera") && checkSelfPermission(android.Manifest.permission.CAMERA)!=0)
                result.add(android.Manifest.permission.CAMERA);
            if (pending.optBoolean("mic") && checkSelfPermission(android.Manifest.permission.RECORD_AUDIO)!=0)
                result.add(android.Manifest.permission.RECORD_AUDIO);
            return result.toArray(new String[0]);
        }
        synchronized void switchTo(JSONObject event) throws Exception {
            if (closed || stopped || pending!=null) return;
            JSONObject next=new JSONObject(cfg.toString());
            for (String k:new String[]{"mic","camera","speaker","hd","aec","eco","stable","ultra","meterOnly","muted"})
                next.put(k,event.getBoolean(k));
            next.put("lens",event.getString("lens")).put("videoMode",event.optString("videoMode",""));
            if (!(next.getBoolean("mic")||next.getBoolean("camera")||next.getBoolean("speaker"))) return;
            pending=next.put("id",event.getInt("id"));
            deadline=elapsedRealtime()+45000;
            if (permissions().length!=0) {
                waiting=this;
                update("需要授权","请在手机端确认新增通道的权限。");
            } else finishSwitch();
        }
        synchronized void finishSwitch() {
            if (closed || stopped || pending==null) return;
            JSONObject next=pending;
            boolean ok=permissions().length==0 && elapsedRealtime()<=deadline;
            pending=null;waiting=null;
            if (ok) {
                try { foreground(next); }
                catch (RuntimeException e) { ok=false; }
            }
            try {
                notice=ok?"":"未开启新通道，请解锁手机并确认权限。原通道仍可使用。";
                if (ok) {
                    apply(next);
                    java.util.Iterator<String> keys=next.keys();
                    while(keys.hasNext()){String k=keys.next();cfg.put(k,next.get(k));}
                    channels=(player!=null?"电脑声音  ":"")+(recorder!=null?"麦克风  ":"")+(video!=null?"摄像头":"");
                }
                update("已连接",channels+(ok?"\n可息屏播放，电脑断开后自动停止。":"\n"+notice));
                if (!ws.text(new JSONObject().put("type","channels").put("id",next.getInt("id"))
                        .put("ok",ok).put("notice",notice).toString()))ws.close();
                report();
            } catch (Exception e) { ws.close(); }
        }
        synchronized void report() {
            if (closed || stopped) return;
            try {
                if(pending!=null && elapsedRealtime()>=deadline){finishSwitch();return;}
                JSONObject report = new JSONObject().put("live",true).put("blocked",false).put("notice",notice);
                if (player!=null) {
                    player.stats(report);
                    report.put("volumeAck",volumeAck);
                }
                if (recorder!=null) recorder.stats(report);
                if (video!=null) report.put("capture",video.description());
                if (probe) report.put("capture","pair-only-ack");
                if (!ws.text(report.toString()))ws.close();
            } catch (Exception e) { ws.close(); }
        }
        synchronized void control(JSONObject e) throws Exception {
            String type=e.optString("type");
            if(video!=null&&"demand".equals(type))video.demand(e.getInt("fps"));
            if(video!=null&&"key".equals(type))video.key();
            if("control".equals(type)){
                String name=e.optString("name");
                if(recorder!=null&&"mute".equals(name))recorder.mute(e.getBoolean("value"));
                if(player!=null&&"systemVolume".equals(name)) {
                    if (!(e.opt("value") instanceof Integer)
                            || (e.has("volumeId") && (!(e.opt("volumeId") instanceof Integer) || e.getInt("volumeId")<=0))
                            || (e.has("speakerMuted") && !(e.opt("speakerMuted") instanceof Boolean))) return;
                    int value=e.getInt("value");
                    if(value<0 || value>100) return;
                    player.systemVolume(value,e.optBoolean("speakerMuted",false));
                    volumeAck=e.optInt("volumeId",0);
                    report();
                }
            }
        }
        @Override public synchronized void close() {
            closed=true;waiting=null;pending=null;ws.binary=null;
            if(video!=null)video.close();
            if(recorder!=null)recorder.close();
            if(player!=null)player.close();
        }
    }
    @Override public void onDestroy() {
        stopLink();
        if (wake != null && wake.isHeld()) wake.release();
        if (current == this) {
            current = null;
            show("已断开","请从电脑重新发起连接。");
        }
        super.onDestroy();
    }
}
