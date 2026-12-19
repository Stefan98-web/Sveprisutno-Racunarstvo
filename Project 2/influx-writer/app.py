import os
import json
import time
from datetime import datetime

import paho.mqtt.client as mqtt
from influxdb_client import InfluxDBClient, Point, WritePrecision

# CONFIG
MQTT_HOST = os.getenv("MQTT_HOST", "mosquitto")
MQTT_PORT = int(os.getenv("MQTT_PORT", "1883"))
MQTT_TOPIC = os.getenv("MQTT_TOPIC", "sensors/data")

INFLUX_URL = os.getenv("INFLUX_URL")
INFLUX_TOKEN = os.getenv("INFLUX_TOKEN")
INFLUX_ORG = os.getenv("INFLUX_ORG")
INFLUX_BUCKET = os.getenv("INFLUX_BUCKET")

#  INFLUX CLIENT
influx = InfluxDBClient(
    url=INFLUX_URL,
    token=INFLUX_TOKEN,
    org=INFLUX_ORG
)

write_api = influx.write_api()

STATS_INTERVAL = 10.0
written = 0
last_stats_time = time.time()


def write_to_influx(data: dict):

    point = Point("sensor_data")

    # fields
    point.field("proximity", float(data.get("Proximity", 0)))
    point.field("accel_x", float(data.get("AccelX", 0)))
    point.field("accel_y", float(data.get("AccelY", 0)))
    point.field("accel_z", float(data.get("AccelZ", 0)))
    point.field("gyro_x", float(data.get("GyroX", 0)))
    point.field("gyro_y", float(data.get("GyroY", 0)))
    point.field("gyro_z", float(data.get("GyroZ", 0)))
    point.field("button", int(data.get("Button", 0)))

    if "CreatedAt" in data:
        point.field("created_at", float(data["CreatedAt"]))

    if "ReceivedAt" in data:
        try:
            ts = datetime.fromisoformat(data["ReceivedAt"])
            point.time(ts, WritePrecision.MS)
        except ValueError:
            pass

    write_api.write(bucket=INFLUX_BUCKET, org=INFLUX_ORG, record=point)


# MQTT CALLBACKS
def on_connect(client, userdata, flags, rc):
    # subscribe in on_connect -> renewed after every reconnect
    print(f"[MQTT] connected (rc={rc}), subscribing to {MQTT_TOPIC}")
    client.subscribe(MQTT_TOPIC)


def on_message(client, userdata, msg):
    try:
        payload = msg.payload.decode("utf-8")
        data = json.loads(payload)

        write_to_influx(data)
        log_stats()

    except Exception as e:
        print("[ERROR] processing message:", e)


def log_stats():
    """One summary line every STATS_INTERVAL seconds instead of two lines per message."""
    global written, last_stats_time

    written += 1
    now = time.time()
    if now - last_stats_time >= STATS_INTERVAL:
        print(f"[INFLUX] wrote {written} points in the last {now - last_stats_time:.0f}s")
        written = 0
        last_stats_time = now


def main():
    client = mqtt.Client()

    client.reconnect_delay_set(min_delay=1, max_delay=30)

    client.on_connect = on_connect
    client.on_message = on_message

    # connect_async + retry_first_connection: does not crash if the broker is not up yet
    client.connect_async(MQTT_HOST, MQTT_PORT, 60)

    print("[INFO] Influx writer started")
    client.loop_forever(retry_first_connection=True)


if __name__ == "__main__":
    main()
