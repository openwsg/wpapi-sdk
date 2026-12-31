"""Windows x64: exercise an SDK reference .bundle without a DSP server."""
import argparse
from concurrent.futures import ThreadPoolExecutor
import ctypes as C
import json
import struct
from pathlib import Path

from check_control_shell import (B, I, P, Q, S, U, WavesControlHost, _fourcc,
                                 extract_bundle_contract, require)

INVALID, SIZE, STATE, FORMAT = -1, -2, -3, -4
XPST = _fourcc("XPst")
EXEC = C.WINFUNCTYPE(I, I, C.c_int64, P, P, C.POINTER(P))


def resources():
    k32 = C.windll.kernel32
    proc = P(-1)  # current process pseudo-handle
    count = U()
    require(k32.GetProcessHandleCount(proc, C.byref(count)), "GetProcessHandleCount")
    gui = C.windll.user32.GetGuiResources
    return {"handles": count.value, "gdi": gui(proc, 0), "user": gui(proc, 1)}


def exercise(lib, host, key, repeats, worker, stream):
    ptr = host.fn("?GetPtr@WCStConstMemObj@Utils@$@@QEBAPEAXXZ", P, P)
    length = host.fn("?GetPtrSize@WCStConstMemObj@Utils@$@@QEBA_KXZ", Q, P)
    assign = host.fn("?Assign@WCStMemObj@Utils@$@@QEAAHPEBD_K@Z", I, P, S, Q)
    value = C.c_double()
    packet = P()
    location = (I * 17)()  # Wp17Location
    live = {}
    errors = []
    nested = []
    submitted = []
    meters = chains = 0
    probe = None

    def call(name, *args, expected=0):
        rc = getattr(lib, "WP_" + name)(key, *args)
        require(rc == expected, f"WP_{name}: {rc}, expected {expected}")

    @EXEC
    def execute(op, ref, request, other, out):
        nonlocal chains
        # Wp17Buffer (native/wpapi_control.h). Keep all host allocations live
        # until explicitly released by the shell or returned to this caller.
        if op == 5:  # WP17_ALLOCATE
            if probe == "send":
                dst = P(1)
                nested.append((lib.WP_ReadMetersSend(key, C.byref(dst)), dst.value))
                nested.append(lib.WP_DeleteInstance(key))
            elif probe == "edit":
                # Require progress on a different thread while the host callback runs.
                edit = worker.submit(lib.WP_SetControllerValue, key, 0, C.c_double(0))
                try:
                    nested.append(edit.result(timeout=5))
                except TimeoutError:
                    return INVALID
            elif probe == "receive":
                nested.append(lib.WP_ReadMetersReceive(key))
            buf = C.create_string_buffer(C.string_at(request, 56), 56)
            data = (I * I.from_buffer(buf, 52).value)()
            if probe == "bad_size":
                I.from_buffer(buf, 52).value = 0
            P.from_buffer(buf).value = C.addressof(data)
            out[0] = C.addressof(buf)
            live[out[0]] = buf, data, ref
            return 0
        if request not in live or live[request][2] != ref:
            errors.append((op, ref, request))
            return INVALID
        if op == 0:  # WP17_SUBMIT
            submitted.append(bytes(live[request][1]))
            if probe == "recall":
                nested.append(lib.WP_SetActiveSetupType(key, _fourcc("setB")))
            return 0
        if op == 3:  # WP17_CHAIN: ref_stream_offload requests WSGT then WSGC.
            if other not in live or live[other][2] != ref or (len(live[request][1]), len(live[other][1])) != (50, 16):
                errors.append((op, request, other))
                return INVALID
            P.from_buffer(live[request][0], 8).value = other
            out[0] = request
            chains += int(i > 0)
            return 0
        if op == 4:  # WP17_RELEASE
            del live[request]
            return 0
        return INVALID

    def state():
        call("GetParamState", 0, C.byref(value))
        return value.value

    def scenes(mem):
        call("GetChunk", XPST, mem, True)
        xml = C.string_at(ptr(mem), length(mem))
        initial = state()
        call("SetControllerValue", 0, C.c_double(0))
        call("SetChunk", XPST, mem)
        require(state() == initial, "XPst roundtrip failed")
        prefix, separator, body = xml.partition(b'<Parameters Type="RealWorld">')
        require(separator, "missing XPst parameters")
        count = len(body.split(b"<", 1)[0].split())
        call("SetControllerValue", 0, C.c_double(0))
        before = state()
        call("SetControllerValue", 0, C.c_double(float("nan")), expected=INVALID)
        valid = B(True)
        call("SetControllerValueFromText", 0, b"+-0", C.byref(valid), expected=INVALID)
        require(not valid.value, "invalid text accepted")
        call("LoadFromBuffer", (I * count)(1), _fourcc("curS"), count - 1, expected=INVALID)
        require(state() == before, "truncated state or NaN mutated control")
        tail = body.lstrip(b"0123456789.eE+-")
        for bad in (xml[:-1], prefix + separator + b"+-0" + tail, prefix + separator + b"NaN" + tail):
            require(assign(mem, bad, len(bad)) == 0, "WCStMemObj::Assign")
            call("SetChunk", XPST, mem, expected=FORMAT)
            require(state() == before, "malformed XPst mutated control")
        call("GetChunk", 0, mem, False)
        raw = C.string_at(ptr(mem), length(mem))
        require(assign(mem, raw, len(raw) - 1) == 0, "truncate SFW1")
        # Nonlinear profiles carry a 64-byte schema trailer checked before SFW1 size.
        payload = 24 + 16 * count
        require(len(raw) in (payload, payload + 64), "unexpected SFW1 size")
        call("SetChunk", 0, mem, expected=SIZE if len(raw) == payload else FORMAT)
        require(state() == before, "short SFW1 changed parameter")
        return before

    for i in range(repeats + 1):
        call("CreateInstance")
        try:
            call("CreateInstance", expected=STATE)
            call("InitInstanceData")
            call("InitGUI", False, expected=STATE)
            with host.obj("WCStMemObj@Utils@$") as mem:
                before_zero = scenes(mem)
                for reopen in range(2):
                    call("CreateGUI")
                    call("InitGUI", False)
                    call("ActivateWindow", None, 0, expected=STATE)
                    call("ActivateWindow", key, 0)  # opaque host view identity
                    call("GetDrawInstructions", mem)
                    require(length(mem) > 120, "empty graphic stream")
                    if not reopen:
                        pixels = C.string_at(ptr(mem), length(mem))
                        call("GetDrawInstructions", mem)
                        require(C.string_at(ptr(mem), length(mem)) == pixels, "cached frame changed")
                        call("DoMouseDown", None, expected=INVALID)
                        used = B()
                        # SfProxyTouch: the reference GUIs put the first slider at (20,40,440,40).
                        for action, x in ((2, float("nan")), (2, 240), (4, 240)):
                            touch = struct.pack("<IIff56x", action, 1, x, 60)
                            require(assign(mem, touch, len(touch)) == 0, "assign touch")
                            ok = x == 240
                            call("DoTouch", mem, C.byref(used), expected=0 if ok else INVALID)
                            require(used.value == ok, "incorrect touch acceptance")
                        require(state() != before_zero, "touch did not change parameter")
                        call("GetDrawInstructions", mem)
                        require(C.string_at(ptr(mem), length(mem)) != pixels, "stale frame after touch")
                        call("LocateDSP", location, None, None, expected=INVALID)
                        call("InitAlgToHardware", execute, C.c_int64(7), 48000)
                        packed = C.create_string_buffer(C.sizeof(location) + 1)
                        call("LocateDSP", C.byref(packed, 1), None, None)
                        call("InitAlg")
                        probe = "bad_size"
                        call("UpdateAlgBuf", C.byref(packet), expected=SIZE)
                        require(not packet.value and not live, "malformed allocation retained")
                        nested.clear()
                        probe = "send"
                        call("UpdateAlgBuf", C.byref(packet))
                        probe = None
                        del live[packet.value]
                        require(nested == [(STATE, None), STATE], f"nested meter/delete: {nested}")
                        call("SetControllerValue", 0, C.c_double(1000))
                        probe = "edit"
                        call("UpdatePar", 0, 500, C.byref(packet), expected=STATE)
                        require(nested[-1] == 0 and not packet.value and state() == before_zero,
                                "stale UpdatePar replaced a newer edit")
                        submitted.clear()
                        probe = "recall"
                        call("UpdateAlg")
                        probe = None
                        require(nested[-1] == 0 and state() != before_zero, "nested setup recall failed")
                    call("ReadMetersSend", C.byref(packet))
                    meters += int(bool(packet.value) and i > 0)
                    if not reopen:
                        require(len(submitted) == 2 and submitted[0] != submitted[1],
                                "lost Coefs refresh after nested setup recall")
                        if stream:
                            (history, epoch), (next_history, next_epoch) = [
                                struct.unpack_from("<II", packet_bytes, 12) for packet_bytes in submitted]
                            require(history == next_history and epoch and next_epoch and epoch != next_epoch,
                                    "setup recall must advance telemetry without resetting audio history")
                        probe = "receive"
                        call("UpdateAlg")
                        probe = None
                        require(nested[-1] == STATE, "nested receive consumed pending meter")
                    call("ReadMetersSend", C.byref(packet), expected=STATE)
                    call("ReadMetersReceive")
                    call("ReadMetersReceive", expected=STATE)
                    if reopen:
                        if i % 2:
                            call("DisposeGUI")  # dispose without deactivation
                        break  # otherwise destroy with a live GUI
                    call("InitAlgToHardware", execute, C.c_int64(8), 48000)
                    require(not live, "old meter allocation survived hardware rebind")
                    call("LocateDSP", location, None, None)
                    call("DeactivateWindow")
                    call("DisposeGUI")
                    call("GetDrawInstructions", mem, expected=STATE)
                    require(length(mem) == 0, "disposed GUI returned stale pixels")
        finally:
            call("DeleteInstance")
        call("DeleteInstance", expected=STATE)
        require(not errors, f"invalid packet callback: {errors}")
        require(not live, "host packets retained after delete")
        if i == 0:
            start = resources()
    end = resources()
    require(all(end[k] <= start[k] for k in start), f"resource growth: {start} -> {end}")
    return {"before": start, "after": end, "meter_packets": meters, "meter_chains": chains}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("bundle", type=Path)
    parser.add_argument("--cycles", type=int, default=32)
    parser.add_argument("--telemetry", action="store_true", help="require host States meter packets")
    args = parser.parse_args()
    require(args.cycles > 0, "positive cycle count required")
    bundle = args.bundle.resolve()
    contract = extract_bundle_contract(bundle)
    stream = contract["plugin_id"] == "RFS0"
    host = WavesControlHost(contract["waveslib"])
    lib = C.WinDLL(str(bundle / "Contents/Win64" / (contract["name"] + ".dll")), winmode=0x800)
    result = {}
    for route in contract["routes"]:
        if route["os"] != "Win":
            continue
        with host.obj("WavesComponentInfo@$") as key, ThreadPoolExecutor(max_workers=1) as worker:
            ids = (U * 2).from_buffer(key, 32)
            ids[:] = [_fourcc(route["kind"]), _fourcc(route["component"])]
            data = exercise(lib, host, key, args.cycles, worker, stream)
            require(data["meter_packets"] == (2 * args.cycles if args.telemetry or stream else 0),
                    "unexpected number of host meter packets")
            require(data["meter_chains"] == (2 * args.cycles if stream else 0), "unexpected WSGT/WSGC chain count")
            result[route["component"] + "/" + route["kind"]] = data
    require(result, "missing Windows routes")
    print(json.dumps({"plugin": contract["name"], "waveslib": contract["waveslib"],
                      "cycles_per_route": args.cycles, "warmup_per_route": 1, "routes": result}, indent=2))


if __name__ == "__main__":
    main()
