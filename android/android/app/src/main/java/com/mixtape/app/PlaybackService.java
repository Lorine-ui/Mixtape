package com.mixtape.app;

import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.app.Service;
import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.IntentFilter;
import android.media.AudioAttributes;
import android.media.AudioFocusRequest;
import android.media.AudioManager;
import android.media.MediaMetadata;
import android.media.session.MediaSession;
import android.media.session.PlaybackState;
import android.os.Build;
import android.content.Intent;
import android.content.pm.ServiceInfo;
import android.graphics.drawable.Icon;
import android.os.IBinder;
import android.os.PowerManager;

/**
 * Музыка играет, пока экран выключен или приложение свёрнуто: Android не трогает процесс,
 * у которого есть такой сервис с уведомлением. В шторке — название и кнопки «назад / пауза / вперёд».
 */
public class PlaybackService extends Service {
    static final String ACTION_UPDATE = "com.mixtape.app.UPDATE";
    static final String ACTION_MEDIA = "com.mixtape.app.MEDIA";
    private static final String CHANNEL = "playback";
    private static final int NOTE_ID = 1;
    private PowerManager.WakeLock lock;
    private MediaSession session;          // кнопки наушников и экрана блокировки
    private AudioFocusRequest focus;
    private boolean isPlaying, hasFocus, resumeAfter;

    // выдернули наушники или отключился Bluetooth — не играть на всю округу
    private final BroadcastReceiver noisy = new BroadcastReceiver() {
        @Override public void onReceive(Context c, Intent i) { resumeAfter = false; if (isPlaying) send(3); }
    };

    private void send(int action) {
        if (lock != null && action != 3) lock.acquire(5000);  // чтобы плеер успел проснуться и ответить
        try { MainActivity.nativeOnMedia(action); } catch (Throwable ignored) { }
    }

    // звонок или другое приложение со звуком: ставим на паузу, после короткого перерыва продолжаем
    private void onFocus(int change) {
        if (change == AudioManager.AUDIOFOCUS_LOSS) {
            hasFocus = false;
            resumeAfter = false;
            if (isPlaying) send(3);
            else stopForeground(STOP_FOREGROUND_DETACH);
        } else if (change == AudioManager.AUDIOFOCUS_LOSS_TRANSIENT) {
            if (isPlaying) { resumeAfter = true; send(3); }
        } else if (change == AudioManager.AUDIOFOCUS_GAIN && resumeAfter) {
            resumeAfter = false;
            send(4);
        }
    }

    @Override
    public IBinder onBind(Intent i) { return null; }

    @Override
    public void onCreate() {
        super.onCreate();
        NotificationChannel ch = new NotificationChannel(CHANNEL, "Воспроизведение", NotificationManager.IMPORTANCE_LOW);
        ch.setShowBadge(false);
        getSystemService(NotificationManager.class).createNotificationChannel(ch);
        lock = ((PowerManager) getSystemService(POWER_SERVICE)).newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, "Mixtape:play");
        lock.setReferenceCounted(false);
        session = new MediaSession(this, "Mixtape");
        session.setCallback(new MediaSession.Callback() {
            @Override public void onPlay() { send(4); }
            @Override public void onPause() { resumeAfter = false; send(3); }
            @Override public void onStop() { resumeAfter = false; send(3); }
            @Override public void onSkipToNext() { send(1); }
            @Override public void onSkipToPrevious() { send(2); }
        });
        session.setActive(true);
        focus = new AudioFocusRequest.Builder(AudioManager.AUDIOFOCUS_GAIN)
                .setAudioAttributes(new AudioAttributes.Builder().setUsage(AudioAttributes.USAGE_MEDIA)
                        .setContentType(AudioAttributes.CONTENT_TYPE_MUSIC).build())
                .setOnAudioFocusChangeListener(this::onFocus)
                .build();
        IntentFilter f = new IntentFilter(AudioManager.ACTION_AUDIO_BECOMING_NOISY);
        if (Build.VERSION.SDK_INT >= 33) registerReceiver(noisy, f, Context.RECEIVER_NOT_EXPORTED);
        else registerReceiver(noisy, f);
    }

    @Override
    public int onStartCommand(Intent i, int flags, int startId) {
        if (i != null && ACTION_MEDIA.equals(i.getAction())) {
            resumeAfter = false;  // нажали сами — после звонка не спорим
            try { MainActivity.nativeOnMedia(i.getIntExtra("a", 0)); } catch (Throwable ignored) { }
            return START_NOT_STICKY;
        }
        boolean playing = i != null && i.getBooleanExtra("playing", false);
        String title = i != null ? i.getStringExtra("title") : "";
        String artist = i != null ? i.getStringExtra("artist") : "";
        String cover = i != null ? i.getStringExtra("cover") : "";
        MixtapeWidget.update(this, title == null ? "" : title, artist == null ? "" : artist, playing, cover == null ? "" : cover);
        isPlaying = playing;
        updateSession(playing, title == null ? "" : title, artist == null ? "" : artist);
        if (playing) {
            resumeAfter = false;
            if (!hasFocus) hasFocus = getSystemService(AudioManager.class).requestAudioFocus(focus) == AudioManager.AUDIOFOCUS_REQUEST_GRANTED;
        }
        Notification n = build(playing, title == null ? "" : title, artist == null ? "" : artist);
        if (playing) {
            try { startForeground(NOTE_ID, n, ServiceInfo.FOREGROUND_SERVICE_TYPE_MEDIA_PLAYBACK); }
            catch (RuntimeException e) { getSystemService(NotificationManager.class).notify(NOTE_ID, n); }
            lock.acquire(6 * 60 * 60 * 1000L);
        } else if (resumeAfter) {
            // звонок: остаёмся на переднем плане, иначе из фона музыку потом не вернуть
            getSystemService(NotificationManager.class).notify(NOTE_ID, n);
            if (lock.isHeld()) lock.release();
        } else {
            // пауза: уведомление остаётся (можно продолжить из шторки), но процесс больше не держим
            stopForeground(STOP_FOREGROUND_DETACH);
            getSystemService(NotificationManager.class).notify(NOTE_ID, n);
            if (lock.isHeld()) lock.release();
        }
        return START_NOT_STICKY;
    }

    @Override
    public void onDestroy() {
        if (lock != null && lock.isHeld()) lock.release();
        try { unregisterReceiver(noisy); } catch (RuntimeException ignored) { }
        if (focus != null) getSystemService(AudioManager.class).abandonAudioFocusRequest(focus);
        if (session != null) session.release();
        MixtapeWidget.stopped(this);
        super.onDestroy();
    }

    private void updateSession(boolean playing, String title, String artist) {
        session.setMetadata(new MediaMetadata.Builder()
                .putString(MediaMetadata.METADATA_KEY_TITLE, title)
                .putString(MediaMetadata.METADATA_KEY_ARTIST, artist)
                .build());
        session.setPlaybackState(new PlaybackState.Builder()
                .setActions(PlaybackState.ACTION_PLAY | PlaybackState.ACTION_PAUSE | PlaybackState.ACTION_PLAY_PAUSE
                        | PlaybackState.ACTION_SKIP_TO_NEXT | PlaybackState.ACTION_SKIP_TO_PREVIOUS | PlaybackState.ACTION_STOP)
                .setState(playing ? PlaybackState.STATE_PLAYING : PlaybackState.STATE_PAUSED, PlaybackState.PLAYBACK_POSITION_UNKNOWN, 1f)
                .build());
    }

    private PendingIntent media(int action) {
        Intent i = new Intent(this, PlaybackService.class).setAction(ACTION_MEDIA).putExtra("a", action);
        return PendingIntent.getService(this, 10 + action, i, PendingIntent.FLAG_IMMUTABLE | PendingIntent.FLAG_UPDATE_CURRENT);
    }

    private Notification build(boolean playing, String title, String artist) {
        Intent open = new Intent(this, MainActivity.class).setFlags(Intent.FLAG_ACTIVITY_SINGLE_TOP);
        PendingIntent pi = PendingIntent.getActivity(this, 0, open, PendingIntent.FLAG_IMMUTABLE);
        Icon icPrev = Icon.createWithResource(this, android.R.drawable.ic_media_previous);
        Icon icPlay = Icon.createWithResource(this, playing ? android.R.drawable.ic_media_pause : android.R.drawable.ic_media_play);
        Icon icNext = Icon.createWithResource(this, android.R.drawable.ic_media_next);
        return new Notification.Builder(this, CHANNEL)
                .setSmallIcon(android.R.drawable.ic_media_play)
                .setContentTitle(title.isEmpty() ? "Mixtape" : title)
                .setContentText(artist)
                .setContentIntent(pi)
                .setOngoing(playing)
                .setOnlyAlertOnce(true)
                .setVisibility(Notification.VISIBILITY_PUBLIC)
                .addAction(new Notification.Action.Builder(icPrev, "Назад", media(2)).build())
                .addAction(new Notification.Action.Builder(icPlay, playing ? "Пауза" : "Играть", media(0)).build())
                .addAction(new Notification.Action.Builder(icNext, "Вперёд", media(1)).build())
                .setStyle(new Notification.MediaStyle().setShowActionsInCompactView(0, 1, 2).setMediaSession(session.getSessionToken()))
                .build();
    }
}
