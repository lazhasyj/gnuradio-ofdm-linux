#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
Level 11 - MQTT 物联网上报（演示版：回放真实 BER-SNR 数据）
对应《正点原子 Linux C 应用编程指南》第33章 MQTT 物联网（p1030-1098）
  - 33.2 MQTT 协议(上)：连接服务端 / 发布订阅 / 主题设计   (p1033)
  - 33.4 MQTT 协议(下)：QoS 分级(p1060) / 心跳(p1066) / 遗嘱 LWT(p1067)

数据源：data/ber_vs_snr.csv（Level 5 实测的 BER-SNR 曲线），逐行回放模拟实时上报。
每条 data 消息带 ts(ms) 时间戳，订阅端用它算端到端上报延迟。

用法：
  python3 mqtt_ber_demo.py [broker_host] [broker_port] [qos] [interval_s] [csv_path]
默认连 EMQX 公共 broker；手机 MQTTX 订阅 ofdm/ber/# 即可实时看 BER。
"""
import sys, os, csv, json, time, inspect
import paho.mqtt.client as mqtt

# ---------- 配置（可命令行覆盖）----------
BROKER   = sys.argv[1] if len(sys.argv) > 1 else "broker.emqx.io"
PORT     = int(sys.argv[2]) if len(sys.argv) > 2 else 1883
QOS      = int(sys.argv[3]) if len(sys.argv) > 3 else 1      # QoS 分级：0/1/2
INTERVAL = float(sys.argv[4]) if len(sys.argv) > 4 else 1.0  # 上报间隔秒
CSV      = sys.argv[5] if len(sys.argv) > 5 else "data/ber_vs_snr.csv"

CLIENT_ID = "ofdm_ber_pub_demo"
NODE      = "gnuradio-ofdm-pc"

# ---------- 主题设计（第33章 主题进阶）----------
TOPIC_DATA   = "ofdm/ber/data"        # BER 遥测（QoS 可配置）
TOPIC_STATUS = "ofdm/ber/status"      # 在线状态（遗嘱 + retain，断线自动变 offline）
TOPIC_HB     = "ofdm/ber/heartbeat"   # 心跳（QoS0，周期上报，演示心跳机制）

t_start = time.time()
def now_ms():
    return int(time.time() * 1000)

# ---------- paho 1.x / 2.x 兼容客户端工厂 ----------
# 经验：paho 2.x 的 Client 构造第一个参数必须是 callback_api_version，
# 仍用旧版位置参数写法会报 Unsupported callback API version。这里用签名探测 + 关键字参数。
def make_client():
    params = inspect.signature(mqtt.Client.__init__).parameters
    kw = dict(client_id=CLIENT_ID)
    if "callback_api_version" in params:
        kw["callback_api_version"] = mqtt.CallbackAPIVersion.VERSION2
    return mqtt.Client(**kw)

client = make_client()

# ---------- 回调（2.x 多 reason_code/properties；1.x 用默认值兼容）----------
def on_connect(client, userdata, flags, reason_code, properties=None):
    rc = reason_code if isinstance(reason_code, int) else getattr(reason_code, "value", reason_code)
    print(f"[mqtt] connected {BROKER}:{PORT} rc={rc}", flush=True)
    # 上线：发布 retain 在线状态，与遗嘱的 offline 配对
    client.publish(TOPIC_STATUS,
                   json.dumps({"ts": now_ms(), "status": "online", "node": NODE, "qos": QOS}),
                   qos=1, retain=True)

def on_disconnect(client, userdata, disconnect_flags, reason_code, properties=None):
    print(f"[mqtt] disconnected rc={reason_code}", flush=True)

client.on_connect = on_connect
client.on_disconnect = on_disconnect

# ---------- 遗嘱 LWT（33.4 p1067）：异常断开时 broker 代发 offline(retain) ----------
client.will_set(TOPIC_STATUS,
                json.dumps({"ts": now_ms(), "status": "offline", "node": NODE}),
                qos=1, retain=True)
# ---------- 心跳保活（33.4 p1066）：keepalive=60s，broker 超时判定客户端存活 ----------
client.connect(BROKER, PORT, keepalive=60)
client.loop_start()

time.sleep(2)  # 等连接建立

# ---------- 载入 BER-SNR 曲线 ----------
if not os.path.exists(CSV):
    print(f"[demo] csv 不存在: {CSV}", flush=True); sys.exit(1)
rows = []
with open(CSV, newline="") as f:
    for row in csv.DictReader(f):
        try:
            rows.append((float(row["SNR_dB"]), float(row["BER"]),
                         int(row["bits"]), int(row["err_bits"])))
        except (ValueError, KeyError):
            continue
print(f"[demo] 载入 {len(rows)} 个 BER-SNR 点 <- {CSV}", flush=True)
print(f"[demo] 发布到 {BROKER}:{PORT}  qos={QOS}  间隔={INTERVAL}s", flush=True)
print(f"[demo] 主题: {TOPIC_DATA} / {TOPIC_STATUS}(retain) / {TOPIC_HB}", flush=True)
print(f"[demo] 手机端: MQTTX 新建连接 host={BROKER} port={PORT}，订阅 ofdm/ber/#", flush=True)

cycle = 0
last_hb = 0.0
try:
    while True:
        cycle += 1
        for i, (snr, ber, bits, err) in enumerate(rows):
            now = time.time()
            # 周期心跳（QoS0，演示心跳主题；每 10s 一次）
            if now - last_hb >= 10:
                client.publish(TOPIC_HB,
                               json.dumps({"ts": now_ms(), "uptime_s": int(now - t_start), "node": NODE}),
                               qos=0)
                last_hb = now
            payload = {
                "ts": now_ms(), "node": NODE,
                "snr_db": snr, "ber": ber, "bits": bits, "err_bits": err,
                "cycle": cycle, "point": i, "qos": QOS,
            }
            info = client.publish(TOPIC_DATA, json.dumps(payload), qos=QOS)
            info.wait_for_publish(timeout=5)  # QoS1/2 等 PUBACK，量化确认开销
            print(f"  [pub] cycle{cycle} pt{i:02d} snr={snr:6.2f}dB BER={ber:.3e} mid={info.mid} ts={payload['ts']}",
                  flush=True)
            time.sleep(INTERVAL)
except KeyboardInterrupt:
    print("[demo] 收到中断，发布 offline 后断开", flush=True)
finally:
    client.publish(TOPIC_STATUS,
                   json.dumps({"ts": now_ms(), "status": "offline", "node": NODE}),
                   qos=1, retain=True)
    time.sleep(0.5)
    client.loop_stop()
    client.disconnect()
