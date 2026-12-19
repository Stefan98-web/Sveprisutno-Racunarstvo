/*
 * Projekat 1 - Arduino Nano 33 BLE Sense
 * Glasovne komande (Edge Impulse, kontinualna klasifikacija) + senzori + BLE
 *
 * Glasovne komande:
 *   monitor                -> rezim nadgledanja: crvena LED, lokalno pracenje blizine
 *   begin_data_acquisition -> slanje senzorskih podataka preko BLE-a (~20 Hz)
 *   silence                -> gasi nadgledanje i slanje podataka
 *   noise                  -> pozadinska klasa, ignorise se
 *
 * Dogadjaj (dok je senzor aktivan): blizina < PROXIMITY_THRESHOLD -> plava LED
 *
 * BLE servis 180C ("Nano33-Sensors"):
 *   2A56 notify : "Proximity:..,AccelX:..,AccelY:..,AccelZ:..,GyroX:..,GyroY:..,GyroZ:..,Button:..,CreatedAt:.."
 *   2A57 write  : "movement" (zelena LED blinkne 1x) / "violent_movement" (3x)
 */

// Kontinualna klasifikacija: prozor modela se deli na delove (slice-ove) i model se
// izvrsava posle svakog dela nad poslednjim prozorom zvuka -> mikrofon nikad ne prestaje
// da snima. Ako se na Serial-u pojavi "buffer overrun", smanjiti na 3.
#define EI_CLASSIFIER_SLICES_PER_MODEL_WINDOW 4
#define EIDSP_QUANTIZE_FILTERBANK 0

#include <PDM.h>
#include <stefan.marinkovic-project-1_inferencing.h>
#include <ArduinoBLE.h>
#include <Arduino_APDS9960.h>
#include <Arduino_LSM9DS1.h>

// ================= KONFIGURACIJA =================

#define RED_LED    LEDR   // rezim nadgledanja
#define GREEN_LED  LEDG   // ML alarm sa Raspberry Pi-ja
#define BLUE_LED   LEDB   // dogadjaj: objekat blizu senzora
#define BUTTON_PIN A0

// Minimalna (usrednjena) sigurnost da bi se komanda prihvatila. Rezultati se usrednjavaju
// kroz nekoliko delova prozora, pa je prag nizi nego kod klasifikacije celog prozora.
static const float    COMMAND_THRESHOLD   = 0.70f;
static const uint32_t SENSOR_INTERVAL_MS  = 50;    // ocitavanje/slanje senzora, ~20 Hz
static const int      PROXIMITY_THRESHOLD = 100;   // APDS9960: 0 = blizu, 255 = daleko
static const uint32_t BLINK_MS            = 120;

// RGB LED na Nano 33 BLE je active-low
static inline void ledOn(int pin)  { digitalWrite(pin, LOW); }
static inline void ledOff(int pin) { digitalWrite(pin, HIGH); }

// ================= BLE =================

BLEService sensorService("180C");
BLECharacteristic sensorChar("2A56", BLENotify, 256);
BLECharacteristic commandChar("2A57", BLEWrite, 64);

// ================= STANJE =================

bool monitoringActive = false;   // "monitor"
bool dataCollecting   = false;   // "begin_data_acquisition"

int proximity = -1;
float ax = 0, ay = 0, az = 0;
float gx = 0, gy = 0, gz = 0;
uint32_t lastSensorAt = 0;

// neblokirajuce blinkanje zelene LED
int greenToggles = 0;            // preostali broj promena stanja (2 po blinku)
bool greenIsOn = false;
uint32_t nextGreenToggleAt = 0;

// ================= MIKROFON (dvostruki bafer) =================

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

    // Puni jedan bafer dok model obradjuje drugi; kad se napuni, bafer se menja.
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
    // model cita bafer koji je upravo napunjen (ne onaj koji se trenutno puni)
    numpy::int16_to_float(&inference.buffers[inference.buf_select ^ 1][offset], out_ptr, length);
    return 0;
}

// ================= SENZORI =================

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
        "Proximity:%d,AccelX:%.8f,AccelY:%.8f,AccelZ:%.8f,GyroX:%.8f,GyroY:%.8f,GyroZ:%.8f,Button:%d,CreatedAt:%lu",
        proximity,
        ax, ay, az,
        gx, gy, gz,
        button, (unsigned long)millis()
    );

    sensorChar.writeValue(buffer);
}

// Dogadjaj iz okruzenja -> aktuator (plava LED)
void updateProximityLed()
{
    bool sensing = monitoringActive || dataCollecting;

    if (sensing && proximity >= 0 && proximity < PROXIMITY_THRESHOLD)
        ledOn(BLUE_LED);
    else
        ledOff(BLUE_LED);
}

// ================= ZELENA LED (ML alarm) =================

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

// Komanda sa Raspberry Pi-ja (ble-proxy). Samo postavlja blinkanje, bez delay-a.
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

// ================= POZADINSKI POSLOVI =================

// Poziva se stalno dok se ceka sledeci deo zvuka: BLE, senzori i LED rade nezavisno
// od klasifikacije zvuka.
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

// ================= GLASOVNE KOMANDE =================

// Komande menjaju stanje samo kad je promena stvarna, pa ponovljeno prepoznavanje iste
// reci u uzastopnim delovima prozora nema efekta.
void handleCommand(const char *label)
{
    if (strcmp(label, "monitor") == 0 && !monitoringActive) {
        monitoringActive = true;
        ledOn(RED_LED);
        Serial.println(">> MONITOR: nadgledanje ukljuceno");
    }
    else if (strcmp(label, "begin_data_acquisition") == 0 && !dataCollecting) {
        dataCollecting = true;
        Serial.println(">> BEGIN DATA ACQUISITION: slanje preko BLE-a ukljuceno");
    }
    else if (strcmp(label, "silence") == 0 && (monitoringActive || dataCollecting)) {
        monitoringActive = false;
        dataCollecting = false;
        proximity = -1;
        ledOff(RED_LED);
        ledOff(BLUE_LED);
        Serial.println(">> SILENCE: nadgledanje i slanje iskljuceni");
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

    // ispis jednom po celom prozoru modela (inace bi Serial bio zatrpan)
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

// Ceka da se napuni sledeci deo zvuka; u medjuvremenu radi BLE i senzore.
static bool microphone_inference_record(void)
{
    bool ok = true;

    if (inference.buf_ready == 1) {
        // model je sporiji od snimanja -> izgubljen je deo zvuka
        ei_printf("ERR: buffer overrun, smanjiti EI_CLASSIFIER_SLICES_PER_MODEL_WINDOW\n");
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

    // 1) senzori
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

    // 3) model + mikrofon (poslednji, da se bafer ne prepuni tokom inicijalizacije)
    run_classifier_init();
    if (!microphone_inference_start(EI_CLASSIFIER_SLICE_SIZE)) {
        Serial.println("MIC init failed");
        while (1);
    }

    Serial.println("Ready: recite 'monitor', 'begin data acquisition' ili 'silence'");
}

void loop()
{
    if (!microphone_inference_record()) return;
    runInference();
}
