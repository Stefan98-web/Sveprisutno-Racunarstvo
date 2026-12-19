import asyncio
import os
import json
from datetime import datetime, timezone

import paho.mqtt.client as mqtt # type: ignore
from bleak import BleakClient, BleakScanner # type: ignore
import time

last_send_time = 0
SEND_INTERVAL = 2.0

# ================= CONFIG =================

MQTT_HOST = os.getenv("MQTT_HOST", "127.0.0.1")
MQTT_PORT = int(os.getenv("MQTT_PORT", "1883"))

SENSOR_TOPIC = os.getenv("MQTT_TOPIC", "sensors/data")
ALERT_TOPIC = os.getenv("ALERT_TOPIC", "model/alerts")
ACTION_TOPIC = os.getenv("ACTION_TOPIC", "action/user")

DEVICE_NAME = "Nano33-Sensors"

# BLE UUIDs
NOTIFY_UUID = "2A56"
WRITE_UUID = "2A57"

# ================= GLOBALS =================

ble_client = None
event_loop = None

# ================= MQTT =================

client = mqtt.Client()
skip_action = False

def on_user_action(client_mqtt, userdata, msg):
    global skip_action

    try:
        payload_raw = msg.payload.decode().strip()
        payload = json.loads(payload_raw)
        enabled = payload.get("enabled")
        skip_action = bool(enabled)

    except Exception as e:
        print("[USER ACTION ERROR]", e)

def on_mqtt_message(client_mqtt, userdata, msg):

    global ble_client
    global event_loop
    global last_send_time

    try:
        payload = json.loads(msg.payload.decode())

        print("[ALERT RECEIVED]", payload)
        movement = payload.get("movement", 0)
        violent = payload.get("violent_movement", 0)

        if ble_client and ble_client.is_connected:
            now = time.time()

            if skip_action:
                return

            if now - last_send_time < SEND_INTERVAL:
                return
            
            print("[BLE] Sending LED_ON command...")
            if violent > movement:
                command = "violent_movement"
            else:
                command = "movement"

            last_send_time = now

            future = asyncio.run_coroutine_threadsafe(
                ble_client.write_gatt_char(
                    WRITE_UUID,
                    command.encode("utf-8")
                ),
                event_loop
            )
            future.add_done_callback(_log_ble_write_error)

        else:
            print("[BLE] No connected BLE client")

    except Exception as e:
        print("[MQTT ALERT ERROR]", e)


def _log_ble_write_error(future):
    exc = future.exception()
    if exc:
        print("[BLE WRITE ERROR]", exc)


def on_mqtt_connect(client_mqtt, userdata, flags, rc):
    # subscribe in on_connect -> renewed after every reconnect
    print(f"[MQTT] connected (rc={rc})")
    client_mqtt.subscribe(ALERT_TOPIC)
    client_mqtt.subscribe(ACTION_TOPIC)


client.on_connect = on_mqtt_connect
client.on_message = on_mqtt_message
client.message_callback_add(ACTION_TOPIC, on_user_action)

client.reconnect_delay_set(min_delay=1, max_delay=30)
# connect_async + loop_start: does not crash if the broker is not up yet, reconnects on its own
client.connect_async(MQTT_HOST, MQTT_PORT, 60)
client.loop_start()

# ================= PARSER =================


def parse_payload(data: str):
    try:
        parts = data.split(",")

        result = {}

        for p in parts:
            if ":" in p:
                k, v = p.split(":")
                result[k.strip()] = v.strip()

        # convert numeric fields
        for k in result:
            try:
                result[k] = float(result[k])
            except:
                pass

        return result

    except Exception as e:
        print("[PARSE ERROR]", e)
        return None


# ================= BLE HANDLER =================


async def handle_device(device):

    global ble_client

    print(f"[BLE] Connecting to {device.name} ...")

    try:
        async with BleakClient(device) as client_ble:

            ble_client = client_ble

            print("[BLE] Connected!")

            # ===== NOTIFICATION CALLBACK =====

            def callback(sender, data):

                try:
                    text = data.decode("utf-8").strip()

                    #print("[BLE RAW]", text)

                    parsed = parse_payload(text)

                    if parsed:

                        parsed["ReceivedAt"] = datetime.now(
                            timezone.utc
                        ).isoformat()

                        payload = json.dumps(parsed)

                        client.publish(SENSOR_TOPIC, payload)

                        #print("[MQTT] sent:", payload)

                except Exception as e:
                    print("[BLE CALLBACK ERROR]", e)

            # subscribe notifications
            await client_ble.start_notify(
                NOTIFY_UUID,
                callback
            )

            # keep connection alive
            while client_ble.is_connected:
                await asyncio.sleep(0.5)

            print(f"[BLE] Device {device.name} disconnected.")

    except Exception as e:
        print("[BLE CONNECTION ERROR]", e)

    finally:
        ble_client = None


# ================= SCAN LOOP =================


async def run():

    print("[BLE] Scanning...")

    while True:

        try:
            devices = await BleakScanner.discover()

            target = None

            for d in devices:

                if d.name == DEVICE_NAME:
                    target = d
                    break

            if target:
                await handle_device(target)

            else:
                print("[BLE] Device not found")

        except Exception as e:
            print("[SCAN ERROR]", e)

        await asyncio.sleep(3)


# ================= MAIN =================

async def main():

    global event_loop

    event_loop = asyncio.get_running_loop()

    print("[APP STARTED]")

    await run()


if __name__ == "__main__":
    asyncio.run(main())