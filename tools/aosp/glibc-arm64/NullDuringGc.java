// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test. No GPL-3.0 sources.

/** Reads a reference field of a null object while the collector marks: each read must throw. */
public final class NullDuringGc {
    static final class Node { Object next; Object pad; }
    static volatile boolean sStop;
    static Object[] sKeep = new Object[200_000];

    // Not a leaf, so its entry probes the stack and leaves a stack address in ip0.
    static Node find(int i) { return i < 0 ? make(i) : null; }
    static Node make(int i) { final Node n = new Node(); n.pad = String.valueOf(i); return n; }
    static Object read(int i) { return find(i).next; }

    public static void main(String[] args) throws Exception {
        for (int i = 0; i < sKeep.length; i++) sKeep[i] = new Node();
        final Thread gc = new Thread(() -> { while (!sStop) Runtime.getRuntime().gc(); });
        gc.start();
        final long end = System.nanoTime() + Long.parseLong(args.length > 0 ? args[0] : "10") * 1_000_000_000L;
        long thrown = 0;
        while (System.nanoTime() < end) {
            for (int i = 0; i < 1000; i++) {
                try {
                    read(i);
                    System.out.println("a read of null returned");
                    System.exit(1);
                } catch (NullPointerException e) {
                    thrown++;
                }
            }
        }
        sStop = true;
        gc.join();
        System.out.println("OK " + thrown + " reads threw");
    }
}
