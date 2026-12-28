// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture for tests/integration/run_media_recorder_test.py.
// Compiled against AOSP android.jar stubs (Apache-2.0). No GPL-3.0 sources.
//
// Records a second with android.media.MediaRecorder and plays it with android.media.MediaPlayer:
// as a messenger plays a voice message (Conversations: prepare, start, pause, seek, the end),
// with prepareAsync, from a MediaDataSource, one player after another, and in the wrong order.
//
// Logs "RECORDER:" lines, as the recorder's fixture does.
package com.acl.recorder;

import android.app.Activity;
import android.media.MediaDataSource;
import android.media.MediaPlayer;
import android.media.MediaRecorder;
import android.os.Bundle;
import android.util.Log;
import java.io.File;
import java.io.IOException;
import java.io.RandomAccessFile;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;

public class Main extends Activity {
    static void log(String s) {
        Log.i("acl", "RECORDER: " + s);
    }

    interface Step {
        void run() throws Exception;
    }

    static String thrown(Step s) {
        try {
            s.run();
            return "nothing";
        } catch (Throwable t) {
            return t.getClass().getSimpleName();
        }
    }

    static class Bytes extends MediaDataSource {
        final RandomAccessFile mFile;
        volatile boolean mClosed;
        Bytes(File f) throws IOException { mFile = new RandomAccessFile(f, "r"); }
        @Override public synchronized int readAt(long at, byte[] b, int off, int n)
                throws IOException {
            mFile.seek(at);
            return mFile.read(b, off, n);
        }
        @Override public long getSize() throws IOException { return mFile.length(); }
        @Override public void close() { mClosed = true; }
    }

    static boolean await(CountDownLatch l) throws InterruptedException {
        return l.await(5, TimeUnit.SECONDS);
    }

    // Whether the player came to its end once it was started.
    static boolean plays(MediaPlayer p) throws Exception {
        final CountDownLatch end = new CountDownLatch(1);
        p.setOnCompletionListener(which -> end.countDown());
        p.start();
        return await(end);
    }

    @Override protected void onCreate(Bundle b) {
        super.onCreate(b);
        new Thread(() -> {
            try {
                play();
            } catch (Throwable t) {
                log("failed: " + t);
            }
            System.exit(0);
        }).start();
    }

    private void play() throws Exception {
        final File voice = new File(getFilesDir(), "voice.m4a");
        final MediaRecorder r = new MediaRecorder();
        r.setAudioSource(MediaRecorder.AudioSource.MIC);
        r.setOutputFormat(MediaRecorder.OutputFormat.MPEG_4);
        r.setAudioEncoder(MediaRecorder.AudioEncoder.HE_AAC);
        r.setAudioSamplingRate(24000);
        r.setOutputFile(voice);
        r.prepare();
        r.start();
        Thread.sleep(1000);
        r.stop();
        r.release();

        final MediaPlayer p = new MediaPlayer();
        p.setDataSource(voice.getAbsolutePath());
        p.setAudioStreamType(3);
        p.prepare();
        final int length = p.getDuration();
        log("length " + (length > 800 && length < 1600));
        log("before: " + p.isPlaying() + " " + p.getCurrentPosition());
        p.setVolume(0.5f, 0.5f);
        p.start();
        Thread.sleep(300);
        p.pause();
        final int at = p.getCurrentPosition();
        Thread.sleep(300);
        log("paused " + (at > 50 && at < 700 && at == p.getCurrentPosition())
                + " " + p.isPlaying());
        final CountDownLatch sought = new CountDownLatch(1);
        p.setOnSeekCompleteListener(which -> sought.countDown());
        p.seekTo(700);
        log("sought " + await(sought) + " " + p.getCurrentPosition());
        log("played " + plays(p));
        log("at the end: " + p.isPlaying() + " " + (p.getCurrentPosition() == length));
        log("again " + plays(p));
        p.stop();
        p.prepare();
        log("after a stop " + plays(p));
        p.reset();
        log("reset: " + thrown(p::prepare));
        p.release();
        log("released: " + thrown(p::start));

        final MediaPlayer q = new MediaPlayer();
        final Bytes bytes = new Bytes(voice);
        q.setDataSource(bytes);
        final CountDownLatch ready = new CountDownLatch(1);
        q.setOnPreparedListener(which -> ready.countDown());
        q.prepareAsync();
        log("prepared " + await(ready));
        final MediaPlayer then = MediaPlayer.create(this, android.net.Uri.fromFile(voice));
        final CountDownLatch last = new CountDownLatch(1);
        then.setOnCompletionListener(which -> last.countDown());
        q.setNextMediaPlayer(then);
        log("from the app's source " + plays(q) + ", the next " + await(last));
        q.release();
        then.release();

        final MediaPlayer w = new MediaPlayer();
        final CountDownLatch error = new CountDownLatch(1);
        w.setOnErrorListener((which, what, extra) -> {
            log("error " + what);
            error.countDown();
            return true;
        });
        log("start first: " + thrown(w::start) + " " + await(error));
        w.reset();
        log("address: " + thrown(() -> w.setDataSource("http://localhost/x.mp3")));
        final File text = new File(getFilesDir(), "text");
        try (RandomAccessFile f = new RandomAccessFile(text, "rw")) {
            f.writeBytes("no sound in this");
        }
        w.reset();
        w.setDataSource(text.getAbsolutePath());
        log("not a sound: " + thrown(w::prepare));
        w.release();
        log("done");
    }
}
