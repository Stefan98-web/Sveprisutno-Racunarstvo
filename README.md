# Sveprisutno računarstvo – IoT sistem za detekciju pokreta

IoT sistem koji se aktivira glasom, prikuplja podatke o pokretu sa **Arduino Nano 33 BLE Sense** ploče, šalje ih na **Raspberry Pi** gde se čuvaju, vizuelizuju i analiziraju ML modelom, a detektovani događaji pokreću akciju na aktuatoru i prikazuju se u web dashboardu.

Repo sadrži tri projekta koja se nadovezuju jedan na drugi:

| Projekat | Sadržaj | Folder |
|---|---|---|
| **1** – Edge uređaj | Prepoznavanje glasovnih komandi (Edge Impulse) na Arduinu, očitavanje senzora, LED aktuator | [`Project 1/`](Project%201/) |
| **2** – SBC / edge server | BLE→MQTT proxy, InfluxDB, Grafana, ML klasifikacija pokreta, Docker Compose | [`Project 2/`](Project%202/) |
| **3** – Kontrolni dashboard | FastAPI backend + React web aplikacija (prilagođena za mobilni) | [`Project 3/iot-dashboard/`](Project%203/iot-dashboard/) |

Postavke zadataka su u PDF fajlovima u svakom folderu.

## Arhitektura

```
 Arduino Nano 33 BLE Sense                         Raspberry Pi (Docker Compose)
┌──────────────────────────┐   BLE notify    ┌───────────┐  sensors/data  ┌───────────────┐
│ mikrofon → Edge Impulse  │ ──────────────► │ ble-proxy │ ─────────────► │   Mosquitto   │
│ (glasovne komande)       │   (2A56)        │           │                │  MQTT broker  │
│ IMU, blizina, taster     │                 │           │ ◄───────────── │               │
│ LED (aktuator)           │ ◄────────────── │           │  model/alerts  └──┬─────┬───┬──┘
└──────────────────────────┘   BLE write     └───────────┘  action/user      │     │   │
                               (2A57)                                         │     │   │
              ┌───────────────────────────────────────────────────────────────┘     │   │
              ▼                                  ▼                                  │   │
      ┌───────────────┐                  ┌──────────────┐  HTTP  ┌──────────────┐   │   │
      │ influx-writer │                  │  ml-service  │ ─────► │ edge-impulse │   │   │
      └──────┬────────┘                  │ (prozor 40)  │        │  inference   │   │   │
             ▼                           └──────────────┘        └──────────────┘   │   │
      ┌───────────────┐   ┌─────────┐                                               │   │
      │   InfluxDB    │ ◄─│ Grafana │                                               │   │
      └──────┬────────┘   └─────────┘                                               │   │
             │ /sensors/latest                                                      │   │
             ▼                                                                      ▼   │
      ┌───────────────────────────┐   WebSocket /ws (ML alarmi)                         │
      │  backend (FastAPI :8000)  │ ◄───────────────────────────────────────────────────┘
      └──────────┬────────────────┘   POST /action → action/user
                 ▼
      ┌───────────────────────────┐
      │ frontend (React :5173)    │  ← telefon / browser
      └───────────────────────────┘
```

### Tok podataka
1. Arduino neprekidno sluša mikrofon i kontinualno klasifikuje glasovne komande (Edge Impulse model).
2. Komanda **`begin_data_acquisition`** pokreće slanje podataka sa senzora (blizina, akcelerometar, žiroskop, taster) preko BLE-a.
3. **ble-proxy** prima BLE notifikacije, parsira ih i objavljuje kao JSON na `sensors/data`.
4. **influx-writer** upisuje podatke u InfluxDB (measurement `sensor_data`), a **Grafana** ih prikazuje.
5. **ml-service** pravi klizni prozor od 40 očitavanja (accel + gyro), šalje ga Edge Impulse inference serveru i, ako je `movement` ili `violent_movement` > 0.90, objavljuje alarm na `model/alerts`.
6. **ble-proxy** na alarm šalje komandu nazad Arduinu → zelena LED blinkne: 1x za `movement`, 3x za `violent_movement` (aktuator).
7. **backend** prosleđuje alarme dashboardu preko WebSocket-a i servira poslednje vrednosti senzora iz InfluxDB-a.
8. U dashboardu korisnik može da isključi/uključi reakciju LED-a na pokret (`action/user`).

## Glasovne komande (Projekat 1)

| Komanda | Efekat |
|---|---|
| `monitor` | Uključuje režim nadgledanja: crvena LED, lokalno praćenje senzora blizine |
| `begin_data_acquisition` | Pokreće slanje podataka sa senzora preko BLE-a (~20 Hz) |
| `silence` | Gasi režim nadgledanja i zaustavlja slanje podataka |

Model ima i pozadinsku klasu `noise`, koja se ignoriše. Klasifikacija je kontinualna (Edge Impulse `run_classifier_continuous`): mikrofon snima bez prekida, a model se izvršava 4 puta u sekundi nad poslednjim prozorom zvuka, pa komanda može da se izgovori u bilo kom trenutku.

**Aktuatori (RGB LED):**
- crvena – režim nadgledanja je uključen
- plava – događaj: dok su senzori aktivni (`monitor` ili `begin_data_acquisition`), objekat je blizu senzora (blizina < 100)
- zelena – ML alarm sa Raspberry Pi-ja: 1 blink za `movement`, 3 blinka za `violent_movement`

## MQTT teme

| Tema | Objavljuje | Pretplaćeni | Sadržaj |
|---|---|---|---|
| `sensors/data` | ble-proxy | influx-writer, ml-service | `{"Proximity", "AccelX/Y/Z", "GyroX/Y/Z", "Button", "CreatedAt", "ReceivedAt"}` |
| `model/alerts` | ml-service | ble-proxy, backend | `{"idle", "movement", "violent_movement"}` – verovatnoće klasa |
| `action/user` | backend | ble-proxy | `{"enabled": true/false}` – `true` = ne reaguj LED-om na pokret |

## BLE protokol

Servis `180C`, uređaj se oglašava kao **`Nano33-Sensors`**.

| Karakteristika | Tip | Sadržaj |
|---|---|---|
| `2A56` | Notify (Arduino → RPi) | `Proximity:<int>,AccelX:<f>,AccelY:<f>,AccelZ:<f>,GyroX:<f>,GyroY:<f>,GyroZ:<f>,Button:<0/1>,CreatedAt:<ms>` |
| `2A57` | Write (RPi → Arduino) | `movement` (zelena LED 1 blink) ili `violent_movement` (3 blinka) |

## Pokretanje

### 1. Arduino
1. Instalirati Edge Impulse biblioteku iz `Project 1/ei-model-arduino-1.0.11-impulse-#5.zip` (Arduino IDE → *Sketch → Include Library → Add .ZIP Library*).
2. Instalirati biblioteke `ArduinoBLE`, `Arduino_APDS9960`, `Arduino_LSM9DS1`.
3. Otvoriti i flešovati [`Project 1/data-collector/data-collector.ino`](Project%201/data-collector/data-collector.ino).

### 2. Raspberry Pi
```bash
cd "Project 2"
cp .env.example .env      # popuniti EI_API_KEY, INFLUX_TOKEN, lozinke
docker compose up -d --build
```

> `docker-compose.yaml` builduje i dashboard iz `Project 3/`, pa je potrebno klonirati ceo repo.
> InfluxDB `INIT_*` vrednosti se primenjuju samo pri prvom pokretanju (prazan volume) – ako baza već postoji, `INFLUX_TOKEN` u `.env` mora biti postojeći token.

| Servis | Adresa |
|---|---|
| Dashboard (web) | `http://<rpi-ip>:5173` |
| Backend API | `http://<rpi-ip>:8000` |
| Grafana | `http://<rpi-ip>:3000` – dashboard *IoT → IoT senzori* se kreira automatski |
| InfluxDB | `http://<rpi-ip>:8086` |
| MQTT | `<rpi-ip>:1883` |

Dashboard automatski koristi adresu sa koje je otvoren (`window.location.hostname`), pa nije potrebno menjati IP u kodu. Ako backend radi na drugom hostu, postaviti `VITE_API_HOST`.

## Backend API (Projekat 3)

| Metod | Putanja | Opis |
|---|---|---|
| `GET` | `/sensors/latest` | Poslednje vrednosti svih senzora (poslednjih 10 min) |
| `POST` | `/action` | Body `{"value": true/false}` – isključi/uključi LED reakciju na pokret |
| `WS` | `/ws` | Push notifikacije ML alarma u realnom vremenu |
