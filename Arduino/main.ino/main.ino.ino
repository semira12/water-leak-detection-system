#include <WiFi.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>
#include <Preferences.h>

// --- 1. Wi-Fi & Backend Configuration ---
const char* WIFI_SSID     = "BIBLE";
const char* WIFI_PASS     = "j123456i";
const char* TELEMETRY_URL = "http://192.168.224.176:8000/api/telemetry"; // Replace with laptop IP
const char* DEVICE_ID     = "esp32_meter_01";

// --- 2. Pin Assignments (Match with ECE Wiring) ---
const int PIN_FLOW       = 27;  // YF-S201 signal pin (use voltage divider if sensor outputs 5V!)
const int PIN_RELAY      = 26;  // Relay IN pin for 12V Solenoid Valve
const int PIN_BUZZER     = 25;  // Active buzzer
const int PIN_LED_NORMAL = 14;  // LED 1 (Green): Normal / Wi-Fi OK
const int PIN_LED_ALERT  = 13;  // LED 2 (Red): Warning / Leak Confirmed
const int PIN_RESET_BTN  = 33;  // Optional push-button to manually reset latch

// --- 3. Calibration & Thresholds (Aligned with main.py) ---
const float K_FACTOR               = 450.0f;  // Pulses per liter (tune during calibration)
const unsigned long BURST_MS       = 5000;    // 5 seconds above 12.0 L/min -> Leak
const unsigned long LOW_FLOW_MS    = 60000;   // 60s demo window (main.py uses 180s)

// Set true if your relay module turns ON when given LOW (most 5V optocoupler relays)
const bool RELAY_ACTIVE_LOW = true;

Preferences prefs;
portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;

volatile uint32_t pulseCount = 0;
float flowRateLpm  = 0.0f;
float totalVolumeL = 0.0f;

bool leakLatched = false;
bool valveClosed = false;
String leakStatus = "NORMAL";

unsigned long lastCalcMs      = 0;
unsigned long lastTxMs        = 0;
unsigned long lastWifiAttemptMs = 0;
const unsigned long WIFI_RETRY_MS = 15000;
unsigned long burstStartMs    = 0;
unsigned long lowFlowStartMs  = 0;

void IRAM_ATTR onFlowPulse() {
  portENTER_CRITICAL_ISR(&mux);
  pulseCount++;
  portEXIT_CRITICAL_ISR(&mux);
}

void applyValveState(bool closeValve) {
  valveClosed = closeValve;
  bool relayEnergize = valveClosed; // Change logic here if using Normally Open vs Closed valve
  if (RELAY_ACTIVE_LOW) {
    digitalWrite(PIN_RELAY, relayEnergize ? LOW : HIGH);
  } else {
    digitalWrite(PIN_RELAY, relayEnergize ? HIGH : LOW);
  }
}

void updateIndicators(unsigned long now) {
  if (leakLatched || leakStatus == "LEAK_CONFIRMED") {
    digitalWrite(PIN_LED_NORMAL, LOW);
    digitalWrite(PIN_LED_ALERT, HIGH);
    digitalWrite(PIN_BUZZER, HIGH);
  } else if (leakStatus == "WARNING") {
    bool blink = (now / 500) % 2;
    digitalWrite(PIN_LED_NORMAL, LOW);
    digitalWrite(PIN_LED_ALERT, blink);
    digitalWrite(PIN_BUZZER, blink);
  } else {
    bool wifiOk = (WiFi.status() == WL_CONNECTED);
    digitalWrite(PIN_LED_NORMAL, wifiOk ? HIGH : ((now / 1000) % 2));
    digitalWrite(PIN_LED_ALERT, LOW);
    digitalWrite(PIN_BUZZER, LOW);
  }
}

void connectWifiNonBlocking() {
  if (WiFi.status() == WL_CONNECTED) return;

  unsigned long now = millis();
  if (lastWifiAttemptMs != 0 && (now - lastWifiAttemptMs < WIFI_RETRY_MS)) {
    return;
  }

  wl_status_t status = WiFi.status();
  if (status == WL_IDLE_STATUS) {
    return;
  }

  lastWifiAttemptMs = now;
  Serial.println("[WiFi] Reconnecting...");
  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
}

void syncLeakStatusFromServer(const String& serverStatus) {
  if (serverStatus == "LEAK_CONFIRMED") {
    leakStatus = "LEAK_CONFIRMED";
    leakLatched = true;
  } else if (serverStatus == "WARNING") {
    if (!leakLatched) {
      leakStatus = "WARNING";
    }
  } else if (serverStatus == "NORMAL" || serverStatus == "OK" || serverStatus == "CLEARED") {
    leakStatus = "NORMAL";
    leakLatched = false;
  }
}

void sendTelemetry() {
  if (WiFi.status() != WL_CONNECTED) {
    Serial.println("[HTTP] Skipped (Wi-Fi offline)");
    return;
  }

  JsonDocument req;
  req["device_id"]           = DEVICE_ID;
  req["flow_rate_lpm"]       = serialized(String(flowRateLpm, 2));
  req["total_volume_liters"] = serialized(String(totalVolumeL, 2));
  req["valve_state"]         = valveClosed ? "CLOSED" : "OPEN";
  req["leak_status"]         = leakStatus;

  String body;
  serializeJson(req, body);

  HTTPClient http;
  http.setTimeout(1500);
  http.begin(TELEMETRY_URL);
  http.addHeader("Content-Type", "application/json");

  int code = http.POST(body);
  if (code > 0) {
    String resp = http.getString();
    Serial.printf("[HTTP %d] %s\n", code, resp.c_str());

    JsonDocument res;
    if (!deserializeJson(res, resp)) {
      const char* serverLeak = res["leak_status"] | (res["status"] | "");
      if (serverLeak[0] != '\0') {
        syncLeakStatusFromServer(String(serverLeak));
      }

      const char* cmd = res["command_valve"] | "OPEN";
      if (strcmp(cmd, "CLOSE") == 0 && !valveClosed) {
        applyValveState(true);
        Serial.println("[VALVE] Closed by dashboard command");
      } else if (strcmp(cmd, "OPEN") == 0 && valveClosed && strcmp(serverLeak, "LEAK_CONFIRMED") != 0) {
        // Remote dashboard override clears latch and reopens valve
        leakLatched = false;
        leakStatus = "NORMAL";
        burstStartMs = 0;
        lowFlowStartMs = 0;
        applyValveState(false);
        Serial.println("[VALVE] Reopened & latch cleared by dashboard");
      }
    }
  } else {
    Serial.printf("[HTTP ERROR] %s\n", http.errorToString(code).c_str());
  }
  http.end();
}

void setup() {
  Serial.begin(115200);
  pinMode(PIN_FLOW, INPUT_PULLUP);
  pinMode(PIN_RELAY, OUTPUT);
  pinMode(PIN_BUZZER, OUTPUT);
  pinMode(PIN_LED_NORMAL, OUTPUT);
  pinMode(PIN_LED_ALERT, OUTPUT);
  pinMode(PIN_RESET_BTN, INPUT_PULLUP);

  applyValveState(false);
  attachInterrupt(digitalPinToInterrupt(PIN_FLOW), onFlowPulse, RISING);

  prefs.begin("meter", false);
  totalVolumeL = prefs.getFloat("vol", 0.0f);

  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  Serial.println("[BOOT] Smart Water Meter initialized (LED + Buzzer + Solenoid mode)");
  lastWifiAttemptMs = millis();
}

void loop() {
  unsigned long now = millis();
  connectWifiNonBlocking();

  // Manual hardware reset button
  if (digitalRead(PIN_RESET_BTN) == LOW) {
    leakLatched = false;
    leakStatus = "NORMAL";
    burstStartMs = 0;
    lowFlowStartMs = 0;
    applyValveState(false);
    Serial.println("[RESET] Manual button reset triggered");
    delay(250); // simple debounce
  }

  // 1-second flow calculation & leak state machine
  if (now - lastCalcMs >= 1000) {
    float dtSec = (now - lastCalcMs) / 1000.0f;
    lastCalcMs = now;

    uint32_t pulses = 0;
    portENTER_CRITICAL(&mux);
    pulses = pulseCount;
    pulseCount = 0;
    portEXIT_CRITICAL(&mux);

    float liters = pulses / K_FACTOR;
    flowRateLpm = (liters / dtSec) * 60.0f;
    totalVolumeL += liters;
    if (pulses > 0) {
      prefs.putFloat("vol", totalVolumeL); // Write only when water moves to save flash
    }

    // Rule B: Burst Spike (> 12.0 L/min for > 5s)
    if (flowRateLpm > 12.0f) {
      if (burstStartMs == 0) burstStartMs = now;
      if (now - burstStartMs >= BURST_MS) {
        leakLatched = true;
        leakStatus = "LEAK_CONFIRMED";
        applyValveState(true);
      }
    } else {
      burstStartMs = 0;
    }

    // Rule A: Continuous Low Flow (0.15 - 1.50 L/min)
    if (!leakLatched) {
      if (flowRateLpm >= 0.15f && flowRateLpm <= 1.50f) {
        if (lowFlowStartMs == 0) lowFlowStartMs = now;
        leakStatus = (now - lowFlowStartMs >= LOW_FLOW_MS) ? "WARNING" : "NORMAL";
      } else {
        lowFlowStartMs = 0;
        leakStatus = "NORMAL";
      }
    }

    Serial.printf("Flow: %.2f L/m | Total: %.2f L | Status: %s | Valve: %s\n",
                  flowRateLpm, totalVolumeL, leakStatus.c_str(), valveClosed ? "CLOSED" : "OPEN");
  }

  updateIndicators(now);

  // Adaptive telemetry: 2s when flowing, 10s when idle
  unsigned long txInterval = (flowRateLpm > 0.05f) ? 2000 : 10000;
  if (now - lastTxMs >= txInterval) {
    lastTxMs = now;
    sendTelemetry();
  }
}