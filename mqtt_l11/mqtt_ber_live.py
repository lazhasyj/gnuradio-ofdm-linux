#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
Level 11 - MQTT 实时上报（接真实 flowgraph）
链路：
  flowgraph (modified/rx_ofdm.py, ZMQ PUB tcp://*:5555)
      --> 本脚本 (ZMQ SUB 127.0.0.1:5555，实时算 BER)
      --> MQTT broker.emqx.io:1883
      --> 手机 MQTTX 订阅 ofdm/ber/#

复用：
  - zmq_rx_ber.py 的 ZMQ 接收 + BER 算法（Level 6，搬 calc_ber）
  - mqtt_ber_demo.py 的 MQTT 连接/主题/遗嘱/心跳/payload 格式（Level 11）

用法（在项目根目录运行，需要 data/ber_tx.dat）：
  1. 先起 flowgraph（后台）： python3 modified/rx_ofdm.py --noise-voltage 0.5
  2. 再起本脚本：            python3 mqtt_l11/mqtt_ber_live.py [broker] [port] [qos] [interval_s] [noise_v]
  3. 手机 MQTTX 订阅 ofdm/ber/#
"""
import sys, os, json, time, inspect
import numpy as np
from numpy.lib.stride_tricks import sliding_window_view
import zmq
import paho.mqtt.client as mqtt

# ---------- 配置 ----------
BROKER       = sys.argv[1] if len(sys.argv) > 1 else "broker.emqx.io"
PORT         = int(sys.argv[2]) if len(sys.argv) > 2 else 1883
QOS          = int(sys.argv[3]) if len(sys.argv) > 3 else 1
INTERVAL     = float(sys.argv[4]) if len(sys.argv) > 4 else 2.0   # 上报间隔上限秒
NOISE_V      = float(sys.argv[5]) if len(sys.argv) > 5 else 0.5   # flowgraph 噪声电压（payload 展示用）

ZMQ_ADDR     = "tcp://127.0.0.1:5555"
TX_REF       = "data/ber_tx.dat"
WINDOW_BYTES = 4000   # 窗口上限（攒这么多必报）
MIN_WINDOW   = 2000   # 至少攒够这么多字节（约20包）才算 BER，保证统计样本量、避免小窗口波动

CLIENT_ID = "ofdm_ber_pub_live"
NODE      = "gnuradio-ofdm-pc"

TOPIC_DATA   = "ofdm/ber/data"
TOPIC_STATUS = "ofdm/ber/status"
TOPIC_HB     = "ofdm/ber/heartbeat"

t_start = time.time()
def now_ms():
    return int(time.time() * 1000)

# ---------- paho 1.x / 2.x 兼容 ----------
def make_client():
    params = inspect.signature(mqtt.Client.__init__).parameters
    kw = dict(client_id=CLIENT_ID)
    if "callback_api_version" in params:
        kw["callback_api_version"] = mqtt.CallbackAPIVersion.VERSION2
    return mqtt.Client(**kw)

client = make_client()

def on_connect(client, userdata, flags, reason_code, properties=None):
    rc = reason_code if isinstance(reason_code, int) else getattr(reason_code, "value", reason_code)
    print(f"[mqtt] connected {BROKER}:{PORT} rc={rc}", flush=True)
    client.publish(TOPIC_STATUS,
                   json.dumps({"ts": now_ms(), "status": "online", "node": NODE, "mode": "live", "qos": QOS}),
                   qos=1, retain=True)

def on_disconnect(client, userdata, disconnect_flags, reason_code, properties=None):
    print(f"[mqtt] disconnected rc={reason_code}", flush=True)

client.on_connect = on_connect
client.on_disconnect = on_disconnect

# ---------- 遗嘱 + 心跳 ----------
client.will_set(TOPIC_STATUS,
                json.dumps({"ts": now_ms(), "status": "offline", "node": NODE, "mode": "live"}),
                qos=1, retain=True)
client.connect(BROKER, PORT, keepalive=60)
client.loop_start()
time.sleep(2)  # 等连接建立

# ---------- 加载参考发送数据（同 zmq_rx_ber.py）----------
PERIOD, PKT = 1000, 96
if not os.path.exists(TX_REF):
    print(f"[live] 参考文件不存在: {TX_REF}（请在项目根目录运行）", flush=True)
    sys.exit(1)
tx = np.fromfile(TX_REF, dtype=np.uint8)
ref = tx[:2 * PERIOD]
refw = sliding_window_view(ref, PKT)

def best_match(blk):
    s = np.sum(refw == blk, axis=1)
    return int(s.max()), int(s.argmax())

def calc_ber(rx):
    """rx: np.uint8 数组。返回 (ber, total_bits, total_err, npkts) 或 None。"""
    if len(rx) < PKT:
        return None
    # stride 检测
    stride = 100
    seg = rx[:min(1500, len(rx))]
    if len(seg) > PKT:
        rxw = sliding_window_view(seg, PKT)
        scores = np.zeros(len(seg) - PKT + 1, dtype=np.int32)
        for roff in range(len(ref) - PKT + 1):
            scores = np.maximum(scores, np.sum(rxw == ref[roff:roff + PKT], axis=1))
        peaks = [i for i in range(1, len(scores) - 1)
                 if scores[i] >= 60 and scores[i] >= scores[i - 1] and scores[i] >= scores[i + 1]]
        if len(peaks) >= 2:
            diffs = np.diff(peaks)
            vals, cnts = np.unique(diffs, return_counts=True)
            stride = int(vals[np.argmax(cnts)])
        if not (80 <= stride <= 120):
            stride = 100
    # phase 搜索
    best_phase, best_avg = 0, -1.0
    for phase in range(stride):
        tot, cnt, o = 0, 0, phase
        while o + PKT <= len(rx):
            m, _ = best_match(rx[o:o + PKT])
            if m < 40:
                break
            tot += m; cnt += 1; o += stride
        if cnt > 0 and tot / cnt > best_avg:
            best_avg = tot / cnt; best_phase = phase
    # 算 BER
    total_bits = total_err = npkts = 0
    o = best_phase
    while o + PKT <= len(rx):
        blk = rx[o:o + PKT]
        m, off = best_match(blk)
        if m < 40:
            break
        total_err += int(np.sum(np.unpackbits(blk ^ ref[off:off + PKT])))
        total_bits += PKT * 8; npkts += 1; o += stride
    if total_bits:
        return total_err / total_bits, total_bits, total_err, npkts
    return None

# ---------- ZMQ SUB ----------
ctx = zmq.Context()
sub = ctx.socket(zmq.SUB)
sub.connect(ZMQ_ADDR)
sub.setsockopt(zmq.SUBSCRIBE, b"")
sub.setsockopt(zmq.RCVTIMEO, 1000)
print(f"[live] ZMQ SUB {ZMQ_ADDR}  窗口={WINDOW_BYTES}B  上报间隔<={INTERVAL}s", flush=True)
print(f"[live] MQTT -> {BROKER}:{PORT} qos={QOS} noise_v={NOISE_V}  手机订阅 ofdm/ber/#", flush=True)

chunks, nbytes = [], 0
last_report = time.time()
last_hb = 0.0
seq = 0
try:
    while True:
        try:
            data = sub.recv()
            chunks.append(data)
            nbytes += len(data)
        except zmq.Again:
            pass
        now = time.time()
        # 心跳（QoS0，每 10s）
        if now - last_hb >= 10:
            client.publish(TOPIC_HB,
                           json.dumps({"ts": now_ms(), "uptime_s": int(now - t_start),
                                       "node": NODE, "mode": "live"}),
                           qos=0)
            last_hb = now
        # 触发上报：攒够最小窗口样本量（保证 BER 统计可靠；WINDOW_BYTES 上限也会触发）
        if nbytes >= MIN_WINDOW:
            rx = np.frombuffer(b"".join(chunks), dtype=np.uint8)
            res = calc_ber(rx)
            seq += 1
            if res:
                ber, bits, err, npkts = res
                payload = {
                    "ts": now_ms(), "node": NODE, "mode": "live",
                    "noise_v": NOISE_V,
                    "ber": ber, "bits": bits, "err_bits": err, "pkts": npkts,
                    "window_bytes": nbytes, "seq": seq, "qos": QOS,
                }
                info = client.publish(TOPIC_DATA, json.dumps(payload), qos=QOS)
                info.wait_for_publish(timeout=5)
                print(f"  [pub] seq{seq:03d} BER={ber:.3e} pkts={npkts} bits={bits} "
                      f"err={err} win={nbytes}B mid={info.mid}", flush=True)
            else:
                print(f"  [pub] seq{seq:03d} 暂无有效包（已收 {nbytes}B，等待同步）", flush=True)
            chunks, nbytes = [], 0   # 清空窗口，下一帧重新攒
            last_report = now
except KeyboardInterrupt:
    print("[live] 收到中断，发 offline 后退出", flush=True)
finally:
    client.publish(TOPIC_STATUS,
                   json.dumps({"ts": now_ms(), "status": "offline", "node": NODE, "mode": "live"}),
                   qos=1, retain=True)
    time.sleep(0.5)
    client.loop_stop()
    client.disconnect()
    sub.close()
    ctx.term()
