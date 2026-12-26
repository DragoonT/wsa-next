/*
 * Copyright 2026 Marek Wesołowski - wesmar
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */
package org.wsanext.registration;

import android.app.job.JobInfo;
import android.app.job.JobParameters;
import android.app.job.JobScheduler;
import android.app.job.JobService;
import android.content.ComponentName;
import android.content.Context;

/**
 * The refresh of Google Play after an update of the image (Registration.refreshAfterUpdate). A job
 * and not the boot broadcast itself: Android starts it when the Internet connection is there, gives
 * it minutes instead of seconds, tries again later when Google did not answer, and still has it
 * after a restart.
 */
public final class RefreshJob extends JobService {
    private static final int ID = 1;

    static void schedule(Context context) {
        final JobScheduler scheduler = context.getSystemService(JobScheduler.class);
        if (scheduler.getPendingJob(ID) != null) return;  // waiting or running: a new one would stop it
        scheduler.schedule(new JobInfo.Builder(ID, new ComponentName(context, RefreshJob.class))
                .setRequiredNetworkType(JobInfo.NETWORK_TYPE_ANY)
                .setExpedited(true)
                .setPersisted(true)
                .build());
    }

    @Override
    public boolean onStartJob(JobParameters params) {
        new Thread(() -> jobFinished(params, !Registration.refresh(this)), "WsaNextRefresh").start();
        return true;
    }

    @Override
    public boolean onStopJob(JobParameters params) {
        return true;  // the connection went away in the middle of it: again later
    }
}
