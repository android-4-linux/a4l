// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture; Android SDK docs (LayoutTransition, LinearLayout,
// Dialog). No GPL-3.0 sources.
//
// A column whose layout changes are animated (LayoutTransition, as android:animateLayoutChanges
// gives it), in the Activity and then in a Dialog, as an account menu whose list opens at a tap.
// A hidden list between two rows is shown. Within the limit the transition must have ended,
// with the list at its height and the row below it moved down.
//
// Logs "TRANSITION: activity ok" and "TRANSITION: dialog ok", or a FAIL line, and exits.
package com.acl.transition;

import android.animation.LayoutTransition;
import android.app.Activity;
import android.app.Dialog;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.util.Log;
import android.view.View;
import android.view.ViewGroup;
import android.widget.FrameLayout;
import android.widget.LinearLayout;

public class Main extends Activity {
    static final int ROW = 40, LIST = 120;
    static final int POLL_MS = 100, POLLS = 100;
    final Handler main = new Handler(Looper.getMainLooper());

    static void log(String s) {
        Log.i("acl", "TRANSITION: " + s);
    }

    /** The column in one window. */
    class Column {
        final String where;
        final FrameLayout frame = new FrameLayout(Main.this);
        final LinearLayout group = new LinearLayout(Main.this);
        final View above = row(0xFF2060A0, ROW);
        final View list = row(0xFF20A060, LIST);
        final View below = row(0xFFA06020, ROW);

        Column(String where) {
            this.where = where;
            group.setOrientation(LinearLayout.VERTICAL);
            group.setLayoutTransition(new LayoutTransition());
            list.setVisibility(View.GONE);
            group.addView(above);
            group.addView(list);
            group.addView(below);
            frame.addView(group, new FrameLayout.LayoutParams(300,
                    ViewGroup.LayoutParams.WRAP_CONTENT));
        }

        View row(int color, int height) {
            View v = new View(Main.this);
            v.setBackgroundColor(color);
            v.setLayoutParams(new LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT, height));
            return v;
        }

        boolean closed() {
            return !group.getLayoutTransition().isRunning() && below.getTop() == ROW;
        }

        boolean open() {
            return !group.getLayoutTransition().isRunning() && list.getHeight() == LIST
                    && below.getTop() == ROW + LIST && group.getHeight() == 2 * ROW + LIST;
        }

        String state() {
            final LayoutTransition t = group.getLayoutTransition();
            return "list height=" + list.getHeight() + ", row below at " + below.getTop()
                    + ", group height=" + group.getHeight() + ", running=" + t.isRunning()
                    + ", changing=" + t.isChangingLayout();
        }

        void check(final Runnable next) {
            await(false, 0, new Runnable() {
                @Override public void run() {
                    list.setVisibility(View.VISIBLE);
                    await(true, 0, next);
                }
            });
        }

        void await(final boolean opened, final int polls, final Runnable then) {
            if (opened ? open() : closed()) {
                if (opened) log(where + " ok");
                then.run();
                return;
            }
            if (polls == POLLS) {
                log("FAIL " + where + (opened ? " did not open: " : " was not laid out: ")
                        + state());
                System.exit(1);
            }
            main.postDelayed(new Runnable() {
                @Override public void run() {
                    await(opened, polls + 1, then);
                }
            }, POLL_MS);
        }
    }

    @Override
    protected void onCreate(Bundle b) {
        super.onCreate(b);
        final Column own = new Column("activity");
        setContentView(own.frame);
        own.check(new Runnable() {
            @Override public void run() {
                final Column inDialog = new Column("dialog");
                final Dialog dialog = new Dialog(Main.this);
                dialog.setContentView(inDialog.frame);
                dialog.show();
                inDialog.check(new Runnable() {
                    @Override public void run() {
                        System.exit(0);
                    }
                });
            }
        });
    }
}
