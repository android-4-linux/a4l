// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture; android.net.LocalSocket and LocalServerSocket as the
// Android SDK documents them. No GPL-3.0 sources.
//
// For the local-socket test. Logs "LOCAL: <name> ok" or "LOCAL: <name> FAIL <what>" for each
// step, then "LOCAL: done".
package com.acl.localsocket;

import android.app.Activity;
import android.net.LocalServerSocket;
import android.net.LocalSocket;
import android.net.LocalSocketAddress;
import android.os.Bundle;
import android.util.Log;
import java.io.File;
import java.io.FileDescriptor;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.util.Arrays;

public class Main extends Activity {
    interface Step { String run() throws Exception; }

    static void step(String name, Step s) {
        String bad;
        try {
            bad = s.run();
        } catch (Throwable t) {
            bad = t.toString();
        }
        Log.i("acl", "LOCAL: " + name + (bad == null ? " ok" : " FAIL " + bad));
    }

    static LocalSocket connect(LocalSocketAddress a) throws IOException {
        final LocalSocket s = new LocalSocket();
        s.connect(a);
        return s;
    }

    static LocalSocketAddress named(String name) {
        return new LocalSocketAddress(name);  // the abstract namespace
    }

    // Everything `in` gives until its end.
    static byte[] drain(InputStream in, int most) throws IOException {
        final byte[] all = new byte[most];
        int n = 0;
        for (int r; n < most && (r = in.read(all, n, most - n)) > 0;) n += r;
        return Arrays.copyOf(all, n);
    }

    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        final File dir = getFilesDir();
        final int me = android.os.Process.myUid(), pid = android.os.Process.myPid();
        new Thread(() -> {
            steps(dir, me, pid);
            Log.i("acl", "LOCAL: done");
        }).start();
    }

    static void steps(File dir, int me, int pid) {
        step("echo", () -> {
            final LocalServerSocket server = new LocalServerSocket("a4l-test");
            final byte[] sent = new byte[300000];  // more than one read or socket buffer
            for (int i = 0; i < sent.length; i++) sent[i] = (byte) (i * 31);
            final Thread t = new Thread(() -> {
                try (LocalSocket c = connect(named("a4l-test"))) {
                    final OutputStream out = c.getOutputStream();
                    out.write(200);  // one byte, not negative when it is read
                    out.write(sent, 0, sent.length);
                } catch (IOException e) {
                    Log.i("acl", "LOCAL: client " + e);
                }
            });
            t.start();
            try (LocalSocket s = server.accept()) {
                final InputStream in = s.getInputStream();
                final int first = in.read();
                final byte[] got = drain(in, sent.length + 1);
                if (first != 200) return "first byte " + first;
                if (!Arrays.equals(got, sent)) return got.length + " bytes, or not the same";
                if (in.read() != -1) return "no end of stream";
                return null;
            } finally {
                t.join();
                server.close();
            }
        });
        step("taken", () -> {
            final LocalServerSocket one = new LocalServerSocket("a4l-taken");
            try {
                new LocalServerSocket("a4l-taken").close();
                return "a second server had the name";
            } catch (IOException e) {
                // The first still has it.
                connect(named("a4l-taken")).close();
                return null;
            } finally {
                one.close();
            }
        });
        step("free", () -> {
            // Closed, the name is nobody's: refused, and another server can have it.
            try {
                connect(named("a4l-taken")).close();
                return "connected to a closed server";
            } catch (IOException e) { }
            new LocalServerSocket("a4l-taken").close();
            return null;
        });
        step("absent", () -> {
            try {
                connect(named("a4l-nobody")).close();
                return "connected";
            } catch (IOException e) {
                return null;
            }
        });
        step("name", () -> {
            final char[] many = new char[300];
            Arrays.fill(many, '/');
            final LocalServerSocket server = new LocalServerSocket(new String(many) + "é");
            connect(named(new String(many) + "é")).close();
            server.close();
            return null;
        });
        step("file", () -> {
            // A path longer than a socket address holds.
            final char[] many = new char[150];
            Arrays.fill(many, 'd');
            final File deep = new File(dir, new String(many));
            if (!deep.mkdirs()) return "mkdirs";
            final LocalSocketAddress a = new LocalSocketAddress(
                    new File(deep, "s").getPath(), LocalSocketAddress.Namespace.FILESYSTEM);
            final LocalSocket bound = new LocalSocket();
            bound.bind(a);
            final LocalServerSocket server = new LocalServerSocket(bound.getFileDescriptor());
            if (!new File(deep, "s").exists()) return "no file";
            connect(a).close();
            server.close();
            return null;
        });
        step("reserved", () -> {
            try {
                connect(new LocalSocketAddress("zygote",
                        LocalSocketAddress.Namespace.RESERVED)).close();
                return "connected";
            } catch (IOException e) {
                return null;
            }
        });
        step("descriptor", () -> {
            final File f = new File(dir, "passed");
            try (FileOutputStream o = new FileOutputStream(f)) { o.write("passed on".getBytes()); }
            final LocalServerSocket server = new LocalServerSocket("a4l-fd");
            final LocalSocket c = connect(named("a4l-fd")), s = server.accept();
            try (FileInputStream in = new FileInputStream(f)) {
                c.setFileDescriptorsForSend(new FileDescriptor[] {in.getFD()});
                c.getOutputStream().write(1);
                c.setFileDescriptorsForSend(null);
                if (s.getInputStream().read() != 1) return "the byte";
                final FileDescriptor[] got = s.getAncillaryFileDescriptors();
                if (got == null || got.length != 1) return "descriptors "
                        + (got == null ? "none" : got.length);
                try (FileInputStream passed = new FileInputStream(got[0])) {
                    final String text = new String(drain(passed, 64));
                    if (!text.equals("passed on")) return "read '" + text + "'";
                }
                return s.getAncillaryFileDescriptors() == null ? null : "given twice";
            } finally {
                c.close();
                s.close();
                server.close();
            }
        });
        step("peer", () -> {
            final LocalServerSocket server = new LocalServerSocket("a4l-peer");
            final LocalSocket c = connect(named("a4l-peer")), s = server.accept();
            final android.net.Credentials p = s.getPeerCredentials();
            c.close();
            s.close();
            server.close();
            return p.getUid() == me && p.getPid() == pid ? null
                    : "uid " + p.getUid() + " pid " + p.getPid() + ", not " + me + " " + pid;
        });
        step("bounds", () -> {
            final LocalServerSocket server = new LocalServerSocket("a4l-bounds");
            final LocalSocket c = connect(named("a4l-bounds"));
            try {
                c.getOutputStream().write(new byte[4], 2, Integer.MAX_VALUE);
                return "a range outside the array was written";
            } catch (ArrayIndexOutOfBoundsException e) {
                return null;
            } finally {
                c.close();
                server.close();
            }
        });
    }
}
