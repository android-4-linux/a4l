// SPDX-License-Identifier: Apache-2.0
// Provenance: original test fixture (public Android SDK surface).
package com.acl.fragments;

import android.app.Activity;
import android.app.Fragment;
import android.app.LoaderManager;
import android.content.AsyncTaskLoader;
import android.content.Intent;
import android.content.Loader;
import android.os.Bundle;
import android.util.Log;
import android.view.LayoutInflater;
import android.view.View;
import android.view.ViewGroup;

/**
 * A screen whose content is a fragment of the framework's, added in code, with a loader in it. It
 * opens a second such screen, which closes, and is resumed then.
 */
public class Main extends Activity {
    /** The second screen. */
    public static class Two extends Main {}

    public static class Part extends Fragment implements LoaderManager.LoaderCallbacks<String> {
        private void log(String s) {
            Log.i("acl", "FRAG: " + getActivity().getClass().getSimpleName() + " " + s);
        }

        @Override
        public View onCreateView(LayoutInflater i, ViewGroup parent, Bundle b) {
            log("view");
            return new View(getActivity());
        }

        @Override
        public void onActivityCreated(Bundle b) {
            super.onActivityCreated(b);
            getLoaderManager().initLoader(0, null, this);
        }

        @Override
        public void onStart() {
            super.onStart();
            log("start");
        }

        @Override
        public void onResume() {
            super.onResume();
            log("resume");
        }

        @Override
        public void onPause() {
            log("pause");
            super.onPause();
        }

        @Override
        public void onStop() {
            log("stop");
            super.onStop();
        }

        @Override
        public void onDestroy() {
            log("destroy");
            super.onDestroy();
        }

        @Override
        public Loader<String> onCreateLoader(int id, Bundle b) {
            return new AsyncTaskLoader<String>(getActivity()) {
                private String have;

                @Override
                protected void onStartLoading() {
                    if (have == null) forceLoad();
                }

                @Override
                public String loadInBackground() {
                    have = "text";
                    return have;
                }
            };
        }

        @Override
        public void onLoadFinished(Loader<String> l, String s) {
            log("loaded");
            final Activity a = getActivity();
            a.getWindow().getDecorView().postDelayed(() -> {
                if (a instanceof Two) a.finish();
                else a.startActivity(new Intent(a, Two.class));
            }, 300);
        }

        @Override
        public void onLoaderReset(Loader<String> l) {}
    }

    private int resumed;

    @Override
    protected void onCreate(Bundle b) {
        super.onCreate(b);
        getFragmentManager().beginTransaction().add(android.R.id.content, new Part()).commit();
    }

    @Override
    protected void onResume() {
        super.onResume();
        if (++resumed < 2) return;
        getWindow().getDecorView().postDelayed(() -> {
            Log.i("acl", "FRAG: done");
            finish();
        }, 500);
    }
}
