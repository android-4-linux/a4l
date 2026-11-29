// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture; android.view.View and MotionEvent as the Android SDK
// documents them. No GPL-3.0 sources.
//
// The touches a4l's test fling (ACL_TEST_FLING) gives a view, for the test-fling test. The view
// draws the same thing every frame, so a4l presents nothing new while a fling goes on. The
// driver runs at each traversal and counted its steps off the presented frames, so it sent a
// step again at each traversal that presented nothing: a second Down, and Moves after the Up.
// Each fling must be one Down, four Moves and one Up, with nothing between flings. Logs
// "TF: flings=<n> <the first problem, or none>" after RUN_MS, and exits.
package com.acl.testfling;

import android.app.Activity;
import android.graphics.Color;
import android.os.Bundle;
import android.util.Log;
import android.view.MotionEvent;
import android.view.View;

public class Main extends Activity {
    static final long RUN_MS = 4000;
    int flings;
    int moves;
    boolean in;
    String problem;

    void bad(String why) {
        if (problem == null) {
            problem = why + " in fling " + (flings + 1);
        }
    }

    @Override
    protected void onCreate(Bundle b) {
        super.onCreate(b);
        View v = new View(this) {
            @Override
            public boolean onTouchEvent(MotionEvent e) {
                switch (e.getActionMasked()) {
                    case MotionEvent.ACTION_DOWN:
                        if (in) {
                            bad("a second Down");
                        }
                        in = true;
                        moves = 0;
                        break;
                    case MotionEvent.ACTION_MOVE:
                        if (in) {
                            moves++;
                        } else {
                            bad("a Move after the Up");
                        }
                        break;
                    case MotionEvent.ACTION_UP:
                        if (!in) {
                            bad("a second Up");
                        } else {
                            if (moves != 4) {
                                bad(moves + " Moves");
                            }
                            in = false;
                            flings++;
                        }
                        break;
                    default:
                        break;
                }
                return true;
            }
        };
        v.setBackgroundColor(Color.WHITE);
        setContentView(v);
        v.postDelayed(() -> {
            Log.i("acl", "TF: flings=" + flings + " " + (problem == null ? "none" : problem));
            System.exit(0);
        }, RUN_MS);
    }
}
