package com.xiaomi.miwear.service;

import android.os.Binder;
import android.os.IBinder;
import android.os.IInterface;
import android.os.RemoteException;

/**
 * Compile-only stub matching lingxi's /system_ext/framework/miwear-services.jar
 * IMiWearService AIDL interface. Excluded from cpc_bridge.dex so the stock
 * framework class is resolved at runtime.
 */
public interface IMiWearService extends IInterface {
    void sendMessage(String channel, byte[] data) throws RemoteException;
    void attachCallback(IMiWearServiceCallback callback) throws RemoteException;

    abstract class Stub extends Binder implements IMiWearService {
        public Stub() {}

        public static IMiWearService asInterface(IBinder obj) {
            throw new UnsupportedOperationException("compile-only stub");
        }

        @Override
        public IBinder asBinder() {
            return this;
        }
    }
}
