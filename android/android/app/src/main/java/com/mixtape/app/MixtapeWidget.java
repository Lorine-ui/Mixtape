package com.mixtape.app;

import android.app.PendingIntent;
import android.appwidget.AppWidgetManager;
import android.appwidget.AppWidgetProvider;
import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.content.SharedPreferences;
import android.graphics.Bitmap;
import android.graphics.BitmapFactory;
import android.widget.RemoteViews;

import java.io.ByteArrayOutputStream;
import java.io.FileInputStream;
import java.io.InputStream;
import java.net.HttpURLConnection;
import java.net.URL;

/** Виджет на главном экране: обложка, что играет и кнопки «назад / пауза / вперёд». */
public class MixtapeWidget extends AppWidgetProvider {
    private static String coverKey = "";   // для какой ссылки лежит картинка
    private static Bitmap coverBitmap;

    @Override
    public void onUpdate(Context c, AppWidgetManager m, int[] ids) {
        SharedPreferences p = c.getSharedPreferences("widget", Context.MODE_PRIVATE);
        render(c);
        loadCover(c.getApplicationContext(), p.getString("cover", ""));
    }

    // сервис сообщает, что сейчас играет
    static void update(Context c, String title, String artist, boolean playing, String cover) {
        c.getSharedPreferences("widget", Context.MODE_PRIVATE).edit()
                .putString("title", title).putString("artist", artist)
                .putBoolean("playing", playing).putString("cover", cover).apply();
        render(c);
        loadCover(c.getApplicationContext(), cover);
    }

    static void stopped(Context c) {
        c.getSharedPreferences("widget", Context.MODE_PRIVATE).edit().putBoolean("playing", false).apply();
        render(c);
    }

    private static PendingIntent button(Context c, int action) {
        Intent i = new Intent(c, WidgetActivity.class).setFlags(Intent.FLAG_ACTIVITY_NEW_TASK).putExtra("a", action);
        return PendingIntent.getActivity(c, 100 + action, i, PendingIntent.FLAG_IMMUTABLE | PendingIntent.FLAG_UPDATE_CURRENT);
    }

    private static void render(Context c) {
        AppWidgetManager m = AppWidgetManager.getInstance(c);
        int[] ids = m.getAppWidgetIds(new ComponentName(c, MixtapeWidget.class));
        if (ids == null || ids.length == 0) return;
        SharedPreferences p = c.getSharedPreferences("widget", Context.MODE_PRIVATE);
        String title = p.getString("title", ""), artist = p.getString("artist", "");
        boolean playing = p.getBoolean("playing", false);
        RemoteViews v = new RemoteViews(c.getPackageName(), R.layout.widget);
        v.setTextViewText(R.id.w_title, title.isEmpty() ? "Mixtape" : title);
        v.setTextViewText(R.id.w_artist, artist);
        v.setImageViewResource(R.id.w_play, playing ? android.R.drawable.ic_media_pause : android.R.drawable.ic_media_play);
        if (coverBitmap != null && coverKey.equals(p.getString("cover", ""))) v.setImageViewBitmap(R.id.w_cover, coverBitmap);
        else v.setImageViewResource(R.id.w_cover, R.mipmap.ic_launcher);
        v.setOnClickPendingIntent(R.id.w_prev, button(c, 2));
        v.setOnClickPendingIntent(R.id.w_play, button(c, 0));
        v.setOnClickPendingIntent(R.id.w_next, button(c, 1));
        PendingIntent open = PendingIntent.getActivity(c, 99, new Intent(c, MainActivity.class), PendingIntent.FLAG_IMMUTABLE);
        v.setOnClickPendingIntent(R.id.w_root, open);
        m.updateAppWidget(ids, v);
    }

    private static void loadCover(Context c, String url) {
        if (url.isEmpty() || url.equals(coverKey)) return;
        new Thread(() -> {
            try {
                Bitmap b = decode(url);
                if (b == null) return;
                synchronized (MixtapeWidget.class) {
                    coverBitmap = b;
                    coverKey = url;
                }
                render(c);
            } catch (Throwable ignored) { }
        }).start();
    }

    // картинку в виджет передают целиком, поэтому уменьшаем до 256 точек
    private static Bitmap decode(String url) throws Exception {
        byte[] bytes;
        if (url.startsWith("file:")) {
            try (InputStream in = new FileInputStream(url.substring(5))) { bytes = readAll(in); }
        } else {
            HttpURLConnection h = (HttpURLConnection) new URL(url).openConnection();
            h.setConnectTimeout(10000);
            h.setReadTimeout(10000);
            try (InputStream in = h.getInputStream()) { bytes = readAll(in); } finally { h.disconnect(); }
        }
        BitmapFactory.Options o = new BitmapFactory.Options();
        o.inJustDecodeBounds = true;
        BitmapFactory.decodeByteArray(bytes, 0, bytes.length, o);
        o.inSampleSize = 1;
        while (Math.max(o.outWidth, o.outHeight) / (o.inSampleSize * 2) >= 256) o.inSampleSize *= 2;
        o.inJustDecodeBounds = false;
        Bitmap b = BitmapFactory.decodeByteArray(bytes, 0, bytes.length, o);
        if (b == null) return null;
        int side = Math.min(b.getWidth(), b.getHeight());  // квадрат из середины
        Bitmap sq = Bitmap.createBitmap(b, (b.getWidth() - side) / 2, (b.getHeight() - side) / 2, side, side);
        return side > 256 ? Bitmap.createScaledBitmap(sq, 256, 256, true) : sq;
    }

    private static byte[] readAll(InputStream in) throws java.io.IOException {
        ByteArrayOutputStream out = new ByteArrayOutputStream();
        byte[] buf = new byte[1 << 16];
        int n;
        while ((n = in.read(buf)) > 0) {
            out.write(buf, 0, n);
            if (out.size() > (20 << 20)) throw new java.io.IOException("too big");
        }
        return out.toByteArray();
    }
}
