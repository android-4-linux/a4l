// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture; Android SDK docs (java.lang.System, java.io.File,
// java.util.zip.ZipInputStream). No GPL-3.0 sources.
//
// Reads a zip as Nordic's DFU library does: each name is made a canonical path, and that less
// its first character is taken for the name again. It is on Android, where an app's directory
// is /.
package com.acl.userdir;

import java.io.ByteArrayInputStream;
import java.io.ByteArrayOutputStream;
import java.io.File;
import java.util.zip.ZipEntry;
import java.util.zip.ZipInputStream;
import java.util.zip.ZipOutputStream;

public class Main {
    public static void main(String[] args) throws Exception {
        System.out.println("USERDIR: " + System.getProperty("user.dir") + " "
                + new File("a/b").getAbsolutePath() + " " + new File(".").getCanonicalPath());
        ByteArrayOutputStream bytes = new ByteArrayOutputStream();
        ZipOutputStream out = new ZipOutputStream(bytes);
        for (String name : new String[] {"manifest.json", "app/image.bin"}) {
            out.putNextEntry(new ZipEntry(name));
            out.write(name.getBytes("UTF-8"));
            out.closeEntry();
        }
        out.close();
        ZipInputStream in = new ZipInputStream(new ByteArrayInputStream(bytes.toByteArray()));
        StringBuilder names = new StringBuilder();
        for (ZipEntry e; (e = in.getNextEntry()) != null; ) {
            names.append(' ').append(new File(e.getName()).getCanonicalPath().substring(1));
        }
        System.out.println("USERDIR: names" + names);
    }
}
