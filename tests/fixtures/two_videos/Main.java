// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture; Android SDK docs (android.media.MediaCodec,
// android.view.SurfaceView, SurfaceHolder.Callback). No GPL-3.0 sources.
//
// Two videos in one window, each with its own SurfaceView and its own decoder, as an app has that
// keeps the next item's player ready. One view is shown at a time. Both decoders go on releasing
// frames to be rendered the whole time, also while their view has no surface: on Android those
// frames are not shown. assets/first.h264 and assets/second.h264 are Annex B with an access unit
// delimiter before every frame, each of one color, and are played over and over.
package com.acl.twovideos;

import android.app.Activity;
import android.media.MediaCodec;
import android.media.MediaFormat;
import android.os.Bundle;
import android.os.Handler;
import android.util.Log;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.View;
import android.widget.FrameLayout;

import java.io.ByteArrayOutputStream;
import java.io.InputStream;
import java.util.ArrayList;

public class Main extends Activity {
    static final int W = 640, H = 360, LEFT = 80, TOP = 60, FPS = 30;
    static final long SHOWN_MS = 7000;

    private final SurfaceView[] views = new SurfaceView[2];
    private final Player[] players = new Player[2];
    private Handler main;

    @Override
    protected void onCreate(Bundle b) {
        super.onCreate(b);
        main = new Handler(getMainLooper());
        FrameLayout root = new FrameLayout(this);
        root.setBackgroundColor(0xFF203040);
        for (int i = 0; i < 2; i++) {
            final int n = i;
            views[i] = new SurfaceView(this);
            views[i].setVisibility(i == 0 ? View.VISIBLE : View.GONE);
            views[i].getHolder().addCallback(new SurfaceHolder.Callback() {
                public void surfaceCreated(SurfaceHolder h) {
                    Log.i("acl", "TWOVIDEOS: surface " + n + " created");
                    if (players[n] != null) return;  // it never stopped
                    players[n] = new Player(n, h);
                    players[n].start();
                }
                public void surfaceChanged(SurfaceHolder h, int f, int w, int hh) {}
                public void surfaceDestroyed(SurfaceHolder h) {
                    Log.i("acl", "TWOVIDEOS: surface " + n + " destroyed");
                }
            });
            FrameLayout.LayoutParams lp = new FrameLayout.LayoutParams(W, H);
            lp.leftMargin = LEFT;
            lp.topMargin = TOP;
            root.addView(views[i], lp);
        }
        setContentView(root);
    }

    // Called when player `n` has shown its first half second.
    private void playing(int n) {
        say(n == 0 ? "first shown" : "second shown");
        if (n == 0) {
            main.postDelayed(() -> show(1), SHOWN_MS);
        } else {
            main.postDelayed(() -> {
                show(0);
                main.postDelayed(() -> say("first shown again"), 700);
            }, SHOWN_MS);
        }
    }

    private void show(int n) {
        views[1 - n].setVisibility(View.GONE);
        views[n].setVisibility(View.VISIBLE);
    }

    private void say(String what) {
        Log.i("acl", "TWOVIDEOS: " + what + "; rendered " + count(0) + " and " + count(1));
    }

    private int count(int n) {
        return players[n] == null ? 0 : players[n].rendered;
    }

    private final class Player extends Thread {
        private final int n;
        private final SurfaceHolder holder;
        volatile int rendered;

        Player(int n, SurfaceHolder holder) {
            super("player-" + n);
            this.n = n;
            this.holder = holder;
        }

        @Override
        public void run() {
            try {
                play();
            } catch (Throwable t) {
                Log.e("acl", "TWOVIDEOS: FAILED", t);
                System.exit(3);
            }
        }

        private void play() throws Exception {
            final byte[] data = read(n == 0 ? "first.h264" : "second.h264");
            final ArrayList<Integer> at = accessUnits(data);
            if (at.isEmpty()) throw new IllegalStateException("no access units");
            MediaCodec c = MediaCodec.createDecoderByType("video/avc");
            c.configure(MediaFormat.createVideoFormat("video/avc", W, H), holder.getSurface(),
                    null, 0);
            c.start();
            final MediaCodec.BufferInfo info = new MediaCodec.BufferInfo();
            final long start = System.nanoTime() + 100000000L;
            for (int fed = 0; ; ) {
                int in = c.dequeueInputBuffer(5000);
                if (in >= 0) {
                    int i = fed % at.size();
                    int from = at.get(i);
                    int to = i + 1 < at.size() ? at.get(i + 1) : data.length;
                    c.getInputBuffer(in).put(data, from, to - from);
                    c.queueInputBuffer(in, 0, to - from, fed * 1000000L / FPS, 0);
                    fed++;
                }
                int out = c.dequeueOutputBuffer(info, 5000);
                if (out < 0) continue;
                long due = start + info.presentationTimeUs * 1000L;
                long ahead = (due - System.nanoTime()) / 1000000L - 20;
                if (ahead > 0) Thread.sleep(ahead);
                c.releaseOutputBuffer(out, due);
                if (++rendered == FPS / 2) main.post(() -> playing(n));
            }
        }
    }

    private byte[] read(String name) throws Exception {
        try (InputStream is = getAssets().open(name)) {
            ByteArrayOutputStream bo = new ByteArrayOutputStream();
            byte[] t = new byte[8192];
            for (int k; (k = is.read(t)) > 0; ) bo.write(t, 0, k);
            return bo.toByteArray();
        }
    }

    // The offsets at which access units start: every access unit delimiter (NAL type 9).
    private static ArrayList<Integer> accessUnits(byte[] d) {
        ArrayList<Integer> at = new ArrayList<>();
        for (int i = 0; i + 4 < d.length; i++) {
            if (d[i] != 0 || d[i + 1] != 0) continue;
            int nal;
            if (d[i + 2] == 1) nal = i + 3;
            else if (d[i + 2] == 0 && d[i + 3] == 1) nal = i + 4;
            else continue;
            if ((d[nal] & 0x1f) == 9) at.add(i);
            i = nal;
        }
        return at;
    }
}
