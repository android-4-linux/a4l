// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture (#571); Android SDK docs (Surface, SurfaceView,
// Service, Binder). No GPL-3.0 sources.
//
// What a browser does: the main process has a SurfaceView, and a process of the app's own,
// ":gpu", draws into it. Main sends the view's Surface in a Binder call; Gpu hands it to the
// library (remote_surface.c), which draws one color from a thread of its own. Under the view
// is a gray window, over it a red banner.
//
// The test leads: each file that appears in the directory A4L_STEPS is the next step.
//   1  the view takes the upper half of the window
//   2  the drawing process ends in the middle of drawing; another is started and draws blue
//   3  the view is hidden; before its Surface goes, the drawing process is asked to stop
//   4  the view is shown again, and yellow drawn
//
// Main also hands Gpu the Binder of a third process, ":page", as a browser does with its
// pages': Gpu calls it, gives it back, and hears of that process's end.
package com.acl.remotesurface;

import android.app.Activity;
import android.app.Service;
import android.content.ComponentName;
import android.content.Intent;
import android.content.ServiceConnection;
import android.graphics.Rect;
import android.os.Binder;
import android.os.Bundle;
import android.os.Handler;
import android.os.IBinder;
import android.os.Looper;
import android.os.Parcel;
import android.os.SystemClock;
import android.util.Log;
import android.view.Gravity;
import android.view.Surface;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.View;
import android.view.ViewGroup;
import android.widget.FrameLayout;
import java.io.File;

public class Main extends Activity implements SurfaceHolder.Callback, ServiceConnection {
    static final int DRAW = 1, STOP = 2, CRASH = 3, PASS = 4, WHO = 5;
    static final int GREEN = 0xFF20C020, BLUE = 0xFF2020C0, YELLOW = 0xFFC0C020;

    static void log(String s) {
        Log.i("acl", "REMOTE: " + s);
    }

    private final Handler mHandler = new Handler(Looper.getMainLooper());
    private SurfaceView mView;
    private IBinder mGpu;
    private boolean mHaveSurface, mBoundByHandler;
    private int mColor = GREEN;
    private int mStep = 1;

    @Override
    protected void onCreate(Bundle b) {
        super.onCreate(b);
        FrameLayout root = new FrameLayout(this);
        root.setBackgroundColor(0xFF606060);
        mView = new SurfaceView(this);
        mView.getHolder().addCallback(this);
        root.addView(mView, new FrameLayout.LayoutParams(-1, -1));
        View banner = new View(this);
        banner.setBackgroundColor(0xFFC02020);
        root.addView(banner, new FrameLayout.LayoutParams(-1, 60, Gravity.TOP));
        setContentView(root);
        // An ImageReader's Surface cannot be drawn into elsewhere, and reads as not valid. A
        // SurfaceTexture's can be decoded into.
        android.media.ImageReader reader = android.media.ImageReader.newInstance(
                64, 64, android.graphics.PixelFormat.RGBA_8888, 2);
        log("ImageReader Surface valid=" + throughParcel(reader.getSurface()));
        log("SurfaceTexture Surface valid="
                + throughParcel(new Surface(new android.graphics.SurfaceTexture(0))));
        bind();
        mHandler.postDelayed(this::look, 100);
    }

    private static boolean throughParcel(Surface s) {
        Parcel p = Parcel.obtain();
        s.writeToParcel(p, 0);
        p.setDataPosition(0);
        Surface read = Surface.CREATOR.createFromParcel(p);
        boolean valid = read.isValid();
        read.release();
        p.recycle();
        return valid;
    }

    private void bind() {
        log("bind " + bindService(new Intent(this, Gpu.class), this, BIND_AUTO_CREATE));
    }

    // As Chromium binds its GPU process: told on a thread of its own, which the main thread
    // waits for.
    private void bindByHandler() {
        mBoundByHandler = true;
        android.os.HandlerThread t = new android.os.HandlerThread("launcher");
        t.start();
        java.util.concurrent.CountDownLatch told = new java.util.concurrent.CountDownLatch(1);
        ServiceConnection c = new ServiceConnection() {
            @Override public void onServiceConnected(ComponentName n, IBinder b) {
                log("told on " + Thread.currentThread().getName());
                told.countDown();
            }
            @Override public void onServiceDisconnected(ComponentName n) {}
        };
        try {
            boolean bound = (Boolean) android.content.Context.class.getDeclaredMethod(
                    "bindServiceAsUser", Intent.class, ServiceConnection.class, int.class,
                    Handler.class, android.os.UserHandle.class).invoke(getBaseContext(),
                    new Intent(this, Gpu.class), c, BIND_AUTO_CREATE,
                    new Handler(t.getLooper()), android.os.Process.myUserHandle());
            log("bound by handler=" + bound + " while main waited="
                    + told.await(5, java.util.concurrent.TimeUnit.SECONDS));
            unbindService(c);
        } catch (Exception e) {
            log("bound by handler: " + e + " " + e.getCause());
        }
        t.quitSafely();
    }

    private void passOn(IBinder gpu) {
        bindService(new Intent(this, Page.class), new ServiceConnection() {
            @Override public void onServiceConnected(ComponentName n, IBinder page) {
                new Thread(() -> passOn(gpu, page)).start();
            }
            @Override public void onServiceDisconnected(ComponentName n) {
                unbindService(this);
            }
        }, BIND_AUTO_CREATE);
    }

    private static void passOn(IBinder gpu, IBinder page) {
        Parcel data = Parcel.obtain(), reply = Parcel.obtain();
        try {
            page.transact(WHO, Parcel.obtain(), reply, 0);
            int pid = reply.readInt();
            data.writeInt(pid);
            data.writeStrongBinder(page);
            reply.setDataSize(0);
            gpu.transact(PASS, data, reply, 0);
            log("passed on: same object back=" + (reply.readStrongBinder() == page)
                    + " another process=" + (pid != android.os.Process.myPid()));
            page.transact(CRASH, Parcel.obtain(), null, IBinder.FLAG_ONEWAY);
        } catch (Exception e) {
            log("passed on: " + e);
        }
    }

    private void look() {
        if (new File(System.getenv("A4L_STEPS"), "" + mStep).exists()) step(mStep++);
        mHandler.postDelayed(this::look, 100);
    }

    private void step(int n) {
        log("step " + n);
        if (n == 1) {
            ViewGroup.LayoutParams lp = mView.getLayoutParams();
            lp.height = ((View) mView.getParent()).getHeight() / 2;
            mView.setLayoutParams(lp);
        } else if (n == 2) {
            mColor = BLUE;
            call(CRASH);
        } else if (n == 3) {
            mView.setVisibility(View.GONE);
        } else if (n == 4) {
            mColor = YELLOW;
            mView.setVisibility(View.VISIBLE);
        }
    }

    private void call(int code) {
        if (mGpu == null) return;
        Parcel data = Parcel.obtain(), reply = Parcel.obtain();
        try {
            if (code == DRAW) {
                data.writeInt(mColor);
                mView.getHolder().getSurface().writeToParcel(data, 0);
            }
            mGpu.transact(code, data, reply, code == CRASH ? IBinder.FLAG_ONEWAY : 0);
            if (code == DRAW) log("sent, drawing=" + reply.readInt());
        } catch (Exception e) {
            log("call " + code + ": " + e);
        } finally {
            data.recycle();
            reply.recycle();
        }
    }

    @Override public void surfaceCreated(SurfaceHolder h) {
        log("surfaceCreated");
        mHaveSurface = true;
        call(DRAW);
    }
    @Override public void surfaceChanged(SurfaceHolder h, int format, int w, int ht) {
        log("surfaceChanged " + w + "x" + ht);
        // What an app reads that gets the holder later.
        Rect f = h.getSurfaceFrame();
        log("surface frame " + (f.left == 0 && f.top == 0 && f.right == w && f.bottom == ht));
    }
    @Override public void surfaceDestroyed(SurfaceHolder h) {
        mHaveSurface = false;
        long t = SystemClock.uptimeMillis();
        call(STOP);  // as a browser: the main thread waits until nobody draws
        log("surfaceDestroyed, stopped in " + (SystemClock.uptimeMillis() - t) + " ms");
    }
    @Override public void onServiceConnected(ComponentName n, IBinder b) {
        log("connected");
        mGpu = b;
        if (!mBoundByHandler) {
            bindByHandler();
            passOn(b);
        }
        if (mHaveSurface) call(DRAW);
    }
    @Override public void onServiceDisconnected(ComponentName n) {
        log("disconnected");
        mGpu = null;
        unbindService(this);
        bind();
    }

    /** A third process. */
    public static class Page extends Service {
        private final Binder mBinder = new Binder() {
            @Override
            protected boolean onTransact(int code, Parcel data, Parcel reply, int flags) {
                if (code == CRASH) android.os.Process.killProcess(android.os.Process.myPid());
                if (code != WHO) return false;
                reply.writeInt(android.os.Process.myPid());
                return true;
            }
        };
        @Override public IBinder onBind(Intent i) {
            return mBinder;
        }
    }

    /** The drawing process. */
    public static class Gpu extends Service {
        static {
            System.loadLibrary("remotesurface");
        }
        static native boolean draw(Surface s, int color);
        static native void stop();
        static native void post();
        static native int tasks();
        static native boolean sandbox();
        static native long coreLimit();

        // A thread started under a filter that does not allow rseq(2).
        private static void sandboxed() {
            log("core limit=" + coreLimit());
            boolean on = sandbox();
            Thread t = new Thread(() -> log("thread under the filter=" + on + " ran"));
            t.start();
        }

        // A native task on a HandlerThread, and one on the main thread: run by their Loopers.
        private static void nativeTasks() {
            android.os.HandlerThread t = new android.os.HandlerThread("native tasks");
            t.start();
            new Handler(t.getLooper()).post(Gpu::post);
            for (int i = 0; i < 50 && tasks() < 1; i++) SystemClock.sleep(20);
            log("native task on a HandlerThread ran=" + tasks());
            new Handler(Looper.getMainLooper()).post(Gpu::post);
            for (int i = 0; i < 50 && tasks() < 2; i++) SystemClock.sleep(20);
            log("native tasks ran=" + tasks());
        }

        private static void passedOn(Parcel data, Parcel reply) {
            int pid = data.readInt();
            IBinder page = data.readStrongBinder();
            Parcel who = Parcel.obtain();
            try {
                page.linkToDeath(() -> {
                    String call = "answered";
                    try {
                        page.transact(WHO, Parcel.obtain(), Parcel.obtain(), 0);
                    } catch (android.os.RemoteException e) {
                        call = e.getClass().getSimpleName();
                    }
                    log("passed on: gone, alive=" + page.isBinderAlive() + " call=" + call);
                }, 0);
                boolean known = page.transact(WHO, Parcel.obtain(), who, 0);
                log("passed on: answered=" + known + " by its process=" + (who.readInt() == pid)
                        + " unknown code=" + page.transact(99, Parcel.obtain(), who, 0)
                        + " ping=" + page.pingBinder());
            } catch (android.os.RemoteException e) {
                log("passed on: " + e);
            }
            reply.writeStrongBinder(page);
        }

        private final Binder mBinder = new Binder() {
            @Override
            protected boolean onTransact(int code, Parcel data, Parcel reply, int flags) {
                if (code == PASS) {
                    passedOn(data, reply);
                } else if (code == DRAW) {
                    int color = data.readInt();
                    Surface s = Surface.CREATOR.createFromParcel(data);
                    log("pid " + android.os.Process.myPid() + " got " + s.isValid());
                    stop();
                    boolean ok = s.isValid() && draw(s, color);
                    if (reply != null) reply.writeInt(ok ? 1 : 0);
                } else if (code == STOP) {
                    stop();
                } else if (code == CRASH) {
                    android.os.Process.killProcess(android.os.Process.myPid());
                }
                return true;
            }
        };

        @Override public IBinder onBind(Intent i) {
            new Thread(Gpu::nativeTasks).start();
            new Thread(Gpu::sandboxed).start();
            return mBinder;
        }
    }
}
