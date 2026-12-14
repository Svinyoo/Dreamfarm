#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>       // ต้องติดตั้ง ArduinoJson เวอร์ชัน 7.x จาก Library Manager
#include <esp_task_wdt.h>      // Hardware Watchdog กันบอร์ดค้าง
#include "secrets.h"           // คัดลอกมาจาก secrets.example.h แล้วกรอกค่าจริง

// ====== ตั้งค่าฮาร์ดแวร์และเวลา (ชุดวาล์วหมุนไฟฟ้า 2 นิ้ว AC 220V + รีเลย์ Optocoupler) ======
constexpr int VALVE_RELAY_PIN = D5;          // ขา D5 -> ขา IN ของโมดูลรีเลย์ 1 ช่อง (AC 250V 10A แบบมี Optocoupler)
constexpr int LED_OPEN_PIN = D6;             // ขา D6 -> ผ่านตัวต้านทาน 220-330 Ω -> LED สีเขียว (ติดเมื่อวาล์วเปิด)
constexpr int LED_CLOSE_PIN = D7;            // ขา D7 -> ผ่านตัวต้านทาน 220-330 Ω -> LED สีแดง (ติดเมื่อวาล์วปิด / กะพริบเมื่อ Wi-Fi หลุด)

constexpr uint32_t POLL_INTERVAL_MS = 10000; // เช็คคำสั่งทุก 10 วินาที (~259,200 ครั้ง/เดือน ไม่เกินโควต้าฟรี Supabase 500k)
constexpr uint32_t MAX_OPEN_MINUTES = 60;    // ปิดวาล์วอัตโนมัติหากเปิดค้างเกิน 60 นาที (กันลืมปิด; ตั้ง 0 หากไม่ต้องการปิดอัตโนมัติ)
constexpr uint32_t HTTP_TIMEOUT_MS = 5000;   // ตัดการเชื่อมต่อ HTTP หากค้างเกิน 5 วินาที
constexpr uint32_t WIFI_RETRY_MS = 5000;     // เว้นระยะต่อ Wi-Fi ใหม่ทุก 5 วินาที
constexpr uint32_t WDT_TIMEOUT_S = 30;       // รีเซ็ตบอร์ดอัตโนมัติถ้าโค้ดค้างเกิน 30 วินาที

// โมดูลรีเลย์รุ่นที่มีจัมเปอร์เลือก High/Low Trigger:
// - หากตั้งจัมเปอร์เป็น High-Level Trigger ให้ใช้ true
// - หากใช้โมดูลรีเลย์ทั่วไปที่เป็น Active LOW (สั่ง LOW = รีเลย์ดูด) ให้แก้เป็น false
constexpr bool RELAY_ACTIVE_HIGH = true;
// ======================================================================================

bool valveOpen = false;
uint32_t valveOpenedAt = 0;
uint32_t lastPoll = 0;
uint32_t lastWifiRetry = 0;
uint32_t lastLedBlink = 0;
bool blinkState = false;
bool pendingAutoCloseReport = false;

void updateStatusLEDs(bool wifiConnected) {
  if (!wifiConnected) {
    // เมื่อ Wi-Fi หลุด: ปิดไฟเขียว และให้ไฟแดงกะพริบเพื่อเตือนหน้างานว่าออฟไลน์
    digitalWrite(LED_OPEN_PIN, LOW);
    if (millis() - lastLedBlink >= 500) {
      lastLedBlink = millis();
      blinkState = !blinkState;
      digitalWrite(LED_CLOSE_PIN, blinkState ? HIGH : LOW);
    }
    return;
  }

  // สถานะปกติ: วาล์วเปิด = เขียวติด/แดงดับ, วาล์วปิด = แดงติด/เขียวดับ
  digitalWrite(LED_OPEN_PIN, valveOpen ? HIGH : LOW);
  digitalWrite(LED_CLOSE_PIN, valveOpen ? LOW : HIGH);
}

void setValve(bool open) {
  valveOpen = open;
  digitalWrite(VALVE_RELAY_PIN, (open == RELAY_ACTIVE_HIGH) ? HIGH : LOW);
  if (open) {
    valveOpenedAt = millis();
  }
  updateStatusLEDs(WiFi.status() == WL_CONNECTED);
}

bool request(const char* method, const String& body, String& response) {
  if (WiFi.status() != WL_CONNECTED) return false;

  WiFiClientSecure client;
  client.setCACert(ROOT_CA);

  HTTPClient http;
  http.setTimeout(HTTP_TIMEOUT_MS);
  if (!http.begin(client, SUPABASE_FUNCTION_URL)) return false;

  http.addHeader("x-device-secret", DEVICE_SECRET);
  http.addHeader("Content-Type", "application/json");

  int code = (strcmp(method, "GET") == 0) ? http.GET() : http.sendRequest(method, body);
  if (code > 0) {
    response = http.getString();
  } else {
    Serial.printf("HTTP error (%s): %s\n", method, http.errorToString(code).c_str());
  }
  http.end();
  return code >= 200 && code < 300;
}

bool reportCommandStatus(long cmdId, bool success) {
  if (cmdId < 0) return true;
  String out;
  String body = "{\"id\":" + String(cmdId) + ",\"status\":\"" + (success ? "done" : "failed") + "\"}";
  return request("PATCH", body, out);
}

bool reportAutoClose() {
  String out;
  return request("PATCH", "{\"auto_close\":true}", out);
}

void setup() {
  // ตั้งสถานะปิดรีเลย์ก่อนกำหนดเป็น OUTPUT เพื่อกันรีเลย์กระตุกตอนเปิดเครื่อง
  digitalWrite(VALVE_RELAY_PIN, RELAY_ACTIVE_HIGH ? LOW : HIGH);
  pinMode(VALVE_RELAY_PIN, OUTPUT);

  pinMode(LED_OPEN_PIN, OUTPUT);
  pinMode(LED_CLOSE_PIN, OUTPUT);
  setValve(false); // เริ่มต้นในสถานะปิดวาล์วเสมอ (Fail-safe)

  Serial.begin(115200);
  delay(200);
  Serial.println("\n[DreamFarm] Starting Nano ESP32 2-inch AC 220V Valve Controller...");

  // เปิดใช้งาน Hardware Watchdog (รองรับ ESP32 Core v3.x)
  esp_task_wdt_config_t wdtConfig = {
    .timeout_ms = WDT_TIMEOUT_S * 1000,
    .idle_core_mask = 0,
    .trigger_panic = true,
  };
  esp_task_wdt_reconfigure(&wdtConfig);
  esp_task_wdt_add(NULL);

  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  Serial.print("Connecting WiFi");
  uint32_t start = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - start < 20000) {
    esp_task_wdt_reset();
    updateStatusLEDs(false);
    delay(250);
    Serial.print('.');
  }
  bool ok = (WiFi.status() == WL_CONNECTED);
  updateStatusLEDs(ok);
  Serial.println(ok ? " connected!" : " offline; will retry in loop.");
}

void loop() {
  esp_task_wdt_reset(); // บอก Watchdog ว่าบอร์ดยังทำงานปกติ

  // 1) Fail-safe: ถ้า Wi-Fi หลุดขณะวาล์วเปิดอยู่ ให้สั่งปิดวาล์วทันที และกะพริบไฟแดงเตือน
  if (WiFi.status() != WL_CONNECTED) {
    if (valveOpen) {
      setValve(false);
      pendingAutoCloseReport = true;
      Serial.println("[FAIL-SAFE] WiFi lost! Valve closed automatically.");
    }
    updateStatusLEDs(false);
    if (millis() - lastWifiRetry >= WIFI_RETRY_MS) {
      lastWifiRetry = millis();
      Serial.println("Reconnecting WiFi...");
      WiFi.reconnect();
    }
    delay(50);
    return;
  }

  updateStatusLEDs(true);

  // 2) แจ้งเซิร์ฟเวอร์หากมีการปิดวาล์วอัตโนมัติตอน Wi-Fi หลุด
  if (pendingAutoCloseReport) {
    if (reportAutoClose()) {
      Serial.println("Reported auto-close to Supabase.");
      pendingAutoCloseReport = false;
    }
  }

  // 3) Safety cap: ปิดวาล์วอัตโนมัติหากเปิดค้างเกิน MAX_OPEN_MINUTES (กันลืมปิด)
  if (valveOpen && MAX_OPEN_MINUTES > 0 && (millis() - valveOpenedAt >= MAX_OPEN_MINUTES * 60000UL)) {
    setValve(false);
    Serial.printf("[SAFETY] Valve open > %lu min; auto-closed.\n", (unsigned long)MAX_OPEN_MINUTES);
    if (!reportAutoClose()) {
      pendingAutoCloseReport = true;
    }
  }

  // 4) เช็คคำสั่งเปิด-ปิดวาล์วจาก Supabase ทุก POLL_INTERVAL_MS (เช็คตลอดทั้งตอนวาล์วเปิดและปิด)
  if (millis() - lastPoll >= POLL_INTERVAL_MS) {
    lastPoll = millis();
    String response;
    if (request("GET", "", response)) {
      JsonDocument doc;
      if (deserializeJson(doc, response) == DeserializationError::Ok && !doc["command"].isNull()) {
        long id = doc["command"]["id"] | 0;
        const char* action = doc["command"]["action"] | "";
        if (id > 0 && strcmp(action, "open") == 0) {
          setValve(true);
          Serial.printf("Command #%ld -> OPEN valve (Green LED ON)\n", id);
          reportCommandStatus(id, true);
        } else if (id > 0 && strcmp(action, "close") == 0) {
          setValve(false);
          Serial.printf("Command #%ld -> CLOSE valve (Red LED ON)\n", id);
          reportCommandStatus(id, true);
        }
      }
    } else {
      Serial.println("Poll failed (check WiFi / TLS ROOT_CA / DEVICE_SECRET)");
    }
  }

  delay(20);
}
