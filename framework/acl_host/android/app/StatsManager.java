// SPDX-License-Identifier: Apache-2.0
// Provenance: clean-room android.app.StatsManager; public type surface from AOSP
// (API 33, Apache-2.0). No GPL-3.0 sources.
package android.app;

/**
 * The way to statsd, Android's metrics daemon. The real class is in the com.android.os.statsd
 * mainline module, which a4l does not have, and there is no statsd: every call answers as
 * Android's does when the daemon is not running. Play services asks for this manager without
 * looking for null, and handles the exception.
 */
public final class StatsManager {
    public StatsManager(android.content.Context context) {}

    public void addConfig(long configKey, byte[] config) throws StatsUnavailableException {
        throw unavailable();
    }

    public void removeConfig(long configKey) throws StatsUnavailableException {
        throw unavailable();
    }

    public void setBroadcastSubscriber(PendingIntent pendingIntent, long configKey,
            long subscriberId) throws StatsUnavailableException {
        throw unavailable();
    }

    public void setFetchReportsOperation(PendingIntent pendingIntent, long configKey)
            throws StatsUnavailableException {
        throw unavailable();
    }

    public long[] setActiveConfigsChangedOperation(PendingIntent pendingIntent)
            throws StatsUnavailableException {
        throw unavailable();
    }

    public byte[] getReports(long configKey) throws StatsUnavailableException {
        throw unavailable();
    }

    public byte[] getStatsMetadata() throws StatsUnavailableException {
        throw unavailable();
    }

    public long[] getRegisteredExperimentIds() throws StatsUnavailableException {
        throw unavailable();
    }

    private static StatsUnavailableException unavailable() {
        return new StatsUnavailableException("could not connect");
    }

    /** There is no statsd to ask. */
    public static class StatsUnavailableException extends android.util.AndroidException {
        public StatsUnavailableException(String reason) {
            super("Failed to connect to statsd: " + reason);
        }

        public StatsUnavailableException(String reason, Throwable e) {
            super("Failed to connect to statsd: " + reason, e);
        }
    }
}
