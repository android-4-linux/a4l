// SPDX-License-Identifier: Apache-2.0
// Provenance: clean-room android.net.TrafficStats; public static-method surface from AOSP
// android.jar (API 33) stubs (Apache-2.0). Device-total byte counters map to the Linux
// /proc/net/dev interface statistics (the real host counters, which is exactly what
// TrafficStats' "since device boot" totals mean); per-UID accounting and socket/thread
// tagging have no host equivalent, so they report UNSUPPORTED / no-op. Not on a4l's framework
// runtime boot classpath (it lives in the connectivity apex a4l doesn't load), so a shim is
// needed — e.g. Chromium's org.chromium.net.AndroidTrafficStats hard-references it and a
// NoClassDefFoundError there aborts the process via chromium's JNI CheckException. No GPL-3.0 sources.
package android.net;

import java.io.BufferedReader;
import java.io.FileReader;

public class TrafficStats {
    /** Returned when a value is unavailable (e.g. per-UID stats on the host). */
    public static final int UNSUPPORTED = -1;

    private static final ThreadLocal<Integer> sThreadTag = new ThreadLocal<>();
    private static final ThreadLocal<Integer> sThreadUid = new ThreadLocal<>();

    public TrafficStats() {}

    // Sum column `col` (0-based within a /proc/net/dev data row: 0=rx_bytes, 8=tx_bytes) across
    // every non-loopback interface. Returns UNSUPPORTED if the file can't be read.
    private static long sumProcNetDev(int col) {
        return sumProcNetDev(col, null);
    }

    // The same for the one interface `only`, where it is not null.
    private static long sumProcNetDev(int col, String only) {
        try (BufferedReader r = new BufferedReader(new FileReader("/proc/net/dev"))) {
            long total = 0;
            String line;
            while ((line = r.readLine()) != null) {
                int colon = line.indexOf(':');
                if (colon < 0) continue;                 // header rows have no ':'
                String iface = line.substring(0, colon).trim();
                // Loopback is left out, as the framework does.
                if (only != null ? !iface.equals(only) : iface.equals("lo")) continue;
                String[] f = line.substring(colon + 1).trim().split("\\s+");
                if (col < f.length) total += Long.parseLong(f[col]);
            }
            return total;
        } catch (Throwable t) {
            return UNSUPPORTED;
        }
    }

    public static long getTotalRxBytes() { return sumProcNetDev(0); }   // rx_bytes
    public static long getTotalTxBytes() { return sumProcNetDev(8); }   // tx_bytes
    public static long getTotalRxPackets() { return sumProcNetDev(1); }
    public static long getTotalTxPackets() { return sumProcNetDev(9); }

    public static long getMobileRxBytes() { return getTotalRxBytes(); }
    public static long getMobileTxBytes() { return getTotalTxBytes(); }
    public static long getMobileRxPackets() { return getTotalRxPackets(); }
    public static long getMobileTxPackets() { return getTotalTxPackets(); }
    public static long getMobileTcpRxPackets() { return UNSUPPORTED; }
    public static long getMobileTcpTxPackets() { return UNSUPPORTED; }

    public static long getRxBytes(String iface) { return sumProcNetDev(0, iface); }
    public static long getTxBytes(String iface) { return sumProcNetDev(8, iface); }
    public static long getRxPackets(String iface) { return sumProcNetDev(1, iface); }
    public static long getTxPackets(String iface) { return sumProcNetDev(9, iface); }

    public static long getLoopbackRxBytes() { return getRxBytes("lo"); }
    public static long getLoopbackTxBytes() { return getTxBytes("lo"); }
    public static long getLoopbackRxPackets() { return getRxPackets("lo"); }
    public static long getLoopbackTxPackets() { return getTxPackets("lo"); }

    // Per-UID accounting is a kernel xt_qtaguid / eBPF feature Android provides; the host has no
    // per-app split, so report unavailable (callers fall back gracefully).
    public static long getUidRxBytes(int uid) { return UNSUPPORTED; }
    public static long getUidTxBytes(int uid) { return UNSUPPORTED; }
    public static long getUidRxPackets(int uid) { return UNSUPPORTED; }
    public static long getUidTxPackets(int uid) { return UNSUPPORTED; }

    // Deprecated, and UNSUPPORTED on Android too. An app still links them: Google Drive did not
    // get through its start without.
    public static long getUidTcpRxBytes(int uid) { return UNSUPPORTED; }
    public static long getUidTcpTxBytes(int uid) { return UNSUPPORTED; }
    public static long getUidUdpRxBytes(int uid) { return UNSUPPORTED; }
    public static long getUidUdpTxBytes(int uid) { return UNSUPPORTED; }
    public static long getUidTcpRxSegments(int uid) { return UNSUPPORTED; }
    public static long getUidTcpTxSegments(int uid) { return UNSUPPORTED; }
    public static long getUidUdpRxPackets(int uid) { return UNSUPPORTED; }
    public static long getUidUdpTxPackets(int uid) { return UNSUPPORTED; }

    // Socket/thread tagging drives Android's per-tag data accounting; no host equivalent, so the
    // tag/uid are just tracked per-thread for get/set parity and sockets are left untouched.
    public static void setThreadStatsTag(int tag) { sThreadTag.set(tag); }
    public static int getThreadStatsTag() { Integer t = sThreadTag.get(); return t != null ? t : -1; }
    public static void clearThreadStatsTag() { sThreadTag.remove(); }
    public static void setThreadStatsUid(int uid) { sThreadUid.set(uid); }
    public static int getThreadStatsUid() { Integer u = sThreadUid.get(); return u != null ? u : -1; }
    public static void clearThreadStatsUid() { sThreadUid.remove(); }

    public static void tagSocket(java.net.Socket socket) {}
    public static void untagSocket(java.net.Socket socket) {}
    public static void tagDatagramSocket(java.net.DatagramSocket socket) {}
    public static void untagDatagramSocket(java.net.DatagramSocket socket) {}
    public static void tagFileDescriptor(java.io.FileDescriptor fd) {}
    public static void untagFileDescriptor(java.io.FileDescriptor fd) {}
    public static void incrementOperationCount(int operationCount) {}
    public static void incrementOperationCount(int tag, int operationCount) {}

    public static int getAndSetThreadStatsTag(int tag) {
        final int had = getThreadStatsTag();
        setThreadStatsTag(tag);
        return had;
    }
}
