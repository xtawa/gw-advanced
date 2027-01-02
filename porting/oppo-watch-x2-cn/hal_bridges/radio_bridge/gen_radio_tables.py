#!/usr/bin/env python3
"""Deterministic generator for radio_v2_transactions.h and radio14_unsupported.inc.

Reads:
  1. Frozen AOSP AIDL Radio V2 specs (aidl_api/android.hardware.radio.*/2)
  2. Pinned AOSP Android 11 VNDK v30 generated HIDL headers (radio@1.0..1.4)

Verifies every frozen package hash against the SM-L705F vendor V2 binary table.
"""

from __future__ import annotations

import argparse
import pathlib
import re
from typing import Dict, List, Set, Tuple

# SHA-1 hashes verified from SM-L705F /vendor/lib/android.hardware.radio.*-V2-ndk.so
EXPECTED_V2_HASHES: Dict[str, str] = {
    "android.hardware.radio": "bb059adfc597be7a26032661374ee203320b3494",
    "android.hardware.radio.config": "0be135cf3de9586d6aabb58cb6af0ba425431743",
    "android.hardware.radio.data": "cb458326b02e0e87143f24118543e8cc7d6a9e8e",
    "android.hardware.radio.messaging": "50aefda34c9dd40090c8d5925e71d5b84530c3d0",
    "android.hardware.radio.modem": "09927560afccc75a063944fbbab3af48099261ca",
    "android.hardware.radio.network": "1b6608f238bd0b1c642df315621a7b605eafc883",
    "android.hardware.radio.sim": "4f348cc7aca716cc41c09ea95895c4b261231035",
    "android.hardware.radio.voice": "8c5e0d53dc67b5ed221b2da0570a17684d973a20",
}

# Methods explicitly implemented by Radio14Service (excluded from unsupported stubs)
BRIDGED_RADIO14_METHODS: Set[str] = {
    "setResponseFunctions",
    "responseAcknowledgement",
    # SIM & eUICC APDU
    "getIccCardStatus",
    "getImsiForApp",
    "iccOpenLogicalChannel",
    "iccCloseLogicalChannel",
    "iccTransmitApduLogicalChannel",
    "iccTransmitApduBasicChannel",
    "iccIOForApp",
    "requestIccSimAuthentication",
    "supplyIccPinForApp",
    "supplyIccPukForApp",
    "supplyIccPin2ForApp",
    "supplyIccPuk2ForApp",
    "changeIccPinForApp",
    "changeIccPin2ForApp",
    "getFacilityLockForApp",
    "setFacilityLockForApp",
    "setSimCardPower",
    "setSimCardPower_1_1",
    "setUiccSubscription",
    "reportStkServiceIsRunning",
    "sendTerminalResponseToSim",
    "sendEnvelope",
    "sendEnvelopeWithStatus",
    # Modem
    "setRadioPower",
    "getBasebandVersion",
    "getDeviceIdentity",
    "getRadioCapability",
    "setRadioCapability",
    "enableModem",
    "getModemStackStatus",
    "nvResetConfig",
    "requestShutdown",
    "sendDeviceState",
    # Network
    "getVoiceRegistrationState",
    "getDataRegistrationState",
    "getOperator",
    "getSignalStrength",
    "getSignalStrength_1_4",
    "getVoiceRadioTechnology",
    "getNetworkSelectionMode",
    "setNetworkSelectionModeAutomatic",
    "setNetworkSelectionModeManual",
    "getPreferredNetworkType",
    "setPreferredNetworkType",
    "getPreferredNetworkTypeBitmap",
    "setPreferredNetworkTypeBitmap",
    "getImsRegistrationState",
    "setLocationUpdates",
    "setIndicationFilter",
    "setIndicationFilter_1_2",
    "setCellInfoListRate",
    "stopNetworkScan",
    # Data
    "setupDataCall",
    "setupDataCall_1_2",
    "setupDataCall_1_4",
    "deactivateDataCall",
    "deactivateDataCall_1_2",
    "getDataCallList",
    "setInitialAttachApn",
    "setInitialAttachApn_1_4",
    "setDataProfile",
    "setDataProfile_1_4",
    "setDataAllowed",
    # Voice
    "getCurrentCalls",
    "dial",
    "acceptCall",
    "rejectCall",
    "hangup",
    "hangupWaitingOrBackground",
    "hangupForegroundResumeBackground",
    "switchWaitingOrHoldingAndActive",
    "conference",
    "getLastCallFailCause",
    "getMute",
    "setMute",
    "sendDtmf",
    "startDtmf",
    "stopDtmf",
    # Messaging
    "sendSms",
    "sendSMSExpectMore",
    "acknowledgeLastIncomingGsmSms",
    "getSmscAddress",
    "setSmscAddress",
    "reportSmsMemoryStatus",
    "deleteSmsOnSim",
}


def parse_aidl_methods(aidl_path: pathlib.Path) -> List[Tuple[str, int]]:
    txt = aidl_path.read_text(encoding="utf-8")
    # Strip block comments
    txt = re.sub(r"/\*.*?\*/", "", txt, flags=re.S)
    methods: List[Tuple[str, int]] = []
    idx = 0
    for line in txt.splitlines():
        s = line.strip()
        if not s or s.startswith("//") or s.startswith("package ") or s.startswith("@") or s.startswith("const "):
            continue
        m = re.match(r"^(?:oneway\s+)?[\w.<>\[\]]+\s+(\w+)\s*\([^)]*\)(?:\s*=\s*(\d+))?\s*;", s)
        if m:
            name = m.group(1)
            explicit = m.group(2)
            idx = int(explicit) if explicit is not None else (idx + 1)
            methods.append((name, idx))
    return methods


def generate_transactions_header(aidl_root: pathlib.Path, out_path: pathlib.Path) -> None:
    for pkg, expected in EXPECTED_V2_HASHES.items():
        hash_file = aidl_root / pkg / "2" / ".hash"
        actual = hash_file.read_text(encoding="utf-8").strip()
        if actual != expected:
            raise RuntimeError(f"Hash mismatch for {pkg}: {actual} != {expected}")

    ifaces = [
        ("android.hardware.radio.config", "IRadioConfig", "ConfigReq"),
        ("android.hardware.radio.config", "IRadioConfigResponse", "ConfigResp"),
        ("android.hardware.radio.config", "IRadioConfigIndication", "ConfigInd"),
        ("android.hardware.radio.sim", "IRadioSim", "SimReq"),
        ("android.hardware.radio.sim", "IRadioSimResponse", "SimResp"),
        ("android.hardware.radio.sim", "IRadioSimIndication", "SimInd"),
        ("android.hardware.radio.modem", "IRadioModem", "ModemReq"),
        ("android.hardware.radio.modem", "IRadioModemResponse", "ModemResp"),
        ("android.hardware.radio.modem", "IRadioModemIndication", "ModemInd"),
        ("android.hardware.radio.network", "IRadioNetwork", "NetReq"),
        ("android.hardware.radio.network", "IRadioNetworkResponse", "NetResp"),
        ("android.hardware.radio.network", "IRadioNetworkIndication", "NetInd"),
        ("android.hardware.radio.data", "IRadioData", "DataReq"),
        ("android.hardware.radio.data", "IRadioDataResponse", "DataResp"),
        ("android.hardware.radio.data", "IRadioDataIndication", "DataInd"),
        ("android.hardware.radio.voice", "IRadioVoice", "VoiceReq"),
        ("android.hardware.radio.voice", "IRadioVoiceResponse", "VoiceResp"),
        ("android.hardware.radio.voice", "IRadioVoiceIndication", "VoiceInd"),
        ("android.hardware.radio.messaging", "IRadioMessaging", "MsgReq"),
        ("android.hardware.radio.messaging", "IRadioMessagingResponse", "MsgResp"),
        ("android.hardware.radio.messaging", "IRadioMessagingIndication", "MsgInd"),
    ]

    lines: List[str] = [
        "/* AUTO-GENERATED by gen_radio_tables.py from frozen AOSP AIDL Radio V2 specs.",
        " * Verified 8/8 package hashes against SM-L705F /vendor/lib/android.hardware.radio.*-V2-ndk.so.",
        " */",
        "#pragma once",
        "#include <cstdint>",
        "",
        "namespace gw::radio::v2 {",
        "",
        "static constexpr int32_t kInterfaceVersion = 2;",
        "static constexpr uint32_t kTxGetInterfaceVersion = 16777215u; /* FIRST_CALL_TRANSACTION + 0xfffffe */",
        "static constexpr uint32_t kTxGetInterfaceHash = 16777214u;    /* FIRST_CALL_TRANSACTION + 0xfffffd */",
        "",
        'static constexpr const char* kInstConfig = "android.hardware.radio.config.IRadioConfig/default";',
        'static constexpr const char* kInstSim = "android.hardware.radio.sim.IRadioSim/slot1";',
        'static constexpr const char* kInstModem = "android.hardware.radio.modem.IRadioModem/slot1";',
        'static constexpr const char* kInstNetwork = "android.hardware.radio.network.IRadioNetwork/slot1";',
        'static constexpr const char* kInstData = "android.hardware.radio.data.IRadioData/slot1";',
        'static constexpr const char* kInstVoice = "android.hardware.radio.voice.IRadioVoice/slot1";',
        'static constexpr const char* kInstMessaging = "android.hardware.radio.messaging.IRadioMessaging/slot1";',
        "",
    ]

    for pkg, h in EXPECTED_V2_HASHES.items():
        short = pkg.split(".")[-1]
        cap = short[0].upper() + short[1:]
        lines.append(f'static constexpr const char* kHash{cap} = "{h}";')
    lines.append("")

    for pkg, iface, ns in ifaces:
        lines.append(f'static constexpr const char* kDesc{ns} = "{pkg}.{iface}";')
    lines.append("")

    for pkg, iface, ns in ifaces:
        p = aidl_root / pkg / "2" / pkg.replace(".", "/") / f"{iface}.aidl"
        methods = parse_aidl_methods(p)
        lines.append(f"namespace {ns} {{")
        for mname, code in methods:
            lines.append(f"static constexpr uint32_t k_{mname} = {code}u;")
        lines.append(f"}}  // namespace {ns}")
        lines.append("")

    lines.append("}  // namespace gw::radio::v2")
    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_text("\n".join(lines) + "\n", encoding="utf-8")


def parse_hidl_virtuals(hpath: pathlib.Path) -> Dict[str, str]:
    txt = hpath.read_text(encoding="utf-8", errors="replace")
    out: Dict[str, str] = {}
    for m in re.finditer(r"virtual\s+::android::hardware::Return<void>\s+(\w+)\(([^)]*)\)\s*=\s*0;", txt, re.S):
        name = m.group(1)
        args = re.sub(r"\s+", " ", m.group(2)).strip()
        out[name] = args
    return out


def split_params(args: str) -> List[Tuple[str, str]]:
    if not args.strip():
        return []
    parts: List[str] = []
    depth = 0
    cur: List[str] = []
    for ch in args:
        if ch == "<":
            depth += 1
        elif ch == ">":
            depth -= 1
        elif ch == "," and depth == 0:
            parts.append("".join(cur).strip())
            cur = []
            continue
        cur.append(ch)
    if cur:
        parts.append("".join(cur).strip())
    res: List[Tuple[str, str]] = []
    for p in parts:
        m = re.match(r"^(.*\S)\s+(\w+)$", p)
        if not m:
            raise ValueError(f"Cannot parse param: {p}")
        res.append((m.group(1).strip(), m.group(2).strip()))
    return res


def strip_const_ref(ptype: str) -> str:
    t = ptype.strip()
    if t.startswith("const "):
        t = t[6:].strip()
    if t.endswith("&"):
        t = t[:-1].strip()
    return t


def generate_unsupported_inc(vndk_radio: pathlib.Path, out_path: pathlib.Path) -> None:
    radio14 = parse_hidl_virtuals(
        vndk_radio / "1.4/android.hardware.radio@1.4_genc++_headers/gen/android/hardware/radio/1.4/IRadio.h"
    )
    resp_by_ver: Dict[str, Dict[str, str]] = {}
    for ver in ("1.0", "1.1", "1.2", "1.3", "1.4"):
        resp_by_ver[ver] = parse_hidl_virtuals(
            vndk_radio
            / f"{ver}/android.hardware.radio@{ver}_genc++_headers/gen/android/hardware/radio/{ver}/IRadioResponse.h"
        )

    lines: List[str] = [
        "/* AUTO-GENERATED by gen_radio_tables.py from Android 11 VNDK v30 IRadio@1.4 headers.",
        " * Included inside class Radio14Service; returns typed RadioError::REQUEST_NOT_SUPPORTED",
        " * for every non-bridged IRadio@1.0..1.4 pure virtual method.",
        " */",
    ]
    count = 0
    for mname, margs in sorted(radio14.items()):
        if mname in BRIDGED_RADIO14_METHODS:
            continue
        params = split_params(margs)
        # Unused params annotation to keep -Wall -Wextra clean
        sig_params = ", ".join(f"{pt} {pn}" for pt, pn in params)
        unused_casts = "".join(f" (void){pn};" for _, pn in params if pn != "serial")

        # Locate matching IRadioResponse method
        cands = [mname + "Response"]
        m_suf = re.match(r"^(.+)(_1_\d)$", mname)
        if m_suf:
            cands.insert(0, m_suf.group(1) + "Response" + m_suf.group(2))
            cands.append(m_suf.group(1) + "Response")

        found = None
        # Prefer exact versioned response name first (e.g. getAllowedCarriersResponse_1_4)
        # before falling back to legacy unversioned names.
        for c in cands:
            for ver in ("1.0", "1.1", "1.2", "1.3", "1.4"):
                if c in resp_by_ver[ver]:
                    found = (ver, c, resp_by_ver[ver][c])
                    break
            if found:
                break
        if not found:
            low_map = {
                k.lower(): (ver, k, v)
                for ver in ("1.0", "1.1", "1.2", "1.3", "1.4")
                for k, v in resp_by_ver[ver].items()
            }
            for c in cands:
                if c.lower() in low_map:
                    found = low_map[c.lower()]
                    break
        if not found:
            raise RuntimeError(f"No IRadioResponse match for {mname}")

        rver, rname, rargs = found
        rparams = split_params(rargs)
        # First param is RadioResponseInfo
        extra_decls: List[str] = []
        call_args = ["info"]
        for idx, (rpt, _) in enumerate(rparams[1:]):
            base_t = strip_const_ref(rpt)
            vname = f"d{idx}"
            extra_decls.append(f"{base_t} {vname}{{}};")
            call_args.append(vname)

        accessor = {
            "1.0": "resp10",
            "1.1": "resp11",
            "1.2": "resp12",
            "1.3": "resp13",
            "1.4": "resp14",
        }[rver]

        lines.append(f"::android::hardware::Return<void> {mname}({sig_params}) override {{")
        if unused_casts:
            lines.append(f"   {unused_casts}")
        lines.append("    auto cbs = getFrameworkCallbacks();")
        lines.append(f"    if (cbs.{accessor}) {{")
        lines.append("        auto info = makeUnsupportedInfo(serial);")
        for decl in extra_decls:
            lines.append(f"        {decl}")
        lines.append(f"        (void)cbs.{accessor}->{rname}({', '.join(call_args)}).isOk();")
        lines.append("    }")
        lines.append("    return ::android::hardware::Void();")
        lines.append("}")
        count += 1

    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_text("\n".join(lines) + "\n", encoding="utf-8")
    print(f"Generated {out_path.name}: {count} unsupported stubs (bridged={len(BRIDGED_RADIO14_METHODS)})")


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("--aidl-root", required=True, type=pathlib.Path)
    ap.add_argument("--vndk-radio", required=True, type=pathlib.Path)
    ap.add_argument("--out-dir", required=True, type=pathlib.Path)
    args = ap.parse_args()

    generate_transactions_header(args.aidl_root, args.out_dir / "radio_v2_transactions.h")
    generate_unsupported_inc(args.vndk_radio, args.out_dir / "radio14_unsupported.inc")
    print("DONE")


if __name__ == "__main__":
    main()
