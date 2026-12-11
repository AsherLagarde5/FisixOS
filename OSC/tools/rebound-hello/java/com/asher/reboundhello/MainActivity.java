package com.asher.reboundhello;

import android.app.Activity;
import android.os.Bundle;
import android.widget.TextView;

/** Rebound Hello: the smallest possible Android 13 app.
 *  One Activity, one TextView, no Play Services, no native code,
 *  no permissions. Built for the Rebound OS Android layer tests. */
public class MainActivity extends Activity {
    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        TextView tv = new TextView(this);
        tv.setText("Hello from Rebound OS");
        setContentView(tv);
    }
}
