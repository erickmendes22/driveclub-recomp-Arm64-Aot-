package org.driveclub.port;

import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.app.Service;
import android.content.Intent;
import android.content.pm.ServiceInfo;
import android.net.Uri;
import android.os.Bundle;
import android.os.Handler;
import android.os.IBinder;
import android.os.Looper;
import android.os.Message;
import android.os.Messenger;
import android.os.RemoteException;
import android.os.SystemClock;
import android.text.format.Formatter;
import java.io.IOException;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.atomic.AtomicBoolean;

/** Keeps native PKG reading and extraction outside the launcher process. */
public final class PkgInstallService extends Service {
    static final int INSPECT = 1, CANCEL = 2, PLAN = 3, PROGRESS = 4, DONE = 5, FAILED = 6;
    static final String SOURCE = "source", TARGET = "target", FINGERPRINT = "fingerprint",
            UPDATE = "update", REPLY = "reply", TEXT = "text", DONE_BYTES = "done", TOTAL = "total";
    private static final String CHANNEL = "driveclub-pkg";
    private static final int NOTIFICATION = 62;
    private final ExecutorService worker = Executors.newSingleThreadExecutor();
    private final Handler main = new Handler(Looper.getMainLooper());
    private final AtomicBoolean cancelled = new AtomicBoolean();
    private final Messenger commands = new Messenger(new Handler(Looper.getMainLooper(), this::command));
    private boolean busy;
    private boolean installing;

    @Override public IBinder onBind(Intent intent) { return commands.getBinder(); }

    private boolean command(Message message) {
        if (message.what == CANCEL) {
            cancelled.set(true);
            return true;
        }
        if (message.what != INSPECT || message.replyTo == null) return false;
        Uri source = Uri.parse(message.getData().getString(SOURCE, ""));
        Messenger reply = message.replyTo;
        if (busy) {
            send(reply, FAILED, "Há uma instalação em andamento.", 0, 0);
            return true;
        }
        busy = true;
        cancelled.set(false);
        worker.execute(() -> {
            String response;
            int type;
            try {
                response = PkgInstaller.inspectEncoded(this, source);
                if (cancelled.get()) throw new PkgInstaller.CancelledException();
                type = PLAN;
            } catch (IOException | RuntimeException | LinkageError failure) {
                response = describe(failure);
                type = FAILED;
            }
            complete(reply, type, response, 0);
        });
        return true;
    }

    @Override public int onStartCommand(Intent command, int flags, int startId) {
        if (command == null) return START_NOT_STICKY;
        Messenger reply = (Messenger) command.getParcelableExtra(REPLY);
        Uri source = Uri.parse(command.getStringExtra(SOURCE));
        Uri target = Uri.parse(command.getStringExtra(TARGET));
        String fingerprint = command.getStringExtra(FINGERPRINT);
        boolean update = command.getBooleanExtra(UPDATE, false);
        long expectedBytes = command.getLongExtra(TOTAL, 0);
        NotificationManager notifications = getSystemService(NotificationManager.class);
        notifications.createNotificationChannel(new NotificationChannel(CHANNEL, "Instalação do Driveclub",
                NotificationManager.IMPORTANCE_LOW));
        startForeground(NOTIFICATION, notification("Preparando a instalação…", 0, 0),
                ServiceInfo.FOREGROUND_SERVICE_TYPE_DATA_SYNC);
        if (busy) {
            send(reply, FAILED, "Há uma instalação em andamento.", 0, 0);
            if (!installing) {
                stopForeground(STOP_FOREGROUND_REMOVE);
                stopSelf(startId);
            }
            return START_NOT_STICKY;
        }
        busy = true;
        installing = true;
        cancelled.set(false);
        worker.execute(() -> {
            int type;
            String response;
            try {
                long[] last = {-1000};
                PkgInstaller.Plan plan = PkgInstaller.installInto(this, source, fingerprint, target, update, expectedBytes,
                        (done, total, path) -> {
                            if (cancelled.get() || Thread.currentThread().isInterrupted()) return false;
                            long now = SystemClock.elapsedRealtime();
                            if (now - last[0] >= 500) {
                                last[0] = now;
                                send(reply, PROGRESS, path, done, total);
                                notifications.notify(NOTIFICATION, notification(
                                        Formatter.formatFileSize(this, done) + " / " + Formatter.formatFileSize(this, total),
                                        done, total));
                            }
                            return true;
                        });
                type = DONE;
                response = plan.encoded;
            } catch (IOException | RuntimeException | LinkageError failure) {
                type = FAILED;
                response = describe(failure);
            }
            complete(reply, type, response, startId);
        });
        return START_NOT_STICKY;
    }

    private Notification notification(String status, long done, long total) {
        PendingIntent open = PendingIntent.getActivity(this, 0, new Intent(this, PortActivity.class),
                PendingIntent.FLAG_IMMUTABLE);
        return new Notification.Builder(this, CHANNEL).setSmallIcon(android.R.drawable.stat_sys_download)
                .setContentTitle("Instalando Driveclub").setContentText(status).setContentIntent(open)
                .setOnlyAlertOnce(true).setOngoing(true)
                .setProgress(1000, total > 0 ? (int) (1000.0 * done / total) : 0, total <= 0).build();
    }

    private static String describe(Throwable failure) {
        String message = failure.getMessage();
        if (message == null || message.isEmpty()) message = failure.getClass().getSimpleName();
        if (failure.getSuppressed().length != 0)
            message += "\nRecuperação pendente: " + failure.getSuppressed()[0].getMessage();
        return message;
    }

    private void complete(Messenger reply, int type, String text, int startId) {
        main.post(() -> {
            busy = false;
            if (startId != 0) {
                stopForeground(STOP_FOREGROUND_REMOVE);
                stopSelf();
                installing = false;
            }
            send(reply, type, text, 0, 0);
        });
    }

    private static void send(Messenger reply, int type, String text, long done, long total) {
        if (reply == null) return;
        Bundle values = new Bundle();
        values.putString(TEXT, text);
        values.putLong(DONE_BYTES, done);
        values.putLong(TOTAL, total);
        Message message = Message.obtain(null, type);
        message.setData(values);
        try { reply.send(message); }
        catch (RemoteException launcherClosed) { /* The launcher recovers committed and interrupted installs on return. */ }
    }

    @Override public void onTimeout(int startId, int type) {
        cancelled.set(true);
        stopForeground(STOP_FOREGROUND_REMOVE);
        stopSelf(startId);
    }

    @Override public void onDestroy() {
        cancelled.set(true);
        worker.shutdownNow();
        super.onDestroy();
    }
}
