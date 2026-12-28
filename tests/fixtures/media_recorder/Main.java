// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture for tests/integration/run_media_recorder_test.py.
// Compiled against AOSP android.jar stubs (Apache-2.0). No GPL-3.0 sources.
//
// Records sound with android.media.MediaRecorder as a messenger records a voice message
// (Conversations: HE-AAC at 24 kHz in an MP4 file, whose closing it waits for with a
// FileObserver), then with a pause, up to a length, into each other kind of file, and in the
// wrong order.
//
// Logs "RECORDER:" lines and leaves its files in the app's files directory.
package com.acl.recorder;

import android.app.Activity;
import android.media.MediaRecorder;
import android.os.Bundle;
import android.os.FileObserver;
import android.util.Log;
import java.io.File;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;

public class Main extends Activity {
    static void log(String s) {
        Log.i("acl", "RECORDER: " + s);
    }

    interface Step {
        void run() throws Exception;
    }

    // What a step throws, by its class; "nothing" where it throws nothing.
    static String thrown(Step s) {
        try {
            s.run();
            return "nothing";
        } catch (Throwable t) {
            return t.getClass().getSimpleName();
        }
    }

    private MediaRecorder recorder(int format, int encoder, File to) {
        final MediaRecorder r = new MediaRecorder();
        r.setAudioSource(MediaRecorder.AudioSource.MIC);
        r.setOutputFormat(format);
        r.setAudioEncoder(encoder);
        r.setOutputFile(to.getAbsolutePath());
        return r;
    }

    @Override protected void onCreate(Bundle b) {
        super.onCreate(b);
        new Thread(() -> {
            try {
                record();
            } catch (Throwable t) {
                log("failed: " + t);
            }
            System.exit(0);
        }).start();
    }

    private void record() throws Exception {
        final File dir = getFilesDir();
        final File voice = new File(dir, "voice.m4a");
        final CountDownLatch closed = new CountDownLatch(1);
        final FileObserver watch = new FileObserver(dir.getAbsolutePath(),
                FileObserver.CLOSE_WRITE) {
            @Override public void onEvent(int event, String path) {
                if ("voice.m4a".equals(path)) closed.countDown();
            }
        };
        MediaRecorder r = new MediaRecorder();
        r.setAudioSource(MediaRecorder.AudioSource.MIC);
        r.setPrivacySensitive(true);
        r.setOutputFormat(MediaRecorder.OutputFormat.MPEG_4);
        r.setAudioEncoder(MediaRecorder.AudioEncoder.HE_AAC);
        r.setAudioSamplingRate(24000);
        r.setAudioEncodingBitRate(28000);
        r.setOutputFile(voice.getAbsolutePath());
        r.prepare();
        watch.startWatching();
        r.start();
        Thread.sleep(600);
        r.pause();
        Thread.sleep(1500);
        r.resume();
        Thread.sleep(600);
        log("amplitude " + r.getMaxAmplitude());
        r.stop();
        r.release();
        log("closed " + closed.await(5, TimeUnit.SECONDS));
        log("released: " + thrown(r::start));

        final CountDownLatch full = new CountDownLatch(1);
        final MediaRecorder limited = recorder(MediaRecorder.OutputFormat.MPEG_4,
                MediaRecorder.AudioEncoder.AAC, new File(dir, "limited.m4a"));
        limited.setAudioSamplingRate(44100);
        limited.setAudioChannels(2);
        limited.setMaxDuration(500);
        limited.setOnInfoListener((which, what, extra) -> {
            log("info " + what + " of it " + (which == limited));
            full.countDown();
        });
        limited.prepare();
        limited.start();
        full.await(10, TimeUnit.SECONDS);
        log("stop after the limit: " + thrown(limited::stop));
        // The same object again, as it may be after stop().
        limited.setAudioSource(MediaRecorder.AudioSource.VOICE_RECOGNITION);
        limited.setOutputFormat(MediaRecorder.OutputFormat.AAC_ADTS);
        limited.setAudioEncoder(MediaRecorder.AudioEncoder.AAC);
        limited.setOutputFile(new File(dir, "plain.aac"));
        limited.prepare();
        limited.start();
        Thread.sleep(400);
        limited.stop();
        limited.release();

        r = recorder(MediaRecorder.OutputFormat.THREE_GPP, MediaRecorder.AudioEncoder.AMR_NB,
                new File(dir, "phone.3gp"));
        r.prepare();
        r.start();
        Thread.sleep(400);
        r.stop();
        r.release();

        final MediaRecorder opus = recorder(MediaRecorder.OutputFormat.OGG,
                MediaRecorder.AudioEncoder.OPUS, new File(dir, "voice.ogg"));
        opus.setAudioSamplingRate(48000);
        final String prepared = thrown(opus::prepare);
        log("opus: " + prepared);
        if ("nothing".equals(prepared)) {
            opus.start();
            Thread.sleep(400);
            opus.stop();
        }
        opus.release();

        final MediaRecorder w = new MediaRecorder();
        log("format first: " + thrown(() -> w.setOutputFormat(2)));
        log("start first: " + thrown(w::start));
        log("stop first: " + thrown(w::stop));
        log("video: " + thrown(() -> w.setVideoSource(1)));
        w.setAudioSource(1);
        log("source twice: " + thrown(() -> w.setAudioSource(1)));
        w.setOutputFormat(2);
        log("no encoder: " + thrown(() -> {
            w.setOutputFile(new File(dir, "none.m4a"));
            w.prepare();
        }));
        w.reset();
        w.setAudioSource(1);  // as a new one takes it
        w.release();
        final MediaRecorder n = new MediaRecorder();
        n.setAudioSource(1);
        n.setOutputFormat(2);
        n.setAudioEncoder(3);
        log("no file: " + thrown(n::prepare));
        n.release();
        log("done");
    }
}
