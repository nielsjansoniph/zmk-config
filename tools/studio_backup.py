"""Read-only ZMK Studio RPC client: dumps keymap, layouts and behaviors as JSON.

Usage (via build-local.sh): ./build-local.sh studio-backup /dev/ttyACM0 [out.json]
Needs the Python modules generated from zmk-studio-messages (done by build-local.sh)
in the directory given by $STUDIO_PB_DIR. Only read requests are sent.
"""
import sys, os, json, time, tty
sys.path.insert(0, os.environ["STUDIO_PB_DIR"])
import studio_pb2, keymap_pb2, behaviors_pb2, core_pb2
from google.protobuf.json_format import MessageToDict

SOF, ESC, EOF = 0xAB, 0xAC, 0xAD
dev = sys.argv[1]; out = sys.argv[2]
fd = os.open(dev, os.O_RDWR | os.O_NOCTTY)
tty.setraw(fd)
buf = bytearray(); req_id = 0

def frame(payload):
    b = bytearray([SOF])
    for c in payload:
        if c in (SOF, ESC, EOF): b.append(ESC)
        b.append(c)
    b.append(EOF); return bytes(b)

def read_frames(timeout=3.0):
    """yield decoded frames until timeout"""
    global buf
    end = time.time() + timeout
    while time.time() < end:
        try:
            import select
            r, _, _ = select.select([fd], [], [], 0.2)
            if r: buf += os.read(fd, 4096)
        except BlockingIOError: pass
        while SOF in buf and EOF in buf[buf.index(SOF):]:
            s = buf.index(SOF); data = bytearray(); i = s + 1; done = False
            while i < len(buf):
                c = buf[i]
                if c == ESC and i + 1 < len(buf): data.append(buf[i+1]); i += 2; continue
                if c == EOF: done = True; break
                data.append(c); i += 1
            if not done: break
            del buf[:i+1]
            yield bytes(data)

def call(**sub):
    global req_id
    req_id += 1
    r = studio_pb2.Request(request_id=req_id, **sub)
    os.write(fd, frame(r.SerializeToString()))
    for f in read_frames(5.0):
        resp = studio_pb2.Response(); resp.ParseFromString(f)
        if resp.HasField("request_response") and resp.request_response.request_id == req_id:
            return resp.request_response
    raise TimeoutError(f"no response to {sub}")

d = lambda m: MessageToDict(m, preserving_proto_field_name=True, including_default_value_fields=True)
result = {}
result["device_info"] = d(call(core=core_pb2.Request(get_device_info=True)))
result["lock_state"] = d(call(core=core_pb2.Request(get_lock_state=True)))
result["unsaved_changes"] = d(call(keymap=keymap_pb2.Request(check_unsaved_changes=True)))
result["physical_layouts"] = d(call(keymap=keymap_pb2.Request(get_physical_layouts=True)))
result["keymap"] = d(call(keymap=keymap_pb2.Request(get_keymap=True)))
beh = call(behaviors=behaviors_pb2.Request(list_all_behaviors=True))
ids = list(beh.behaviors.list_all_behaviors.behaviors)
result["behaviors"] = []
for i in ids:
    r = call(behaviors=behaviors_pb2.Request(get_behavior_details=behaviors_pb2.GetBehaviorDetailsRequest(behavior_id=i)))
    result["behaviors"].append(d(r.behaviors.get_behavior_details))
json.dump(result, open(out, "w"), indent=1)
print("ok:", result["device_info"], "| layers:", len(result["keymap"].get("keymap", {}).get("get_keymap", {}).get("layers", [])), "| behaviors:", len(ids))
