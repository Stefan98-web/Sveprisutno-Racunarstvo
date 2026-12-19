import json
import time
import numpy as np # type: ignore
import os
import requests # type: ignore
import paho.mqtt.client as mqtt # type: ignore
from collections import deque

MQTT_HOST = os.getenv("MQTT_HOST", "mosquitto")
MQTT_PORT = int(os.getenv("MQTT_PORT", "1883"))

INPUT_TOPIC = os.getenv("INPUT_MQTT_TOPIC", "sensors/data")
OUTPUT_TOPIC = os.getenv("OUTPUT_MQTT_TOPIC", "model/alerts")
EI_URL = os.getenv("EI_URL")

WINDOW_SIZE = 40
THRESHOLD = 0.90
# Classify every STRIDE new readings instead of on every reading
# (~20 Hz input / 10 = 2 classifications per second).
STRIDE = int(os.getenv("ML_STRIDE", "10"))
# The same alert is not re-published more often than this (seconds).
ALERT_COOLDOWN = float(os.getenv("ML_ALERT_COOLDOWN", "1.0"))
STATS_INTERVAL = 10.0

buffer = deque(maxlen=WINDOW_SIZE)
new_samples = 0

last_alert_label = None
last_alert_time = 0.0

stats = {"classified": 0, "alerts": 0, "last": None}
last_stats_time = time.time()

# keep-alive connection to the inference server (no new TCP connection per request)
session = requests.Session()

client = mqtt.Client()


def classify(window):
    """Sends the window to the Edge Impulse inference server. Returns None on failure."""
    payload = {"features": window.flatten().tolist()}

    try:
        r = session.post(EI_URL, json=payload, timeout=5)
    except requests.RequestException as e:
        print("[ML] inference server unavailable:", e)
        return None

    if r.status_code != 200:
        print("[ML] inference error:", r.status_code, r.text)
        return None

    return r.json()


def filter_result(result):
    """Extracts class probabilities. Returns None if the response has an unexpected shape."""
    try:
        classes = result["result"]["classification"]

        return {
            "idle": float(classes.get("idle", 0)),
            "movement": float(classes.get("movement", 0)),
            "violent_movement": float(classes.get("violent_movement", 0))
        }

    except (KeyError, TypeError, ValueError) as e:
        print("[ML] unexpected model response:", e, result)
        return None


def on_connect(client, userdata, flags, rc):
    print(f"[MQTT] connected (rc={rc}), subscribing to {INPUT_TOPIC}")
    client.subscribe(INPUT_TOPIC)


def on_message(client, userdata, msg):
    global new_samples, last_alert_label, last_alert_time

    # an exception in the callback must not crash the service
    try:
        data = json.loads(msg.payload.decode())

        features = [
            float(data["AccelX"]),
            float(data["AccelY"]),
            float(data["AccelZ"]),
            float(data["GyroX"]),
            float(data["GyroY"]),
            float(data["GyroZ"]),
        ]
    except (ValueError, KeyError, TypeError) as e:
        print("[ML] bad input data:", e)
        return

    buffer.append(features)
    new_samples += 1

    if len(buffer) < WINDOW_SIZE or new_samples < STRIDE:
        return
    new_samples = 0

    result = classify(np.array(buffer))
    if result is None:
        return

    filtered = filter_result(result)
    if filtered is None:
        return

    stats["classified"] += 1
    stats["last"] = filtered

    label = max(("movement", "violent_movement"), key=lambda k: filtered[k])
    if filtered[label] > THRESHOLD:
        now = time.time()
        # publish a new kind of alert immediately, the same one at most once per cooldown
        if label != last_alert_label or now - last_alert_time >= ALERT_COOLDOWN:
            client.publish(OUTPUT_TOPIC, json.dumps(filtered))
            last_alert_label = label
            last_alert_time = now
            stats["alerts"] += 1
            print(f"[ML] ALERT {label} {filtered[label]:.2f}")

    log_stats()


def log_stats():
    """One summary line every STATS_INTERVAL seconds instead of one line per classification."""
    global last_stats_time

    now = time.time()
    if now - last_stats_time < STATS_INTERVAL:
        return

    print(f"[ML] last {now - last_stats_time:.0f}s: {stats['classified']} classifications, "
          f"{stats['alerts']} alerts, last={stats['last']}")
    stats["classified"] = 0
    stats["alerts"] = 0
    last_stats_time = now


client.on_connect = on_connect
client.on_message = on_message
client.reconnect_delay_set(min_delay=1, max_delay=30)
client.connect_async(MQTT_HOST, MQTT_PORT, 60)

print("ML service started")
client.loop_forever(retry_first_connection=True)
