#include <Arduino.h>
#include <HardwareSerial.h>
#include <Wire.h>
#include <esp32-hal-gpio.h>
#include <esp32-hal-ledc.h>
#include <esp32-hal.h>

#include "mqtt_manager.h"

// ============================================================================
// HARDWARE PIN ASSIGNMENTS
// ============================================================================
// HC-SR04 Ultrasonic Distance Sensor Pins
#define TRIG_PIN 22 // GPIO 22: Output trigger pulse (10 microseconds)
#define ECHO_PIN 23 // GPIO 23: Input echo pulse width (via voltage divider)

// Analog Gravity TDS Sensor Pin
#define TDS_PIN 34  // GPIO 34: ADC1_CH6 input (input-only GPIO on ESP32)

// Acoustic Actuator Pin
#define BUZZER_PIN 21 // GPIO 21: Driven by ESP32 LEDC PWM peripheral

// Visual Status Indicators (LEDs)
#define LED_RED 19    // GPIO 19: Critical alert (empty water / contaminated water)
#define LED_YELLOW 18 // GPIO 18: Warning (water level dropping below threshold)
#define LED_GREEN 5   // GPIO 5:  Normal operation (safe volume and clean water)

// ============================================================================
// PHYSICAL THRESHOLDS & CALIBRATION
// ============================================================================
// Distance threshold in centimeters:
// Distance from sensor at top of tank down to water surface.
// Greater distance = lower water level.
// < 15.0 cm indicates water is safe/normal (e.g. 14.0 cm).
// >= 15.0 cm indicates water is running low (approaching empty).
// >= 16.0 cm indicates depleted reservoir (empty).
const float DISTANCE_WARNING = 14.5;
const float DISTANCE_EMPTY = 15.5;

// Water purity threshold in PPM (Parts Per Million):
// Values >= 300.0 PPM indicate contamination requiring water replacement.
const float TDS_DIRTY = 300.0;

// Calibration offset subtracted from computed TDS value
float tdsOffset = 0.0;

// Calibration offset subtracted from computed ultrasonic distance (cm)
float distanceOffset = 0.0;

// ============================================================================
// HARDWARE LEDC PWM CONFIGURATION (BUZZER)
// ============================================================================
// The ESP32 features a hardware LED PWM Controller (LEDC) with 16 independent
// channels. We use channel 0 to generate square waves in hardware without
// loading the CPU core.
const int BUZZER_CHANNEL = 0;    // LEDC hardware timer channel (0 to 15)
const int BUZZER_FREQ = 2000;    // Audible frequency in Hertz (2 kHz resonant peak)
const int BUZZER_BIT = 8;        // Duty cycle resolution: 8-bit (0 - 255 levels)

// ============================================================================
// ALARM PATTERN STATE MACHINE
// ============================================================================
enum AlarmType {
  ALARM_OFF,          // Buzzer silent
  ALARM_INTERMITTENT, // Low water: 200ms ON, 1000ms OFF
  ALARM_LONG_BEEP,    // Dirty water: 800ms ON, 2000ms OFF
  ALARM_RAPID_3       // Depleted & Dirty: 3 rapid bursts (100ms ON/OFF x 3, 1500ms rest)
};

static AlarmType currentAlarm = ALARM_OFF;

/**
 * @brief Sets the active acoustic alarm pattern.
 * If the pattern changes, the hardware tone is immediately silenced to prevent
 * glitching before the new sequence begins.
 */
void setAlarm(AlarmType alarm) {
  if (currentAlarm != alarm) {
    currentAlarm = alarm;
    ledcWriteTone(BUZZER_CHANNEL, 0); // Silence hardware timer immediately
  }
}

/**
 * @brief Asynchronous buzzer pattern generator.
 * Called on every pass of loop(). Uses non-blocking timestamp comparisons
 * (millis()) to toggle hardware PWM frequencies on and off according to the
 * active AlarmType sequence.
 */
void updateBuzzer() {
  static unsigned long lastToggle = 0;
  static int step = 0;
  static bool buzzerActive = false;

  unsigned long now = millis();

  switch (currentAlarm) {
    case ALARM_OFF:
      if (buzzerActive) {
        ledcWriteTone(BUZZER_CHANNEL, 0);
        buzzerActive = false;
        step = 0;
      }
      break;

    case ALARM_INTERMITTENT: {
      // 200 ms ON, 1000 ms OFF cadence
      unsigned long duration = buzzerActive ? 200 : 1000;
      if (now - lastToggle >= duration) {
        lastToggle = now;
        buzzerActive = !buzzerActive;
        ledcWriteTone(BUZZER_CHANNEL, buzzerActive ? BUZZER_FREQ : 0);
      }
      break;
    }

    case ALARM_LONG_BEEP: {
      // 800 ms ON, 2000 ms OFF cadence
      unsigned long duration = buzzerActive ? 800 : 2000;
      if (now - lastToggle >= duration) {
        lastToggle = now;
        buzzerActive = !buzzerActive;
        ledcWriteTone(BUZZER_CHANNEL, buzzerActive ? BUZZER_FREQ : 0);
      }
      break;
    }

    case ALARM_RAPID_3: {
      // Step cycle (0 to 5):
      // Step 0: ON  (100ms)
      // Step 1: OFF (100ms)
      // Step 2: ON  (100ms)
      // Step 3: OFF (100ms)
      // Step 4: ON  (100ms)
      // Step 5: OFF (1500ms rest interval)
      unsigned long stepDuration = (step == 5) ? 1500 : 100;
      if (now - lastToggle >= stepDuration) {
        lastToggle = now;
        step = (step + 1) % 6;
        // Even steps 0, 2, 4 are active beeps; odd steps 1, 3, 5 are silence
        bool shouldSound = (step % 2 == 0 && step < 5);
        buzzerActive = shouldSound;
        ledcWriteTone(BUZZER_CHANNEL, shouldSound ? BUZZER_FREQ : 0);
      }
      break;
    }
  }
}

/**
 * @brief Drives visual status LEDs.
 * @param tipeLed 'r' = Red, 'y' = Yellow, 'g' = Green
 */
void nyalakanLed(char tipeLed) {
  digitalWrite(LED_RED, tipeLed == 'r' ? HIGH : LOW);
  digitalWrite(LED_YELLOW, tipeLed == 'y' ? HIGH : LOW);
  digitalWrite(LED_GREEN, tipeLed == 'g' ? HIGH : LOW);
}

/**
 * @brief Measures a single raw distance sample from HC-SR04 in cm.
 * @return Raw distance in cm, or -1.0 if timed out or invalid.
 */
static float ambilSatuSampelJarak() {
  digitalWrite(TRIG_PIN, LOW);
  delayMicroseconds(2);
  digitalWrite(TRIG_PIN, HIGH);
  delayMicroseconds(10);
  digitalWrite(TRIG_PIN, LOW);

  // Maximum distance of pet water fountain is ~30 cm.
  // 25,000 us timeout (~4.3m) prevents blocking while allowing fast sampling.
  long duration = pulseIn(ECHO_PIN, HIGH, 25000);
  if (duration <= 0) {
    return -1.0;
  }
  // Speed of sound at ~28 deg C is ~0.0348 cm/microsecond
  return (float)duration * 0.0348 / 2.0;
}

/**
 * @brief Measures distance using a 5-sample median filter with outlier rejection.
 * Effectively filters out water surface ripple reflections, noise, and bounce glitches.
 * @return Calibrated distance in cm.
 */
float bacaJarakUltrasonik() {
  const int NUM_SAMPLES = 5;
  float samples[NUM_SAMPLES];
  int validCount = 0;

  for (int i = 0; i < NUM_SAMPLES; i++) {
    float d = ambilSatuSampelJarak();
    if (d > 0.0 && d < 100.0) { // Valid fountain physical range
      samples[validCount++] = d;
    }
    delay(6); // 6ms spacing between ultrasonic pings to prevent echo overlap
  }

  static float lastValidDistance = 10.0;

  if (validCount == 0) {
    // If no echo returned (e.g., surface too close into dead zone < 2cm)
    return lastValidDistance;
  }

  // Sort valid samples (bubble sort for small N)
  for (int i = 0; i < validCount - 1; i++) {
    for (int j = i + 1; j < validCount; j++) {
      if (samples[i] > samples[j]) {
        float temp = samples[i];
        samples[i] = samples[j];
        samples[j] = temp;
      }
    }
  }

  // Pick median value to eliminate multi-bounce or reflection outliers
  float medianDistance = samples[validCount / 2];

  // Apply calibration offset
  float calibratedDistance = medianDistance - distanceOffset;
  if (calibratedDistance < 0.0) {
    calibratedDistance = 0.0;
  }

  lastValidDistance = calibratedDistance;
  return calibratedDistance;
}

/**
 * @brief Samples analog TDS voltage and converts it to PPM.
 * Uses 20 rapid ADC samples (averaged) to filter electrical noise.
 * Applies temperature compensation and a 3rd-order polynomial to convert
 * non-linear sensor voltage into calibrated TDS PPM.
 */
float bacaTdsPpm() {
  long analogSum = 0;
  const int sampleCount = 20;

  // Rapid sample burst (20 samples * 100 microseconds = 2 ms total)
  for (int i = 0; i < sampleCount; i++) {
    analogSum += analogRead(TDS_PIN);
    delayMicroseconds(100);
  }

  // Calculate raw ADC average (0 to 4095)
  float rawADC = (float)analogSum / sampleCount;

  // Convert raw 12-bit ADC value to voltage (ESP32 11dB attenuation = 3.3V full scale)
  float voltage = rawADC * (3.3 / 4095.0);

  // Temperature compensation formula (normalized to 25.0 degrees Celsius)
  float temperature = 25.0;
  float compensationCoefficient = 1.0 + 0.02 * (temperature - 25.0);
  float compensationVoltage = voltage / compensationCoefficient;

  // 3rd-order polynomial mapping compensation voltage to TDS PPM:
  // TDS = (133.42 * V^3 - 255.86 * V^2 + 857.39 * V) * 0.5
  float tdsValue = (133.42 * compensationVoltage * compensationVoltage * compensationVoltage -
                    255.86 * compensationVoltage * compensationVoltage +
                    857.39 * compensationVoltage) * 0.5;

  tdsValue -= tdsOffset;
  if (tdsValue < 0) {
    tdsValue = 0;
  }
  return tdsValue;
}

/**
 * @brief Microcontroller hardware initialization routine.
 */
void setup() {
  Serial.begin(115200);
  Wire.begin(26, 25);

  // Initialize non-blocking WiFi and MQTT network client
  setupCommunication();

  // Configure sensor and indicator GPIO modes
  pinMode(TRIG_PIN, OUTPUT);
  pinMode(ECHO_PIN, INPUT);
  pinMode(TDS_PIN, INPUT);
  pinMode(LED_RED, OUTPUT);
  pinMode(LED_YELLOW, OUTPUT);
  pinMode(LED_GREEN, OUTPUT);

  // Configure ESP32 LEDC PWM peripheral for buzzer
  ledcSetup(BUZZER_CHANNEL, BUZZER_FREQ, BUZZER_BIT);
  ledcAttachPin(BUZZER_PIN, BUZZER_CHANNEL);
  ledcWrite(BUZZER_CHANNEL, 0); // Start silent

  // Configure ESP32 Successive Approximation Register (SAR) ADC
  analogReadResolution(12);       // 12-bit resolution: 0 - 4095 levels
  analogSetAttenuation(ADC_11db); // 11dB attenuation: 0 - 3.3V input range

  Serial.println("===============================================");
  Serial.println("  SMART PET WATER FOUNTAIN - MONITOR MONITOR  ");
  Serial.println("===============================================");
}

/**
 * @brief Continuous round-robin execution loop.
 * Runs non-blockingly to guarantee network keepalive responsiveness.
 */
void loop() {
  // 1. Service WiFi reconnection and MQTT packet loop (microseconds)
  communicationLoop();

  // 2. Advance non-blocking acoustic alarm sequencer (microseconds)
  updateBuzzer();

  // 3. Periodic sensor acquisition and classification logic (every 1000 ms)
  static unsigned long lastSensorRead = 0;
  static float distance = 0.0;
  static float tdsValue = 0.0;
  static const char *status = "Memulai...";

  unsigned long now = millis();

  if (now - lastSensorRead >= 1000) {
    lastSensorRead = now;

    distance = bacaJarakUltrasonik();
    tdsValue = bacaTdsPpm();

    // Evaluate health rules against physical thresholds
    bool airHabis = (distance >= DISTANCE_EMPTY);
    bool airMauHabis = (distance >= DISTANCE_WARNING && distance < DISTANCE_EMPTY);
    bool airKotor = (tdsValue >= TDS_DIRTY);

    if (airHabis && airKotor) {
      status = "Habis & Kotor";
      nyalakanLed('r');
      setAlarm(ALARM_RAPID_3);
    } else if (airHabis) {
      status = "Air Habis!";
      nyalakanLed('r');
      setAlarm(ALARM_RAPID_3);
    } else if (airMauHabis && airKotor) {
      status = "Habis & Kotor";
      nyalakanLed('r');
      setAlarm(ALARM_RAPID_3);
    } else if (airMauHabis) {
      status = "Air Mau Habis!";
      nyalakanLed('y');
      setAlarm(ALARM_INTERMITTENT);
    } else if (airKotor) {
      status = "Air Kotor / Perlu Diganti!";
      nyalakanLed('r');
      setAlarm(ALARM_LONG_BEEP);
    } else {
      status = "Air Aman & Bersih";
      nyalakanLed('g');
      setAlarm(ALARM_OFF);
    }

    // Local serial diagnostics
    Serial.print("Jarak Air: ");
    Serial.print(distance, 1);
    Serial.print(" cm | Kejernihan Air: ");
    Serial.print(tdsValue, 1);
    Serial.print(" PPM -> Status: ");
    Serial.println(status);
  }

  // 4. Periodic telemetry publication over MQTT (every 2000 ms)
  static unsigned long lastPublish = 0;
  if (now - lastPublish >= 2000) {
    lastPublish = now;
    publishTelemetry(distance, tdsValue, status);
  }
}
