import asyncio
import paho.mqtt.client as mqtt # type: ignore
import os


class MQTTBridge:
    def __init__(
        self,
        host=None,
        port=None,
        topic=None
    ):
        # ENV DEFAULTS (kao kod tebe)
        self.host = host or os.getenv("MQTT_HOST", "mosquitto")
        self.port = port or int(os.getenv("MQTT_PORT", "1883"))
        self.topic = topic or os.getenv("MQTT_TOPIC", "model/alerts")

        self.ws_clients = set()
        self.loop = None
        self.client = None

    # ================= LOOP / WS =================

    def set_loop(self, event_loop):
        self.loop = event_loop

    def register_clients(self, clients):
        self.ws_clients = clients

    # ================= INTERNAL =================

    def safe_broadcast(self, payload: str):
        if not self.loop:
            return

        for ws in list(self.ws_clients):
            asyncio.run_coroutine_threadsafe(
                ws.send_text(payload),
                self.loop
            )

    # ================= MQTT CALLBACK =================

    def on_message(self, client, userdata, msg):
        payload = msg.payload.decode()
        self.safe_broadcast(payload)

    # ================= START =================

    def start(self):
        self.client = mqtt.Client()
        self.client.on_message = self.on_message

        self.client.connect(self.host, self.port, 60)
        self.client.subscribe(self.topic)

        self.client.loop_start()
        return self.client