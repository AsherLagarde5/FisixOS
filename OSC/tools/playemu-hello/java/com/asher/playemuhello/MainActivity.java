package com.asher.playemuhello;

import android.app.Activity;
import android.os.Bundle;
import android.widget.TextView;

/** PlayEmu Hello: the smallest possible Android 13 app that
 *  needs Google Play Services. One Activity, one TextView, no
 *  native code, no permissions — its only GMS link is the
 *  uses-library entry in the manifest. Built for the PlayEmu
 *  tests: inspector says NEEDS_PLAY_SERVICES, PlayEmu says
 *  PLAYEMU_COVERED. */
public class MainActivity extends Activity {
    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        TextView tv = new TextView(this);
        tv.setText("Hello from PlayEmu");
        setContentView(tv);
    }
}
