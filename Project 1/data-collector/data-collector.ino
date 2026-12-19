/*
 * Projekat 1 - Arduino Nano 33 BLE Sense
 * Voice commands (Edge Impulse, continuous classification) + sensors + BLE
 *
 * Voice commands:
 *   monitor                -> monitoring mode: red LED, local proximity monitoring
 *   begin_data_acquisition -> stream sensor data over BLE (~20 Hz)
 *   silence                -> stops monitoring and data streaming
 *   noise                  -> background class, ignored
 *
 * Event (while sensors are active): proximity < PROXIMITY_THRESHOLD -> blue LED
 *
 * BLE service 180C ("Nano33-Sensors"):
 *   2A56 notify : "Proximity:..,AccelX:..,AccelY:..,AccelZ:..,GyroX:..,GyroY:..,GyroZ:..,Button:..,CreatedAt:.."
 *   2A57 write  : "movement" (green LED blinks once) / "violent_movement" (3 times)
 */

// Continuous classification: the model window is split into slices and the model runs
// after every slice over the most recent window of audio -> the microphone never stops
// recording. If "buffer overrun" appears on Serial, reduce this to 3.
#define EI_CLASSIFIER_SLICES_PER_MODEL_WINDOW 4
#define EIDSP_QUANTIZE_FILTERBANK 0

#include <PDM.h>
#include <stefan.marinkovic-project-1_inferencing.h>
#include <ArduinoBLE.h>
#include <Arduino_APDS9960.h>
#include <Arduino_LSM9DS1.h>

// ================= CONFIGURATION =================

#define RED_LED    LEDR   // monitoring mode
#define GREEN_LED  LEDG   // ML alert from the Raspberry Pi
#define BLUE_LED   LEDB   // event: object close to the sensor
#define BUTTON_PIN A0

// Minimum (averaged) confidence for a command to be accepted. Results are averaged over
// several slices, so the threshold is lower than for whole-window classification.
static const float    COMMAND_THRESHOLD   = 0.70f;
static const uint32_t SENSOR_INTERVAL_MS  = 50;    // sensor read/send interval, ~20 Hz
static const int      PROXIMITY_THRESHOLD = 100;   // APDS9960: 0 = close, 255 = far
static const uint32_t BLINK_MS            = 120;

// The RGB LED on the Nano 33 BLE is active-low
static inline void ledOn(int pin)  { digitalWrite(pin, LOW); }
static inline void ledOff(int pin) { digitalWrite(pin, HIGH); }

// ================= BLE =================

BLEService sensorService("180C");
BLECharacteristic sensorChar("2A56", BLENotify, 256);
BLECharacteristic commandChar("2A57", BLEWrite, 64);

// ================= STATE =================

bool monitoringActive = false;   // "monitor"
bool dataCollecting   = false;   // "begin_data_acquisition"

int proximity = -1;
float ax = 0, ay = 0, az = 0;
float gx = 0, gy = 0, gz = 0;
uint32_t lastSensorAt = 0;

// non-blocking green LED blinking
int greenToggles = 0;            // remaining state toggles (2 per blink)
bool greenIsOn = false;
uint32_t nextGreenToggleAt = 0;

// ================= MICROPHONE (double buffer) =================

typedef struct {
    signed short *buffers[2];
    unsigned char buf_select;
    volatile unsigned char buf_ready;
    unsigned int buf_count;
    unsigned int n_samples;
} inference_t;

static inference_t inference;
static bool record_ready = false;
static signed short *sampleBuffer;
static int printCounter = 0;

static void pdm_data_ready_inference_callback(void)
{
    int bytesAvailable = PDM.available();
    int bytesRead = PDM.read((char *)&sampleBuffer[0], bytesAvailable);

    if (!record_ready) return;

    // Fill one buffer while the model processes the other; swap when full.
    for (int i = 0; i < bytesRead >> 1; i++) {
        inference.buffers[inference.buf_select][inference.buf_count++] = sampleBuffer[i];

        if (inference.buf_count >= inference.n_samples) {
            inference.buf_select ^= 1;
            inference.buf_count = 0;
            inference.buf_ready = 1;
        }
    }
}

static bool microphone_inference_start(uint32_t n_samples)
{
    inference.buffers[0] = (signed short *)malloc(n_samples * sizeof(signed short));
    inference.buffers[1] = (signed short *)malloc(n_samples * sizeof(signed short));
    sampleBuffer = (signed short *)malloc((n_samples >> 1) * sizeof(signed short));

    if (!inference.buffers[0] || !inference.buffers[1] || !sampleBuffer) return false;

    inference.buf_select = 0;
    inference.buf_count = 0;
    inference.n_samples = n_samples;
    inference.buf_ready = 0;

    PDM.onReceive(&pdm_data_ready_inference_callback);
    PDM.setBufferSize((n_samples >> 1) * sizeof(int16_t));

    if (!PDM.begin(1, EI_CLASSIFIER_FREQUENCY)) return false;

    PDM.setGain(127);
    record_ready = true;
    return true;
}

static int microphone_audio_signal_get_data(size_t offset, size_t length, float *out_ptr)
{
    // the model reads the buffer that was just filled (not the one being filled)
    numpy::int16_to_float(&inference.buffers[inference.buf_select ^ 1][offset], out_ptr, length);
    return 0;
}

// ================= SENSORS =================

void readSensors()
{
    if (APDS.proximityAvailable()) proximity = APDS.readProximity();
    if (IMU.accelerationAvailable()) IMU.readAcceleration(ax, ay, az);
    if (IMU.gyroscopeAvailable())    IMU.readGyroscope(gx, gy, gz);
}

void sendOverBT()
{
    int button = digitalRead(BUTTON_PIN) == LOW ? 1 : 0;

    char buffer[256];
    snprintf(buffer, sizeof(buffer),
        "Proximity:%d,AccelX:%.4f,AccelY:%.4f,AccelZ:%.4f,GyroX:%.4f,GyroY:%.4f,GyroZ:%.4f,Button:%d,CreatedAt:%lu",
        proximity,
        ax, ay, az,
        gx, gy, gz,
        button, (unsigned long)millis()
    );

    sensorChar.writeValue(buffer);
}

// Environment event -> actuator (blue LED)
void updateProximityLed()
{
    bool sensing = monitoringActive || dataCollecting;

    if (sensing && proximity >= 0 && proximity < PROXIMITY_THRESHOLD)
        ledOn(BLUE_LED);
    else
        ledOff(BLUE_LED);
}

// ================= GREEN LED (ML alert) =================

void startGreenBlink(int times)
{
    ledOff(GREEN_LED);
    greenIsOn = false;
    greenToggles = times * 2;
    nextGreenToggleAt = millis();
}

void updateGreenBlink()
{
    if (greenToggles <= 0 || (int32_t)(millis() - nextGreenToggleAt) < 0) return;

    greenIsOn = !greenIsOn;
    if (greenIsOn) ledOn(GREEN_LED); else ledOff(GREEN_LED);

    greenToggles--;
    nextGreenToggleAt = millis() + BLINK_MS;
}

// Command from the Raspberry Pi (ble-proxy). Only schedules the blink, no delay().
void onCommandWritten(BLEDevice central, BLECharacteristic characteristic)
{
    String cmd = "";
    const uint8_t* data = characteristic.value();
    for (int i = 0; i < characteristic.valueLength(); i++) cmd += (char)data[i];
    cmd.trim();

    Serial.print("[BLE] alert: ");
    Serial.println(cmd);

    if (cmd == "movement")              startGreenBlink(1);
    else if (cmd == "violent_movement") startGreenBlink(3);
}

// ================= BACKGROUND TASKS =================

// Called continuously while waiting for the next audio slice: BLE, sensors and LEDs
// run independently of audio classification.
void serviceTasks()
{
    BLE.poll();
    updateGreenBlink();

    if (!(monitoringActive || dataCollecting)) return;

    uint32_t now = millis();
    if (now - lastSensorAt < SENSOR_INTERVAL_MS) return;
    lastSensorAt = now;

    readSensors();
    updateProximityLed();
    if (dataCollecting) sendOverBT();
}

// ================= VOICE COMMANDS =================

// Commands only change state when the state actually changes, so recognising the same
// word in consecutive slices has no effect.
void handleCommand(const char *label)
{
    if (strcmp(label, "monitor") == 0 && !monitoringActive) {
        monitoringActive = true;
        ledOn(RED_LED);
        Serial.println(">> MONITOR: monitoring on");
    }
    else if (strcmp(label, "begin_data_acquisition") == 0 && !dataCollecting) {
        dataCollecting = true;
        Serial.println(">> BEGIN DATA ACQUISITION: BLE streaming on");
    }
    else if (strcmp(label, "silence") == 0 && (monitoringActive || dataCollecting)) {
        monitoringActive = false;
        dataCollecting = false;
        proximity = -1;
        ledOff(RED_LED);
        ledOff(BLUE_LED);
        Serial.println(">> SILENCE: monitoring and streaming off");
    }
}

void runInference()
{
    signal_t signal;
    signal.total_length = EI_CLASSIFIER_SLICE_SIZE;
    signal.get_data = &microphone_audio_signal_get_data;

    ei_impulse_result_t result = { 0 };

    EI_IMPULSE_ERROR r = run_classifier_continuous(&signal, &result, false);
    if (r != EI_IMPULSE_OK) {
        ei_printf("ERR: classifier (%d)\n", r);
        return;
    }

    // print once per full model window (otherwise Serial gets flooded)
    if (++printCounter >= EI_CLASSIFIER_SLICES_PER_MODEL_WINDOW) {
        printCounter = 0;
        for (size_t i = 0; i < EI_CLASSIFIER_LABEL_COUNT; i++) {
            Serial.print(result.classification[i].label);
            Serial.print(": ");
            Serial.print(result.classification[i].value, 2);
            Serial.print(i + 1 < EI_CLASSIFIER_LABEL_COUNT ? "  " : "\n");
        }
    }

    for (size_t i = 0; i < EI_CLASSIFIER_LABEL_COUNT; i++) {
        if (result.classification[i].value >= COMMAND_THRESHOLD) {
            handleCommand(result.classification[i].label);
        }
    }
}

// Waits for the next audio slice; services BLE and sensors in the meantime.
static bool microphone_inference_record(void)
{
    bool ok = true;

    if (inference.buf_ready == 1) {
        // the model is slower than recording -> part of the audio was lost
        ei_printf("ERR: buffer overrun, reduce EI_CLASSIFIER_SLICES_PER_MODEL_WINDOW\n");
        ok = false;
    }

    while (inference.buf_ready == 0) {
        serviceTasks();
        delay(1);
    }

    inference.buf_ready = 0;
    return ok;
}

// ================= SETUP / LOOP =================

void setup()
{
    Serial.begin(115200);

    pinMode(RED_LED, OUTPUT);
    pinMode(GREEN_LED, OUTPUT);
    pinMode(BLUE_LED, OUTPUT);
    pinMode(BUTTON_PIN, INPUT_PULLUP);
    ledOff(RED_LED);
    ledOff(GREEN_LED);
    ledOff(BLUE_LED);

    // 1) sensors
    if (!APDS.begin()) Serial.println("APDS9960 init failed");
    if (!IMU.begin())  Serial.println("IMU init failed");

    // 2) BLE
    if (!BLE.begin()) {
        Serial.println("BLE init failed");
        while (1);
    }
    BLE.setLocalName("Nano33-Sensors");
    BLE.setAdvertisedService(sensorService);
    sensorService.addCharacteristic(sensorChar);
    sensorService.addCharacteristic(commandChar);
    BLE.addService(sensorService);
    commandChar.setEventHandler(BLEWritten, onCommandWritten);
    sensorChar.writeValue("INIT");
    BLE.advertise();

    // 3) model + microphone (last, so the buffer does not overflow during init)
    run_classifier_init();
    if (!microphone_inference_start(EI_CLASSIFIER_SLICE_SIZE)) {
        Serial.println("MIC init failed");
        while (1);
    }

    Serial.println("Ready: say 'monitor', 'begin data acquisition' or 'silence'");
}

void loop()
{
    if (!microphone_inference_record()) return;
    runInference();
}
