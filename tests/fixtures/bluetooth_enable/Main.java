// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture; Android SDK reference
// (BluetoothAdapter.ACTION_REQUEST_ENABLE). No GPL-3.0 sources.
package com.acl.btenable;

import android.app.Activity;
import android.bluetooth.BluetoothAdapter;
import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.os.Bundle;

/**
 * Asks to have Bluetooth turned on, as an app that needs it does: refused by the user, then
 * allowed, then with Bluetooth on already, and at last from the Application's context, which
 * has no result.
 */
public final class Main extends Activity {
    private final BluetoothAdapter adapter = BluetoothAdapter.getDefaultAdapter();
    private boolean last;
    // Of the second request: its result, and the broadcast that Bluetooth is on.
    private int told;

    private static void log(String s) { System.out.println("BTON: " + s); }

    private void ask(int request) {
        startActivityForResult(new Intent(BluetoothAdapter.ACTION_REQUEST_ENABLE), request);
    }

    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        registerReceiver(new BroadcastReceiver() {
            @Override public void onReceive(Context context, Intent intent) {
                final int now = intent.getIntExtra(BluetoothAdapter.EXTRA_STATE, -1);
                log("state changed to " + now);
                if (!last && now == BluetoothAdapter.STATE_ON) next();
                if (last && now == BluetoothAdapter.STATE_OFF)
                    getApplicationContext().startActivity(
                            new Intent(BluetoothAdapter.ACTION_REQUEST_ENABLE)
                                    .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK));
                if (last && now == BluetoothAdapter.STATE_ON) {
                    log("done");
                    finish();
                }
            }
        }, new IntentFilter(BluetoothAdapter.ACTION_STATE_CHANGED));
        log("at first on " + adapter.isEnabled());
        ask(1);
    }

    private void next() {
        if (++told == 2) ask(3);
    }

    @Override protected void onActivityResult(int request, int result, Intent data) {
        log("request " + request + " result " + result + " on " + adapter.isEnabled());
        if (request == 1) {
            ask(2);
        } else if (result != RESULT_OK) {
            log("done");
            finish();
        } else if (request == 2) {
            next();
        } else {
            last = true;
            log("turned off " + adapter.disable());
        }
    }
}
