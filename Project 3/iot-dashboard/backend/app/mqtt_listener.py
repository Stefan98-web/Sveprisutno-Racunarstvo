import asyncio
import paho.mqtt.client as mqtt # type: ignore
import os


class MQTTBridge:
    """Forwards MQTT messages (ML alerts) to all connected WebSocket clients."""

    def __init__(
        self,
        host=None,
        port=None,
        topic=None
    ):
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

    def _make_cleanup(self, ws):
        # a client whose send fails (closed connection) is removed from the set
        def _done(future):
            if future.exception() is not None:
                self.ws_clients.discard(ws)
        return _done

    def safe_broadcast(self, payload: str):
        if not self.loop:
            return

        for ws in list(self.ws_clients):
            future = asyncio.run_coroutine_threadsafe(
                ws.send_text(payload),
                self.loop
            )
            future.add_done_callback(self._make_cleanup(ws))

    # ================= MQTT CALLBACKS =================

    def on_connect(self, client, userdata, flags, rc):
        # subscribe in on_connect -> renewed after every reconnect
        print(f"[MQTT] connected (rc={rc}), subscribing to {self.topic}")
        client.subscribe(self.topic)

    def on_message(self, client, userdata, msg):
        payload = msg.payload.decode()
        self.safe_broadcast(payload)

    # ================= START =================

    def start(self):
        self.client = mqtt.Client()
        self.client.on_connect = self.on_connect
        self.client.on_message = self.on_message

        self.client.reconnect_delay_set(min_delay=1, max_delay=30)
        # connect_async: the backend starts even if the broker is not ready yet
        self.client.connect_async(self.host, self.port, 60)

        self.client.loop_start()
        return self.client
