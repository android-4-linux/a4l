// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture; android.graphics.Interpolator and android.widget.ListView
// as the Android SDK documents them. No GPL-3.0 sources.
//
// For the interpolator test. First android.graphics.Interpolator itself: two keyframes, 255 at
// 1000 ms and 0 at 1250 ms, sampled before, inside, at the end of and after them; then two
// mirrored repeats; then a Bezier blend. Each sample logs "IP: <name> ok" or
// "IP: <name> FAIL <what>". Then what it is for: View fades scrollbars with one, and redraws
// them until it answers FREEZE_END. A ListView with its scrollbars woken is left alone; once
// the fade is long over, "IP: still draws=<n>" counts how often the list was drawn in a second
// in which nothing changed. "IP: done" at the end.
package com.acl.interpolator;

import android.app.Activity;
import android.graphics.Canvas;
import android.graphics.Interpolator;
import android.os.Bundle;
import android.util.Log;
import android.widget.ArrayAdapter;
import android.widget.ListView;

public class Main extends Activity {
    static final long STILL_FROM_MS = 2000, STILL_FOR_MS = 1000;

    static void check(String name, Interpolator ip, int msec, Interpolator.Result want,
                      float wantValue, float tolerance) {
        float[] v = new float[1];
        Interpolator.Result got = ip.timeToValues(msec, v);
        if (got == want && Math.abs(v[0] - wantValue) <= tolerance) {
            Log.i("acl", "IP: " + name + " ok");
        } else {
            Log.i("acl", "IP: " + name + " FAIL " + got + " " + v[0] + ", want " + want + " "
                    + wantValue);
        }
    }

    static class CountingList extends ListView {
        int draws;

        CountingList(Activity a) {
            super(a);
        }

        @Override
        public void draw(Canvas c) {
            draws++;
            super.draw(c);
        }

        void wake() {
            awakenScrollBars();
        }
    }

    @Override
    protected void onCreate(Bundle b) {
        super.onCreate(b);
        Interpolator ip = new Interpolator(1, 2);
        ip.setKeyFrame(0, 1000, new float[] {255f});
        ip.setKeyFrame(1, 1250, new float[] {0f});
        check("before", ip, 900, Interpolator.Result.FREEZE_START, 255f, 0f);
        check("first-key", ip, 1000, Interpolator.Result.NORMAL, 255f, 0f);
        check("middle", ip, 1125, Interpolator.Result.NORMAL, 127.5f, 0.01f);
        check("last-key", ip, 1250, Interpolator.Result.NORMAL, 0f, 0f);
        check("after", ip, 1300, Interpolator.Result.FREEZE_END, 0f, 0f);
        // Two passes, the second backwards: at 1300 the second pass is 50 ms in, which mirrored
        // is 200 ms into the keys, 0.8 of the way from 255 to 0.
        ip.setRepeatMirror(2f, true);
        check("mirror", ip, 1300, Interpolator.Result.NORMAL, 51f, 0.01f);
        check("mirror-end", ip, 1500, Interpolator.Result.NORMAL, 255f, 0f);
        check("mirror-after", ip, 1501, Interpolator.Result.FREEZE_END, 255f, 0f);
        // An ease-in-out blend: symmetric about the middle, and slow at the start.
        Interpolator eased = new Interpolator(1, 2);
        eased.setKeyFrame(0, 0, new float[] {0f}, new float[] {0.42f, 0f, 0.58f, 1f});
        eased.setKeyFrame(1, 1000, new float[] {1f});
        check("blend-middle", eased, 500, Interpolator.Result.NORMAL, 0.5f, 0.001f);
        float[] v = new float[1];
        eased.timeToValues(200, v);
        Log.i("acl", "IP: blend-start " + (v[0] > 0f && v[0] < 0.2f ? "ok" : "FAIL " + v[0]));

        final CountingList list = new CountingList(this);
        String[] rows = new String[60];
        for (int i = 0; i < rows.length; i++) {
            rows[i] = "Row " + i;
        }
        list.setAdapter(new ArrayAdapter<>(this, android.R.layout.simple_list_item_1, rows));
        setContentView(list);
        list.postDelayed(list::wake, 500);
        final int[] from = new int[1];
        list.postDelayed(() -> from[0] = list.draws, STILL_FROM_MS);
        list.postDelayed(() -> {
            Log.i("acl", "IP: still draws=" + (list.draws - from[0]));
            Log.i("acl", "IP: done");
            System.exit(0);
        }, STILL_FROM_MS + STILL_FOR_MS);
    }
}
