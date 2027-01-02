package com.miwear.server;

import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import java.util.Arrays;

/**
 * Zero-dependency Protobuf wire-format encoder/decoder for HyperOS CPC and
 * Xiaomi WearPacket messages.
 */
public final class ProtoUtils {
    private ProtoUtils() {}

    /**
     * Reads a protobuf base-128 varint starting at {@code offset}.
     * Returns {@code {value, nextOffset}}, or {@code null} on truncation.
     */
    public static int[] readVarint(byte[] data, int offset) {
        if (data == null || offset < 0 || offset >= data.length) {
            return null;
        }
        int result = 0;
        int shift = 0;
        int pos = offset;
        while (pos < data.length && shift < 35) {
            int b = data[pos++] & 0xFF;
            result |= (b & 0x7F) << shift;
            if ((b & 0x80) == 0) {
                return new int[] {result, pos};
            }
            shift += 7;
        }
        return null;
    }

    public static void writeRawVarint32(OutputStream out, int value) {
        int v = value;
        try {
            while ((v & ~0x7F) != 0) {
                out.write((v & 0x7F) | 0x80);
                v >>>= 7;
            }
            out.write(v & 0x7F);
        } catch (IOException ignored) {
            // ByteArrayOutputStream does not throw IOException.
        }
    }

    public static void writeVarintField(ByteArrayOutputStream out, int fieldNumber, int value) {
        writeRawVarint32(out, (fieldNumber << 3));
        writeRawVarint32(out, value);
    }

    public static void writeBytesField(ByteArrayOutputStream out, int fieldNumber, byte[] bytes) {
        if (bytes == null) {
            return;
        }
        writeRawVarint32(out, (fieldNumber << 3) | 2);
        writeRawVarint32(out, bytes.length);
        out.write(bytes, 0, bytes.length);
    }

    public static void writeStringField(ByteArrayOutputStream out, int fieldNumber, String value) {
        byte[] utf8 = (value == null ? "" : value).getBytes(StandardCharsets.UTF_8);
        writeBytesField(out, fieldNumber, utf8);
    }

    public static int extractVarintField(byte[] data, int targetField, int defaultValue) {
        if (data == null || data.length == 0) {
            return defaultValue;
        }
        int pos = 0;
        while (pos < data.length) {
            int[] tag = readVarint(data, pos);
            if (tag == null) {
                break;
            }
            int field = tag[0] >>> 3;
            int wire = tag[0] & 0x07;
            pos = tag[1];
            if (wire == 0) {
                int[] val = readVarint(data, pos);
                if (val == null) {
                    break;
                }
                if (field == targetField) {
                    return val[0];
                }
                pos = val[1];
            } else if (wire == 1) {
                pos += 8;
            } else if (wire == 2) {
                int[] len = readVarint(data, pos);
                if (len == null || len[0] < 0) {
                    break;
                }
                pos = len[1] + len[0];
            } else if (wire == 5) {
                pos += 4;
            } else {
                break;
            }
        }
        return defaultValue;
    }

    public static byte[] extractLengthDelimitedField(byte[] data, int targetField) {
        if (data == null || data.length == 0) {
            return null;
        }
        int pos = 0;
        while (pos < data.length) {
            int[] tag = readVarint(data, pos);
            if (tag == null) {
                break;
            }
            int field = tag[0] >>> 3;
            int wire = tag[0] & 0x07;
            pos = tag[1];
            if (wire == 0) {
                int[] val = readVarint(data, pos);
                if (val == null) {
                    break;
                }
                pos = val[1];
            } else if (wire == 1) {
                pos += 8;
            } else if (wire == 2) {
                int[] len = readVarint(data, pos);
                if (len == null || len[0] < 0 || len[1] + len[0] > data.length) {
                    break;
                }
                if (field == targetField) {
                    return Arrays.copyOfRange(data, len[1], len[1] + len[0]);
                }
                pos = len[1] + len[0];
            } else if (wire == 5) {
                pos += 4;
            } else {
                break;
            }
        }
        return null;
    }

    public static String extractStringField(byte[] data, int targetField) {
        byte[] raw = extractLengthDelimitedField(data, targetField);
        if (raw == null) {
            return "";
        }
        return new String(raw, StandardCharsets.UTF_8);
    }
}
