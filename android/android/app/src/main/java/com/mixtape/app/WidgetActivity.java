package com.mixtape.app;

import android.app.Activity;
import android.content.Intent;
import android.os.Bundle;

/** Невидимая прослойка для кнопок виджета: приложение открыто — управляем им, закрыто — открываем. */
public class WidgetActivity extends Activity {
    @Override
    protected void onCreate(Bundle b) {
        super.onCreate(b);
        boolean done = false;
        if (MainActivity.inst != null) {
            try {
                MainActivity.nativeOnMedia(getIntent().getIntExtra("a", 0));
                done = true;
            } catch (Throwable ignored) { }
        }
        if (!done) startActivity(new Intent(this, MainActivity.class).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK));
        finish();
    }
}
