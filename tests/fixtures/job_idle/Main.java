// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture for tests/integration/run_job_idle_test.py.
// Compiled against AOSP android.jar stubs (Apache-2.0). No GPL-3.0 sources.
//
// An app that schedules one job as it starts, due in JOB_IN_MS, and does nothing else. With
// JOB_RETRY_MS the job fails, to be tried again after that time.
package com.acl.jobidle;

import android.app.Application;
import android.app.job.JobInfo;
import android.app.job.JobParameters;
import android.app.job.JobScheduler;
import android.app.job.JobService;
import android.content.ComponentName;

public class Main extends Application {
    static final String RETRY = System.getenv("JOB_RETRY_MS");

    @Override public void onCreate() {
        super.onCreate();
        JobInfo.Builder job = new JobInfo.Builder(1, new ComponentName(this, Later.class))
                .setMinimumLatency(Long.parseLong(System.getenv("JOB_IN_MS")));
        if (RETRY != null)
            job.setBackoffCriteria(Long.parseLong(RETRY), JobInfo.BACKOFF_POLICY_LINEAR);
        getSystemService(JobScheduler.class).schedule(job.build());
    }

    public static class Later extends JobService {
        @Override public boolean onStartJob(JobParameters p) {
            if (RETRY == null) return false;
            jobFinished(p, true);
            return true;
        }

        @Override public boolean onStopJob(JobParameters p) { return false; }
    }
}
