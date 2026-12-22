// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test app; Android public API usage. No GPL-3.0 sources.
//
// A check of calls on a real modem: the ringing call, calling back, answering, hanging up.
// Built by tools/build-fixture-apk.py; what to look for is in docs/device-checks.md.
package com.acl.callapp;

import android.app.Activity;
import android.graphics.Color;
import android.net.Uri;
import android.os.Bundle;
import android.os.Handler;
import android.telecom.TelecomManager;
import android.telephony.PhoneStateListener;
import android.telephony.TelephonyManager;
import android.util.Log;
import android.view.Gravity;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.TextView;

// Calls back the last caller, and only when its button is tapped. The number comes from the
// incoming call (READ_CALL_LOG); it is never logged or shown, only its length. A call the app
// placed is ended by its Hang up button, or by itself after 2 min.
public class Main extends Activity {
    static final String[] NEED = {"android.permission.READ_PHONE_STATE",
            "android.permission.READ_CALL_LOG", "android.permission.CALL_PHONE",
            "android.permission.ANSWER_PHONE_CALLS"};
    TextView view;
    Button call, end, answer;
    TelephonyManager tm;
    TelecomManager telecom;
    Handler h;
    String last;
    String state = "idle";
    boolean placed;

    static void say(String what) { Log.i("acl", "CALLAPP: " + what); }

    void show(String note) {
        view.setText("Call test\n\nstate: " + state + "\nlast caller: "
                + (last == null ? "none yet. Call this phone, then hang up."
                        : "known (" + last.length() + " digits)")
                + (note == null ? "" : "\n\n" + note));
        call.setVisibility(last != null && !placed ? 0 : 8);
        end.setVisibility(placed ? 0 : 8);
        answer.setVisibility("ringing".equals(state) && !placed ? 0 : 8);
    }

    final Runnable timeout = new Runnable() {
        public void run() { if (placed) hangUp("ended by the 2 min limit"); }
    };

    void hangUp(String why) {
        boolean ok = false;
        try {
            ok = telecom.endCall();
        } catch (Throwable t) {
            say("endCall threw " + t.getClass().getSimpleName());
        }
        say("endCall -> " + ok + " (" + why + ")");
        placed = false;
        h.removeCallbacks(timeout);
        show(ok ? "Call ended by the app." : "The app could not end the call.");
    }

    void listen() {
        tm.listen(new PhoneStateListener() {
            @Override public void onCallStateChanged(int s, String number) {
                state = s == 1 ? "ringing" : s == 2 ? "in a call" : "idle";
                if (s == 1 && number != null && !number.isEmpty()) last = number;
                say("state " + state + " number-length=" + (number == null ? -1 : number.length())
                        + " placed=" + placed);
                if (s == 0 && placed) {
                    placed = false;
                    h.removeCallbacks(timeout);
                    show("The call ended.");
                } else {
                    show(null);
                }
            }
        }, PhoneStateListener.LISTEN_CALL_STATE);
    }

    @Override protected void onCreate(Bundle b) {
        super.onCreate(b);
        h = new Handler(getMainLooper());
        tm = getSystemService(TelephonyManager.class);
        telecom = getSystemService(TelecomManager.class);
        view = new TextView(this);
        view.setTextSize(20);
        view.setTextColor(Color.WHITE);
        view.setGravity(Gravity.CENTER);
        view.setPadding(40, 40, 40, 40);
        call = new Button(this);
        call.setTextSize(22);
        call.setText("Call back the last caller");
        call.setOnClickListener(v -> {
            try {
                telecom.placeCall(Uri.fromParts("tel", last, null), null);
                placed = true;
                say("placeCall handed over, number-length=" + last.length());
                h.postDelayed(timeout, 120000);
                show("Calling...");
            } catch (SecurityException e) {
                say("placeCall not allowed");
                show("Calling was refused.");
            }
        });
        answer = new Button(this);
        answer.setTextSize(22);
        answer.setText("Answer");
        answer.setOnClickListener(v -> {
            try {
                telecom.acceptRingingCall();
                placed = true;
                say("acceptRingingCall handed over");
                h.postDelayed(timeout, 120000);
                show("Answering...");
            } catch (SecurityException e) {
                say("acceptRingingCall not allowed");
                show("Answering was refused.");
            }
        });
        end = new Button(this);
        end.setTextSize(22);
        end.setText("Hang up");
        end.setOnClickListener(v -> hangUp("button"));
        final LinearLayout box = new LinearLayout(this);
        box.setOrientation(LinearLayout.VERTICAL);
        box.setBackgroundColor(0xFF203050);
        box.addView(view, new LinearLayout.LayoutParams(-1, 0, 1f));
        box.addView(answer, new LinearLayout.LayoutParams(-1, 220));
        box.addView(call, new LinearLayout.LayoutParams(-1, 220));
        box.addView(end, new LinearLayout.LayoutParams(-1, 220));
        setContentView(box);
        show(null);
        boolean all = true;
        for (String p : NEED) all &= checkSelfPermission(p) == 0;
        say("permissions at start " + all);
        if (all) listen();
        else requestPermissions(NEED, 1);
    }

    @Override public void onRequestPermissionsResult(int code, String[] names, int[] results) {
        final StringBuilder s = new StringBuilder();
        for (int r : results) s.append(r == 0 ? "y" : "n");
        say("permission answers " + s);
        listen();
    }
}
