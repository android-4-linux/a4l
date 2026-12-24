// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture; Android SDK docs (RoleManager.ROLE_SMS,
// RoleManager.createRequestRoleIntent, Telephony.Sms.getDefaultSmsPackage,
// Telephony.Sms.Intents.SMS_DELIVER_ACTION). No GPL-3.0 sources.
//
// A text message app as Android has it: it asks for the SMS role and never for READ_SMS. The
// fixture logs whether the role can be had and is held, the permissions the role brings and
// who the default SMS app is, asks for the role, and logs the same again with the result.
package com.acl.smsrole;

import android.app.Activity;
import android.app.role.RoleManager;
import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.os.Bundle;
import android.provider.Telephony;
import android.util.Log;
import android.view.View;

public class Main extends Activity {
    public static class Deliver extends BroadcastReceiver {
        @Override public void onReceive(Context c, Intent i) {}
    }

    static void log(String s) {
        Log.i("acl", "SMSROLE: " + s);
    }

    private String state() {
        final RoleManager rm = getSystemService(RoleManager.class);
        String holder;
        try {
            holder = String.valueOf(Telephony.Sms.getDefaultSmsPackage(this));
        } catch (Throwable t) {
            holder = t.getClass().getSimpleName();
        }
        final StringBuilder s = new StringBuilder();
        s.append("available=").append(rm.isRoleAvailable(RoleManager.ROLE_SMS));
        s.append(" dialer=").append(rm.isRoleAvailable(RoleManager.ROLE_DIALER));
        s.append(" held=").append(rm.isRoleHeld(RoleManager.ROLE_SMS));
        for (String p : new String[] {"READ_SMS", "SEND_SMS", "READ_PHONE_STATE", "CALL_PHONE"})
            s.append(' ').append(p).append('=').append(
                    checkSelfPermission("android.permission." + p)
                            == PackageManager.PERMISSION_GRANTED);
        s.append(" default=").append(holder);
        // The SIM's ICCID, which the role brings: how long it is, never what it is.
        String iccid;
        try {
            final android.telephony.SubscriptionInfo sub =
                    getSystemService(android.telephony.SubscriptionManager.class)
                            .getActiveSubscriptionInfo(1);
            iccid = sub == null ? "none" : Integer.toString(sub.getIccId().length());
        } catch (SecurityException e) {
            iccid = "denied";
        }
        s.append(" iccid=").append(iccid);
        return s.toString();
    }

    @Override
    protected void onCreate(Bundle b) {
        super.onCreate(b);
        final View v = new View(this);
        v.setBackgroundColor(0xFF304020);
        setContentView(v);
        v.postDelayed(new Runnable() {
            @Override public void run() {
                try {
                    log("before " + state());
                    final Intent ask = getSystemService(RoleManager.class)
                            .createRequestRoleIntent(RoleManager.ROLE_SMS);
                    log("resolves=" + (ask.resolveActivity(getPackageManager()) != null));
                    startActivityForResult(ask, 7);
                } catch (Throwable t) {
                    log("FAIL " + Log.getStackTraceString(t).replace('\n', '|'));
                    log("done");
                }
            }
        }, 500);
    }

    @Override
    protected void onActivityResult(int requestCode, int resultCode, Intent data) {
        log("result code=" + requestCode + " ok=" + (resultCode == RESULT_OK));
        log("after " + state());
        log("done");
        finish();
    }
}
