package com.xiaomi.miwear.service;

import android.os.IInterface;
import android.os.RemoteException;

/**
 * Compile-only stub matching lingxi's /system_ext/framework/miwear-services.jar
 * IMiWearServiceCallback AIDL interface. Excluded from cpc_bridge.dex.
 */
public interface IMiWearServiceCallback extends IInterface {
    void onMessageReceived(String channel, byte[] data) throws RemoteException;
}
