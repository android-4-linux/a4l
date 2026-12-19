// SPDX-License-Identifier: Apache-2.0
// Provenance: clean-room android.net.InetAddresses; public method surface from AOSP
// android.jar (API 33) stubs (Apache-2.0). No GPL-3.0 sources.
package android.net;

/** Numeric IP addresses in text, without a DNS lookup. The parser is libcore's. */
public class InetAddresses {
    private InetAddresses() {}

    public static boolean isNumericAddress(String address) {
        return libcore.net.InetAddressUtils.isNumericAddress(address);
    }

    /** @throws IllegalArgumentException where {@code address} is not a numeric address */
    public static java.net.InetAddress parseNumericAddress(String address) {
        return libcore.net.InetAddressUtils.parseNumericAddress(address);
    }
}
