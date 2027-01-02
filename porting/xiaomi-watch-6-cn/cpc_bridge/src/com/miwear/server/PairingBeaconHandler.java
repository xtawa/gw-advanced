package com.miwear.server;

import android.app.AlarmManager;
import android.bluetooth.BluetoothAdapter;
import android.bluetooth.BluetoothDevice;
import android.bluetooth.BluetoothGatt;
import android.bluetooth.BluetoothGattCharacteristic;
import android.bluetooth.BluetoothGattDescriptor;
import android.bluetooth.BluetoothGattServer;
import android.bluetooth.BluetoothGattServerCallback;
import android.bluetooth.BluetoothGattService;
import android.bluetooth.BluetoothManager;
import android.bluetooth.BluetoothProfile;
import android.bluetooth.BluetoothServerSocket;
import android.bluetooth.BluetoothSocket;
import android.bluetooth.le.AdvertiseCallback;
import android.bluetooth.le.AdvertiseData;
import android.bluetooth.le.AdvertiseSettings;
import android.bluetooth.le.BluetoothLeAdvertiser;
import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.os.Handler;
import android.os.ParcelUuid;
import android.provider.Settings;
import android.util.Log;
import java.io.ByteArrayOutputStream;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import java.security.KeyPair;
import java.security.MessageDigest;
import java.security.SecureRandom;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Calendar;
import java.util.List;
import java.util.Locale;
import java.util.TimeZone;
import java.util.UUID;

/**
 * Virtual MCU CPC responder and Mi Fitness BLE/GATT/SPP pairing daemon for
 * Xiaomi Watch 6 (lingxi, HyperOS 4.0) running standalone on SM-L705F without
 * a physical Vela/BES2700 co-processor.
 *
 * Implements:
 *  - AP-side CPC handlers (/miwear/system/cpc, /miwear/setupWizard,
 *    /miwear/watch_face/cpc, /miwear/updater/cpc_res_version, /miwear/fitness/*)
 *  - BLE MiBeacon (0xFE95) advertiser & GATT server (0xFDAB FF10..FF17, DIS, BAS)
 *  - Bluetooth Classic SPP server (00001101) with Mi Wear L1/L2 framing
 *  - Local ECDH P-256 + HKDF-SHA256 + Mi-CCM bind/auth handshake with Mi Fitness
 */
public final class PairingBeaconHandler {
    private static final String TAG = "PairingBeaconHandler";

    private static final ParcelUuid MIBEACON_UUID =
            ParcelUuid.fromString("0000FE95-0000-1000-8000-00805F9B34FB");
    private static final ParcelUuid MIWEAR_SERVICE_PARCEL_UUID =
            ParcelUuid.fromString("0000FDAB-0000-1000-8000-00805F9B34FB");
    private static final UUID UUID_SERVICE_MIWEAR =
            UUID.fromString("0000fdab-0000-1000-8000-00805f9b34fb");
    private static final UUID UUID_CHAR_CTRL_POINT =
            UUID.fromString("0000ff10-0000-1000-8000-00805f9b34fb");
    private static final UUID UUID_CHAR_PROTO_VER =
            UUID.fromString("0000ff11-0000-1000-8000-00805f9b34fb");
    private static final UUID UUID_CHAR_MASS_SAR =
            UUID.fromString("0000ff12-0000-1000-8000-00805f9b34fb");
    private static final UUID UUID_CHAR_MIWEAR_VER =
            UUID.fromString("0000ff13-0000-1000-8000-00805f9b34fb");
    private static final UUID UUID_CHAR_PROTO_TX =
            UUID.fromString("0000ff14-0000-1000-8000-00805f9b34fb");
    private static final UUID UUID_CHAR_PROTO_RX =
            UUID.fromString("0000ff15-0000-1000-8000-00805f9b34fb");
    private static final UUID UUID_CHAR_STAT =
            UUID.fromString("0000ff16-0000-1000-8000-00805f9b34fb");
    private static final UUID UUID_CHAR_OOB =
            UUID.fromString("0000ff17-0000-1000-8000-00805f9b34fb");
    private static final UUID UUID_DESC_CCCD =
            UUID.fromString("00002902-0000-1000-8000-00805f9b34fb");

    private static final UUID UUID_SERVICE_DIS =
            UUID.fromString("0000180a-0000-1000-8000-00805f9b34fb");
    private static final UUID UUID_CHAR_MANUFACTURER =
            UUID.fromString("00002a29-0000-1000-8000-00805f9b34fb");
    private static final UUID UUID_CHAR_MODEL_NUM =
            UUID.fromString("00002a24-0000-1000-8000-00805f9b34fb");
    private static final UUID UUID_CHAR_SERIAL_NUM =
            UUID.fromString("00002a25-0000-1000-8000-00805f9b34fb");
    private static final UUID UUID_CHAR_FW_REV =
            UUID.fromString("00002a26-0000-1000-8000-00805f9b34fb");
    private static final UUID UUID_CHAR_SW_REV =
            UUID.fromString("00002a28-0000-1000-8000-00805f9b34fb");

    private static final UUID UUID_SERVICE_BAS =
            UUID.fromString("0000180f-0000-1000-8000-00805f9b34fb");
    private static final UUID UUID_CHAR_BATTERY_LVL =
            UUID.fromString("00002a19-0000-1000-8000-00805f9b34fb");

    private static final UUID UUID_SPP =
            UUID.fromString("00001101-0000-1000-8000-00805F9B34FB");

    private static final byte[] L1_START_RSP_BODY = new byte[] {
        0x02, 0x01, 0x03, 0x00, 0x01, 0x00, 0x00, 0x02,
        0x02, 0x00, 0x00, (byte) 0xFC, 0x03, 0x02, 0x00, 0x20,
        0x00, 0x04, 0x02, 0x00, (byte) 0x88, 0x13
    };

    private static final byte[] BIND_DATA_NONCE_12 = new byte[] {
        0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17, 0x18, 0x19, 0x1A, 0x1B
    };

    private final MiwearCPCBridge mBridge;
    private final Handler mHandler;
    private final McuSettingsStore mSettings = new McuSettingsStore();
    private final SecureRandom mRandom = new SecureRandom();
    private final ByteArrayOutputStream mSarBuffer = new ByteArrayOutputStream();

    private boolean mInitialized;
    private boolean mReceiverRegistered;
    private boolean mAdvertising;
    private boolean mWantAdvertising;
    private int mAdvertisedPid;
    private boolean mQrRequested;
    private int mPreviousScanMode = -1;
    private final Runnable mEndVisibility = this::endVisibility;
    // Keep the wizard responsive even with the adapter off. Republish once ready.
    private final Runnable mQrFallback = () -> {
        if (mQrRequested) {
            Log.w(TAG, "QR requested before BLE ready; publishing provisional response");
            MiwearCPCBridge.dispatchUpstream("/miwear/setupWizard", buildQrCodeUrlPacket(buildQrCodeUrl()));
        }
    };
    private boolean mGattReady;
    private int mRetries;
    private volatile int mSppEpoch;
    private BluetoothLeAdvertiser mAdvertiser;
    private AdvertiseCallback mAdvertiseCallback;
    private volatile BluetoothGattServerCallback mGattCallback;
    private final java.util.ArrayDeque<BluetoothGattService> mPendingServices =
            new java.util.ArrayDeque<>();
    private final Runnable mRetry = () -> ensureBluetoothAdvertisingAndDiscoverable(false);
    private final Runnable mTimeout = () -> radioFailure("registration timeout");
    private volatile boolean mIsBonded;
    private volatile boolean mProvisioned;
    private boolean mSessionEncrypted;

    private int mFrameCounter = 1;
    private int mNegotiatedMtu = 23;
    private final java.util.ArrayDeque<Chunk> mChunks = new java.util.ArrayDeque<>();
    private final java.util.Set<BluetoothGattCharacteristic> mSubscriptions = new java.util.HashSet<>();
    private final Runnable mTxTimeout = () -> {
        if (!mChunks.isEmpty()) {
            Log.w(TAG, "GATT notification timeout");
            dropPendingTx();
        }
    };

    private static final class Chunk {
        final BluetoothGattCharacteristic ch;
        final byte[] bytes;

        Chunk(BluetoothGattCharacteristic ch, byte[] bytes) {
            this.ch = ch;
            this.bytes = bytes;
        }
    }
    private int mSarExpectedFrames;
    private int mSarReceivedFrames;
    private int mSppTxSeqNum = 1; // Legacy framing
    // Mi Fitness TaskQueueV2 starts DATA at zero, independent of CMD/ACK.
    private int mVelaTxSeq;
    private volatile int mVelaSession;

    private BluetoothGattServer mGattServer;
    private BluetoothGattCharacteristic mProtoTxChar;
    private BluetoothGattCharacteristic mProtoRxChar;
    private BluetoothDevice mConnectedBleDevice;
    private BluetoothDevice mPendingPairingDevice;
    private int mPendingPairingVariant = -1;
    private BluetoothDevice mBondedPeerDevice;

    private volatile boolean mSppServerRunning;
    private volatile boolean mSppUsesVelaV5;
    private BluetoothServerSocket mSppServerSocket;
    private BluetoothSocket mSppClientSocket;
    private volatile OutputStream mSppClientOut;

    private KeyPair mWatchKeyPair;
    private byte[] mWatchPublicKey65;
    private byte[] mPhonePublicKey65;
    private byte[] mWatchNonce16;
    private byte[] mAppRandom16;
    private byte[] mSharedSecret;
    private byte[] mBindKey16;
    private byte[] mAppToken16;
    private byte[] mAppKey16;
    private byte[] mDeviceKey16;
    private byte[] mAppIv4;
    private byte[] mDeviceIv4;
    private String mBoundUserId = "";
    private String mActiveWatchfaceId = "com.xiaomi.wear.dwf_120917433120:120917433120";

    // Radio lifecycle and registration transitions run only on the bridge handler.
    private final class Advertising extends AdvertiseCallback {
        @Override
        public void onStartSuccess(AdvertiseSettings settingsInEffect) {
            mHandler.post(() -> {
                if (this != mAdvertiseCallback) return;
                mHandler.removeCallbacks(mTimeout);
                mAdvertising = true;
                mRetries = 0;
                Log.i(TAG, "MiBeacon 0xFE95 BLE advertising started");
                publishPendingQr();
            });
        }

        @Override
        public void onStartFailure(int errorCode) {
            mHandler.post(() -> {
                if (this == mAdvertiseCallback) radioFailure("advertising status=" + errorCode);
            });
        }
    }

    private final class GattEvents extends BluetoothGattServerCallback {
        private void postCurrent(Runnable action) {
            mHandler.post(() -> {
                if (this != mGattCallback) return;
                try {
                    action.run();
                } catch (RuntimeException e) {
                    Log.w(TAG, "GATT callback failed", e);
                }
            });
        }

        @Override
        public void onServiceAdded(int status, BluetoothGattService service) {
            postCurrent(() -> {
                BluetoothGattService expected = mPendingServices.peek();
                if (expected == null || service == null || !expected.getUuid().equals(service.getUuid())) return;
                mHandler.removeCallbacks(mTimeout);
                if (status != BluetoothGatt.GATT_SUCCESS) {
                    radioFailure("addService status=" + status);
                    return;
                }
                mPendingServices.remove();
                addNextService();
            });
        }

        @Override
        public void onConnectionStateChange(BluetoothDevice device, int status, int newState) {
            postCurrent(() -> {
                if (newState == BluetoothProfile.STATE_CONNECTED && status == BluetoothGatt.GATT_SUCCESS) {
                    if (mConnectedBleDevice != null && !device.equals(mConnectedBleDevice)) {
                        mGattServer.cancelConnection(device);
                        return;
                    }
                    resetBleClient();
                    mConnectedBleDevice = device;
                    Log.i(TAG, "BLE client connected");
                    if (!mIsBonded && !mProvisioned) {
                        MiwearCPCBridge.dispatchUpstream(
                                "/miwear/setupWizard", MiwearCPCBridge.buildMiwearBindStartPacket());
                    }
                } else if (newState == BluetoothProfile.STATE_DISCONNECTED && device.equals(mConnectedBleDevice)) {
                    resetBleClient();
                    Log.i(TAG, "BLE client disconnected");
                }
            });
        }

        @Override
        public void onMtuChanged(BluetoothDevice device, int mtu) {
            postCurrent(() -> {
                if (device.equals(mConnectedBleDevice)) {
                    mNegotiatedMtu = Math.max(23, mtu);
                    Log.i(TAG, "BLE MTU changed mtu=" + mNegotiatedMtu);
                }
            });
        }

        @Override
        public void onCharacteristicReadRequest(
                BluetoothDevice device, int requestId, int offset,
                BluetoothGattCharacteristic characteristic) {
            postCurrent(() -> {
                byte[] val = characteristic.getValue();
                if (val == null) val = new byte[0];
                boolean valid = offset >= 0 && offset <= val.length;
                mGattServer.sendResponse(device, requestId, valid ? BluetoothGatt.GATT_SUCCESS
                        : BluetoothGatt.GATT_INVALID_OFFSET, offset,
                        valid ? Arrays.copyOfRange(val, offset, val.length) : null);
            });
        }

        @Override
        public void onNotificationSent(BluetoothDevice device, int status) {
            postCurrent(() -> {
                if (!device.equals(mConnectedBleDevice) || mChunks.isEmpty()) return;
                mHandler.removeCallbacks(mTxTimeout);
                if (status != BluetoothGatt.GATT_SUCCESS) {
                    Log.w(TAG, "GATT notification failed status=" + status);
                    dropPendingTx();
                    return;
                }
                mChunks.remove();
                sendNextChunk();
            });
        }

        @Override
        public void onDescriptorReadRequest(BluetoothDevice device, int requestId, int offset,
                BluetoothGattDescriptor descriptor) {
            postCurrent(() -> {
                byte[] value = mSubscriptions.contains(descriptor.getCharacteristic())
                        ? BluetoothGattDescriptor.ENABLE_NOTIFICATION_VALUE
                        : BluetoothGattDescriptor.DISABLE_NOTIFICATION_VALUE;
                boolean ok = offset >= 0 && offset <= value.length;
                mGattServer.sendResponse(device, requestId, ok ? BluetoothGatt.GATT_SUCCESS
                        : BluetoothGatt.GATT_INVALID_OFFSET, offset,
                        ok ? Arrays.copyOfRange(value, offset, value.length) : null);
            });
        }

        @Override
        public void onDescriptorWriteRequest(BluetoothDevice device, int requestId,
                BluetoothGattDescriptor descriptor, boolean prepared, boolean respond, int offset, byte[] value) {
            byte[] copy = value == null ? new byte[0] : value.clone();
            postCurrent(() -> {
                int status = writeStatus(device, prepared, offset);
                if (status == BluetoothGatt.GATT_SUCCESS) {
                    boolean enable = Arrays.equals(copy, BluetoothGattDescriptor.ENABLE_NOTIFICATION_VALUE)
                            || Arrays.equals(copy, BluetoothGattDescriptor.ENABLE_INDICATION_VALUE);
                    boolean disable = Arrays.equals(copy, BluetoothGattDescriptor.DISABLE_NOTIFICATION_VALUE);
                    if (enable || disable) {
                        if (enable) {
                            mSubscriptions.add(descriptor.getCharacteristic());
                        } else {
                            mSubscriptions.remove(descriptor.getCharacteristic());
                        }
                        Log.i(TAG, "BLE CCCD updated subscribed=" + enable);
                    } else {
                        status = BluetoothGatt.GATT_REQUEST_NOT_SUPPORTED;
                    }
                }
                if (respond) mGattServer.sendResponse(device, requestId, status, offset, null);
            });
        }

        @Override
        public void onCharacteristicWriteRequest(BluetoothDevice device, int requestId,
                BluetoothGattCharacteristic characteristic, boolean prepared, boolean respond,
                int offset, byte[] value) {
            byte[] copy = value == null ? new byte[0] : value.clone();
            postCurrent(() -> {
                int status = writeStatus(device, prepared, offset);
                if (respond) mGattServer.sendResponse(device, requestId, status, offset, null);
                if (status == BluetoothGatt.GATT_SUCCESS && copy.length > 0) {
                    handleIncomingBleWrite(device, characteristic, copy);
                }
            });
        }

        private int writeStatus(BluetoothDevice device, boolean prepared, int offset) {
            if (!device.equals(mConnectedBleDevice) || prepared) return BluetoothGatt.GATT_REQUEST_NOT_SUPPORTED;
            return offset == 0 ? BluetoothGatt.GATT_SUCCESS : BluetoothGatt.GATT_INVALID_OFFSET;
        }
    }

    private void resetBleClient() {
        mConnectedBleDevice = null;
        mNegotiatedMtu = 23;
        mSubscriptions.clear();
        dropPendingTx();
        mSarBuffer.reset();
        mSarExpectedFrames = mSarReceivedFrames = 0;
        if (mSppClientOut == null) mSessionEncrypted = false;
    }

    public PairingBeaconHandler(MiwearCPCBridge bridge, Handler handler) {
        this.mBridge = bridge;
        this.mHandler = handler;
    }

    public synchronized void ensureInitialized() {
        if (mInitialized) {
            return;
        }
        loadPersistedBondState();
        mProvisioned = "1".equals(McuSettingsStore.getSysProp("mcu.persist.setup_wizard", "0"));
        mSettings.seedIdentityAndProperties();
        registerBluetoothReceiver();
        mInitialized = true;
        ensureBluetoothAdvertisingAndDiscoverable(false);
        pushUpstreamSystemStatus();
    }

    public void seedIdentityAndProperties() {
        mSettings.seedIdentityAndProperties();
    }

    public boolean isBonded() {
        return mIsBonded;
    }

    private void loadPersistedBondState() {
        String userId = McuSettingsStore.getSysProp("persist.miwear_companion_user_id", "");
        String bindHex = McuSettingsStore.getSysProp("persist.sys.miwear.bind_key", "");
        String tokenHex = McuSettingsStore.getSysProp("persist.sys.miwear.app_token", "");
        if (bindHex.matches("[0-9A-Fa-f]{32}")) {
            mBindKey16 = hexToBytes(bindHex);
        }
        if (tokenHex.matches("[0-9A-Fa-f]{32}")) {
            mAppToken16 = hexToBytes(tokenHex);
        } else if (mBindKey16 != null) {
            mAppToken16 = mBindKey16;
        }
        if ((mAppToken16 != null || mBindKey16 != null) && !userId.isEmpty()) {
            mBoundUserId = userId;
            mIsBonded = true;
        }
    }

    private void savePersistedBondState() {
        if (mBoundUserId != null && !mBoundUserId.isEmpty()) {
            McuSettingsStore.setSysProp("persist.miwear_companion_user_id", mBoundUserId);
        }
        if (mBindKey16 != null && mBindKey16.length == 16) {
            McuSettingsStore.setSysProp("persist.sys.miwear.bind_key", bytesToHexNoSpace(mBindKey16));
        }
        if (mAppToken16 != null && mAppToken16.length == 16) {
            McuSettingsStore.setSysProp("persist.sys.miwear.app_token", bytesToHexNoSpace(mAppToken16));
        }
    }

    // -------------------------------------------------------------------------
    // AP-side CPC Channel Handlers
    // -------------------------------------------------------------------------

    public void handleSystemCpc(byte[] payload) {
        ensureInitialized();
        if (payload == null || payload.length == 0) {
            return;
        }
        try {
            byte[] inner = ProtoUtils.extractLengthDelimitedField(payload, 4);
            if (inner == null) {
                inner = payload;
            }
            int type = ProtoUtils.extractVarintField(inner, 1, -1);
            if (type == 1) {
                // BLUETOOTH request
                ensureBluetoothAdvertisingAndDiscoverable(true);
                sendSystemCpcBluetoothStatus(1);
            } else if (type == 2) {
                // SETTINGS update (write key/value or query)
                byte[] settingsMsg = ProtoUtils.extractLengthDelimitedField(inner, 3);
                if (settingsMsg != null) {
                    String key = ProtoUtils.extractStringField(settingsMsg, 2);
                    String val = ProtoUtils.extractStringField(settingsMsg, 3);
                    if (!key.isEmpty()) {
                        mSettings.put(key, val);
                    }
                }
                sendSystemCpcSettingsResponse(0);
            } else if (type == 10) {
                // SETTINGS_LIST_SYNC
                List<String> keys = parseSettingsListSyncRequests(inner);
                byte[] resp = buildSettingsListSyncResponsePacket(keys);
                MiwearCPCBridge.dispatchUpstream("/miwear/system/cpc", resp);
            } else if (type == 11) {
                // CTA_PERM_CHECK
                sendSystemCpcCtaPermResponse();
            } else if (type == 12) {
                // SYSTEM_READY
                pushUpstreamSystemStatus();
            } else {
                sendSystemCpcSettingsResponse(0);
            }
        } catch (Throwable t) {
            Log.w(TAG, "handleSystemCpc error", t);
        }
    }

    public void handleSetupWizard(byte[] payload) {
        ensureInitialized();
        if (payload == null || payload.length == 0) {
            return;
        }
        try {
            byte[] inner = ProtoUtils.extractLengthDelimitedField(payload, 2);
            if (inner == null) {
                return;
            }
            int type = ProtoUtils.extractVarintField(inner, 1, -1);
            Log.i(TAG, "handleSetupWizard: type=" + type + " len=" + payload.length);
            if (type == 3) {
                // Request QR code URL for Mi Fitness scanning
                mProvisioned = false;
                if (!mQrRequested) mHandler.postDelayed(mQrFallback, 3000L);
                mQrRequested = true;
                requestVisibility();
                ensureBluetoothAdvertisingAndDiscoverable(true);
                publishPendingQr();
            } else if (type == 1) {
                // Bluetooth pairing confirm (BTPairInfo.CONFIRM) or status query
                byte[] pairInfo = ProtoUtils.extractLengthDelimitedField(inner, 2);
                int pairType = pairInfo != null
                        ? ProtoUtils.extractVarintField(pairInfo, 1, -1) : -1;
                if (pairType == 2) {
                    byte[] confirmMsg = ProtoUtils.extractLengthDelimitedField(pairInfo, 3);
                    boolean confirmed = confirmMsg != null
                            && ProtoUtils.extractVarintField(confirmMsg, 1, 0) != 0;
                    BluetoothDevice pending = mPendingPairingDevice;
                    Log.i(TAG, "SetupWizard BTPairInfo CONFIRM confirmed=" + confirmed
                            + " hasPending=" + (pending != null));
                    if (pending != null) {
                        try {
                            if (confirmed) {
                                boolean ok = pending.setPairingConfirmation(true);
                                Log.i(TAG, "BT pairing confirmation submitted ok=" + ok);
                            } else {
                                pending.setPairingConfirmation(false);
                                cancelBondReflectively(pending);
                                mPendingPairingDevice = null;
                                mPendingPairingVariant = -1;
                                MiwearCPCBridge.dispatchUpstream(
                                        "/miwear/setupWizard",
                                        MiwearCPCBridge.buildBtPairResultPacket(false));
                            }
                        } catch (Throwable t) {
                            Log.w(TAG, "BT pairing confirmation failed", t);
                        }
                    } else if (!confirmed) {
                        MiwearCPCBridge.dispatchUpstream(
                                "/miwear/setupWizard",
                                MiwearCPCBridge.buildBtPairResultPacket(false));
                    }
                    return;
                }
                ensureBluetoothAdvertisingAndDiscoverable(true);
                if (mIsBonded) {
                    MiwearCPCBridge.dispatchUpstream(
                            "/miwear/setupWizard", MiwearCPCBridge.buildBtPairResultPacket(true));
                    MiwearCPCBridge.dispatchUpstream(
                            "/miwear/setupWizard", MiwearCPCBridge.buildMiwearBindResultPacket(0));
                }
            } else if (type == 2) {
                // Bind status query
                int code = mIsBonded ? 0 : 1;
                MiwearCPCBridge.dispatchUpstream(
                        "/miwear/setupWizard", MiwearCPCBridge.buildMiwearBindResultPacket(code));
            } else if (type == 4 || type == 5) {
                // Setup wizard finished / skip
                Log.i(TAG, "Wizard completion event type=" + type);
                mProvisioned = true;
                mPendingPairingDevice = null;
                mPendingPairingVariant = -1;
                mHandler.removeCallbacks(mQrFallback);
                mQrRequested = false;
                endVisibility();
                mBridge.markDeviceProvisioned();
            }
        } catch (Throwable t) {
            Log.w(TAG, "handleSetupWizard error", t);
        }
    }

    public void handleWatchfaceCpc(byte[] payload) {
        ensureInitialized();
        try {
            if (payload != null) {
                byte[] wf = ProtoUtils.extractLengthDelimitedField(payload, 6);
                if (wf != null) {
                    String id = ProtoUtils.extractStringField(wf, 2);
                    if (!id.isEmpty()) {
                        mActiveWatchfaceId = id;
                    }
                }
            }
            ByteArrayOutputStream item = new ByteArrayOutputStream();
            ProtoUtils.writeVarintField(item, 1, 0);
            ProtoUtils.writeStringField(item, 2, mActiveWatchfaceId);
            ProtoUtils.writeVarintField(item, 4, 1);
            ProtoUtils.writeVarintField(item, 5, 1);

            ByteArrayOutputStream wfBody = new ByteArrayOutputStream();
            ProtoUtils.writeVarintField(wfBody, 1, 1);
            ProtoUtils.writeBytesField(wfBody, 3, item.toByteArray());

            ByteArrayOutputStream ok = new ByteArrayOutputStream();
            ProtoUtils.writeVarintField(ok, 1, 1);
            ProtoUtils.writeBytesField(wfBody, 5, ok.toByteArray());

            ByteArrayOutputStream res = new ByteArrayOutputStream();
            ProtoUtils.writeVarintField(res, 1, 0);
            ProtoUtils.writeBytesField(wfBody, 7, res.toByteArray());
            ProtoUtils.writeVarintField(wfBody, 9, 1);

            ByteArrayOutputStream outer = new ByteArrayOutputStream();
            ProtoUtils.writeVarintField(outer, 1, 5);
            ProtoUtils.writeBytesField(outer, 6, wfBody.toByteArray());
            MiwearCPCBridge.dispatchUpstream("/miwear/watch_face/cpc", outer.toByteArray());
        } catch (Throwable t) {
            Log.w(TAG, "handleWatchfaceCpc error", t);
        }
    }

    public void handleCpcResVersion(byte[] payload) {
        MiwearCPCBridge.dispatchUpstream(
                "/miwear/updater/cpc_res_version",
                McuSettingsStore.DEFAULT_FW_VERSION.getBytes(StandardCharsets.UTF_8));
    }

    public void handleFitnessCpc(String channel, byte[] payload) {
        // Acknowledge fitness/sensor CPC messages so AP health apps never block.
        ByteArrayOutputStream ack = new ByteArrayOutputStream();
        ProtoUtils.writeVarintField(ack, 1, 0);
        MiwearCPCBridge.dispatchUpstream(channel, ack.toByteArray());
    }

    public void handleWatchFaceWearPacket(String channel, byte[] payload, boolean forward) {
        if (forward) {
            handleOutgoingWearPacketFromAp(channel, payload);
        } else {
            handleWatchfaceCpc(payload);
        }
    }

    public void handleOutgoingWearPacketFromAp(String channel, byte[] payload) {
        if (payload == null || payload.length == 0) {
            return;
        }
        if (mSppClientOut != null) {
            sendWearPacketOverSpp(payload, mSessionEncrypted);
        } else if (mConnectedBleDevice != null && mProtoTxChar != null) {
            sendWearPacketOverBle(payload);
        }
    }

    private void pushUpstreamSystemStatus() {
        sendSystemCpcBluetoothStatus(1);
        sendSystemCpcCtaPermResponse();
    }

    private void sendSystemCpcBluetoothStatus(int status) {
        try {
            ByteArrayOutputStream bt = new ByteArrayOutputStream();
            ProtoUtils.writeVarintField(bt, 1, status);
            ProtoUtils.writeStringField(bt, 2, McuSettingsStore.getWatchMac());
            ProtoUtils.writeStringField(bt, 3, McuSettingsStore.getWatchBtName());

            ByteArrayOutputStream sysCpc = new ByteArrayOutputStream();
            ProtoUtils.writeVarintField(sysCpc, 1, 1);
            ProtoUtils.writeBytesField(sysCpc, 2, bt.toByteArray());

            ByteArrayOutputStream env = new ByteArrayOutputStream();
            ProtoUtils.writeVarintField(env, 1, 3);
            ProtoUtils.writeBytesField(env, 4, sysCpc.toByteArray());
            MiwearCPCBridge.dispatchUpstream("/miwear/system/cpc", env.toByteArray());
        } catch (Throwable t) {
            Log.w(TAG, "sendSystemCpcBluetoothStatus error", t);
        }
    }

    private void sendSystemCpcSettingsResponse(int code) {
        try {
            ByteArrayOutputStream resp = new ByteArrayOutputStream();
            ProtoUtils.writeVarintField(resp, 1, code);

            ByteArrayOutputStream sysCpc = new ByteArrayOutputStream();
            ProtoUtils.writeVarintField(sysCpc, 1, 5);
            ProtoUtils.writeBytesField(sysCpc, 6, resp.toByteArray());

            ByteArrayOutputStream env = new ByteArrayOutputStream();
            ProtoUtils.writeVarintField(env, 1, 3);
            ProtoUtils.writeBytesField(env, 4, sysCpc.toByteArray());
            MiwearCPCBridge.dispatchUpstream("/miwear/system/cpc", env.toByteArray());
        } catch (Throwable t) {
            Log.w(TAG, "sendSystemCpcSettingsResponse error", t);
        }
    }

    private void sendSystemCpcCtaPermResponse() {
        try {
            ByteArrayOutputStream cta = new ByteArrayOutputStream();
            ProtoUtils.writeVarintField(cta, 1, 1);
            ProtoUtils.writeBytesField(cta, 2, new byte[0]);

            ByteArrayOutputStream sysCpc = new ByteArrayOutputStream();
            ProtoUtils.writeVarintField(sysCpc, 1, 11);
            ProtoUtils.writeBytesField(sysCpc, 12, cta.toByteArray());

            ByteArrayOutputStream env = new ByteArrayOutputStream();
            ProtoUtils.writeVarintField(env, 1, 3);
            ProtoUtils.writeBytesField(env, 4, sysCpc.toByteArray());
            MiwearCPCBridge.dispatchUpstream("/miwear/system/cpc", env.toByteArray());
        } catch (Throwable t) {
            Log.w(TAG, "sendSystemCpcCtaPermResponse error", t);
        }
    }

    private static List<String> parseSettingsListSyncRequests(byte[] sysCpc) {
        List<String> keys = new ArrayList<>();
        byte[] sync = ProtoUtils.extractLengthDelimitedField(sysCpc, 11);
        if (sync == null) {
            return keys;
        }
        byte[] listWrap = ProtoUtils.extractLengthDelimitedField(sync, 2);
        byte[] scan = listWrap != null ? listWrap : sync;
        int pos = 0;
        while (pos < scan.length) {
            int[] tag = ProtoUtils.readVarint(scan, pos);
            if (tag == null) {
                break;
            }
            int field = tag[0] >>> 3;
            int wire = tag[0] & 7;
            pos = tag[1];
            if (wire == 0) {
                int[] v = ProtoUtils.readVarint(scan, pos);
                if (v == null) break;
                pos = v[1];
            } else if (wire == 2) {
                int[] len = ProtoUtils.readVarint(scan, pos);
                if (len == null || len[1] + len[0] > scan.length) break;
                byte[] chunk = Arrays.copyOfRange(scan, len[1], len[1] + len[0]);
                if (field == 1) {
                    String k = ProtoUtils.extractStringField(chunk, 2);
                    if (k.isEmpty()) {
                        k = ProtoUtils.extractStringField(chunk, 1);
                    }
                    if (!k.isEmpty()) {
                        keys.add(k);
                    }
                } else if (field == 2) {
                    String k = new String(chunk, StandardCharsets.UTF_8);
                    if (!k.isEmpty()) {
                        keys.add(k);
                    }
                }
                pos = len[1] + len[0];
            } else if (wire == 1) {
                pos += 8;
            } else if (wire == 5) {
                pos += 4;
            } else {
                break;
            }
        }
        return keys;
    }

    private byte[] buildSettingsListSyncResponsePacket(List<String> keys) {
        ByteArrayOutputStream listOut = new ByteArrayOutputStream();
        for (String key : keys) {
            String val = mSettings.resolve(key);
            ByteArrayOutputStream item = new ByteArrayOutputStream();
            ProtoUtils.writeVarintField(item, 1, 0);
            ProtoUtils.writeStringField(item, 2, key);
            ProtoUtils.writeStringField(item, 3, val);
            ProtoUtils.writeBytesField(listOut, 1, item.toByteArray());
        }
        ByteArrayOutputStream sync = new ByteArrayOutputStream();
        ProtoUtils.writeVarintField(sync, 1, 2);
        ProtoUtils.writeBytesField(sync, 2, listOut.toByteArray());

        ByteArrayOutputStream sysCpc = new ByteArrayOutputStream();
        ProtoUtils.writeVarintField(sysCpc, 1, 10);
        ProtoUtils.writeBytesField(sysCpc, 11, sync.toByteArray());

        ByteArrayOutputStream env = new ByteArrayOutputStream();
        ProtoUtils.writeVarintField(env, 1, 3);
        ProtoUtils.writeBytesField(env, 4, sysCpc.toByteArray());
        return env.toByteArray();
    }

    public String buildQrCodeUrl() {
        String macNoColon = McuSettingsStore.getWatchMac().replace(":", "");
        String nameEnc = percentEncodeVelaStyle(McuSettingsStore.getWatchBtName());
        int pid = mAdvertisedPid != 0 ? mAdvertisedPid : McuSettingsStore.getWatchPid();
        String mode = McuSettingsStore.getQrMode();
        if ("v3".equals(mode)) {
            return "https://watch.iot.mi.com/download-apps-v3.html?mac=" + macNoColon
                    + "&name=" + nameEnc.replace("%20", "+")
                    + "&redir=" + pid + "&region=cn";
        }
        if ("legacy".equals(mode)) {
            return "https://hlth.io.mi.com/download?redir=7800&pid=" + pid
                    + "&name=" + nameEnc
                    + "&mac=" + macNoColon;
        }
        // Matches physical Xiaomi Watch 6 eSIM pairing QR:
        // https://hlth.io.mi.com/download?redir=34487&name=Xiaomi%20Watch%206%20eSIM&mac=<MAC>
        return "https://hlth.io.mi.com/download?redir=" + pid
                + "&name=" + nameEnc
                + "&mac=" + macNoColon;
    }

    private static byte[] buildQrCodeUrlPacket(String url) {
        ByteArrayOutputStream qr = new ByteArrayOutputStream();
        ProtoUtils.writeStringField(qr, 1, url);

        ByteArrayOutputStream inner = new ByteArrayOutputStream();
        ProtoUtils.writeVarintField(inner, 1, 3);
        ProtoUtils.writeBytesField(inner, 4, qr.toByteArray());

        ByteArrayOutputStream outer = new ByteArrayOutputStream();
        ProtoUtils.writeVarintField(outer, 1, 1);
        ProtoUtils.writeBytesField(outer, 2, inner.toByteArray());
        return outer.toByteArray();
    }

    private static String percentEncodeVelaStyle(String input) {
        StringBuilder sb = new StringBuilder();
        byte[] bytes = input.getBytes(StandardCharsets.UTF_8);
        for (byte b : bytes) {
            int c = b & 0xFF;
            if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')
                    || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~') {
                sb.append((char) c);
            } else {
                sb.append(String.format(Locale.US, "%%%02X", c));
            }
        }
        return sb.toString();
    }

    // -------------------------------------------------------------------------
    // BLE MiBeacon (0xFE95) + GATT Server (0xFDAB)
    // -------------------------------------------------------------------------

    private void registerBluetoothReceiver() {
        if (mReceiverRegistered) {
            return;
        }
        Context ctx = MiwearCPCBridge.getSystemContext();
        if (ctx == null) {
            return;
        }
        try {
            IntentFilter filter = new IntentFilter();
            filter.addAction(BluetoothAdapter.ACTION_STATE_CHANGED);
            filter.addAction(BluetoothDevice.ACTION_BOND_STATE_CHANGED);
            filter.addAction(BluetoothDevice.ACTION_PAIRING_REQUEST);
            filter.setPriority(900);
            ctx.registerReceiver(new BroadcastReceiver() {
                @Override
                public void onReceive(Context context, Intent intent) {
                    mHandler.post(() -> handleBluetoothIntent(intent));
                }
            }, filter);
            mReceiverRegistered = true;
        } catch (Throwable t) {
            Log.w(TAG, "registerBluetoothReceiver failed", t);
        }
    }

    private void handleBluetoothIntent(Intent intent) {
        if (intent == null) {
            return;
        }
        String action = intent.getAction();
        if (BluetoothAdapter.ACTION_STATE_CHANGED.equals(action)) {
            int state = intent.getIntExtra(BluetoothAdapter.EXTRA_STATE, BluetoothAdapter.ERROR);
            if (state == BluetoothAdapter.STATE_ON) {
                mRetries = 0;
                if (mQrRequested) requestVisibility();
                ensureBluetoothAdvertisingAndDiscoverable(true);
            } else if (state == BluetoothAdapter.STATE_TURNING_OFF || state == BluetoothAdapter.STATE_OFF) {
                mPendingPairingDevice = null;
                mPendingPairingVariant = -1;
                endVisibility();
                stopSppServer();
                closeGatt();
            }
        } else if (BluetoothDevice.ACTION_PAIRING_REQUEST.equals(action)) {
            BluetoothDevice device = intent.getParcelableExtra(BluetoothDevice.EXTRA_DEVICE);
            if (device == null || mIsBonded || mProvisioned) {
                return;
            }
            int variant = intent.getIntExtra(BluetoothDevice.EXTRA_PAIRING_VARIANT, -1);
            int passkey = intent.getIntExtra(BluetoothDevice.EXTRA_PAIRING_KEY, 0);
            mPendingPairingDevice = device;
            mPendingPairingVariant = variant;
            String baseName = safeDeviceName(device);
            String displayName = baseName.isEmpty() ? "Phone" : baseName;
            if (variant == BluetoothDevice.PAIRING_VARIANT_PASSKEY_CONFIRMATION
                    && passkey >= 0 && passkey <= 999999) {
                displayName = displayName + " (" + String.format(Locale.US, "%06d", passkey) + ")";
            }
            int transport = device.getType() == BluetoothDevice.DEVICE_TYPE_LE ? 2 : 1;
            Log.i(TAG, "BT pairing request variant=" + variant
                    + " transport=" + transport + " hasName=" + !baseName.isEmpty());
            MiwearCPCBridge.dispatchUpstream(
                    "/miwear/setupWizard",
                    MiwearCPCBridge.buildBtPairDisplayPacket(
                            passkey,
                            displayName,
                            macToBytesBigEndian(device.getAddress()),
                            transport));
        } else if (BluetoothDevice.ACTION_BOND_STATE_CHANGED.equals(action)) {
            int bond = intent.getIntExtra(BluetoothDevice.EXTRA_BOND_STATE, BluetoothDevice.BOND_NONE);
            int prevBond = intent.getIntExtra(
                    BluetoothDevice.EXTRA_PREVIOUS_BOND_STATE, BluetoothDevice.BOND_NONE);
            BluetoothDevice peer = intent.getParcelableExtra(BluetoothDevice.EXTRA_DEVICE);
            if (peer != null && bond == BluetoothDevice.BOND_BONDING
                    && !mIsBonded && !mProvisioned && mPendingPairingDevice == null) {
                mPendingPairingDevice = peer;
            }
            boolean relevant = peer != null && (peer.equals(mPendingPairingDevice)
                    || peer.equals(mBondedPeerDevice) || isActivePeer(peer));
            if (relevant) {
                Log.i(TAG, "BT bond state changed prev=" + prevBond + " next=" + bond);
                if (bond == BluetoothDevice.BOND_BONDED) {
                    mBondedPeerDevice = peer;
                    mPendingPairingDevice = null;
                    mPendingPairingVariant = -1;
                    MiwearCPCBridge.dispatchUpstream(
                            "/miwear/setupWizard", MiwearCPCBridge.buildBtPairResultPacket(true));
                    sendSystemCpcBluetoothStatus(2);
                } else if (bond == BluetoothDevice.BOND_NONE
                        && prevBond == BluetoothDevice.BOND_BONDING) {
                    mPendingPairingDevice = null;
                    mPendingPairingVariant = -1;
                    MiwearCPCBridge.dispatchUpstream(
                            "/miwear/setupWizard", MiwearCPCBridge.buildBtPairResultPacket(false));
                }
            }
        }
    }

    private synchronized boolean isActivePeer(BluetoothDevice peer) {
        return peer.equals(mConnectedBleDevice)
                || (mSppClientSocket != null && peer.equals(mSppClientSocket.getRemoteDevice()));
    }

    // Classic inquiry and LE advertising are independent. Only open a bounded
    // inquiry window after the wizard requests its QR, never merely on boot.
    private void requestVisibility() {
        if (mIsBonded) return;
        try {
            BluetoothAdapter adapter = BluetoothAdapter.getDefaultAdapter();
            if (adapter == null || !adapter.isEnabled()) return;
            int before = adapter.getScanMode();
            if (before == BluetoothAdapter.SCAN_MODE_CONNECTABLE_DISCOVERABLE) {
                if (mPreviousScanMode < 0) return; // Another component owns this window.
            } else {
                if (before != BluetoothAdapter.SCAN_MODE_CONNECTABLE
                        && before != BluetoothAdapter.SCAN_MODE_NONE) return;
                if (!changeScanMode(adapter, BluetoothAdapter.SCAN_MODE_CONNECTABLE_DISCOVERABLE)) return;
                mPreviousScanMode = before;
            }
            mHandler.removeCallbacks(mEndVisibility);
            mHandler.postDelayed(mEndVisibility, 120000L);
            Log.i(TAG, "Wizard requested bounded Classic discovery");
        } catch (RuntimeException e) {
            Log.w(TAG, "Classic discovery unavailable", e);
        }
    }

    private static boolean changeScanMode(BluetoothAdapter adapter, int mode) {
        try {
            // System API on the Android 15 platform, absent from the public SDK jar.
            Object status = BluetoothAdapter.class.getMethod("setScanMode", int.class).invoke(adapter, mode);
            if (Boolean.TRUE.equals(status) || Integer.valueOf(0).equals(status)) return true;
            Log.w(TAG, "Classic scan mode rejected: " + status);
        } catch (ReflectiveOperationException | RuntimeException e) {
            Log.w(TAG, "Classic scan mode unavailable", e);
        }
        return false;
    }

    private void endVisibility() {
        mHandler.removeCallbacks(mEndVisibility);
        int previous = mPreviousScanMode;
        mPreviousScanMode = -1;
        if (previous < 0) return;
        try {
            BluetoothAdapter adapter = BluetoothAdapter.getDefaultAdapter();
            if (adapter != null && adapter.isEnabled()
                    && adapter.getScanMode() == BluetoothAdapter.SCAN_MODE_CONNECTABLE_DISCOVERABLE) {
                changeScanMode(adapter, previous);
            }
        } catch (RuntimeException e) {
            Log.w(TAG, "Classic discovery cleanup failed", e);
        }
    }

    private void publishPendingQr() {
        if (!mQrRequested || !mAdvertising || !mGattReady) return;
        mQrRequested = false;
        mHandler.removeCallbacks(mQrFallback);
        Log.i(TAG, "QR response after GATT and advertising readiness");
        MiwearCPCBridge.dispatchUpstream("/miwear/setupWizard", buildQrCodeUrlPacket(buildQrCodeUrl()));
    }

    private void closeGatt() {
        mHandler.removeCallbacks(mRetry);
        mHandler.removeCallbacks(mTimeout);
        mGattCallback = null;
        mGattReady = mAdvertising = false;
        mAdvertisedPid = 0;
        mPendingServices.clear();
        resetBleClient();
        mProtoTxChar = mProtoRxChar = null;
        AdvertiseCallback adv = mAdvertiseCallback;
        mAdvertiseCallback = null;
        try {
            if (adv != null && mAdvertiser != null) mAdvertiser.stopAdvertising(adv);
        } catch (RuntimeException e) { Log.w(TAG, "stopAdvertising during reset", e); }
        mAdvertiser = null;
        BluetoothGattServer server = mGattServer;
        mGattServer = null;
        try {
            if (server != null) server.close();
        } catch (RuntimeException e) { Log.w(TAG, "GATT close during reset", e); }
    }

    private void radioFailure(String reason) {
        Log.w(TAG, "BLE registration failed: " + reason);
        closeGatt();
        if (mRetries < 4) {
            mHandler.postDelayed(mRetry, 1000L << mRetries++);
        }
    }

    public void ensureBluetoothAdvertisingAndDiscoverable(boolean requested) {
        mHandler.removeCallbacks(mRetry);
        if (requested) mWantAdvertising = true;
        try {
            registerBluetoothReceiver();
            BluetoothAdapter adapter = BluetoothAdapter.getDefaultAdapter();
            if (adapter == null || !adapter.isEnabled()) {
                if (mGattServer != null) closeGatt();
                if ((!mReceiverRegistered || mQrRequested) && mRetries < 4)
                    mHandler.postDelayed(mRetry, 1000L << mRetries++);
                return;
            }
            if (!mSppServerRunning) {
                try {
                    startSppServer();
                } catch (RuntimeException e) {
                    Log.w(TAG, "SPP unavailable; continuing BLE", e);
                }
            }
            if (mGattServer == null) {
                mSettings.refreshAdapterIdentity(mIsBonded);
                // Replay after the controller address resolves. The initial CPC
                // callback can run several seconds before Bluetooth is ON.
                sendSystemCpcBluetoothStatus(1);
                String currentName = adapter.getName();
                if (!mIsBonded && (McuSettingsStore.DEFAULT_WATCH_MODEL.equals(currentName)
                        || McuSettingsStore.legacyBtName().equals(currentName)
                        || "Xiaomi Watch 6 eSIM".equals(currentName))) {
                    try {
                        String desired = McuSettingsStore.getWatchBtName();
                        if (!desired.equals(currentName)
                                && desired.getBytes(StandardCharsets.UTF_8).length <= 25
                                && adapter.setName(desired)) {
                            Log.i(TAG, "Requested wizard name for factory adapter");
                        }
                    } catch (RuntimeException e) {
                        Log.w(TAG, "Adapter name unavailable", e);
                    }
                }
                startGattServer();
                return;
            }
            if (!mGattReady || !mWantAdvertising || mAdvertiseCallback != null) return;
            mAdvertiser = adapter.getBluetoothLeAdvertiser();
            if (mAdvertiser == null) {
                radioFailure("no advertiser");
                return;
            }
            AdvertiseSettings settings = new AdvertiseSettings.Builder()
                    .setAdvertiseMode(AdvertiseSettings.ADVERTISE_MODE_BALANCED)
                    .setConnectable(true).setTimeout(0)
                    .setTxPowerLevel(AdvertiseSettings.ADVERTISE_TX_POWER_HIGH).build();
            AdvertiseData data = new AdvertiseData.Builder()
                    // 3 flags + 4 UUID list + 4 service-data header + 19 payload = 30/31.
                    .addServiceUuid(MIBEACON_UUID)
                    .addServiceData(MIBEACON_UUID, buildMiBeaconServiceData()).build();
            String name = adapter.getName();
            // Legacy scan response: 31 bytes minus UUID16 AD (4) and name header (2).
            AdvertiseData scan = new AdvertiseData.Builder()
                    .setIncludeDeviceName(name != null && name.getBytes(StandardCharsets.UTF_8).length <= 25)
                    .addServiceUuid(MIWEAR_SERVICE_PARCEL_UUID).build();
            mAdvertiseCallback = new Advertising();
            mHandler.postDelayed(mTimeout, 8000L);
            mAdvertiser.startAdvertising(settings, data, scan, mAdvertiseCallback);
        } catch (RuntimeException e) {
            radioFailure(e.getClass().getSimpleName());
        }
    }

    private void addNextService() {
        BluetoothGattService next = mPendingServices.peek();
        if (next == null) {
            mGattReady = true;
            Log.i(TAG, "GATT ready: FDAB DIS BAS");
            ensureBluetoothAdvertisingAndDiscoverable(false);
            return;
        }
        mHandler.postDelayed(mTimeout, 8000L);
        if (!mGattServer.addService(next)) radioFailure("addService rejected " + next.getUuid());
    }

    private byte[] buildMiBeaconServiceData() {
        int pid = McuSettingsStore.getWatchPid();
        mAdvertisedPid = pid;
        byte[] macLe = macToBytesLittleEndian(McuSettingsStore.getWatchMac());
        Log.i(TAG, "FE95 pid=" + pid + " registered=" + mIsBonded);
        byte ctr = (byte) (mFrameCounter++ & 0xFF);
        if (ctr == 0) {
            ctr = 1;
            mFrameCounter = 2;
        }
        return new byte[] {
            // MiBeacon registered flag is bit 8 of the little-endian control word.
            0x10, (byte) (mIsBonded ? 0x59 : 0x58),
            (byte) (pid & 0xFF), (byte) ((pid >>> 8) & 0xFF),
            ctr,
            macLe[0], macLe[1], macLe[2], macLe[3], macLe[4], macLe[5],
            0x2D, 0x01,
            0x00, 0x00, 0x00, 0x00, 0x00, 0x00
        };
    }

    private synchronized void startGattServer() {
        if (mGattServer != null) {
            return;
        }
        Context ctx = MiwearCPCBridge.getSystemContext();
        if (ctx == null) {
            radioFailure("no context");
            return;
        }
        try {
            BluetoothManager bm = (BluetoothManager) ctx.getSystemService(Context.BLUETOOTH_SERVICE);
            if (bm == null) {
                radioFailure("no BluetoothManager");
                return;
            }
            mGattCallback = new GattEvents();
            mGattServer = bm.openGattServer(ctx, mGattCallback);
            if (mGattServer == null) {
                radioFailure("openGattServer failed");
                return;
            }
            BluetoothGattService miwear = new BluetoothGattService(
                    UUID_SERVICE_MIWEAR, BluetoothGattService.SERVICE_TYPE_PRIMARY);
            addChar(miwear, UUID_CHAR_CTRL_POINT,
                    BluetoothGattCharacteristic.PROPERTY_READ
                            | BluetoothGattCharacteristic.PROPERTY_WRITE
                            | BluetoothGattCharacteristic.PROPERTY_NOTIFY,
                    new byte[] {0x00, 0x00});
            addChar(miwear, UUID_CHAR_PROTO_VER,
                    BluetoothGattCharacteristic.PROPERTY_READ,
                    new byte[] {0x02, 0x00, 0x00, 0x00});
            addChar(miwear, UUID_CHAR_MASS_SAR,
                    BluetoothGattCharacteristic.PROPERTY_WRITE_NO_RESPONSE
                            | BluetoothGattCharacteristic.PROPERTY_NOTIFY,
                    new byte[0]);
            addChar(miwear, UUID_CHAR_MIWEAR_VER,
                    BluetoothGattCharacteristic.PROPERTY_READ,
                    McuSettingsStore.DEFAULT_FW_VERSION.getBytes(StandardCharsets.UTF_8));
            mProtoTxChar = addChar(miwear, UUID_CHAR_PROTO_TX,
                    BluetoothGattCharacteristic.PROPERTY_READ
                            | BluetoothGattCharacteristic.PROPERTY_NOTIFY,
                    new byte[0]);
            mProtoRxChar = addChar(miwear, UUID_CHAR_PROTO_RX,
                    BluetoothGattCharacteristic.PROPERTY_WRITE
                            | BluetoothGattCharacteristic.PROPERTY_WRITE_NO_RESPONSE
                            | BluetoothGattCharacteristic.PROPERTY_NOTIFY,
                    new byte[0]);
            addChar(miwear, UUID_CHAR_STAT,
                    BluetoothGattCharacteristic.PROPERTY_READ
                            | BluetoothGattCharacteristic.PROPERTY_NOTIFY,
                    new byte[] {0x00});
            addChar(miwear, UUID_CHAR_OOB,
                    BluetoothGattCharacteristic.PROPERTY_READ
                            | BluetoothGattCharacteristic.PROPERTY_WRITE
                            | BluetoothGattCharacteristic.PROPERTY_NOTIFY,
                    new byte[0]);
            mPendingServices.add(miwear);
            addDisAndBasServices();
            addNextService();
        } catch (Throwable t) {
            radioFailure("startGattServer " + t.getClass().getSimpleName());
        }
    }

    private BluetoothGattCharacteristic addChar(
            BluetoothGattService svc, UUID uuid, int props, byte[] initialVal) {
        int perms = (props & BluetoothGattCharacteristic.PROPERTY_READ) != 0
                ? BluetoothGattCharacteristic.PERMISSION_READ : 0;
        if ((props & (BluetoothGattCharacteristic.PROPERTY_WRITE
                | BluetoothGattCharacteristic.PROPERTY_WRITE_NO_RESPONSE)) != 0) {
            perms |= BluetoothGattCharacteristic.PERMISSION_WRITE;
        }
        BluetoothGattCharacteristic ch = new BluetoothGattCharacteristic(uuid, props, perms);
        ch.setValue(initialVal);
        if ((props & (BluetoothGattCharacteristic.PROPERTY_NOTIFY
                | BluetoothGattCharacteristic.PROPERTY_INDICATE)) != 0) {
            BluetoothGattDescriptor cccd = new BluetoothGattDescriptor(
                    UUID_DESC_CCCD,
                    BluetoothGattDescriptor.PERMISSION_READ
                            | BluetoothGattDescriptor.PERMISSION_WRITE);
            cccd.setValue(BluetoothGattDescriptor.DISABLE_NOTIFICATION_VALUE);
            ch.addDescriptor(cccd);
        }
        svc.addCharacteristic(ch);
        return ch;
    }

    private void addDisAndBasServices() {
        BluetoothGattService dis = new BluetoothGattService(
                UUID_SERVICE_DIS, BluetoothGattService.SERVICE_TYPE_PRIMARY);
        addChar(dis, UUID_CHAR_MANUFACTURER, BluetoothGattCharacteristic.PROPERTY_READ,
                "Xiaomi".getBytes(StandardCharsets.UTF_8));
        addChar(dis, UUID_CHAR_MODEL_NUM, BluetoothGattCharacteristic.PROPERTY_READ,
                McuSettingsStore.DEFAULT_WATCH_MODEL.getBytes(StandardCharsets.UTF_8));
        addChar(dis, UUID_CHAR_SERIAL_NUM, BluetoothGattCharacteristic.PROPERTY_READ,
                McuSettingsStore.getWatchPsn().getBytes(StandardCharsets.UTF_8));
        addChar(dis, UUID_CHAR_FW_REV, BluetoothGattCharacteristic.PROPERTY_READ,
                McuSettingsStore.DEFAULT_FW_VERSION.getBytes(StandardCharsets.UTF_8));
        addChar(dis, UUID_CHAR_SW_REV, BluetoothGattCharacteristic.PROPERTY_READ,
                "OS4.0.53.5.VQFACNXM".getBytes(StandardCharsets.UTF_8));
        mPendingServices.add(dis);

        BluetoothGattService bas = new BluetoothGattService(
                UUID_SERVICE_BAS, BluetoothGattService.SERVICE_TYPE_PRIMARY);
        addChar(bas, UUID_CHAR_BATTERY_LVL,
                BluetoothGattCharacteristic.PROPERTY_READ
                        | BluetoothGattCharacteristic.PROPERTY_NOTIFY,
                new byte[] {85});
        mPendingServices.add(bas);
    }

    private void handleIncomingBleWrite(
            BluetoothDevice device, BluetoothGattCharacteristic ch, byte[] value) {
        if (value == null || value.length < 2) {
            return;
        }
        int seq = (value[0] & 0xFF) | ((value[1] & 0xFF) << 8);
        if (seq == 0 && value.length >= 6 && value[2] == 0x00) {
            // SAR handshake start frame: [0x00, 0x00, 0x00, framesLo, framesHi, ...]
            mSarBuffer.reset();
            mSarExpectedFrames = (value[3] & 0xFF) | ((value[4] & 0xFF) << 8);
            mSarReceivedFrames = 0;
            sendBleNotification(device, ch, new byte[] {0x00, 0x00, 0x01, 0x01, 0x00, 0x00});
            return;
        }
        if (mSarExpectedFrames > 0) {
            mSarBuffer.write(value, 2, value.length - 2);
            mSarReceivedFrames++;
            if (mSarReceivedFrames >= mSarExpectedFrames) {
                byte[] full = mSarBuffer.toByteArray();
                mSarBuffer.reset();
                mSarExpectedFrames = 0;
                mSarReceivedFrames = 0;
                sendBleNotification(device, ch, new byte[] {0x00, 0x00, 0x01, 0x00, 0x00, 0x00});
                processReassembledBlePacket(device, ch, full);
            }
            return;
        }
        processReassembledBlePacket(device, ch, value);
    }

    private void processReassembledBlePacket(
            BluetoothDevice device, BluetoothGattCharacteristic ch, byte[] packet) {
        processIncomingWearPayload(device, ch, packet, mSessionEncrypted);
    }

    private void processIncomingWearPayload(
            BluetoothDevice device, BluetoothGattCharacteristic ch, byte[] packet, boolean encrypted) {
        if (packet == null || packet.length == 0) {
            return;
        }
        byte[] plain = packet;
        if (encrypted && mAppKey16 != null) {
            byte[] dec = tryDecryptPacket(packet);
            if (dec != null) {
                plain = dec;
            }
        }
        int type = ProtoUtils.extractVarintField(plain, 1, -1);
        int id = ProtoUtils.extractVarintField(plain, 2, -1);
        String transport = device != null ? "BLE" : "SPP";
        if (type > 0) {
            Log.i(TAG, "WearPacket rx " + transport + " enc=" + encrypted
                    + " type=" + type + " id=" + id + " len=" + plain.length);
        } else {
            Log.w(TAG, "WearPacket rx " + transport + " unparsed enc=" + encrypted
                    + " len=" + plain.length
                    + (encrypted ? "" : " head=" + bytesToHexPrefix(plain, 8)));
        }
        if (type == 1) {
            handleAccountPacket(device, ch, plain, id);
        } else if (type == 2) {
            handleSystemPacket(device, ch, plain, id);
        } else if (type > 0 && mBridge != null) {
            mBridge.onIncomingWearPacket(type, id, plain);
        }
    }

    private void handleAccountPacket(
            BluetoothDevice device, BluetoothGattCharacteristic ch, byte[] packet, int id) {
        try {
            byte[] acct = ProtoUtils.extractLengthDelimitedField(packet, 3);
            if (id == 17) {
                // GET_BIND_INFO -> notify SetupWizard bind started & reply BindInfoV2 (LOCAL)
                if (!mIsBonded && !mProvisioned) {
                    MiwearCPCBridge.dispatchUpstream(
                            "/miwear/setupWizard", MiwearCPCBridge.buildMiwearBindStartPacket());
                }
                replyBindInfo(device, ch);
            } else if (id == 18 && acct != null) {
                // APP_VERIFY (local bind): Account field 17 -> AppVerify(field 1=appDeviceId, field 2=phonePub64)
                byte[] appVerify = ProtoUtils.extractLengthDelimitedField(acct, 17);
                byte[] phonePub = appVerify != null
                        ? ProtoUtils.extractLengthDelimitedField(appVerify, 2)
                        : null;
                if (phonePub == null) {
                    byte[] legacyVerify = ProtoUtils.extractLengthDelimitedField(acct, 13);
                    phonePub = legacyVerify != null
                            ? ProtoUtils.extractLengthDelimitedField(legacyVerify, 1)
                            : find65BytePublicKey(acct);
                }
                if (phonePub == null || (phonePub.length != 64 && phonePub.length != 65)) {
                    Log.w(TAG, "APP_VERIFY missing/invalid phone public key");
                    replyAccountError(device, ch, 18, 7);
                    return;
                }
                mPhonePublicKey65 = MiFitnessCrypto.prepend04(phonePub);
                mWatchKeyPair = MiFitnessCrypto.generateEcdhP256KeyPair();
                byte[] watchPub64 = MiFitnessCrypto.ecdhPubRaw64(mWatchKeyPair);
                mWatchPublicKey65 = MiFitnessCrypto.prepend04(watchPub64);
                mSharedSecret = MiFitnessCrypto.ecdhSharedSecret(mWatchKeyPair, phonePub);
                mWatchNonce16 = new byte[16];
                mRandom.nextBytes(mWatchNonce16);
                byte[] sig = MiFitnessCrypto.hmacSha256(mSharedSecret, mWatchNonce16);
                ByteArrayOutputStream devVerify = new ByteArrayOutputStream();
                ProtoUtils.writeBytesField(devVerify, 1, watchPub64);
                ProtoUtils.writeBytesField(devVerify, 2, mWatchNonce16);
                ProtoUtils.writeBytesField(devVerify, 3, sig);
                ByteArrayOutputStream acctOut = new ByteArrayOutputStream();
                ProtoUtils.writeBytesField(acctOut, 18, devVerify.toByteArray());
                sendAccountReply(device, ch, 18, acctOut.toByteArray());
                Log.i(TAG, "APP_VERIFY(bind) replied DeviceVerify");
            } else if (id == 19 && acct != null) {
                // CONFIRM (local bind): Account field 19 -> AppConfirm(field 1=appRandom16, field 2=appSign)
                byte[] confirm = ProtoUtils.extractLengthDelimitedField(acct, 19);
                if (confirm == null) {
                    confirm = ProtoUtils.extractLengthDelimitedField(acct, 15);
                }
                byte[] appRand = confirm != null
                        ? ProtoUtils.extractLengthDelimitedField(confirm, 1)
                        : null;
                byte[] appSign = confirm != null
                        ? ProtoUtils.extractLengthDelimitedField(confirm, 2)
                        : null;
                if (appRand == null || mSharedSecret == null || mWatchNonce16 == null) {
                    Log.w(TAG, "CONFIRM(bind) missing key material");
                    replyAccountError(device, ch, 19, 7);
                    return;
                }
                if (appSign != null) {
                    byte[] expected = MiFitnessCrypto.hmacSha256(mSharedSecret, appRand);
                    if (!MessageDigest.isEqual(appSign, expected)) {
                        Log.w(TAG, "CONFIRM(bind) appSign verification failed");
                        replyAccountError(device, ch, 19, 7);
                        return;
                    }
                }
                mAppRandom16 = appRand;
                byte[] salt = concat(mAppRandom16, mWatchNonce16);
                byte[] okm = MiFitnessCrypto.hkdfSha256(
                        mSharedSecret, salt,
                        "miwear-bind".getBytes(StandardCharsets.UTF_8), 64);
                mBindKey16 = Arrays.copyOfRange(okm, 16, 32);
                mAppToken16 = Arrays.copyOfRange(okm, 40, 56);
                ByteArrayOutputStream confirmRsp = new ByteArrayOutputStream();
                ProtoUtils.writeVarintField(confirmRsp, 1, 1);
                ByteArrayOutputStream acctOut = new ByteArrayOutputStream();
                ProtoUtils.writeBytesField(acctOut, 20, confirmRsp.toByteArray());
                sendAccountReply(device, ch, 19, acctOut.toByteArray());
                Log.i(TAG, "CONFIRM(bind) OK; bind key & app token derived");
            } else if ((id == 25 || id == 20) && acct != null) {
                // BIND_RESULT (id=25 in vela-v5, Account field 29 -> inner field 1 = CCM blob)
                byte[] bindWrap = ProtoUtils.extractLengthDelimitedField(acct, 29);
                byte[] blob = bindWrap != null
                        ? ProtoUtils.extractLengthDelimitedField(bindWrap, 1)
                        : ProtoUtils.extractLengthDelimitedField(acct, 16);
                if (blob == null || mBindKey16 == null) {
                    Log.w(TAG, "BIND_RESULT missing encrypted payload or bind key");
                    replyAccountError(device, ch, id, 7);
                    return;
                }
                byte[] aad = "bind-data".getBytes(StandardCharsets.UTF_8);
                byte[] dec = MiFitnessCrypto.miCcmDecrypt(mBindKey16, BIND_DATA_NONCE_12, aad, blob);
                if (dec == null && id == 20) {
                    dec = MiFitnessCrypto.miCcmDecrypt(mBindKey16, new byte[12], aad, blob);
                }
                if (dec == null) {
                    Log.w(TAG, "BIND_RESULT CCM decrypt failed");
                    replyAccountError(device, ch, id, 7);
                    return;
                }
                String uid = ProtoUtils.extractStringField(dec, 1);
                if (!uid.isEmpty()) {
                    mBoundUserId = uid;
                }
                mIsBonded = true;
                mHandler.post(mEndVisibility);
                mSettings.put("miwear_conn_status", "1");
                mSettings.put("bt_conn_status", "1");
                savePersistedBondState();
                ByteArrayOutputStream ok = new ByteArrayOutputStream();
                ProtoUtils.writeVarintField(ok, 3, 0);
                sendAccountReply(device, ch, id, ok.toByteArray());
                Log.i(TAG, "BIND_RESULT OK; local bind completed hasUserId=" + !mBoundUserId.isEmpty());
                if (mBridge != null) {
                    mBridge.onDeviceBonded(mBoundUserId);
                }
            } else if (id == 26 && acct != null) {
                // APP_VERIFY (re-auth): Account field 30 -> AppVerify(field 1=appRandom16)
                byte[] authIkm = mAppToken16 != null ? mAppToken16 : mBindKey16;
                if (!mIsBonded || authIkm == null) {
                    Log.i(TAG, "APP_VERIFY(auth) rejected: not bonded");
                    replyAccountError(device, ch, 26, 4);
                    return;
                }
                byte[] verify = ProtoUtils.extractLengthDelimitedField(acct, 30);
                byte[] appRand = verify != null
                        ? ProtoUtils.extractLengthDelimitedField(verify, 1)
                        : null;
                if (appRand == null || appRand.length != 16) {
                    replyAccountError(device, ch, 26, 4);
                    return;
                }
                mAppRandom16 = appRand;
                mWatchNonce16 = new byte[16];
                mRandom.nextBytes(mWatchNonce16);
                byte[] okm = MiFitnessCrypto.hkdfSha256(
                        authIkm, concat(mAppRandom16, mWatchNonce16),
                        "miwear-auth".getBytes(StandardCharsets.UTF_8), 48);
                mDeviceKey16 = Arrays.copyOfRange(okm, 0, 16);
                mAppKey16 = Arrays.copyOfRange(okm, 16, 32);
                mDeviceIv4 = Arrays.copyOfRange(okm, 32, 36);
                mAppIv4 = Arrays.copyOfRange(okm, 36, 40);
                byte[] sig = MiFitnessCrypto.hmacSha256(mDeviceKey16, mWatchNonce16, mAppRandom16);
                ByteArrayOutputStream dv = new ByteArrayOutputStream();
                ProtoUtils.writeBytesField(dv, 1, mWatchNonce16);
                ProtoUtils.writeBytesField(dv, 2, sig);
                ByteArrayOutputStream acctOut = new ByteArrayOutputStream();
                ProtoUtils.writeBytesField(acctOut, 31, dv.toByteArray());
                sendAccountReply(device, ch, 26, acctOut.toByteArray());
                Log.i(TAG, "APP_VERIFY(auth) replied DeviceVerify");
            } else if (id == 27) {
                // APP_CONFIRM (re-auth): Account field 32 -> AppConfirm(field 1=appSign, field 2=companionInfo)
                byte[] confirm = acct != null ? ProtoUtils.extractLengthDelimitedField(acct, 32) : null;
                byte[] appSign = confirm != null
                        ? ProtoUtils.extractLengthDelimitedField(confirm, 1)
                        : null;
                if (mAppKey16 == null || mAppRandom16 == null || mWatchNonce16 == null) {
                    replyAccountError(device, ch, 27, 4);
                    return;
                }
                if (appSign != null) {
                    byte[] expected = MiFitnessCrypto.hmacSha256(
                            mAppKey16, mAppRandom16, mWatchNonce16);
                    if (!MessageDigest.isEqual(appSign, expected)) {
                        Log.w(TAG, "APP_CONFIRM(auth) appSign verification failed");
                        replyAccountError(device, ch, 27, 7);
                        return;
                    }
                }
                mSessionEncrypted = true;
                ByteArrayOutputStream devConfirm = new ByteArrayOutputStream();
                ProtoUtils.writeVarintField(devConfirm, 1, 1);
                ProtoUtils.writeVarintField(devConfirm, 2, 0x227);
                ProtoUtils.writeVarintField(devConfirm, 3, 0);
                ByteArrayOutputStream acctOut = new ByteArrayOutputStream();
                ProtoUtils.writeBytesField(acctOut, 33, devConfirm.toByteArray());
                sendAccountReply(device, ch, 27, acctOut.toByteArray());
                Log.i(TAG, "APP_CONFIRM(auth) OK; encrypted session active");
                if (mBridge != null) {
                    mBridge.onDeviceBonded(mBoundUserId);
                }
            } else if (id == 31) {
                // COMPANION_CAPABILITY — encrypt reply if session is already encrypted
                MiwearCPCBridge.dispatchUpstream("/mihealth/account", packet);
                ByteArrayOutputStream ok = new ByteArrayOutputStream();
                ProtoUtils.writeVarintField(ok, 3, 0);
                ByteArrayOutputStream wp = new ByteArrayOutputStream();
                ProtoUtils.writeVarintField(wp, 1, 1);
                ProtoUtils.writeVarintField(wp, 2, 31);
                ProtoUtils.writeBytesField(wp, 3, ok.toByteArray());
                sendWearPacketReply(device, ch, wp.toByteArray(), mSessionEncrypted);
            } else {
                // Forward other account messages to AP
                MiwearCPCBridge.dispatchUpstream("/mihealth/account", packet);
            }
        } catch (Throwable t) {
            Log.w(TAG, "handleAccountPacket error", t);
        }
    }

    private void replyBindInfo(BluetoothDevice device, BluetoothGattCharacteristic ch) {
        ByteArrayOutputStream info = new ByteArrayOutputStream();
        ProtoUtils.writeVarintField(info, 1, 2); // verifyMode = 2 (LOCAL)
        ProtoUtils.writeStringField(info, 2, McuSettingsStore.getWatchPsn());
        ProtoUtils.writeStringField(info, 3, McuSettingsStore.getWatchMac());
        ProtoUtils.writeStringField(info, 4, McuSettingsStore.getMiwearModel());
        ProtoUtils.writeVarintField(info, 5, 0); // oobMode = 0
        byte[] nonce = new byte[16];
        mRandom.nextBytes(nonce);
        ProtoUtils.writeBytesField(info, 6, nonce);
        ProtoUtils.writeStringField(info, 7, McuSettingsStore.getWatchDid());

        ByteArrayOutputStream acct = new ByteArrayOutputStream();
        ProtoUtils.writeBytesField(acct, 12, info.toByteArray());
        sendAccountReply(device, ch, 17, acct.toByteArray());
        Log.i(TAG, "GET_BIND_INFO prepared model=" + McuSettingsStore.getMiwearModel());
    }

    private void replyAccountError(
            BluetoothDevice device, BluetoothGattCharacteristic ch, int id, int err) {
        ByteArrayOutputStream acct = new ByteArrayOutputStream();
        ProtoUtils.writeVarintField(acct, 3, err);
        sendAccountReply(device, ch, id, acct.toByteArray());
    }

    private void sendAccountReply(
            BluetoothDevice device, BluetoothGattCharacteristic ch, int id, byte[] acctPayload) {
        ByteArrayOutputStream wp = new ByteArrayOutputStream();
        ProtoUtils.writeVarintField(wp, 1, 1);
        ProtoUtils.writeVarintField(wp, 2, id);
        ProtoUtils.writeBytesField(wp, 3, acctPayload);
        sendWearPacketReply(device, ch, wp.toByteArray(), false);
    }

    private void handleSystemPacket(
            BluetoothDevice device, BluetoothGattCharacteristic ch, byte[] packet, int id) {
        try {
            ByteArrayOutputStream sysOut = new ByteArrayOutputStream();
            if (id == 1) {
                // Device status with live SM-L705F BatteryManager telemetry
                HealthSensorBridge.BatterySnapshot battSnap = HealthSensorBridge.readBatteryStatus();
                ByteArrayOutputStream batt = new ByteArrayOutputStream();
                ProtoUtils.writeVarintField(batt, 1, battSnap.levelPct);
                ProtoUtils.writeVarintField(batt, 3, battSnap.xiaomiChargeState);
                ByteArrayOutputStream st = new ByteArrayOutputStream();
                ProtoUtils.writeBytesField(st, 1, batt.toByteArray());
                ProtoUtils.writeBytesField(sysOut, 2, st.toByteArray());
            } else if (id == 2) {
                // GET_DEVICE_INFO
                ByteArrayOutputStream di = new ByteArrayOutputStream();
                ProtoUtils.writeStringField(di, 1, McuSettingsStore.getWatchPsn());
                ProtoUtils.writeStringField(di, 2, McuSettingsStore.DEFAULT_FW_VERSION);
                ProtoUtils.writeStringField(di, 4, McuSettingsStore.getMiwearModel());
                ProtoUtils.writeStringField(di, 5, McuSettingsStore.DEFAULT_WATCH_PRODUCT);
                ProtoUtils.writeBytesField(sysOut, 3, di.toByteArray());
            } else if (id == 3) {
                // SET_SYSTEM_TIME (SystemProtos$System field 4 -> SystemTime)
                applySystemTimeFromPacket(packet);
                ProtoUtils.writeVarintField(sysOut, 100, 0);
            } else if (id == 31) {
                ByteArrayOutputStream cap = new ByteArrayOutputStream();
                ProtoUtils.writeVarintField(cap, 1, 2);
                ProtoUtils.writeVarintField(cap, 2, 0);
                ProtoUtils.writeBytesField(sysOut, 18, cap.toByteArray());
            } else if (id == 41) {
                ProtoUtils.writeVarintField(sysOut, 100, 0);
            } else if (id == 10) {
                ByteArrayOutputStream ack = new ByteArrayOutputStream();
                ProtoUtils.writeVarintField(ack, 1, 0);
                ProtoUtils.writeBytesField(sysOut, 23, ack.toByteArray());
            } else if (id == 24) {
                // GET_WRIST_SCREEN -> WRIST_SCREEN_FIELD_NUMBER = 7
                ByteArrayOutputStream wrist = new ByteArrayOutputStream();
                ProtoUtils.writeVarintField(wrist, 1, 1);
                ProtoUtils.writeBytesField(sysOut, 7, wrist.toByteArray());
            } else {
                ProtoUtils.writeVarintField(sysOut, 100, 0);
            }
            ByteArrayOutputStream wp = new ByteArrayOutputStream();
            ProtoUtils.writeVarintField(wp, 1, 2);
            ProtoUtils.writeVarintField(wp, 2, id);
            ProtoUtils.writeBytesField(wp, 4, sysOut.toByteArray());
            sendWearPacketReply(device, ch, wp.toByteArray(), mSessionEncrypted);
        } catch (Throwable t) {
            Log.w(TAG, "handleSystemPacket error", t);
        }
    }

    /**
     * Parses Xiaomi {@code SystemProtos$SystemTime} (field 4 of {@code SystemProtos$System})
     * and applies timezone, wall clock, and 12h/24h format via {@link AlarmManager}.
     */
    private void applySystemTimeFromPacket(byte[] wearPacket) {
        try {
            byte[] sysMsg = ProtoUtils.extractLengthDelimitedField(wearPacket, 4);
            if (sysMsg == null) {
                return;
            }
            byte[] st = ProtoUtils.extractLengthDelimitedField(sysMsg, 4);
            if (st == null) {
                return;
            }
            byte[] datePb = ProtoUtils.extractLengthDelimitedField(st, 1);
            byte[] timePb = ProtoUtils.extractLengthDelimitedField(st, 2);
            byte[] tzPb = ProtoUtils.extractLengthDelimitedField(st, 3);
            int is12h = ProtoUtils.extractVarintField(st, 4, -1);

            String resolvedTzId = null;
            if (tzPb != null) {
                String id = ProtoUtils.extractStringField(tzPb, 3);
                if (!id.isEmpty()) {
                    resolvedTzId = id;
                } else {
                    int rawOff = ProtoUtils.extractVarintField(tzPb, 1, Integer.MIN_VALUE);
                    if (rawOff != Integer.MIN_VALUE) {
                        int offsetQuarters = (rawOff >>> 1) ^ -(rawOff & 1);
                        int totalMin = offsetQuarters * 15;
                        if (totalMin >= -720 && totalMin <= 840) {
                            char sign = totalMin >= 0 ? '+' : '-';
                            int absMin = Math.abs(totalMin);
                            resolvedTzId = String.format(
                                    Locale.US, "GMT%c%02d:%02d", sign, absMin / 60, absMin % 60);
                        }
                    }
                }
            }

            Context ctx = MiwearCPCBridge.getSystemContext();
            AlarmManager am = null;
            if (ctx != null) {
                Object svc = ctx.getSystemService(Context.ALARM_SERVICE);
                if (svc instanceof AlarmManager) {
                    am = (AlarmManager) svc;
                }
            }

            TimeZone tz = TimeZone.getDefault();
            if (resolvedTzId != null && !resolvedTzId.isEmpty()) {
                mSettings.put("persist.system_tz", resolvedTzId);
                McuSettingsStore.setSysProp("persist.sys.timezone", resolvedTzId);
                if (am != null) {
                    try {
                        am.setTimeZone(resolvedTzId);
                    } catch (Throwable ignored) {
                        // Fall back to property update.
                    }
                }
                tz = TimeZone.getTimeZone(resolvedTzId);
            }

            if (datePb != null && timePb != null) {
                int year = ProtoUtils.extractVarintField(datePb, 1, 0);
                int month = ProtoUtils.extractVarintField(datePb, 2, 0);
                int day = ProtoUtils.extractVarintField(datePb, 3, 0);
                int hour = ProtoUtils.extractVarintField(timePb, 1, 0);
                int minute = ProtoUtils.extractVarintField(timePb, 2, 0);
                int second = ProtoUtils.extractVarintField(timePb, 3, 0);
                int millis = ProtoUtils.extractVarintField(timePb, 4, 0);
                if (year >= 2024 && year <= 2040 && month >= 1 && month <= 12
                        && day >= 1 && day <= 31 && hour >= 0 && hour <= 23
                        && minute >= 0 && minute <= 59 && second >= 0 && second <= 59) {
                    Calendar cal = Calendar.getInstance(tz);
                    cal.set(Calendar.YEAR, year);
                    cal.set(Calendar.MONTH, month - 1);
                    cal.set(Calendar.DAY_OF_MONTH, day);
                    cal.set(Calendar.HOUR_OF_DAY, hour);
                    cal.set(Calendar.MINUTE, minute);
                    cal.set(Calendar.SECOND, second);
                    cal.set(Calendar.MILLISECOND, Math.max(0, Math.min(999, millis)));
                    long epochMs = cal.getTimeInMillis();
                    if (am != null) {
                        try {
                            am.setTime(epochMs);
                        } catch (Throwable ignored) {
                            // Ignore if permission or service unavailable.
                        }
                    }
                    Log.i(TAG, "SET_SYSTEM_TIME applied tz=" + tz.getID()
                            + " date=" + year + "-" + month + "-" + day);
                }
            }

            if (is12h == 0 || is12h == 1) {
                String fmt = is12h == 1 ? "12" : "24";
                mSettings.put("persist.system_time_format", fmt);
                if (ctx != null && ctx.getContentResolver() != null) {
                    try {
                        Settings.System.putString(ctx.getContentResolver(), "time_12_24", fmt);
                    } catch (Throwable ignored) {
                        // Non-fatal.
                    }
                }
            }
        } catch (Throwable t) {
            Log.w(TAG, "applySystemTimeFromPacket error: " + t.getMessage());
        }
    }

    private byte[] tryEncryptPacket(byte[] plain) {
        if (mDeviceKey16 == null) {
            return plain;
        }
        try {
            return MiFitnessCrypto.aesCtrWithKeyIv(mDeviceKey16, plain);
        } catch (Throwable t) {
            return plain;
        }
    }

    private byte[] tryDecryptPacket(byte[] cipher) {
        if (mAppKey16 == null) {
            return null;
        }
        try {
            byte[] dec = MiFitnessCrypto.aesCtrWithKeyIv(mAppKey16, cipher);
            if (ProtoUtils.extractVarintField(dec, 1, -1) > 0) {
                return dec;
            }
            if (mAppIv4 != null) {
                byte[] legacy = MiFitnessCrypto.aesCtrTransform(mAppKey16, mAppIv4, cipher);
                if (ProtoUtils.extractVarintField(legacy, 1, -1) > 0) {
                    return legacy;
                }
            }
            return dec;
        } catch (Throwable t) {
            return null;
        }
    }

    private void sendWearPacketReply(
            BluetoothDevice device, BluetoothGattCharacteristic ch, byte[] wp, boolean encrypt) {
        boolean useEnc = encrypt && mSessionEncrypted;
        if (device != null) {
            byte[] out = useEnc ? tryEncryptPacket(wp) : wp;
            BluetoothGattCharacteristic target = mProtoTxChar != null ? mProtoTxChar : ch;
            sendBleNotification(device, target, out);
        } else if (mSppClientOut != null) {
            sendWearPacketOverSpp(wp, useEnc);
        }
    }

    private void sendWearPacketOverBle(byte[] payload) {
        if (mConnectedBleDevice != null && mProtoTxChar != null) {
            sendBleNotification(mConnectedBleDevice, mProtoTxChar, payload);
        }
    }

    private void sendBleNotification(
            BluetoothDevice device, BluetoothGattCharacteristic ch, byte[] data) {
        if (mGattServer == null || device == null || !device.equals(mConnectedBleDevice)
                || ch == null || data == null || !mSubscriptions.contains(ch)) return;
        int max = Math.min(512, mNegotiatedMtu - 3);
        if (data.length > (256 - mChunks.size()) * max) {
            Log.w(TAG, "GATT transmission queue full");
            return;
        }
        boolean idle = mChunks.isEmpty();
        for (int off = 0; off < data.length; off += max) {
            mChunks.add(new Chunk(ch, Arrays.copyOfRange(data, off, Math.min(data.length, off + max))));
        }
        if (idle) sendNextChunk();
    }

    private void dropPendingTx() {
        mHandler.removeCallbacks(mTxTimeout);
        mChunks.clear();
    }

    private void sendNextChunk() {
        while (!mChunks.isEmpty() && !mSubscriptions.contains(mChunks.peek().ch)) mChunks.remove();
        Chunk next = mChunks.peek();
        if (next == null) return;
        try {
            mHandler.postDelayed(mTxTimeout, 8000L);
            int result = mGattServer.notifyCharacteristicChanged(mConnectedBleDevice, next.ch, false, next.bytes);
            if (result != android.bluetooth.BluetoothStatusCodes.SUCCESS) {
                Log.w(TAG, "GATT notification rejected status=" + result);
                dropPendingTx();
            }
        } catch (RuntimeException e) {
            dropPendingTx();
            Log.w(TAG, "GATT notify failed", e);
        }
    }

    // -------------------------------------------------------------------------
    // Bluetooth Classic SPP Server (00001101) with L1/L2 Framing
    // -------------------------------------------------------------------------

    public synchronized void startSppServer() {
        if (mSppServerRunning) {
            return;
        }
        BluetoothAdapter adapter = BluetoothAdapter.getDefaultAdapter();
        if (adapter == null || !adapter.isEnabled()) {
            return;
        }
        mSppServerRunning = true;
        int epoch = ++mSppEpoch;
        Thread t = new Thread(() -> runSppServerLoop(epoch), "MiwearSppServer");
        t.setDaemon(true);
        t.start();
    }

    public synchronized void stopSppServer() {
        ++mSppEpoch;
        mSppServerRunning = false;
        closeCurrentSppClient();
        try {
            if (mSppServerSocket != null) {
                mSppServerSocket.close();
                mSppServerSocket = null;
            }
        } catch (Throwable ignored) {
            // Ignore close failures.
        }
    }

    private synchronized void closeCurrentSppClient() {
        try {
            if (mSppClientSocket != null) {
                mSppClientSocket.close();
            }
        } catch (Throwable ignored) {
            // Ignore.
        }
        mSppClientSocket = null;
        mSppClientOut = null;
        mSppUsesVelaV5 = false;
        if (mConnectedBleDevice == null) {
            mSessionEncrypted = false;
        }
    }

    private void runSppServerLoop(int epoch) {
        try {
            BluetoothAdapter adapter = BluetoothAdapter.getDefaultAdapter();
            if (adapter == null) return;
            try (BluetoothServerSocket server = adapter.listenUsingRfcommWithServiceRecord(
                    "Xiaomi Watch 6 SPP", UUID_SPP)) {
                synchronized (this) {
                    if (epoch != mSppEpoch) return;
                    mSppServerSocket = server;
                }
                int connSeq = 0;
                while (mSppServerRunning && epoch == mSppEpoch) {
                    BluetoothSocket client = server.accept();
                    if (client == null) break;
                    BluetoothSocket previous;
                    synchronized (this) {
                        if (epoch != mSppEpoch) {
                            client.close();
                            return;
                        }
                        previous = mSppClientSocket;
                        mSppClientSocket = client;
                        mSppClientOut = null;
                        mSppUsesVelaV5 = false;
                        mSppTxSeqNum = 1;
                        mVelaTxSeq = 0;
                        mVelaSession++;
                    }
                    if (previous != null) {
                        try {
                            previous.close();
                        } catch (Throwable ignored) {
                            // Replaced stale RFCOMM socket cleanly.
                        }
                    }
                    final BluetoothSocket accepted = client;
                    final BluetoothDevice remote = accepted.getRemoteDevice();
                    Thread worker = new Thread(
                            () -> processSppStream(accepted, remote),
                            "MiwearSppWorker-" + epoch + "-" + (++connSeq));
                    worker.setDaemon(true);
                    worker.start();
                }
            }
        } catch (Exception e) {
            if (epoch == mSppEpoch) Log.w(TAG, "SPP listener stopped", e);
        } finally {
            synchronized (this) {
                if (epoch == mSppEpoch) {
                    closeCurrentSppClient();
                    mSppServerSocket = null;
                    mSppServerRunning = false;
                }
            }
        }
    }

    private void processSppStream(BluetoothSocket socket, BluetoothDevice device) {
        try {
            InputStream in = socket.getInputStream();
            OutputStream out = socket.getOutputStream();
            synchronized (this) {
                if (mSppClientSocket != socket) return;
                mSppClientOut = out;
                mSppUsesVelaV5 = false;
                mSppTxSeqNum = 1;
                mVelaTxSeq = 0;
                mVelaSession++;
            }
            Log.i(TAG, "SPP client connected");
            if (!mIsBonded && !mProvisioned) {
                mHandler.post(() -> MiwearCPCBridge.dispatchUpstream(
                        "/miwear/setupWizard", MiwearCPCBridge.buildMiwearBindStartPacket()));
            }
            byte[] buf = new byte[4096];
            int filled = 0;
            while (mSppServerRunning && socket.isConnected()) {
                int n = in.read(buf, filled, buf.length - filled);
                if (n <= 0) {
                    break;
                }
                filled += n;
                // Parse L1 frames (magic 0xA5 0xA5) or legacy SPP version probe (0xBA 0xDC)
                int consumed = parseSppFrames(out, device, buf, filled);
                if (consumed > 0 && consumed < filled) {
                    System.arraycopy(buf, consumed, buf, 0, filled - consumed);
                }
                filled -= consumed;
                if (filled == buf.length) {
                    filled = 0;
                }
            }
        } catch (Throwable t) {
            Log.i(TAG, "SPP client stream closed: " + t.getMessage());
        } finally {
            synchronized (this) {
                if (mSppClientSocket == socket) closeCurrentSppClient();
            }
        }
    }

    private int parseSppFrames(OutputStream out, BluetoothDevice dev, byte[] buf, int len)
            throws Exception {
        int pos = 0;
        boolean loggedSkip = false;
        while (pos + 8 <= len) {
            int b0 = buf[pos] & 0xFF;
            int b1 = buf[pos + 1] & 0xFF;
            if (b0 == 0xA5 && b1 == 0xA5) {
                int flags = buf[pos + 2] & 0xFF;
                int seq = buf[pos + 3] & 0xFF;
                int plen = (buf[pos + 4] & 0xFF) | ((buf[pos + 5] & 0xFF) << 8);
                if (pos + 8 + plen > len) {
                    break;
                }
                byte[] body = Arrays.copyOfRange(buf, pos + 8, pos + 8 + plen);
                handleIncomingL1Packet(out, dev, flags, seq, body);
                pos += 8 + plen;
                loggedSkip = false;
            } else if (b0 == 0xBA && b1 == 0xDC && pos + 9 <= len) {
                byte sn = buf[pos + 8];
                out.write(buildSppVersionResponse(sn));
                out.flush();
                pos += Math.min(len - pos, 14);
                loggedSkip = false;
            } else {
                if (!loggedSkip) {
                    Log.w(TAG, "SPP unknown frame prefix len=" + (len - pos)
                            + " head=" + bytesToHexPrefix(
                                    Arrays.copyOfRange(buf, pos, Math.min(len, pos + 8)), 8));
                    loggedSkip = true;
                }
                pos++;
            }
        }
        return pos;
    }

    private synchronized void handleIncomingL1Packet(
            OutputStream out, BluetoothDevice dev, int flags, int seq, byte[] body)
            throws Exception {
        if (out != mSppClientOut) return;
        int type = flags & 0x0F;
        if (type == 1) {
            Log.d(TAG, "SPP L1 ACK rx seq=" + seq);
            return;
        }
        if (type == 2) {
            mSppUsesVelaV5 = true;
            Log.i(TAG, "SPP L1 SessionConfig rx seq=" + seq + " len=" + body.length);
            if (body.length > 0 && body[0] == 0x01) {
                mVelaTxSeq = 0;
                mVelaSession++;
                out.write(buildL1StartRspPacket());
                out.flush();
            }
            return;
        }
        // Do not ACK empty control frames (e.g. a peer rejecting DATA).
        if (body.length == 0) {
            Log.w(TAG, "SPP L1 empty rx flags=" + flags + " seq=" + seq);
            return;
        }
        out.write(buildL1AckPacket(seq));
        out.flush();
        boolean isVelaData = (type == 3)
                || (mSppUsesVelaV5 && body.length >= 2)
                || (!mSessionEncrypted && body.length >= 2
                        && (body[0] == 1 || body[0] == 2 || body[0] == 7)
                        && (body[1] == 1 || body[1] == 2));
        if (isVelaData) {
            mSppUsesVelaV5 = true;
            if (body.length < 2) {
                return;
            }
            int channel = body[0] & 0xFF;
            int opcode = body[1] & 0xFF;
            byte[] payload = Arrays.copyOfRange(body, 2, body.length);
            Log.i(TAG, "SPP vela-v5 rx type=" + type + " seq=" + seq
                    + " ch=" + channel + " op=" + opcode + " len=" + payload.length);
            if (channel == 1 && payload.length > 0) {
                boolean encrypted = (opcode == 2);
                int session = mVelaSession;
                mHandler.post(() -> {
                    if (out == mSppClientOut && session == mVelaSession) {
                        processIncomingWearPayload(null, null, payload, encrypted);
                    }
                });
            }
            return;
        }
        Log.i(TAG, "SPP legacy rx flags=" + flags + " seq=" + seq + " len=" + body.length);
        byte[] copy = body.clone();
        mHandler.post(() -> processIncomingWearPayload(null, null, copy, mSessionEncrypted));
    }

    private static byte[] buildL1StartRspPacket() {
        int crc = MiFitnessCrypto.computeCrc16(L1_START_RSP_BODY);
        byte[] pkt = new byte[8 + L1_START_RSP_BODY.length];
        pkt[0] = (byte) 0xA5;
        pkt[1] = (byte) 0xA5;
        pkt[2] = 0x02;
        pkt[3] = 0x00;
        pkt[4] = (byte) (L1_START_RSP_BODY.length & 0xFF);
        pkt[5] = 0x00;
        pkt[6] = (byte) (crc & 0xFF);
        pkt[7] = (byte) ((crc >>> 8) & 0xFF);
        System.arraycopy(L1_START_RSP_BODY, 0, pkt, 8, L1_START_RSP_BODY.length);
        return pkt;
    }

    private static byte[] buildL1AckPacket(int seq) {
        return new byte[] {(byte) 0xA5, (byte) 0xA5, 0x01, (byte) (seq & 0xFF), 0, 0, 0, 0};
    }

    private static byte[] buildSppVersionResponse(byte sn) {
        return new byte[] {
            (byte) 0xBA, (byte) 0xDC, (byte) 0xFE, 0x00,
            (byte) 0x80, 0x06, 0x00, 0x00, sn, 0x00,
            0x02, 0x00, 0x00, (byte) 0xEF
        };
    }

    private synchronized void sendWearPacketOverSpp(byte[] payload, boolean encrypt) {
        OutputStream target = mSppClientOut;
        if (target == null || payload == null) {
            return;
        }
        try {
            boolean useEnc = encrypt && mSessionEncrypted && mDeviceKey16 != null;
            byte[] data = useEnc ? tryEncryptPacket(payload) : payload;
            byte[] body;
            byte flags;
            if (mSppUsesVelaV5) {
                body = new byte[2 + data.length];
                body[0] = 0x01; // Pb channel
                body[1] = (byte) (useEnc ? 0x02 : 0x01); // 0x01=Plain, 0x02=Encrypted
                System.arraycopy(data, 0, body, 2, data.length);
                flags = 0x03; // Data frame
            } else {
                body = data;
                flags = 0x00;
            }
            int crc = MiFitnessCrypto.computeCrc16(body);
            int seq = flags == 3 ? mVelaTxSeq : mSppTxSeqNum;
            byte[] hdr = new byte[] {
                (byte) 0xA5, (byte) 0xA5, flags, (byte) seq,
                (byte) (body.length & 0xFF), (byte) ((body.length >>> 8) & 0xFF),
                (byte) (crc & 0xFF), (byte) ((crc >>> 8) & 0xFF)
            };
            byte[] frame = Arrays.copyOf(hdr, hdr.length + body.length);
            System.arraycopy(body, 0, frame, hdr.length, body.length);
            target.write(frame);
            target.flush();
            if (flags == 3) {
                mVelaTxSeq = (seq + 1) & 0xFF;
                Log.d(TAG, "SPP L1 DATA tx seq=" + seq + " len=" + body.length);
            } else {
                mSppTxSeqNum = (seq + 1) & 0xFF;
            }
        } catch (Throwable t) {
            Log.w(TAG, "sendWearPacketOverSpp failed", t);
        }
    }

    private static String safeDeviceName(BluetoothDevice device) {
        if (device == null) {
            return "";
        }
        try {
            String name = device.getName();
            return name != null ? name.trim() : "";
        } catch (RuntimeException e) {
            return "";
        }
    }

    private static void cancelBondReflectively(BluetoothDevice device) {
        if (device == null) {
            return;
        }
        try {
            BluetoothDevice.class.getMethod("cancelBondProcess").invoke(device);
        } catch (ReflectiveOperationException | RuntimeException ignored) {
            // Hidden platform API; best-effort cleanup on explicit user rejection.
        }
    }

    private static byte[] find65BytePublicKey(byte[] blob) {
        if (blob == null) {
            return null;
        }
        for (int i = 0; i <= blob.length - 65; i++) {
            if (blob[i] == 0x04) {
                return Arrays.copyOfRange(blob, i, i + 65);
            }
        }
        return null;
    }

    private static byte[] concat(byte[] a, byte[] b) {
        int al = a == null ? 0 : a.length;
        int bl = b == null ? 0 : b.length;
        byte[] out = new byte[al + bl];
        if (al > 0) System.arraycopy(a, 0, out, 0, al);
        if (bl > 0) System.arraycopy(b, 0, out, al, bl);
        return out;
    }

    private static byte[] macToBytesBigEndian(String mac) {
        byte[] out = new byte[6];
        if (mac == null) {
            return out;
        }
        String[] parts = mac.split(":");
        if (parts.length == 6) {
            try {
                for (int i = 0; i < 6; i++) {
                    out[i] = (byte) Integer.parseInt(parts[i], 16);
                }
            } catch (NumberFormatException ignored) {
                return new byte[6];
            }
        }
        return out;
    }

    private static byte[] macToBytesLittleEndian(String mac) {
        String[] parts = mac.split(":");
        byte[] out = new byte[6];
        if (parts.length == 6) {
            for (int i = 0; i < 6; i++) {
                out[5 - i] = (byte) Integer.parseInt(parts[i], 16);
            }
        }
        return out;
    }

    private static byte[] hexToBytes(String hex) {
        int n = hex.length() / 2;
        byte[] out = new byte[n];
        for (int i = 0; i < n; i++) {
            out[i] = (byte) Integer.parseInt(hex.substring(i * 2, i * 2 + 2), 16);
        }
        return out;
    }

    private static String bytesToHexNoSpace(byte[] data) {
        StringBuilder sb = new StringBuilder(data.length * 2);
        for (byte b : data) {
            sb.append(String.format(Locale.US, "%02x", b & 0xFF));
        }
        return sb.toString();
    }

    private static String bytesToHexPrefix(byte[] data, int maxLen) {
        if (data == null || data.length == 0) {
            return "";
        }
        int n = Math.min(data.length, maxLen);
        StringBuilder sb = new StringBuilder(n * 2);
        for (int i = 0; i < n; i++) {
            sb.append(String.format(Locale.US, "%02x", data[i] & 0xFF));
        }
        return sb.toString();
    }
}
