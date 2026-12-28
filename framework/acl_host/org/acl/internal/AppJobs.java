// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l code; android.app.job.IJobService, IJobCallback and
// JobParameters as AOSP's frameworks/base declares them (Apache-2.0), and JobScheduler,
// JobInfo and JobService as the Android SDK documents them. No GPL-3.0 sources.
package org.acl.internal;

import android.app.job.IJobCallback;
import android.app.job.IJobService;
import android.app.job.JobInfo;
import android.app.job.JobParameters;
import android.app.job.JobScheduler;
import android.app.job.JobWorkItem;
import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.content.ServiceConnection;
import android.os.IBinder;

import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.Map;
import java.util.concurrent.ScheduledFuture;
import java.util.concurrent.ScheduledThreadPoolExecutor;
import java.util.concurrent.TimeUnit;

/**
 * The app's jobs. a4l answered JobScheduler.schedule with success and dropped the job, so no
 * JobService was ever called: an app store queues an install as a job, and the install never
 * began. Here a job runs while the app runs, in the app's own process: when it is due its
 * JobService is bound, onStartJob called, and jobFinished and onStopJob honoured.
 *
 * <p>What is kept of Android's rules: a job scheduled with an id that has one replaces it;
 * the minimum latency is waited for (an expedited job starts at once); a periodic job runs
 * late in its first period, not at once, and again each interval; a job that asks to be rescheduled runs again after its backoff; work
 * enqueued for a job is handed out by dequeueWork and the job ends when none is left;
 * a job with trigger content URIs waits for a change to one of them, and is told which.
 * What is not: network, charging, idle and storage constraints count as met; nothing limits
 * how long a job runs; a persisted job is not kept for the next start of the app. A job due
 * after the app has ended does not run (Android would start the app for it).
 */
final class AppJobs {
    private AppJobs() {}

    private static final String TAG = "acl.job";
    // JobInfo.MAX_BACKOFF_DELAY_MILLIS: five hours.
    private static final long MAX_BACKOFF_MS = 5L * 60 * 60 * 1000;

    /** One job. Fields are guarded by AppJobs.class. */
    private static final class Job {
        JobInfo info;
        final ArrayDeque<JobWorkItem> work = new ArrayDeque<>();    // not yet handed out
        final List<JobWorkItem> handedOut = new ArrayList<>();      // dequeued, not completed
        boolean hasWork;            // was enqueued with work: ends when none is left
        int nextWorkId = 1;
        int failures;               // runs that asked to be rescheduled, for the backoff
        ScheduledFuture<?> future;  // while waiting
        long dueAt;                 // while waiting: when it runs, by SystemClock.uptimeMillis
        Run run;                    // while running
        Trigger trigger;            // while waiting for a change to content

        Job(JobInfo info) { this.info = info; }
    }

    // What Android does where the job names no delay, and the least it takes (JobStatus).
    private static final long TRIGGER_UPDATE_MS = 10_000, TRIGGER_UPDATE_MIN_MS = 500;
    private static final long TRIGGER_MAX_MS = 120_000, TRIGGER_MAX_MIN_MS = 1000;
    // ContentObserverController.MAX_URIS_REPORTED.
    private static final int TRIGGER_URIS = 50;

    /**
     * The wait of a job with trigger content URIs. The job runs once a change has come and
     * no other has for the update delay, or the max delay after the first. It is not run
     * without one: such a job schedules itself again to wait for the next change, and one
     * run at once did so without end (the blocked-numbers job of Google Messages kept a
     * processor core busy).
     */
    private static final class Trigger extends android.database.ContentObserver {
        final Context ctx;
        final Job job;
        final long notBefore;   // the job's minimum latency, by SystemClock.uptimeMillis
        long firstAt;           // of the first change; 0 for none yet
        final java.util.LinkedHashSet<android.net.Uri> uris = new java.util.LinkedHashSet<>();
        final java.util.LinkedHashSet<String> authorities = new java.util.LinkedHashSet<>();

        Trigger(Context ctx, Job job, long notBefore) {
            super(new android.os.Handler(android.os.Looper.getMainLooper()));
            this.ctx = ctx;
            this.job = job;
            this.notBefore = notBefore;
        }

        void listen() {
            for (JobInfo.TriggerContentUri u : job.info.getTriggerContentUris()) {
                ctx.getContentResolver().registerContentObserver(u.getUri(),
                        (u.getFlags() & JobInfo.TriggerContentUri.FLAG_NOTIFY_FOR_DESCENDANTS) != 0,
                        this);
            }
            // Canceled or replaced while it registered: nobody is left to do this.
            final boolean over;
            synchronized (AppJobs.class) {
                over = job.trigger != this;
            }
            if (over) ignore();
        }

        void ignore() {
            ctx.getContentResolver().unregisterContentObserver(this);
        }

        @Override public void onChange(boolean self, android.net.Uri uri) {
            synchronized (AppJobs.class) {
                if (job.trigger != this || job.run != null) return;
                final long now = android.os.SystemClock.uptimeMillis();
                if (uri != null) {
                    if (uris.size() < TRIGGER_URIS) uris.add(uri);
                    if (uri.getAuthority() != null) authorities.add(uri.getAuthority());
                }
                if (firstAt == 0) firstAt = now;
                final JobInfo info = job.info;
                final long update = info.getTriggerContentUpdateDelay() < 0 ? TRIGGER_UPDATE_MS
                        : Math.max(info.getTriggerContentUpdateDelay(), TRIGGER_UPDATE_MIN_MS);
                final long max = info.getTriggerContentMaxDelay() < 0 ? TRIGGER_MAX_MS
                        : Math.max(info.getTriggerContentMaxDelay(), TRIGGER_MAX_MIN_MS);
                job.dueAt = Math.max(Math.min(now + update, firstAt + max), notBefore);
                if (job.future != null) job.future.cancel(false);
                job.future = timer().schedule(() -> begin(ctx, job),
                        Math.max(0, job.dueAt - now), TimeUnit.MILLISECONDS);
            }
        }
    }

    /** One run of a job: its connection to the JobService and the callback handed to it. */
    private static final class Run extends IJobCallback.Stub implements ServiceConnection {
        final Context ctx;
        final Job job;
        final int id;
        final Trigger trigger;  // the change it runs for, or null
        IJobService service;
        JobParameters params;
        boolean bound;
        boolean stopping;   // stopJob sent: the answer ends the run
        boolean done;

        Run(Context ctx, Job job) {
            this.ctx = ctx;
            this.job = job;
            this.id = job.info.getId();
            this.trigger = job.trigger;
        }

        @Override public void onServiceConnected(ComponentName name, IBinder binder) {
            final JobInfo info;
            synchronized (AppJobs.class) {
                if (done) return;
                service = IJobService.Stub.asInterface(binder);
                info = job.info;
                params = new JobParameters(this, id, info.getExtras(),
                        info.getTransientExtras(), info.getClipData(), info.getClipGrantFlags(),
                        false /* overrideDeadlineExpired */, info.isExpedited(),
                        trigger != null && !trigger.uris.isEmpty()
                                ? trigger.uris.toArray(new android.net.Uri[0]) : null,
                        trigger != null && !trigger.authorities.isEmpty()
                                ? trigger.authorities.toArray(new String[0]) : null,
                        network(ctx, info));
            }
            android.util.Log.i(TAG, "start job " + id + " " + info.getService().getClassName());
            try {
                service.startJob(params);
            } catch (Throwable t) {
                android.util.Log.w(TAG, "job " + id + ": startJob failed: " + t);
                finish(this, false);
            }
        }

        // Not a JobService: its onBind gave nothing to call.
        @Override public void onNullBinding(ComponentName name) {
            android.util.Log.w(TAG, "job " + id + ": " + name + " is not a JobService");
            finish(this, false);
        }

        // The service's process died or the service was destroyed under the job.
        @Override public void onServiceDisconnected(ComponentName name) {
            finish(this, true);
        }

        @Override public void acknowledgeStartMessage(int jobId, boolean ongoing) {
            // onStartJob returned false: the job did all its work in the call.
            if (!ongoing) finish(this, false);
        }

        @Override public void acknowledgeStopMessage(int jobId, boolean reschedule) {
            finish(this, reschedule);
        }

        @Override public void jobFinished(int jobId, boolean reschedule) {
            finish(this, reschedule);
        }

        @Override public JobWorkItem dequeueWork(int jobId) {
            final JobWorkItem item;
            synchronized (AppJobs.class) {
                if (done) return null;
                item = job.work.poll();
                if (item != null) {
                    item.setWorkId(job.nextWorkId++);
                    item.bumpDeliveryCount();
                    job.handedOut.add(item);
                    return item;
                }
                if (!job.handedOut.isEmpty()) return null;
            }
            // Nothing queued and nothing handed out: as on Android, the job is over.
            finish(this, false);
            return null;
        }

        @Override public boolean completeWork(int jobId, int workId) {
            synchronized (AppJobs.class) {
                for (int i = 0; i < job.handedOut.size(); i++) {
                    if (job.handedOut.get(i).getWorkId() == workId) {
                        job.handedOut.remove(i);
                        return true;
                    }
                }
            }
            return false;
        }
    }

    // JobParameters.getNetwork: the network a job that asked for one is to use, which is
    // the host's; null for a job that asked for none, as on Android.
    private static android.net.Network network(Context ctx, JobInfo info) {
        if (info.getRequiredNetwork() == null) return null;
        try {
            final android.net.ConnectivityManager cm =
                    ctx.getSystemService(android.net.ConnectivityManager.class);
            return cm != null ? cm.getActiveNetwork() : null;
        } catch (Throwable t) {
            return null;
        }
    }

    private static final Map<Integer, Job> sJobs = new HashMap<>();
    private static ScheduledThreadPoolExecutor sTimer;

    private static synchronized ScheduledThreadPoolExecutor timer() {
        if (sTimer == null) {
            sTimer = new ScheduledThreadPoolExecutor(1, r -> {
                final Thread t = new Thread(r, "a4l-jobs");
                t.setDaemon(true);
                return t;
            });
            sTimer.setRemoveOnCancelPolicy(true);
        }
        return sTimer;
    }

    /** JobScheduler.schedule and enqueue ({@code work} null for schedule). */
    static int schedule(Context ctx, JobInfo info, JobWorkItem work) {
        if (ctx == null || info == null || info.getService() == null)
            return JobScheduler.RESULT_FAILURE;
        final Intent service = new Intent().setComponent(info.getService());
        if (AppServices.resolve(ctx, service) == null) {
            // Android throws for a service the app does not declare; a4l had accepted
            // every job, so it says no without ending the caller.
            android.util.Log.w(TAG, "job " + info.getId() + ": no service " + info.getService());
            return JobScheduler.RESULT_FAILURE;
        }
        final Run old;
        final Trigger heard, trigger;
        final long delay;
        synchronized (AppJobs.class) {
            Job job = sJobs.get(info.getId());
            if (job != null && work != null) {
                // enqueue on a job that is there: the work joins it, running or not.
                job.info = info;
                job.hasWork = true;
                job.work.add(work);
                return JobScheduler.RESULT_SUCCESS;
            }
            old = job != null ? job.run : null;
            if (job != null && job.future != null) job.future.cancel(false);
            heard = job != null ? job.trigger : null;
            if (job != null) job.trigger = null;
            job = new Job(info);
            if (work != null) {
                job.hasWork = true;
                job.work.add(work);
            }
            sJobs.put(info.getId(), job);
            delay = firstDelay(info);
            if (triggered(info)) {
                trigger = new Trigger(ctx, job,
                        android.os.SystemClock.uptimeMillis() + delay);
                job.trigger = trigger;
                job.dueAt = Long.MAX_VALUE;
            } else {
                trigger = null;
                waitLocked(ctx, job, delay);
            }
        }
        if (heard != null) heard.ignore();
        if (trigger != null) trigger.listen();
        // A job replaced while it runs is stopped, as cancel stops it.
        if (old != null) stop(old);
        android.util.Log.i(TAG, "schedule job " + info.getId() + " "
                + info.getService().getClassName()
                + (trigger != null ? " when content changes" : " in " + delay + " ms")
                + (info.isPeriodic() ? ", every " + info.getIntervalMillis() + " ms" : ""));
        return JobScheduler.RESULT_SUCCESS;
    }

    private static boolean triggered(JobInfo info) {
        return info.getTriggerContentUris() != null && info.getTriggerContentUris().length > 0;
    }

    // A periodic job runs in the last "flex" of each period, the first one too. Where the
    // flex is the whole period (setPeriodic with one argument) Android may run it at any
    // time: here not in the first minute, which is the app's start, where an app that
    // schedules its jobs anew each start would do its background work every time.
    private static final long PERIODIC_GRACE_MS = 60_000;

    private static long firstDelay(JobInfo info) {
        if (info.isExpedited()) return 0;
        if (info.isPeriodic()) {
            return Math.max(PERIODIC_GRACE_MS,
                    Math.max(info.getIntervalMillis(), JobInfo.getMinPeriodMillis())
                            - Math.max(info.getFlexMillis(), JobInfo.getMinFlexMillis()));
        }
        return Math.max(0, info.getMinLatencyMillis());
    }

    private static void waitLocked(Context ctx, Job job, long delayMs) {
        job.run = null;
        job.dueAt = android.os.SystemClock.uptimeMillis() + delayMs;
        job.future = timer().schedule(() -> begin(ctx, job), delayMs, TimeUnit.MILLISECONDS);
    }

    private static void begin(Context ctx, Job job) {
        final Run run;
        synchronized (AppJobs.class) {
            if (sJobs.get(job.info.getId()) != job || job.run != null) return;
            job.future = null;
            run = new Run(ctx, job);
            job.run = run;
            job.trigger = null;
        }
        if (run.trigger != null) run.trigger.ignore();
        boolean bound = false;
        try {
            bound = AppServices.bind(ctx, new Intent().setComponent(job.info.getService()), run,
                    Context.BIND_AUTO_CREATE, null);
        } catch (Throwable t) {
            android.util.Log.w(TAG, "job " + run.id + ": bind failed: " + t);
        }
        synchronized (AppJobs.class) {
            run.bound = bound;
        }
        if (!bound) {
            android.util.Log.w(TAG, "job " + run.id + ": its service could not be bound");
            finish(run, false);
        }
    }

    /** The run is over. A periodic job, or one that asked for it, waits to run again. */
    private static void finish(Run run, boolean reschedule) {
        final boolean unbind;
        synchronized (AppJobs.class) {
            if (run.done) return;
            run.done = true;
            unbind = run.bound;
            final Job job = run.job;
            if (sJobs.get(run.id) == job && job.run == run) {
                final JobInfo info = job.info;
                // Work handed out and not completed is given again, as on Android.
                for (int i = job.handedOut.size() - 1; i >= 0; i--)
                    job.work.addFirst(job.handedOut.get(i));
                job.handedOut.clear();
                if (reschedule && !run.stopping) {
                    job.failures++;
                    job.trigger = run.trigger;  // told of the same change again
                    waitLocked(run.ctx, job, backoff(info, job.failures));
                } else if (info.isPeriodic() && !run.stopping) {
                    job.failures = 0;
                    waitLocked(run.ctx, job, Math.max(info.getIntervalMillis(),
                            JobInfo.getMinPeriodMillis()));
                } else if (job.hasWork && !job.work.isEmpty() && !run.stopping) {
                    waitLocked(run.ctx, job, 0);
                } else {
                    sJobs.remove(run.id);
                }
            }
        }
        android.util.Log.i(TAG, "job " + run.id + " finished"
                + (reschedule ? ", to run again" : ""));
        if (unbind) {
            try {
                AppServices.unbind(run);
            } catch (Throwable t) {
                android.util.Log.w(TAG, "job " + run.id + ": unbind failed: " + t);
            }
        }
    }

    private static long backoff(JobInfo info, int failures) {
        final long first = Math.max(info.getInitialBackoffMillis(),
                JobInfo.MIN_BACKOFF_MILLIS);
        final int n = Math.min(failures, 16);
        final long delay = info.getBackoffPolicy() == JobInfo.BACKOFF_POLICY_LINEAR
                ? first * n : first << (n - 1);
        return Math.min(delay > 0 ? delay : MAX_BACKOFF_MS, MAX_BACKOFF_MS);
    }

    /** Tells a running job to stop: onStopJob, whose answer ends the run. */
    private static void stop(Run run) {
        final IJobService service;
        final JobParameters params;
        synchronized (AppJobs.class) {
            if (run.done) return;
            run.stopping = true;
            service = run.service;
            params = run.params;
        }
        if (service == null) {
            // Not connected yet: nothing of the app's has run.
            finish(run, false);
            return;
        }
        try {
            service.stopJob(params);
        } catch (Throwable t) {
            android.util.Log.w(TAG, "job " + run.id + ": stopJob failed: " + t);
            finish(run, false);
        }
    }

    /** JobScheduler.cancel. */
    static void cancel(int id) {
        final Run run;
        final Trigger heard;
        synchronized (AppJobs.class) {
            final Job job = sJobs.remove(id);
            if (job == null) return;
            if (job.future != null) job.future.cancel(false);
            run = job.run;
            heard = job.trigger;
            job.trigger = null;
        }
        if (heard != null) heard.ignore();
        if (run != null) stop(run);
    }

    /** JobScheduler.cancelAll. */
    static void cancelAll() {
        final List<Integer> ids;
        synchronized (AppJobs.class) {
            ids = new ArrayList<>(sJobs.keySet());
        }
        for (int id : ids) cancel(id);
    }

    /** JobScheduler.getAllPendingJobs: every job scheduled and not finished, running ones too. */
    static synchronized List<JobInfo> pending() {
        final List<JobInfo> out = new ArrayList<>(sJobs.size());
        for (Job job : sJobs.values()) out.add(job.info);
        return out;
    }

    /** JobScheduler.getPendingJob. */
    static synchronized JobInfo pending(int id) {
        final Job job = sJobs.get(id);
        return job != null ? job.info : null;
    }

    // How far off a job may be due and still keep a background app from ending: a periodic
    // one, and one that is to run once.
    private static final long KEEPS_PERIODIC_MS = 5L * 60 * 1000;
    private static final long KEEPS_ONCE_MS = 60L * 60 * 1000;

    /**
     * Whether a job keeps a background app from ending: one that runs, has work enqueued or
     * is to be tried again (an install that backs off must not be dropped), or one due before
     * long. One due later does not: androidx.work schedules its work days ahead, and an app
     * that uses it would never end. It is lost with the app, as any job due after the app has
     * ended is, and the app schedules it again at its next start. Nor does one that waits for
     * content to change, until it has: that can be never.
     *
     * @param onlyRunning just the ones that run: for a process the broker no longer knows,
     *     beside which it starts another that has the same jobs
     */
    static synchronized boolean keep(boolean onlyRunning) {
        final long now = android.os.SystemClock.uptimeMillis();
        for (Job job : sJobs.values()) {
            if (job.run != null) return true;
            if (onlyRunning) continue;
            if (job.trigger != null && job.trigger.firstAt == 0) continue;
            if (job.failures > 0 || job.hasWork) return true;
            if (job.dueAt - now
                    <= (job.info.isPeriodic() ? KEEPS_PERIODIC_MS : KEEPS_ONCE_MS)) return true;
        }
        return false;
    }
}
