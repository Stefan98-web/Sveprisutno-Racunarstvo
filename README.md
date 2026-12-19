# Ubiquitous Computing – IoT Motion Detection System

A voice-activated IoT system that collects motion data from an **Arduino Nano 33 BLE Sense** board and sends it to a **Raspberry Pi**, where it is stored, visualised and analysed by an ML model. Detected events trigger an actuator and are shown in a web dashboard.

The repository contains three projects that build on each other:

| Project | Contents | Folder |
|---|---|---|
| **1** – Edge device | Voice command recognition (Edge Impulse) on the Arduino, sensor reading, LED actuator | [`Project 1/`](Project%201/) |
| **2** – SBC / edge server | BLE→MQTT proxy, InfluxDB, Grafana, ML motion classification, Docker Compose | [`Project 2/`](Project%202/) |
| **3** – Control dashboard | FastAPI backend + React web app (mobile-friendly) | [`Project 3/iot-dashboard/`](Project%203/iot-dashboard/) |

The assignment for each project is in the PDF file in its folder. A project presentation is in [`Presentation - IoT Motion Detection System.pptx`](Presentation%20-%20IoT%20Motion%20Detection%20System.pptx).

## Architecture

```
 Arduino Nano 33 BLE Sense                         Raspberry Pi (Docker Compose)
┌──────────────────────────┐   BLE notify    ┌───────────┐  sensors/data  ┌───────────────┐
│ mic → Edge Impulse       │ ──────────────► │ ble-proxy │ ─────────────► │   Mosquitto   │
│ (voice commands)         │   (2A56)        │           │                │  MQTT broker  │
│ IMU, proximity, button   │                 │           │ ◄───────────── │               │
│ LED (actuator)           │ ◄────────────── │           │  model/alerts  └──┬─────┬───┬──┘
└──────────────────────────┘   BLE write     └───────────┘  action/user      │     │   │
                               (2A57)                                         │     │   │
              ┌───────────────────────────────────────────────────────────────┘     │   │
              ▼                                  ▼                                  │   │
      ┌───────────────┐                  ┌──────────────┐  HTTP  ┌──────────────┐   │   │
      │ influx-writer │                  │  ml-service  │ ─────► │ edge-impulse │   │   │
      └──────┬────────┘                  │ (window 40)  │        │  inference   │   │   │
             ▼                           └──────────────┘        └──────────────┘   │   │
      ┌───────────────┐   ┌─────────┐                                               │   │
      │   InfluxDB    │ ◄─│ Grafana │                                               │   │
      └──────┬────────┘   └─────────┘                                               │   │
             │ /sensors/latest                                                      │   │
             ▼                                                                      ▼   │
      ┌───────────────────────────┐   WebSocket /ws (ML alerts)                         │
      │  backend (FastAPI :8000)  │ ◄───────────────────────────────────────────────────┘
      └──────────┬────────────────┘   POST /action → action/user
                 ▼
      ┌───────────────────────────┐
      │ frontend (React :5173)    │  ← phone / browser
      └───────────────────────────┘
```

### Data flow
1. The Arduino listens to the microphone non-stop and continuously classifies voice commands (Edge Impulse model).
2. The **`begin_data_acquisition`** command starts streaming sensor data (proximity, accelerometer, gyroscope, button) over BLE.
3. **ble-proxy** receives the BLE notifications, parses them and publishes them as JSON on `sensors/data`.
4. **influx-writer** writes the data to InfluxDB (measurement `sensor_data`) and **Grafana** visualises it.
5. **ml-service** keeps a sliding window of 40 readings (accel + gyro), sends it to the Edge Impulse inference server and, if `movement` or `violent_movement` > 0.90, publishes an alert on `model/alerts`.
6. **ble-proxy** sends a command back to the Arduino on each alert → the green LED blinks: once for `movement`, three times for `violent_movement` (actuator).
7. **backend** forwards alerts to the dashboard over WebSocket and serves the latest sensor values from InfluxDB.
8. In the dashboard, the user can disable/enable the LED reaction to movement (`action/user`).

## Voice commands (Project 1)

| Command | Effect |
|---|---|
| `monitor` | Turns monitoring mode on: red LED, local proximity monitoring |
| `begin_data_acquisition` | Starts streaming sensor data over BLE (~20 Hz) |
| `silence` | Turns monitoring mode off and stops data streaming |

The model also has a background class, `noise`, which is ignored. Classification is continuous (Edge Impulse `run_classifier_continuous`): the microphone records without interruption and the model runs 4 times per second over the latest window of audio, so a command can be spoken at any moment.

**Actuators (RGB LED):**
- red – monitoring mode is on
- blue – event: while sensors are active (`monitor` or `begin_data_acquisition`), an object is close to the sensor (proximity < 100)
- green – ML alert from the Raspberry Pi: 1 blink for `movement`, 3 blinks for `violent_movement`

## MQTT topics

| Topic | Published by | Subscribers | Payload |
|---|---|---|---|
| `sensors/data` | ble-proxy | influx-writer, ml-service | `{"Proximity", "AccelX/Y/Z", "GyroX/Y/Z", "Button", "CreatedAt", "ReceivedAt"}` |
| `model/alerts` | ml-service | ble-proxy, backend | `{"idle", "movement", "violent_movement"}` – class probabilities |
| `action/user` | backend | ble-proxy | `{"enabled": true/false}` – `true` = do not react to movement with the LED |

## BLE protocol

Service `180C`; the device advertises as **`Nano33-Sensors`**.

| Characteristic | Type | Payload |
|---|---|---|
| `2A56` | Notify (Arduino → RPi) | `Proximity:<int>,AccelX:<f>,AccelY:<f>,AccelZ:<f>,GyroX:<f>,GyroY:<f>,GyroZ:<f>,Button:<0/1>,CreatedAt:<ms>` |
| `2A57` | Write (RPi → Arduino) | `movement` (green LED, 1 blink) or `violent_movement` (3 blinks) |

## Running the system

### 1. Arduino
1. Install the Edge Impulse library from `Project 1/ei-model-arduino-1.0.11-impulse-#5.zip` (Arduino IDE → *Sketch → Include Library → Add .ZIP Library*).
2. Install the `ArduinoBLE`, `Arduino_APDS9960` and `Arduino_LSM9DS1` libraries.
3. Open and flash [`Project 1/data-collector/data-collector.ino`](Project%201/data-collector/data-collector.ino).

### 2. Raspberry Pi
```bash
cd "Project 2"
cp .env.example .env      # fill in EI_API_KEY, INFLUX_TOKEN and passwords
docker compose up -d --build
```

> `docker-compose.yaml` also builds the dashboard from `Project 3/`, so the whole repository has to be on the Pi.
> The InfluxDB `INIT_*` values are only applied on the first start (empty volume) – if the database already exists, `INFLUX_TOKEN` in `.env` must be the existing token.

| Service | Address |
|---|---|
| Dashboard (web) | `http://<rpi-ip>:5173` |
| Backend API | `http://<rpi-ip>:8000` |
| Grafana | `http://<rpi-ip>:3000` – the *IoT → IoT sensors* dashboard is created automatically |
| InfluxDB | `http://<rpi-ip>:8086` |
| MQTT | `<rpi-ip>:1883` |

The dashboard automatically uses the address it was opened from (`window.location.hostname`), so there is no IP to change in the code. If the backend runs on a different host, set `VITE_API_HOST`.

## Backend API (Project 3)

| Method | Path | Description |
|---|---|---|
| `GET` | `/sensors/latest` | Latest values of all sensors (last 10 min) |
| `POST` | `/action` | Body `{"value": true/false}` – disable/enable the LED reaction to movement |
| `WS` | `/ws` | Real-time push notifications for ML alerts |
