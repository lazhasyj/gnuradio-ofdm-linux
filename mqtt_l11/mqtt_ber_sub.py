#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
Level 11 - MQTT 订阅端：验证发布链路 + 量化端到端上报延迟(ms)
订阅 ofdm/ber/#；收到 data 时，用消息里的 ts(发布时刻) 与本地时刻差算端到端延迟。
延迟构成：发布处理 + 公网传输 + broker 转发 + 公网回传 + 订阅处理（方案A含公网RTT）。

用法：python3 mqtt_ber_sub.py [broker_host] [broker_port]
退出(Ctrl-C)时打印延迟统计 min/avg/max。
"""
import sys, json, time, inspect
import paho.mqtt.client as mqtt

BROKER = sys.argv[1] if len(sys.argv) > 1 else "broker.emqx.io"
PORT   = int(sys.argv[2]) if len(sys.argv) > 2 else 1883

lats = []
def now_ms():
    return int(time.time() * 1000)

# paho 1.x/2.x 兼容工厂（同 publisher）
def make_client():
    params = inspect.signature(mqtt.Client.__init__).parameters
    kw = dict(client_id="ofdm_ber_sub_lat")
    if "callback_api_version" in params:
        kw["callback_api_version"] = mqtt.CallbackAPIVersion.VERSION2
    return mqtt.Client(**kw)

c = make_client()

def on_connect(client, userdata, flags, reason_code, properties=None):
    rc = reason_code if isinstance(reason_code, int) else getattr(reason_code, "value", reason_code)
    print(f"[sub] 已连接 {BROKER}:{PORT} rc={rc}，订阅 ofdm/ber/#", flush=True)
    client.subscribe("ofdm/ber/#", qos=1)

def on_message(client, userdata, msg):
    topic = msg.topic
    try:
        d = json.loads(msg.payload.decode())
    except Exception:
        print(f"  [{topic}] (非json) {msg.payload[:60]}", flush=True)
        return
    if topic.endswith("/data") and "ts" in d:
        lat = now_ms() - int(d["ts"])
        lats.append(lat)
        print(f"  [data] snr={str(d.get('snr_db')):>6}dB BER={float(d.get('ber')):.3e} "
              f"端到端延迟={lat:>4d}ms (累计 n={len(lats)})", flush=True)
    elif topic.endswith("/status"):
        print(f"  [status] {d.get('status')}  node={d.get('node')}  ts={d.get('ts')}", flush=True)
    elif topic.endswith("/heartbeat"):
        print(f"  [hb]     uptime={d.get('uptime_s')}s", flush=True)
    else:
        print(f"  [{topic}] {d}", flush=True)

c.on_connect = on_connect
c.on_message = on_message
c.connect(BROKER, PORT, keepalive=60)
try:
    c.loop_forever()
except KeyboardInterrupt:
    pass
finally:
    if lats:
        avg = sum(lats) / len(lats)
        print(f"\n[统计] 端到端上报延迟(ms): n={len(lats)}  min={min(lats)}  "
              f"avg={avg:.1f}  max={max(lats)}", flush=True)
    c.disconnect()
