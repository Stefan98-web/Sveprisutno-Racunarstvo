import json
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
buffer = deque(maxlen=WINDOW_SIZE)

client = mqtt.Client()


def classify(window):
    """Sends the window to the Edge Impulse inference server. Returns None on failure."""
    payload = {"features": window.flatten().tolist()}

    try:
        r = requests.post(EI_URL, json=payload, timeout=5)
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

    if len(buffer) < WINDOW_SIZE:
        return

    result = classify(np.array(buffer))
    if result is None:
        return

    filtered = filter_result(result)
    if filtered is None:
        return

    print("[ML RAW]", filtered)

    if (
        filtered["movement"] > THRESHOLD or
        filtered["violent_movement"] > THRESHOLD
    ):
        client.publish(OUTPUT_TOPIC, json.dumps(filtered))


client.on_connect = on_connect
client.on_message = on_message
client.reconnect_delay_set(min_delay=1, max_delay=30)
client.connect_async(MQTT_HOST, MQTT_PORT, 60)

print("ML service started")
client.loop_forever(retry_first_connection=True)
