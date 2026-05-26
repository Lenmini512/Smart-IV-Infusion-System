#include <Arduino.h>
#include <cmath>

// ============================================================
//  DripIQ — ESP32 + IR Sensor IV Drip Monitor
//  Hardware: ESP32 dev board + FC-33 IR sensor module
//  Author  : MediTech LK
//  Version : 1.0
// ============================================================
//
//  WIRING:
//    IR Sensor VCC  →  ESP32 3V3
//    IR Sensor GND  →  ESP32 GND
//    IR Sensor DO   →  ESP32 GPIO 14
//    Built-in LED   →  GPIO 2 (onboard, no wiring needed)
//
// ============================================================

// ---------- PIN DEFINITIONS ---------------------------------
#define IR_SENSOR_PIN   14    // Digital output from FC-33
#define LED_PIN          2    // Built-in LED (alert indicator)
#define BUZZER_PIN      27    // Optional buzzer (connect if available)

// ---------- DRIP SETTINGS -----------------------------------
#define DRIP_SET_TYPE   20    // Your IV set: 10 / 15 / 20 / 60 gtt/mL
                              // (check the label on your IV giving set)
#define TARGET_RATE_MLH 40    // Prescribed flow rate in mL/h
#define ALERT_THRESHOLD 15    // Alert if drops/min deviates by this %
#define NO_DRIP_TIMEOUT 60000 // Alert if no drop for 60 seconds (ms)
#define SAMPLE_WINDOW   2000 // Calculate rate every 10 seconds (ms)

// ---------- GLOBAL STATE ------------------------------------
volatile unsigned long dropCount     = 0;   // Total drops counted
volatile unsigned long lastDropTime  = 0;   // millis() of last drop
unsigned long prevSampleTime         = 0;   // Last rate-calculation time
unsigned long prevDropCount          = 0;   // Drop count at last sample

float currentRateMlH    = 0.0;
float currentDropsPerMin = 0.0;
float targetDropsPerMin  = 0.0;
bool  alertActive        = false;
bool  noDripAlert        = false;

// ---------- FORWARD DECLARATIONS ----------------------------
void printStatus(unsigned long totalDrops);
void checkRateAlert();
void checkNoDripAlert(unsigned long now);
void handleAlerts();

// ---------- INTERRUPT SERVICE ROUTINE -----------------------
// Fires every time the IR beam is broken (one drop detected)
void IRAM_ATTR onDropDetected() {
  unsigned long now = millis();
  // Debounce: ignore signals within 50ms of last drop
  // (prevents one drop triggering multiple counts)
  if (now - lastDropTime > 50) {
    dropCount++;
    lastDropTime = now;
  }
}

// ---------- SETUP -------------------------------------------
void setup() {
  Serial.begin(115200);
  delay(500);

  pinMode(IR_SENSOR_PIN, INPUT_PULLUP);
  pinMode(LED_PIN, OUTPUT);
  pinMode(BUZZER_PIN, OUTPUT);

  // Attach interrupt — triggers on FALLING edge
  // FC-33 DO goes LOW when beam is broken (drop passes through)
  attachInterrupt(digitalPinToInterrupt(IR_SENSOR_PIN),
                  onDropDetected, FALLING);

  // Calculate target drops/min from prescribed mL/h
  // Formula: drops/min = (mL/h × drip_set_gtt/mL) / 60
  targetDropsPerMin = ((float)TARGET_RATE_MLH * DRIP_SET_TYPE) / 60.0;

  prevSampleTime = millis();
  prevDropCount  = 0;

  Serial.println("========================================");
  Serial.println("  DripIQ v1.0  —  IV Drip Monitor");
  Serial.println("========================================");
  Serial.print("  Drip set      : ");
  Serial.print(DRIP_SET_TYPE);
  Serial.println(" gtt/mL");
  Serial.print("  Target rate   : ");
  Serial.print(TARGET_RATE_MLH);
  Serial.println(" mL/h");
  Serial.print("  Target drops  : ");
  Serial.print(targetDropsPerMin, 1);
  Serial.println(" drops/min");
  Serial.println("  Monitoring started...");
  Serial.println("========================================");

  // Flash LED 3x on startup to confirm system is alive
  for (int i = 0; i < 3; i++) {
    digitalWrite(LED_PIN, HIGH);
    delay(200);
    digitalWrite(LED_PIN, LOW);
    delay(200);
  }
}

// ---------- MAIN LOOP ---------------------------------------
void loop() {
  unsigned long now = millis();

  // ---- 1. Calculate drip rate every SAMPLE_WINDOW ms ----
  if (now - prevSampleTime >= SAMPLE_WINDOW) {

    // Read dropCount safely (disable interrupt briefly)
    noInterrupts();
    unsigned long currentDrops = dropCount;
    interrupts();

    unsigned long dropsInWindow = currentDrops - prevDropCount;
    float windowMinutes = (float)SAMPLE_WINDOW / 60000.0;

    currentDropsPerMin = (windowMinutes > 0)
                         ? (dropsInWindow / windowMinutes)
                         : 0.0;

    // Convert drops/min to mL/h
    // Formula: mL/h = (drops/min × 60) / drip_set_gtt/mL
    currentRateMlH = (currentDropsPerMin * 60.0) / (float)DRIP_SET_TYPE;

    prevDropCount  = currentDrops;
    prevSampleTime = now;

    // ---- 2. Print status to Serial Monitor ----
    printStatus(currentDrops);

    // ---- 3. Check for rate deviation alert ----
    checkRateAlert();
  }

  // ---- 4. Check for no-drip timeout ----
  checkNoDripAlert(now);

  // ---- 5. Handle LED and buzzer ----
  handleAlerts();

  delay(100);
}

// ---------- PRINT STATUS ------------------------------------
void printStatus(unsigned long totalDrops) {
  float deviationPct = 0.0;
  if (targetDropsPerMin > 0) {
    deviationPct = ((currentDropsPerMin - targetDropsPerMin)
                    / targetDropsPerMin) * 100.0;
  }

  // Estimate volume delivered (mL)
  float volumeDeliveredMl = (float)totalDrops / (float)DRIP_SET_TYPE;

  Serial.println("----------------------------------------");
  Serial.print("  Drops/min     : ");
  Serial.print(currentDropsPerMin, 1);
  Serial.print("  (target: ");
  Serial.print(targetDropsPerMin, 1);
  Serial.println(")");

  Serial.print("  Flow rate     : ");
  Serial.print(currentRateMlH, 1);
  Serial.println(" mL/h");

  Serial.print("  Total drops   : ");
  Serial.print(totalDrops);
  Serial.print("  (");
  Serial.print(volumeDeliveredMl, 1);
  Serial.println(" mL delivered)");

  Serial.print("  Deviation     : ");
  if (deviationPct >= 0) Serial.print("+");
  Serial.print(deviationPct, 1);
  Serial.println("%");

  if (alertActive) {
    Serial.println("  *** ALERT: Flow rate deviation! ***");
  }
  if (noDripAlert) {
    Serial.println("  *** ALERT: No drip detected! Check IV line. ***");
  }
  if (!alertActive && !noDripAlert) {
    Serial.println("  Status        : OK");
  }
}

// ---------- RATE DEVIATION CHECK ----------------------------
void checkRateAlert() {
  if (targetDropsPerMin == 0) return;

  float deviationPct = abs(currentDropsPerMin - targetDropsPerMin)
                       / targetDropsPerMin * 100.0;

  if (deviationPct > ALERT_THRESHOLD) {
    alertActive = true;
  } else {
    alertActive = false;
  }
}

// ---------- NO-DRIP TIMEOUT CHECK ---------------------------
void checkNoDripAlert(unsigned long now) {
  // Only trigger if we've received at least one drop before
  // (avoids false alert at startup)
  noInterrupts();
  unsigned long lastDrop = lastDropTime;
  unsigned long drops    = dropCount;
  interrupts();

  if (drops > 0 && (now - lastDrop) > NO_DRIP_TIMEOUT) {
    noDripAlert = true;
  } else {
    noDripAlert = false;
  }
}

// ---------- ALERT OUTPUT (LED + BUZZER) ---------------------
void handleAlerts() {
  if (alertActive || noDripAlert) {
    // Blink LED rapidly
    digitalWrite(LED_PIN, (millis() / 250) % 2);

    // Short beep pattern on buzzer
    if ((millis() / 500) % 2 == 0) {
      tone(BUZZER_PIN, 2000, 100);   // 2kHz, 100ms beep
    }
  } else {
    // Normal: slow heartbeat blink (every 2s)
    digitalWrite(LED_PIN, (millis() / 2000) % 2);
    noTone(BUZZER_PIN);
  }
}

// ============================================================
//  HOW TO READ SERIAL MONITOR:
//  Open Arduino IDE → Tools → Serial Monitor → 115200 baud
//
//  OUTPUT EXAMPLE:
//  ----------------------------------------
//  Drops/min     : 15.0  (target: 13.3)
//  Flow rate     : 45.0 mL/h
//  Total drops   : 150  (7.5 mL delivered)
//  Deviation     : +12.8%
//  Status        : OK
//
//  ALERT CONDITIONS:
//  - Deviation > 15%    → LED blinks fast + buzzer beeps
//  - No drop > 60s      → LED blinks fast + buzzer beeps
//  - Normal             → LED slow heartbeat blink
// ============================================================