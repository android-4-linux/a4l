// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture; the name and retention Android documents for
// dalvik.annotation.optimization.CriticalNative. No GPL-3.0 sources.
//
// For javac only, since android.jar has no such class: ART goes by the name in the dex.
package dalvik.annotation.optimization;

import java.lang.annotation.ElementType;
import java.lang.annotation.Retention;
import java.lang.annotation.RetentionPolicy;
import java.lang.annotation.Target;

@Retention(RetentionPolicy.CLASS)
@Target(ElementType.METHOD)
public @interface CriticalNative {}
