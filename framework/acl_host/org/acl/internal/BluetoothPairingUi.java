// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l code; the pairing methods are those of the Bluetooth Core
// Specification (numeric comparison, passkey entry, legacy PIN, just works) as BlueZ's
// org.bluez.Agent1 presents them. No GPL-3.0 sources.
package org.acl.internal;

/**
 * a4l's Bluetooth pairing dialog: what Android's system shows when a device is paired, shown
 * here over the app's top Activity. It is a4l's and not the app's: the app asked to pair
 * (BluetoothDevice.createBond) and the user says whether to.
 *
 * <p>The dialog is in the app's process, as all of a4l's is, so it is no barrier against an
 * app that sets out to answer it itself; it is there so that a person sees and confirms what
 * is paired.
 */
final class BluetoothPairingUi implements BluetoothBridge.PairingUi {
    private final java.util.List<android.app.AlertDialog> mOpen = new java.util.ArrayList<>();

    private static String passkeyText(int passkey) {
        return String.format(java.util.Locale.US, "%06d", passkey);
    }

    @Override public void ask(final long id, String address, String name, final int kind,
            int passkey, String pin) {
        final boolean answered = kind != BluetoothBridge.PAIRING_SHOW_PASSKEY
                && kind != BluetoothBridge.PAIRING_SHOW_PIN;
        final HostBootstrap.ActivityRecord top = HostBootstrap.sTask.peek();
        if (top == null || top.activity == null) {
            android.util.Log.w("acl.bt", "pairing: no window to ask in; refused");
            if (answered) BluetoothBridge.pairingAnswer(id, false, "");
            return;
        }
        final String device = name != null && !name.isEmpty() ? name + " (" + address + ")"
                : address;
        final android.widget.EditText entry;
        final String message;
        switch (kind) {
            case BluetoothBridge.PAIRING_CONFIRM:
                message = "Pair with " + device + "?\n\nMake sure it shows this passkey:\n"
                        + passkeyText(passkey);
                entry = null;
                break;
            case BluetoothBridge.PAIRING_ENTER_PASSKEY:
                message = "Pair with " + device + "?\n\nType the passkey it shows.";
                entry = new android.widget.EditText(top.activity);
                entry.setInputType(android.text.InputType.TYPE_CLASS_NUMBER);
                break;
            case BluetoothBridge.PAIRING_ENTER_PIN:
                message = "Pair with " + device + "?\n\nType its PIN.";
                entry = new android.widget.EditText(top.activity);
                break;
            case BluetoothBridge.PAIRING_SHOW_PASSKEY:
                message = "To pair with " + device + ", type this passkey on it:\n"
                        + passkeyText(passkey);
                entry = null;
                break;
            case BluetoothBridge.PAIRING_SHOW_PIN:
                message = "To pair with " + device + ", type this PIN on it:\n" + pin;
                entry = null;
                break;
            default:
                message = "Pair with " + device + "?";
                entry = null;
                break;
        }
        final boolean[] done = {false};
        final android.app.AlertDialog.Builder b = new android.app.AlertDialog.Builder(top.activity)
                .setTitle("Bluetooth pairing request")
                .setMessage(message)
                .setCancelable(false);
        if (entry != null) b.setView(entry);
        if (answered) {
            b.setPositiveButton("Pair", new android.content.DialogInterface.OnClickListener() {
                @Override public void onClick(android.content.DialogInterface d, int which) {
                    done[0] = true;
                    BluetoothBridge.pairingAnswer(id, true,
                            entry != null ? entry.getText().toString().trim() : "");
                }
            });
            b.setNegativeButton("Cancel", new android.content.DialogInterface.OnClickListener() {
                @Override public void onClick(android.content.DialogInterface d, int which) {
                    done[0] = true;
                    BluetoothBridge.pairingAnswer(id, false, "");
                }
            });
        } else {
            b.setPositiveButton("OK", null);
        }
        final android.app.AlertDialog dialog = b.create();
        // Gone without a button (the Activity went away): that is a no.
        dialog.setOnDismissListener(new android.content.DialogInterface.OnDismissListener() {
            @Override public void onDismiss(android.content.DialogInterface d) {
                mOpen.remove(dialog);
                if (answered && !done[0]) BluetoothBridge.pairingAnswer(id, false, "");
            }
        });
        try {
            dialog.show();
            mOpen.add(dialog);
            android.util.Log.i("acl.bt", "pairing dialog shown (step " + kind + ")");
        } catch (Throwable t) {
            android.util.Log.w("acl.bt", "pairing dialog: " + t);
            if (answered) BluetoothBridge.pairingAnswer(id, false, "");
        }
    }

    // The daemon no longer waits on any step: an answer now would go nowhere, and
    // pairingAnswer drops one for a step that is gone.
    @Override public void dismiss() {
        for (android.app.AlertDialog d : new java.util.ArrayList<>(mOpen)) {
            try { d.dismiss(); } catch (Throwable ignored) {}
        }
        mOpen.clear();
    }
}
