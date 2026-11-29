// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture. No GPL-3.0 sources.
package com.acl.aot;

// A static main whose methods the test lists in the APK's baseline profile, so that run-apk.sh
// compiles them ahead of time (ACL_AOT) and ART runs them compiled.
public class Main {
    static int fib(int n) {
        return n < 2 ? n : fib(n - 1) + fib(n - 2);
    }

    public static void main(String[] args) {
        System.out.println("AOT: fib " + fib(20));
    }
}
