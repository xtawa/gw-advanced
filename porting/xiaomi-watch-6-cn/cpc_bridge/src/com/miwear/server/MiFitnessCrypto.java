package com.miwear.server;

import java.math.BigInteger;
import java.security.KeyFactory;
import java.security.KeyPair;
import java.security.KeyPairGenerator;
import java.security.MessageDigest;
import java.security.PublicKey;
import java.security.interfaces.ECPublicKey;
import java.security.spec.ECGenParameterSpec;
import java.security.spec.ECParameterSpec;
import java.security.spec.ECPoint;
import java.security.spec.ECPublicKeySpec;
import java.util.Arrays;
import javax.crypto.Cipher;
import javax.crypto.KeyAgreement;
import javax.crypto.Mac;
import javax.crypto.spec.IvParameterSpec;
import javax.crypto.spec.SecretKeySpec;

/**
 * Cryptographic primitives for Xiaomi Mi Fitness BLE/SPP pairing and session
 * security: ECDH P-256 (secp256r1), HKDF-SHA256, HMAC-SHA256, AES-128-CCM
 * (4-byte authentication tag per Mi Wear spec), AES-128-CTR, and CRC-16/IBM.
 */
public final class MiFitnessCrypto {
    private static final int[] CRC16_TABLE = new int[256];

    static {
        for (int i = 0; i < 256; i++) {
            int crc = i;
            for (int bit = 0; bit < 8; bit++) {
                if ((crc & 1) != 0) {
                    crc = (crc >>> 1) ^ 0xA001;
                } else {
                    crc >>>= 1;
                }
            }
            CRC16_TABLE[i] = crc & 0xFFFF;
        }
    }

    private MiFitnessCrypto() {}

    /** Reflected CRC-16/IBM (poly 0xA001, init 0x0000) used by Mi Wear SPP L1 framing. */
    public static int computeCrc16(byte[] data) {
        if (data == null) {
            return 0;
        }
        int crc = 0;
        for (byte b : data) {
            crc = (crc >>> 8) ^ CRC16_TABLE[(crc ^ (b & 0xFF)) & 0xFF];
        }
        return crc & 0xFFFF;
    }

    public static KeyPair generateEcdhP256KeyPair() throws Exception {
        KeyPairGenerator kpg = KeyPairGenerator.getInstance("EC");
        kpg.initialize(new ECGenParameterSpec("secp256r1"));
        return kpg.generateKeyPair();
    }

    /** Returns raw 64-byte uncompressed X||Y coordinates of an EC P-256 public key. */
    public static byte[] ecdhPubRaw64(KeyPair kp) {
        ECPoint w = ((ECPublicKey) kp.getPublic()).getW();
        byte[] x = toFixed32Bytes(w.getAffineX());
        byte[] y = toFixed32Bytes(w.getAffineY());
        byte[] out = new byte[64];
        System.arraycopy(x, 0, out, 0, 32);
        System.arraycopy(y, 0, out, 32, 32);
        return out;
    }

    public static byte[] prepend04(byte[] raw64) {
        if (raw64 == null) {
            return null;
        }
        if (raw64.length == 65 && raw64[0] == 0x04) {
            return raw64;
        }
        byte[] out = new byte[raw64.length + 1];
        out[0] = 0x04;
        System.arraycopy(raw64, 0, out, 1, raw64.length);
        return out;
    }

    /** Computes ECDH P-256 shared secret given peer's 64-byte (X||Y) or 65-byte (0x04||X||Y) key. */
    public static byte[] ecdhSharedSecret(KeyPair localKp, byte[] peerPub) throws Exception {
        if (localKp == null || peerPub == null) {
            throw new IllegalArgumentException("Missing ECDH key material");
        }
        int off = (peerPub.length == 65 && peerPub[0] == 0x04) ? 1 : 0;
        if (peerPub.length - off < 64) {
            throw new IllegalArgumentException("Invalid peer EC public key length: " + peerPub.length);
        }
        BigInteger x = new BigInteger(1, Arrays.copyOfRange(peerPub, off, off + 32));
        BigInteger y = new BigInteger(1, Arrays.copyOfRange(peerPub, off + 32, off + 64));
        ECParameterSpec params = ((ECPublicKey) localKp.getPublic()).getParams();
        PublicKey remotePub = KeyFactory.getInstance("EC")
                .generatePublic(new ECPublicKeySpec(new ECPoint(x, y), params));
        KeyAgreement ka = KeyAgreement.getInstance("ECDH");
        ka.init(localKp.getPrivate());
        ka.doPhase(remotePub, true);
        return ka.generateSecret();
    }

    public static byte[] hmacSha256(byte[] key, byte[]... parts) throws Exception {
        Mac mac = Mac.getInstance("HmacSHA256");
        mac.init(new SecretKeySpec(key, "HmacSHA256"));
        for (byte[] p : parts) {
            if (p != null && p.length > 0) {
                mac.update(p);
            }
        }
        return mac.doFinal();
    }

    public static byte[] hkdfSha256(byte[] ikm, byte[] salt, byte[] info, int outLen) throws Exception {
        byte[] realSalt = (salt != null && salt.length > 0) ? salt : new byte[32];
        byte[] prk = hmacSha256(realSalt, ikm);
        byte[] okm = new byte[outLen];
        byte[] t = new byte[0];
        int written = 0;
        int counter = 1;
        while (written < outLen) {
            Mac mac = Mac.getInstance("HmacSHA256");
            mac.init(new SecretKeySpec(prk, "HmacSHA256"));
            if (t.length > 0) {
                mac.update(t);
            }
            if (info != null && info.length > 0) {
                mac.update(info);
            }
            mac.update((byte) counter++);
            t = mac.doFinal();
            int take = Math.min(t.length, outLen - written);
            System.arraycopy(t, 0, okm, written, take);
            written += take;
        }
        return okm;
    }

    /**
     * Mi Wear AES-128-CCM (RFC 3610, tag length = 4 bytes) decrypt.
     * Returns decrypted plaintext or {@code null} if MAC verification fails.
     */
    public static byte[] miCcmDecrypt(byte[] key16, byte[] nonce, byte[] aad, byte[] cipherAndTag) {
        if (key16 == null || nonce == null || nonce.length < 7 || nonce.length > 13
                || cipherAndTag == null || cipherAndTag.length < 4) {
            return null;
        }
        try {
            int ptLen = cipherAndTag.length - 4;
            byte[] ct = Arrays.copyOfRange(cipherAndTag, 0, ptLen);
            byte[] rxTag = Arrays.copyOfRange(cipherAndTag, ptLen, cipherAndTag.length);
            int q = 15 - nonce.length;

            // S0 = E(K, A0)
            byte[] a0 = buildCtrBlock(nonce, q, 0);
            byte[] s0 = aesEcbBlock(key16, a0);

            // Decrypt CTR blocks starting from counter = 1
            byte[] pt = new byte[ptLen];
            int blockNum = 1;
            for (int off = 0; off < ptLen; off += 16) {
                byte[] si = aesEcbBlock(key16, buildCtrBlock(nonce, q, blockNum++));
                int n = Math.min(16, ptLen - off);
                for (int i = 0; i < n; i++) {
                    pt[off + i] = (byte) (ct[off + i] ^ si[i]);
                }
            }

            // Compute CBC-MAC over (B0 || AAD || plaintext) and XOR with S0[0..3]
            byte[] cbcMac = miCcmMac(key16, nonce, aad, pt, q - 1);
            byte[] calcTag = new byte[4];
            for (int i = 0; i < 4; i++) {
                calcTag[i] = (byte) (cbcMac[i] ^ s0[i]);
            }
            if (!MessageDigest.isEqual(calcTag, rxTag)) {
                return null;
            }
            return pt;
        } catch (Exception e) {
            return null;
        }
    }

    /** Mi Wear AES-128-CCM (RFC 3610, tag length = 4 bytes) encrypt. */
    public static byte[] miCcmEncrypt(byte[] key16, byte[] nonce, byte[] aad, byte[] plaintext) {
        if (key16 == null || nonce == null || nonce.length < 7 || nonce.length > 13 || plaintext == null) {
            return null;
        }
        try {
            int q = 15 - nonce.length;
            byte[] s0 = aesEcbBlock(key16, buildCtrBlock(nonce, q, 0));
            byte[] cbcMac = miCcmMac(key16, nonce, aad, plaintext, q - 1);
            byte[] out = new byte[plaintext.length + 4];
            int blockNum = 1;
            for (int off = 0; off < plaintext.length; off += 16) {
                byte[] si = aesEcbBlock(key16, buildCtrBlock(nonce, q, blockNum++));
                int n = Math.min(16, plaintext.length - off);
                for (int i = 0; i < n; i++) {
                    out[off + i] = (byte) (plaintext[off + i] ^ si[i]);
                }
            }
            for (int i = 0; i < 4; i++) {
                out[plaintext.length + i] = (byte) (cbcMac[i] ^ s0[i]);
            }
            return out;
        } catch (Exception e) {
            return null;
        }
    }

    /** AES-128-CTR transform using 16-byte key and 4-byte IV prefix (12 zero counter bytes). */
    public static byte[] aesCtrTransform(byte[] key16, byte[] iv4, byte[] input) throws Exception {
        byte[] iv16 = new byte[16];
        System.arraycopy(iv4, 0, iv16, 0, Math.min(iv4.length, 4));
        Cipher cipher = Cipher.getInstance("AES/CTR/NoPadding");
        cipher.init(Cipher.ENCRYPT_MODE, new SecretKeySpec(key16, "AES"), new IvParameterSpec(iv16));
        return cipher.doFinal(input);
    }

    /** AES-128-CTR transform using the 16-byte session key itself as the initial IV (vela-v5). */
    public static byte[] aesCtrWithKeyIv(byte[] key16, byte[] input) throws Exception {
        Cipher cipher = Cipher.getInstance("AES/CTR/NoPadding");
        cipher.init(Cipher.ENCRYPT_MODE, new SecretKeySpec(key16, "AES"), new IvParameterSpec(key16));
        return cipher.doFinal(input);
    }

    private static byte[] buildCtrBlock(byte[] nonce, int q, int counter) {
        byte[] a = new byte[16];
        a[0] = (byte) ((q - 1) & 0x07);
        System.arraycopy(nonce, 0, a, 1, nonce.length);
        for (int i = 0; i < q && i < 4; i++) {
            a[15 - i] = (byte) ((counter >>> (i * 8)) & 0xFF);
        }
        return a;
    }

    private static byte[] miCcmMac(byte[] key16, byte[] nonce, byte[] aad, byte[] msg, int qMinus1)
            throws Exception {
        int q = qMinus1 + 1;
        boolean hasAad = aad != null && aad.length > 0;
        byte[] b0 = new byte[16];
        // Flags: M'=((4-2)/2)=1 -> (1<<3)=0x08; L'=q-1; Adata=(hasAad ? 0x40 : 0)
        b0[0] = (byte) ((hasAad ? 0x40 : 0x00) | 0x08 | (qMinus1 & 0x07));
        System.arraycopy(nonce, 0, b0, 1, nonce.length);
        for (int i = 0; i < q && i < 4; i++) {
            b0[15 - i] = (byte) ((msg.length >>> (i * 8)) & 0xFF);
        }
        byte[] x = aesEcbBlock(key16, b0);

        if (hasAad) {
            int aadTotal = 2 + aad.length;
            byte[] aadBuf = new byte[((aadTotal + 15) / 16) * 16];
            aadBuf[0] = (byte) ((aad.length >>> 8) & 0xFF);
            aadBuf[1] = (byte) (aad.length & 0xFF);
            System.arraycopy(aad, 0, aadBuf, 2, aad.length);
            for (int off = 0; off < aadBuf.length; off += 16) {
                x = cbcStep(key16, x, Arrays.copyOfRange(aadBuf, off, off + 16));
            }
        }
        if (msg.length > 0) {
            int paddedLen = ((msg.length + 15) / 16) * 16;
            byte[] msgBuf = new byte[paddedLen];
            System.arraycopy(msg, 0, msgBuf, 0, msg.length);
            for (int off = 0; off < msgBuf.length; off += 16) {
                x = cbcStep(key16, x, Arrays.copyOfRange(msgBuf, off, off + 16));
            }
        }
        return x;
    }

    private static byte[] cbcStep(byte[] key16, byte[] prev, byte[] block16) throws Exception {
        byte[] xored = new byte[16];
        for (int i = 0; i < 16; i++) {
            xored[i] = (byte) (prev[i] ^ block16[i]);
        }
        return aesEcbBlock(key16, xored);
    }

    private static byte[] aesEcbBlock(byte[] key16, byte[] block16) throws Exception {
        Cipher cipher = Cipher.getInstance("AES/ECB/NoPadding");
        cipher.init(Cipher.ENCRYPT_MODE, new SecretKeySpec(key16, "AES"));
        return cipher.doFinal(block16);
    }

    private static byte[] toFixed32Bytes(BigInteger value) {
        byte[] raw = value.toByteArray();
        byte[] out = new byte[32];
        if (raw.length == 32) {
            return raw;
        }
        if (raw.length > 32) {
            System.arraycopy(raw, raw.length - 32, out, 0, 32);
        } else {
            System.arraycopy(raw, 0, out, 32 - raw.length, raw.length);
        }
        return out;
    }
}
