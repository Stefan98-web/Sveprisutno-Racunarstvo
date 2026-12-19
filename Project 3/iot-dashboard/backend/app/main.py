from fastapi import FastAPI, WebSocket, WebSocketDisconnect, Request # type: ignore
from fastapi.middleware.cors import CORSMiddleware # type: ignore
from fastapi.responses import JSONResponse # type: ignore
from app.mqtt_listener import MQTTBridge
from app.influx import get_latest_sensor_data
import asyncio
import paho.mqtt.client as mqtt # type: ignore
import os
import json

app = FastAPI()

MQTT_HOST = os.getenv("MQTT_HOST", "mosquitto")
MQTT_PORT = int(os.getenv("MQTT_PORT", "1883"))
MQTT_TOPIC = os.getenv("MQTT_TOPIC", "model/alerts")

app.add_middleware(
    CORSMiddleware,
    allow_origins=["*"],
    allow_methods=["*"],
    allow_headers=["*"],
)

clients = set()


@app.on_event("startup")
async def startup():
    loop = asyncio.get_running_loop()

    app.state.bridge = MQTTBridge()

    app.state.bridge.set_loop(loop)
    app.state.bridge.register_clients(clients)
    app.state.bridge.start()


@app.websocket("/ws")
async def websocket_endpoint(ws: WebSocket):
    await ws.accept()
    clients.add(ws)

    try:
        while True:
            await ws.receive_text()  # keep alive only
    except WebSocketDisconnect:
        pass
    finally:
        # discard: the client may already have been removed after a failed broadcast
        clients.discard(ws)


# plain `def` -> FastAPI runs it in a threadpool, so the blocking
# Influx query does not block the event loop (or the WebSocket broadcast)
@app.get("/sensors/latest")
def latest_sensor_data():
    try:
        return get_latest_sensor_data()
    except Exception as e:
        print("[INFLUX ERROR]", e)
        return JSONResponse(status_code=503, content={"error": "influxdb unavailable"})


@app.post("/action")
async def trigger_action(request: Request):
    bridge = app.state.bridge

    body = await request.json()
    value = body.get("value")

    # basic validation
    if value is None:
        return {"status": "error", "message": "missing value"}

    payload = json.dumps({
        "enabled": bool(value)
    })

    bridge.client.publish(
        os.getenv("ACTION_TOPIC", "action/user"),
        payload
    )

    return {
        "status": "sent",
        "enabled": bool(value)
    }