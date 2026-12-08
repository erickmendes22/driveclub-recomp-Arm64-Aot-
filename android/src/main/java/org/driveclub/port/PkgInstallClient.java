package org.driveclub.port;

import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.content.ServiceConnection;
import android.net.Uri;
import android.os.Bundle;
import android.os.Handler;
import android.os.IBinder;
import android.os.Looper;
import android.os.Message;
import android.os.Messenger;
import android.os.RemoteException;

/** Owns the bind and latest result for the life of the launcher process. Main thread only. */
final class PkgInstallClient {
    interface Listener {
        void event(Uri source, boolean installing, int type, Bundle data);
    }

    private static PkgInstallClient instance;
    static PkgInstallClient get(Context context) {
        if (instance == null) instance = new PkgInstallClient(context.getApplicationContext());
        return instance;
    }

    private final Context context;
    private Session current;
    private Listener listener;
    private Event latest;

    private PkgInstallClient(Context context) { this.context = context; }

    boolean active() { return current != null || latest != null; }
    boolean cancelling() { return current != null && current.cancelled; }
    boolean installing() { return current != null && current.installing; }

    void observe(Listener observer) {
        listener = observer;
        if (latest != null) dispatch(latest);
    }

    void remove(Listener observer) {
        if (listener == observer) listener = null;
    }

    void inspect(Uri source) { start(source, null, null); }
    void install(Uri source, PkgInstaller.Plan plan, Uri target) { start(source, plan, target); }

    private void start(Uri source, PkgInstaller.Plan plan, Uri target) {
        if (current != null) return;
        Session session = new Session(source, plan != null);
        current = session;
        latest = null;
        Intent service = new Intent(context, PkgInstallService.class);
        try {
            session.bound = context.bindService(service, session, Context.BIND_AUTO_CREATE);
            if (!session.bound) {
                session.fail("Não foi possível conectar ao instalador.");
                return;
            }
            if (plan != null) {
                service.setData(source).addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION)
                        .putExtra(PkgInstallService.REPLY, session.reply)
                        .putExtra(PkgInstallService.SOURCE, source.toString())
                        .putExtra(PkgInstallService.TARGET, target.toString())
                        .putExtra(PkgInstallService.FINGERPRINT, plan.fingerprint)
                        .putExtra(PkgInstallService.UPDATE, plan.isUpdate)
                        .putExtra(PkgInstallService.TOTAL, plan.extractedBytes);
                context.startForegroundService(service);
            }
        } catch (RuntimeException failure) {
            session.fail("Não foi possível iniciar o instalador: " + failure.getMessage());
        }
    }

    void cancel() {
        if (current == null) return;
        current.cancelled = true;
        current.sendCancel();
    }

    private static final class Event {
        final Uri source;
        final boolean installing;
        final int type;
        final Bundle data;

        Event(Uri source, boolean installing, int type, Bundle data) {
            this.source = source;
            this.installing = installing;
            this.type = type;
            this.data = data;
        }
    }

    private void dispatch(Event event) {
        latest = event;
        if (listener == null) return;
        if (event.type != PkgInstallService.PROGRESS) latest = null;
        listener.event(event.source, event.installing, event.type, event.data);
    }

    private final class Session implements ServiceConnection {
        final Uri source;
        final boolean installing;
        final Messenger reply = new Messenger(new Handler(Looper.getMainLooper(), this::receive));
        Messenger commands;
        String lastPath;
        boolean bound, cancelled;

        Session(Uri source, boolean installing) {
            this.source = source;
            this.installing = installing;
        }

        private boolean receive(Message message) {
            if (current != this) return true;
            int type = message.what;
            if (type == PkgInstallService.PROGRESS) {
                lastPath = message.getData().getString(PkgInstallService.TEXT);
                if (cancelled) sendCancel();
                if (current != this) return true;
            } else {
                close();
            }
            dispatch(new Event(source, installing, type, message.getData()));
            return true;
        }

        private void close() {
            current = null;
            if (bound) context.unbindService(this);
        }

        void fail(String reason) {
            if (current != this) return;
            close();
            Bundle data = new Bundle();
            data.putString(PkgInstallService.TEXT, reason);
            dispatch(new Event(source, installing, PkgInstallService.FAILED, data));
        }

        private void send(Message message) {
            if (commands == null) return;
            try { commands.send(message); }
            catch (RemoteException ended) { onServiceDisconnected(null); }
        }

        void sendCancel() { send(Message.obtain(null, PkgInstallService.CANCEL)); }

        @Override public void onServiceConnected(ComponentName name, IBinder binder) {
            if (current != this) return;
            commands = new Messenger(binder);
            if (!installing) {
                Message request = Message.obtain(null, PkgInstallService.INSPECT);
                request.getData().putString(PkgInstallService.SOURCE, source.toString());
                request.replyTo = reply;
                send(request);
            }
            if (cancelled) sendCancel();
        }

        @Override public void onServiceDisconnected(ComponentName name) {
            fail("O processo do instalador foi interrompido. Consulte o diagnóstico para ver a causa registrada pelo Android."
                    + (lastPath == null ? "" : "\nÚltima etapa: " + lastPath));
        }

        @Override public void onBindingDied(ComponentName name) { onServiceDisconnected(name); }

        @Override public void onNullBinding(ComponentName name) { fail("O Android recusou a conexão com o instalador."); }
    }
}
