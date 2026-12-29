#include <Wire.h>
#include "MAX30105.h"
#include <LiquidCrystal_I2C.h>

// Set to 0x3F if your I2C LCD backpack uses address 0x3F instead of 0x27
#define LCD_I2C_ADDR 0x27
LiquidCrystal_I2C lcd(LCD_I2C_ADDR, 16, 2);

MAX30105 particleSensor;

// Built-in UNO LED (Pin 13) blinks subtly on each heartbeat
const int STATUS_LED_PIN = 13;

// --- MAX30102 Acquisition Parameters ---
const byte LED_BRIGHTNESS  = 60;    // 0..255 (~12 mA)
const byte SAMPLE_AVERAGE  = 4;     // 4x on-chip averaging -> 400 / 4 = 100 Hz
const byte LED_MODE        = 2;     // Red + IR (required for SpO2)
const int  RAW_SAMPLE_RATE = 400;   // Raw SPS
const int  PULSE_WIDTH_US  = 411;   // 18-bit ADC
const int  ADC_RANGE_NA    = 4096;  // Full-scale ADC range

// --- Thresholds & 3-Stage LCD State ---
const uint32_t FINGER_MIN_IR    = 30000;
const uint32_t SAT_MAX_IR       = 250000;
const unsigned long WARMUP_MS   = 4000;  // 4 seconds of "Taking Samples.." before showing readings

enum DisplayState { STATE_NO_FINGER, STATE_TAKING_SAMPLES, STATE_SHOW_RESULTS };
DisplayState currentState = STATE_NO_FINGER;
unsigned long fingerPlacedMs = 0;
unsigned long lastLcdUpdateMs = 0;
unsigned long samplesInSec = 0;
unsigned long measuredFs = 0;

// --- Lightweight 1-Second Window Accumulators for On-Device HR & SpO2 ---
double sumIr = 0.0, sumRed = 0.0;
uint32_t minIr = 0xFFFFFFFF, maxIr = 0;
uint32_t minRed = 0xFFFFFFFF, maxRed = 0;
unsigned long winCount = 0;

float irBaseline = 0.0f;
bool  beatActive = false;
unsigned long lastBeatMs = 0;
float smoothBpm  = 0.0f;
float smoothSpo2 = 0.0f;

void resetAccumulators() {
  sumIr = 0.0;
  sumRed = 0.0;
  minIr = 0xFFFFFFFF;
  maxIr = 0;
  minRed = 0xFFFFFFFF;
  maxRed = 0;
  winCount = 0;
}

void printPaddedLine(uint8_t row, const char* text) {
  lcd.setCursor(0, row);
  char buf[17];
  int i = 0;
  while (i < 16 && text[i] != '\0') {
    buf[i] = text[i];
    i++;
  }
  while (i < 16) {
    buf[i++] = ' ';
  }
  buf[16] = '\0';
  lcd.print(buf);
}

void updateLcd(uint32_t latestIr) {
  char line0[17];
  char line1[17];

  if (currentState == STATE_NO_FINGER) {
    printPaddedLine(0, "PPG Monitor");
    printPaddedLine(1, "Place Finger...");
    return;
  }

  if (currentState == STATE_TAKING_SAMPLES) {
    unsigned long elapsedSec = (millis() - fingerPlacedMs) / 1000;
    snprintf(line0, sizeof(line0), "Taking Samples..");
    snprintf(line1, sizeof(line1), "Hold Still  %lus/4s", elapsedSec + 1);
    printPaddedLine(0, line0);
    printPaddedLine(1, line1);
    return;
  }

  // STATE_SHOW_RESULTS
  if (latestIr > SAT_MAX_IR) {
    printPaddedLine(0, "Signal Saturated");
    printPaddedLine(1, "Press Lighter!");
    return;
  }

  int hrInt   = (smoothBpm >= 35.0f && smoothBpm <= 210.0f) ? (int)(smoothBpm + 0.5f) : 0;
  int spo2Int = (smoothSpo2 >= 70.0f && smoothSpo2 <= 100.0f) ? (int)(smoothSpo2 + 0.5f) : 0;

  if (hrInt > 0) {
    snprintf(line0, sizeof(line0), "HR:%3d BPM   OK", hrInt);
  } else {
    snprintf(line0, sizeof(line0), "HR: -- BPM  ...");
  }

  if (spo2Int > 0) {
    snprintf(line1, sizeof(line1), "SpO2:%3d%% %3luHz", spo2Int, measuredFs);
  } else {
    snprintf(line1, sizeof(line1), "SpO2: --%% %3luHz", measuredFs);
  }

  printPaddedLine(0, line0);
  printPaddedLine(1, line1);
}

void setup() {
  pinMode(STATUS_LED_PIN, OUTPUT);
  digitalWrite(STATUS_LED_PIN, LOW);

  Serial.begin(115200);
  while (!Serial) {
    ;
  }

  Wire.begin();

  // Initialize 16x2 I2C LCD
  lcd.init();
  lcd.backlight();
  printPaddedLine(0, "PPG Monitor");
  printPaddedLine(1, "Starting Sensor");

  // Initialize MAX30102 over Fast-Mode I2C (400 kHz)
  if (!particleSensor.begin(Wire, I2C_SPEED_FAST)) {
    Serial.println(F("# ERROR: MAX30102 not found. Check SDA (A4) and SCL (A5)."));
    printPaddedLine(0, "MAX30102 Error!");
    printPaddedLine(1, "Check A4/A5 Wire");
    while (1) {
      digitalWrite(STATUS_LED_PIN, !digitalRead(STATUS_LED_PIN));
      delay(250);
    }
  }

  particleSensor.setup(
    LED_BRIGHTNESS,
    SAMPLE_AVERAGE,
    LED_MODE,
    RAW_SAMPLE_RATE,
    PULSE_WIDTH_US,
    ADC_RANGE_NA
  );
  particleSensor.clearFIFO();

  Serial.println(F("# device=Arduino_UNO_MAX30102_LCD"));
  Serial.print(F("# nominal_fs_hz="));
  Serial.println(RAW_SAMPLE_RATE / SAMPLE_AVERAGE);
  Serial.println(F("timestamp_us,ir,red"));

  updateLcd(0);
}

void loop() {
  particleSensor.check();

  uint32_t latestIr = 0;
  while (particleSensor.available()) {
    unsigned long ts_us = micros();
    uint32_t ir  = particleSensor.getFIFOIR();
    uint32_t red = particleSensor.getFIFORed();
    latestIr = ir;
    samplesInSec++;

    // Stream raw timestamped CSV to PC for full Python DSP analysis
    Serial.print(ts_us);
    Serial.print(',');
    Serial.print(ir);
    Serial.print(',');
    Serial.println(red);

    if (ir < FINGER_MIN_IR) {
      currentState = STATE_NO_FINGER;
      fingerPlacedMs = 0;
      irBaseline = 0.0f;
      smoothBpm = 0.0f;
      smoothSpo2 = 0.0f;
      beatActive = false;
      digitalWrite(STATUS_LED_PIN, LOW);
      resetAccumulators();
    } else {
      if (currentState == STATE_NO_FINGER) {
        currentState = STATE_TAKING_SAMPLES;
        fingerPlacedMs = millis();
        resetAccumulators();
      } else if (currentState == STATE_TAKING_SAMPLES && (millis() - fingerPlacedMs >= WARMUP_MS)) {
        currentState = STATE_SHOW_RESULTS;
      }

      // Accumulate 1-second min/max/mean for on-device SpO2 ratio-of-ratios
      sumIr  += (double)ir;
      sumRed += (double)red;
      if (ir  < minIr)  minIr  = ir;
      if (ir  > maxIr)  maxIr  = ir;
      if (red < minRed) minRed = red;
      if (red > maxRed) maxRed = red;
      winCount++;

      // Lightweight beat detector for on-device BPM preview & Pin 13 LED blink
      if (ir <= SAT_MAX_IR) {
        if (irBaseline == 0.0f) irBaseline = (float)ir;
        irBaseline = 0.96f * irBaseline + 0.04f * (float)ir;
        float ac = irBaseline - (float)ir;

        if (ac > 250.0f && !beatActive && (millis() - lastBeatMs > 300)) {
          beatActive = true;
          digitalWrite(STATUS_LED_PIN, HIGH);
          unsigned long nowMs = millis();
          if (lastBeatMs > 0) {
            float instBpm = 60000.0f / (float)(nowMs - lastBeatMs);
            if (instBpm >= 35.0f && instBpm <= 210.0f) {
              smoothBpm = (smoothBpm == 0.0f) ? instBpm : (0.75f * smoothBpm + 0.25f * instBpm);
            }
          }
          lastBeatMs = nowMs;
        } else if (ac < 50.0f && beatActive) {
          beatActive = false;
          digitalWrite(STATUS_LED_PIN, LOW);
        }
      }
    }

    particleSensor.nextSample();
  }

  // Update SpO2 estimate and LCD only 1x per second so I2C LCD never interrupts 100 Hz sampling
  if (millis() - lastLcdUpdateMs >= 1000) {
    measuredFs = samplesInSec;
    samplesInSec = 0;
    lastLcdUpdateMs = millis();

    if (winCount >= 25 && maxIr > minIr && maxRed > minRed) {
      double dcIr  = sumIr / (double)winCount;
      double dcRed = sumRed / (double)winCount;
      double acIr  = (double)(maxIr - minIr);
      double acRed = (double)(maxRed - minRed);
      if (dcIr > 0 && dcRed > 0 && acIr > 0) {
        double R = (acRed / dcRed) / (acIr / dcIr);
        // Uncalibrated empirical prototype approximation: SpO2 ~ 110 - 25*R
        float estSpo2 = (float)(110.0 - 25.0 * R);
        if (estSpo2 > 100.0f) estSpo2 = 100.0f;
        if (estSpo2 >= 70.0f && estSpo2 <= 100.0f) {
          smoothSpo2 = (smoothSpo2 == 0.0f) ? estSpo2 : (0.75f * smoothSpo2 + 0.25f * estSpo2);
        }
      }
    }
    resetAccumulators();
    updateLcd(latestIr);
  }
}
