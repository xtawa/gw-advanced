package com.miwear.server;

import android.app.AlertDialog;
import android.bluetooth.BluetoothDevice;
import android.content.Context;
import android.content.Intent;
import android.hardware.display.DisplayManager;
import android.os.Handler;
import android.os.Looper;
import android.provider.Settings;
import android.util.Log;
import android.view.Display;
import android.view.WindowManager;
import java.util.Locale;

/** Numeric comparison for the stock wizard, whose Settings receiver ignores SSP. */
final class WizardPairing {
    private static final String TAG = "WizardPairing";
    private final Handler ui = new Handler(Looper.getMainLooper());
    private boolean active;
    private BluetoothDevice pending;
    private BluetoothDevice accepted;
    private AlertDialog dialog;
    private final Runnable expiry = this::clear;

    void open() {
        ui.post(() -> {
            active = true;
            ui.removeCallbacks(end);
            ui.postDelayed(end, 120000L);
        });
    }

    private final Runnable end = () -> {
        active = false;
        clear();
    };

    void close() {
        ui.post(end);
    }

    private void clear() {
        ui.removeCallbacks(expiry);
        pending = null;
        accepted = null;
        AlertDialog previous = dialog;
        dialog = null;
        if (previous != null) {
            try { previous.dismiss(); }
            catch (RuntimeException e) { Log.w(TAG, "Dialog cleanup failed", e); }
        }
    }

    void request(Intent intent) {
        ui.post(() -> {
            if (!active || pending != null || accepted != null) return;
            Log.i(TAG, "Wizard received pairing request");
            try {
                Context context = MiwearCPCBridge.getSystemContext();
                if (context == null || Settings.Global.getInt(context.getContentResolver(),
                        Settings.Global.DEVICE_PROVISIONED, 1) != 0) return;
                BluetoothDevice peer = intent.getParcelableExtra(BluetoothDevice.EXTRA_DEVICE);
                int variant = intent.getIntExtra(BluetoothDevice.EXTRA_PAIRING_VARIANT, -1);
                int key = intent.getIntExtra(BluetoothDevice.EXTRA_PAIRING_KEY, -1);
                if (peer == null || peer.getBondState() != BluetoothDevice.BOND_BONDING
                        || variant != BluetoothDevice.PAIRING_VARIANT_PASSKEY_CONFIRMATION
                        || key < 0 || key > 999999) {
                    Log.w(TAG, "No numeric comparison for variant=" + variant);
                    return;
                }
                Display display = context.getSystemService(DisplayManager.class)
                        .getDisplay(Display.DEFAULT_DISPLAY);
                int type = WindowManager.LayoutParams.TYPE_SYSTEM_DIALOG;
                Context window = context.createWindowContext(display, type, null);
                pending = peer;
                AlertDialog prompt = new AlertDialog.Builder(window, android.R.style.Theme_Material_Dialog_Alert)
                        .setMessage(String.format(Locale.US, "蓝牙配对码\n%06d\n与手机一致？", key))
                        .setPositiveButton("配对", (d, w) -> decide(peer, d, true))
                        .setNegativeButton("拒绝", (d, w) -> decide(peer, d, false))
                        .setOnCancelListener(d -> decide(peer, d, false))
                        .create();
                dialog = prompt;
                prompt.getWindow().setType(type);
                prompt.setCanceledOnTouchOutside(false);
                prompt.show();
                ui.postDelayed(expiry, 25000L);
                Log.i(TAG, "SSP comparison shown");
            } catch (RuntimeException e) {
                clear();
                Log.e(TAG, "SSP window unavailable", e);
            }
        });
    }

    private void decide(BluetoothDevice peer, Object source, boolean yes) {
        if (dialog != source || !peer.equals(pending) || !active) return;
        clear();
        try {
            if (peer.getBondState() == BluetoothDevice.BOND_BONDING
                    && peer.setPairingConfirmation(yes) && yes) {
                accepted = peer;
                ui.postDelayed(expiry, 30000L);
                Log.i(TAG, "SSP confirmed locally, waiting for bond");
            }
        } catch (RuntimeException e) {
            Log.w(TAG, "SSP decision failed", e);
        }
    }

    void bond(BluetoothDevice peer, int state, boolean connected, Runnable success) {
        ui.post(() -> {
            if (peer == null || state == BluetoothDevice.BOND_BONDING) return;
            boolean ours = peer.equals(accepted);
            boolean showing = peer.equals(pending);
            if (ours || showing) clear();
            if (state == BluetoothDevice.BOND_BONDED && (ours || (connected && !showing))) {
                Log.i(TAG, "Peer bonded, reporting Bluetooth result only");
                success.run();
            }
        });
    }
}
