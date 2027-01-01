// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test. No GPL-3.0 sources.

/** Reads a reference field of a null object while the collector marks: each read must throw. */
public final class NullDuringGc {
    static final class Node { Object next; Object pad; }
    static volatile boolean sStop;
    static volatile Object sRead;  // or the compiler drops the read and keeps a null check
    static Object[] sKeep = new Object[200_000];

    // Found through one of several classes, so that the compiler does not inline it. It is not a
    // leaf: its entry probes the stack, which leaves a stack address in ip0.
    abstract static class Finder { abstract Node find(int i); }
    static class One extends Finder { Node find(int i) { return i < 0 ? make(i) : null; } }
    static class Two extends Finder { Node find(int i) { return i < -1 ? make(-i) : null; } }
    static class Three extends Finder { Node find(int i) { return i < -2 ? make(i * 2) : null; } }
    static final Finder[] FINDERS = {new One(), new Two(), new Three()};
    static Node make(int i) { final Node n = new Node(); n.pad = String.valueOf(i); return n; }
    static Object read(int i) { return FINDERS[i % 3].find(i).next; }

    public static void main(String[] args) throws Exception {
        for (int i = 0; i < sKeep.length; i++) sKeep[i] = new Node();
        final Thread gc = new Thread(() -> { while (!sStop) Runtime.getRuntime().gc(); });
        gc.start();
        final long end = System.nanoTime() + Long.parseLong(args.length > 0 ? args[0] : "10") * 1_000_000_000L;
        long thrown = 0;
        while (System.nanoTime() < end) {
            for (int i = 0; i < 1000; i++) {
                try {
                    sRead = read(i);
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
