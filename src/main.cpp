/*
 * IoT Kolam Bioflok - ESP32-S3
 * ------------------------------------------------------------
 * Sensor  : pH (GPIO4), Turbidity (GPIO5), TDS (GPIO6),
 *           Suhu DS18B20 (GPIO7), Ultrasonik TRIG/ECHO (GPIO16/17)
 * Tampilan: LCD karakter I2C (SDA GPIO13, SCL GPIO14), 3 baris
 *
 * Dashboard web: http://bioflok.local atau http://<IP> (WiFi diatur via portal
 *   "Bioflok-Setup" di HP saat pertama kali menyala).
 * Kalibrasi lewat Serial Monitor 115200 (ketik "help").
 * Nilai kalibrasi disimpan di flash (Preferences), tidak hilang saat mati.
 */
#include <Arduino.h>
#include <Wire.h>
#include <LiquidCrystal_I2C.h>
#include <OneWire.h>
#include <DallasTemperature.h>
#include <Preferences.h>
#include "esp32-hal-matrix.h"
#include <WiFi.h>
#include <WebServer.h>
#include <ESPmDNS.h>
#include <WiFiManager.h>
#include "dashboard.h"

#define FW_VERSION "1.2.1"

// ===================== PIN =====================
#define PIN_PH        4
#define PIN_TURBIDITY 5
#define PIN_TDS       6
#define PIN_DS18B20   7
#define PIN_US_TRIG   16
#define PIN_US_ECHO   17
#define PIN_I2C_SDA   13
#define PIN_I2C_SCL   14

// ===================== LCD =====================
#define LCD_COLS 20          // ganti 16 bila LCD Anda 16 kolom
#define LCD_ROWS 3           // jumlah baris yang dipakai
#define LCD_PAGE_MS 3000     // lama tiap halaman tampil

// ============ PEMBAGI TEGANGAN (opsional) ============
// Bila output sensor 5V diturunkan dengan pembagi tegangan,
// isi rasio = (R1+R2)/R2. Contoh R1=10k, R2=20k -> 1.5
// Tanpa pembagi (sensor diberi daya 3.3V) -> 1.0
#define DIV_PH        1.5f
#define DIV_TURBIDITY 1.5f
#define DIV_TDS       1.0f

// ===================== INTERVAL =====================
#define READ_INTERVAL_MS 1000

// ===================== OBJEK =====================
LiquidCrystal_I2C *lcd = nullptr;
uint8_t lcdAddr = 0;
OneWire oneWire(PIN_DS18B20);
DallasTemperature ds18b20(&oneWire);
Preferences prefs;
WiFiManager wm;
WebServer server(80);
bool mdnsOn = false;
bool webOn = false;

#define AP_NAME   "Bioflok-Setup"
#define HOSTNAME  "bioflok"

// ===================== RIWAYAT (untuk grafik) =====================
#define HIST_N        120     // 120 sampel x 5 detik = 10 menit
#define HIST_EVERY_MS 5000
struct Sample { float ph, suhu, tds, ec, ntu, jarak, air; };
Sample hist[HIST_N];
int histCount = 0, histHead = 0;

// ===================== KALIBRASI =====================
struct Calib {
  float phV7;        // tegangan sensor pada larutan pH 7
  float phV4;        // tegangan sensor pada larutan pH 4
  float turbScale;   // faktor skala tegangan turbidity (air jernih -> 4.2V)
  float tdsK;        // faktor K TDS
  float tankCm;      // jarak sensor ultrasonik ke dasar kolam (cm)
} cal;

void loadCalib() {
  prefs.begin("bioflok", true);
  cal.phV7      = prefs.getFloat("phV7", 2.50f);
  cal.phV4      = prefs.getFloat("phV4", 3.04f);
  cal.turbScale = prefs.getFloat("turbS", 1.0f);
  cal.tdsK      = prefs.getFloat("tdsK", 1.0f);
  cal.tankCm    = prefs.getFloat("tank", 100.0f);
  prefs.end();
}

void saveCalib() {
  prefs.begin("bioflok", false);
  prefs.putFloat("phV7", cal.phV7);
  prefs.putFloat("phV4", cal.phV4);
  prefs.putFloat("turbS", cal.turbScale);
  prefs.putFloat("tdsK", cal.tdsK);
  prefs.putFloat("tank", cal.tankCm);
  prefs.end();
}

// ===================== DATA =====================
struct Data {
  float phV, ph;
  float turbV, ntu;
  float tdsV, tds, ec;
  float tempC;       // NAN bila sensor tidak terbaca
  float distCm;      // NAN bila tidak ada pantulan
  float levelCm;     // tinggi air = tankCm - distCm
} d;

// ===================== LOG KE 2 PORT =====================
// ESP32-S3 punya port USB native (Serial) dan UART (Serial0 / CH340).
// Semua log dikirim ke keduanya supaya terbaca dari port mana pun.
void logp(const char *fmt, ...) {
  char buf[256];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(buf, sizeof(buf), fmt, ap);
  va_end(ap);
  Serial.print(buf);
#if ARDUINO_USB_CDC_ON_BOOT
  Serial0.print(buf);
#endif
}

// ===================== ADC =====================
// Baca tegangan (volt) di pin dengan median + rata-rata agar stabil
float readVolt(uint8_t pin, float divider) {
  const int N = 21;
  uint32_t s[N];
  for (int i = 0; i < N; i++) {
    s[i] = analogReadMilliVolts(pin);
    delayMicroseconds(800);
  }
  // insertion sort
  for (int i = 1; i < N; i++) {
    uint32_t k = s[i]; int j = i - 1;
    while (j >= 0 && s[j] > k) { s[j + 1] = s[j]; j--; }
    s[j + 1] = k;
  }
  // rata-rata bagian tengah (buang 5 terendah & 5 tertinggi)
  uint32_t sum = 0;
  for (int i = 5; i < N - 5; i++) sum += s[i];
  float mv = (float)sum / (N - 10);
  return mv / 1000.0f * divider;
}

// ===================== SENSOR =====================
float calcPH(float v) {
  float span = cal.phV7 - cal.phV4;
  if (fabsf(span) < 0.01f) return NAN;
  float ph = 7.0f + (v - cal.phV7) * 3.0f / span;
  return constrain(ph, 0.0f, 14.0f);
}

// Rumus DFRobot SEN0189 (berlaku 2.5V - 4.2V pada skala 5V)
float calcNTU(float v) {
  float vn = v * cal.turbScale;
  if (vn >= 4.2f) return 0.0f;
  if (vn < 2.5f) return 3000.0f;
  float ntu = -1120.4f * vn * vn + 5742.3f * vn - 4352.9f;
  return constrain(ntu, 0.0f, 3000.0f);
}

// Rumus DFRobot Gravity TDS dengan kompensasi suhu
float calcTDSraw(float v, float tempC) {
  float t = isnan(tempC) ? 25.0f : tempC;
  float vc = v / (1.0f + 0.02f * (t - 25.0f));
  float tds = (133.42f * vc * vc * vc - 255.86f * vc * vc + 857.39f * vc) * 0.5f;
  return tds < 0 ? 0 : tds;
}

// ---------- Ultrasonik: auto-deteksi mode pulsa (TRIG/ECHO) atau UART ----------
// Mode pulsa : HC-SR04, JSN-SR04T/AJ-SR04M mode 1
// Mode UART  : A02YYUW, JSN-SR04T/AJ-SR04M mode serial (frame 0xFF H L SUM, 9600 bps)
//              kabel: TX sensor -> GPIO17, RX sensor -> GPIO16
enum UsMode { US_NONE, US_PULSE, US_PULSE_SWAP, US_UART };
UsMode usMode = US_NONE;
uint8_t usTrig = PIN_US_TRIG, usEcho = PIN_US_ECHO;
unsigned long usLastDetect = 0;
bool uartOn = false;

void uartOff() {
  if (!uartOn) return;
  Serial1.end();
  // lepas GPIO dari jalur UART (core 2.x tidak melakukannya otomatis)
  pinMatrixOutDetach(PIN_US_TRIG, false, false);
  pinMatrixOutDetach(PIN_US_ECHO, false, false);
  uartOn = false;
}

const char *usModeName() {
  switch (usMode) {
    case US_PULSE: return "pulsa TRIG16/ECHO17";
    case US_PULSE_SWAP: return "pulsa (tertukar) TRIG17/ECHO16";
    case US_UART: return "UART 9600 (RX17/TX16)";
    default: return "tidak terdeteksi";
  }
}

unsigned long pulseOnce(uint8_t trig, uint8_t echo) {
  digitalWrite(trig, LOW);
  delayMicroseconds(5);
  digitalWrite(trig, HIGH);
  delayMicroseconds(20);             // JSN-SR04T butuh pulsa > 10us
  digitalWrite(trig, LOW);
  return pulseIn(echo, HIGH, 35000UL); // maks ~6 m
}

void usPinsPulse(uint8_t trig, uint8_t echo) {
  uartOff();
  pinMode(echo, INPUT);
  pinMode(trig, OUTPUT);
  digitalWrite(trig, LOW);
  usTrig = trig; usEcho = echo;
}

// baca 1 frame UART (0xFF H L SUM), kembalikan mm atau -1
int uartReadMm(uint32_t waitMs) {
  while (Serial1.available()) Serial1.read();     // buang data lama
  Serial1.write(0x55);                             // memicu sensor mode "trigger UART"
  uint8_t b[4]; int idx = 0;
  unsigned long t0 = millis();
  while (millis() - t0 < waitMs) {
    if (!Serial1.available()) { delay(1); continue; }
    uint8_t c = Serial1.read();
    if (idx == 0 && c != 0xFF) continue;
    b[idx++] = c;
    if (idx == 4) {
      if (((b[0] + b[1] + b[2]) & 0xFF) == b[3]) return b[1] * 256 + b[2];
      idx = 0;
    }
  }
  return -1;
}

bool tryPulse(uint8_t trig, uint8_t echo, bool verbose) {
  usPinsPulse(trig, echo);
  delay(5);
  if (verbose) logp("  ECHO (GPIO%d) saat diam: %s\n", echo, digitalRead(echo) ? "HIGH" : "LOW");
  if (verbose) {
    // tes apakah kabel TRIG ditarik HIGH dari luar (pull-up sensor / tersambung 5V)
    pinMode(trig, INPUT);
    delay(2);
    int lv = digitalRead(trig);
    pinMode(trig, OUTPUT);
    digitalWrite(trig, LOW);
    logp("  TRIG (GPIO%d) dilepas: %s\n", trig, lv ? "HIGH (ada pull-up/tegangan dari sensor -> kabel terhubung)" : "LOW (tidak ada tegangan dari sensor -> cek kabel TRIG)");
  }
  int ok = 0;
  for (int i = 0; i < 3; i++) {
    unsigned long us = pulseOnce(trig, echo);
    if (verbose) logp("  pulsa %d: %lu us %s\n", i + 1, us, us ? "" : "(tidak ada ECHO)");
    if (us) ok++;
    delay(70);
  }
  return ok > 0;
}

bool tryUart(bool verbose) {
  Serial1.begin(9600, SERIAL_8N1, PIN_US_ECHO, PIN_US_TRIG);  // RX=17, TX=16
  uartOn = true;
  delay(50);
  int got = 0;
  for (int i = 0; i < 3; i++) {
    int mm = uartReadMm(250);
    if (verbose) logp("  UART %d: %s\n", i + 1, mm < 0 ? "tidak ada frame" : String(mm).c_str());
    if (mm >= 0) got++;
  }
  if (!got) uartOff();
  return got > 0;
}

void detectUltrasonic(bool verbose) {
  usLastDetect = millis();
  if (verbose) logp("Tes mode pulsa TRIG=16 ECHO=17:\n");
  if (tryPulse(PIN_US_TRIG, PIN_US_ECHO, verbose)) { usMode = US_PULSE; goto done; }
  if (verbose) logp("Tes mode UART 9600 (TX sensor->17, RX sensor->16):\n");
  if (tryUart(verbose)) { usMode = US_UART; goto done; }
  if (verbose) logp("Tes pin tertukar TRIG=17 ECHO=16:\n");
  if (tryPulse(PIN_US_ECHO, PIN_US_TRIG, verbose)) { usMode = US_PULSE_SWAP; goto done; }
  usPinsPulse(PIN_US_TRIG, PIN_US_ECHO);
  usMode = US_NONE;
done:
  logp("Ultrasonik: %s\n", usModeName());
  if (verbose && usMode == US_NONE) {
    logp("  -> Tidak ada respons. Cek: VCC 5V, GND bersama, pembagi ECHO (10k ke ECHO, 20k ke GND),\n");
    logp("     arahkan ke benda >50 cm. Ukur VCC sensor dengan multimeter.\n");
  }
}

float readDistanceCm() {
  if (usMode == US_NONE) {
    if (millis() - usLastDetect > 30000) detectUltrasonic(false);  // coba lagi tiap 30 dtk
    if (usMode == US_NONE) return NAN;
  }
  float r[3];
  int n = 0;
  for (int i = 0; i < 3; i++) {
    if (usMode == US_UART) {
      int mm = uartReadMm(150);
      if (mm > 0) r[n++] = mm / 10.0f;
    } else {
      unsigned long us = pulseOnce(usTrig, usEcho);
      if (us) r[n++] = us * 0.0343f / 2.0f;
      delay(60);                       // JSN-SR04T butuh jeda antar ukur
    }
  }
  if (n == 0) return NAN;
  for (int i = 1; i < n; i++) {
    float k = r[i]; int j = i - 1;
    while (j >= 0 && r[j] > k) { r[j + 1] = r[j]; j--; }
    r[j + 1] = k;
  }
  return r[n / 2];
}

bool tempRequested = false;

void readSensors() {
  // Suhu: hasil konversi dari permintaan sebelumnya (non-blocking)
  if (tempRequested) {
    float t = ds18b20.getTempCByIndex(0);
    d.tempC = (t == DEVICE_DISCONNECTED_C || t < -40 || t > 100) ? NAN : t;
  }
  ds18b20.requestTemperatures();
  tempRequested = true;

  d.phV   = readVolt(PIN_PH, DIV_PH);
  d.ph    = calcPH(d.phV);

  d.turbV = readVolt(PIN_TURBIDITY, DIV_TURBIDITY);
  d.ntu   = calcNTU(d.turbV);

  d.tdsV  = readVolt(PIN_TDS, DIV_TDS);
  d.tds   = calcTDSraw(d.tdsV, d.tempC) * cal.tdsK;
  d.ec    = d.tds * 2.0f;   // uS/cm (faktor 0.5)

  d.distCm  = readDistanceCm();
  d.levelCm = isnan(d.distCm) ? NAN : max(0.0f, cal.tankCm - d.distCm);
}

// ===================== RIWAYAT & WEB =====================
void pushHistory() {
  hist[histHead] = {d.ph, d.tempC, d.tds, d.ec, d.ntu, d.distCm, d.levelCm};
  histHead = (histHead + 1) % HIST_N;
  if (histCount < HIST_N) histCount++;
}

// angka JSON ke String, "null" bila NAN
String js(float v, int dec) { return isnan(v) ? String("null") : String(v, dec); }

// ===================== WEB =====================
void handleData() {
  String o = "{";
  o += "\"ph\":" + js(d.ph, 2);
  o += ",\"suhu\":" + js(d.tempC, 2);
  o += ",\"tds\":" + js(d.tds, 0);
  o += ",\"ec\":" + js(d.ec, 0);
  o += ",\"ntu\":" + js(d.ntu, 0);
  o += ",\"jarak\":" + js(d.distCm, 1);
  o += ",\"air\":" + js(d.levelCm, 1);
  o += ",\"v_ph\":" + js(d.phV, 3);
  o += ",\"v_turb\":" + js(d.turbV, 3);
  o += ",\"v_tds\":" + js(d.tdsV, 3);
  o += ",\"uptime\":" + String(millis() / 1000);
  o += ",\"ip\":\"" + WiFi.localIP().toString() + "\"";
  o += ",\"fw\":\"" FW_VERSION "\"}";
  server.sendHeader("Access-Control-Allow-Origin", "*");
  server.send(200, "application/json", o);
}

void handleHistory() {
  const char *keys[] = {"ph", "suhu", "tds", "ec", "ntu", "jarak", "air"};
  const int decs[] = {2, 2, 0, 0, 0, 1, 1};
  String o;
  o.reserve(histCount * 7 * 7 + 100);
  o = "{";
  for (int k = 0; k < 7; k++) {
    if (k) o += ",";
    o += "\""; o += keys[k]; o += "\":[";
    for (int i = 0; i < histCount; i++) {
      const Sample &s = hist[(histHead - histCount + i + HIST_N) % HIST_N];
      float v = k == 0 ? s.ph : k == 1 ? s.suhu : k == 2 ? s.tds : k == 3 ? s.ec
              : k == 4 ? s.ntu : k == 5 ? s.jarak : s.air;
      if (i) o += ",";
      o += js(v, decs[k]);
    }
    o += "]";
  }
  o += "}";
  server.sendHeader("Access-Control-Allow-Origin", "*");
  server.send(200, "application/json", o);
}

void startWeb() {
  if (webOn) return;
  webOn = true;
  server.on("/", []() { server.send_P(200, "text/html", DASHBOARD_HTML); });
  server.on("/api/data", handleData);
  server.on("/api/history", handleHistory);
  server.onNotFound([]() { server.send(404, "text/plain", "Not found"); });
  server.begin();
  mdnsOn = MDNS.begin(HOSTNAME);
  if (mdnsOn) MDNS.addService("http", "tcp", 80);
  logp("Dashboard: http://%s/  atau  http://" HOSTNAME ".local/\n",
       WiFi.localIP().toString().c_str());
}

// ===================== LCD =====================
uint8_t findLcdAddr() {
  const uint8_t cand[] = {0x27, 0x3F, 0x20, 0x21, 0x22, 0x23, 0x24, 0x25, 0x26,
                          0x38, 0x39, 0x3A, 0x3B, 0x3C, 0x3D, 0x3E};
  for (uint8_t a : cand) {
    Wire.beginTransmission(a);
    if (Wire.endTransmission() == 0) return a;
  }
  return 0;
}

void lcdLine(uint8_t row, const char *text) {
  if (!lcd || row >= LCD_ROWS) return;
  char buf[LCD_COLS + 1];
  snprintf(buf, sizeof(buf), "%-*s", LCD_COLS, text);   // padding spasi -> tanpa flicker
  lcd->setCursor(0, row);
  lcd->print(buf);
}

// format angka, "--" bila NAN
const char *fmtNum(char *out, size_t len, float v, int dec) {
  if (isnan(v)) snprintf(out, len, "--");
  else snprintf(out, len, "%.*f", dec, v);
  return out;
}

// angka untuk JSON, "null" bila NAN
const char *jnum(char *out, float v, int dec) {
  if (isnan(v)) snprintf(out, 12, "null");
  else snprintf(out, 12, "%.*f", dec, v);
  return out;
}

uint8_t page = 0;
const uint8_t PAGE_COUNT = 3;

void drawLcd() {
  char a[12], line[LCD_COLS + 8];
  if (page == 0) {
    snprintf(line, sizeof(line), "pH   : %s", fmtNum(a, sizeof(a), d.ph, 2));
    lcdLine(0, line);
    snprintf(line, sizeof(line), "Suhu : %s C", fmtNum(a, sizeof(a), d.tempC, 1));
    lcdLine(1, line);
    snprintf(line, sizeof(line), "TDS  : %s ppm", fmtNum(a, sizeof(a), d.tds, 0));
    lcdLine(2, line);
  } else if (page == 1) {
    snprintf(line, sizeof(line), "Keruh: %s NTU", fmtNum(a, sizeof(a), d.ntu, 0));
    lcdLine(0, line);
    snprintf(line, sizeof(line), "Air  : %s cm", fmtNum(a, sizeof(a), d.levelCm, 1));
    lcdLine(1, line);
    snprintf(line, sizeof(line), "Jarak: %s cm", fmtNum(a, sizeof(a), d.distCm, 1));
    lcdLine(2, line);
  } else {
    if (WiFi.status() == WL_CONNECTED) {
      lcdLine(0, "Dashboard WiFi:");
      snprintf(line, sizeof(line), "%s", WiFi.localIP().toString().c_str());
      lcdLine(1, line);
      lcdLine(2, HOSTNAME ".local");
    } else {
      lcdLine(0, "WiFi belum terhubung");
      lcdLine(1, "Setup via HP ke WiFi");
      lcdLine(2, AP_NAME);
    }
  }
}

// ===================== SERIAL COMMAND =====================
void printHelp() {
  logp("\n=== Perintah kalibrasi (ketik lalu Enter) ===\n");
  logp("ph7          : celup probe di buffer pH 7, lalu ketik ph7\n");
  logp("ph4          : celup probe di buffer pH 4, lalu ketik ph4\n");
  logp("ph <nilai>   : kalibrasi 1 titik, mis. 'ph 7.3' sesuai pH meter/lakmus\n");
  logp("turb         : celup sensor turbidity di air jernih\n");
  logp("tds <ppm>    : celup probe TDS di larutan standar, mis. tds 707\n");
  logp("tinggi <cm>  : jarak sensor ultrasonik ke dasar kolam, mis. tinggi 120\n");
  logp("info         : tampilkan nilai kalibrasi\n");
  logp("ustes        : diagnosa sensor ultrasonik (pulsa/UART/pin tertukar)\n");
  logp("wifi         : status WiFi & alamat dashboard\n");
  logp("wifireset    : hapus WiFi tersimpan, buka portal " AP_NAME "\n");
  logp("reset        : kembalikan kalibrasi ke default\n");
  logp("help         : tampilkan bantuan ini\n\n");
}

void printCalib() {
  logp("Kalibrasi: phV7=%.3fV phV4=%.3fV turbScale=%.3f tdsK=%.3f tinggiKolam=%.1fcm\n",
       cal.phV7, cal.phV4, cal.turbScale, cal.tdsK, cal.tankCm);
}

void handleCommand(String cmd) {
  cmd.trim();
  cmd.toLowerCase();
  if (cmd.length() == 0) return;

  if (cmd == "ph7") {
    // geser offset, kemiringan (selisih pH7-pH4) dipertahankan
    float span = cal.phV4 - cal.phV7;
    cal.phV7 = readVolt(PIN_PH, DIV_PH);
    cal.phV4 = cal.phV7 + span;
    saveCalib();
    logp("OK pH7 = %.3f V (lanjutkan 'ph4' bila punya buffer pH 4)\n", cal.phV7);
  } else if (cmd == "ph4") {
    float v = readVolt(PIN_PH, DIV_PH);
    if (fabsf(v - cal.phV7) < 0.1f) {
      logp("Gagal: tegangan pH4 (%.3f V) hampir sama dengan pH7 (%.3f V). Probe sudah di buffer pH 4?\n", v, cal.phV7);
    } else {
      cal.phV4 = v;
      saveCalib();
      logp("OK pH4 = %.3f V, kemiringan %.3f V/pH\n", cal.phV4, (cal.phV4 - cal.phV7) / 3.0f);
    }
  } else if (cmd.startsWith("ph ")) {
    // kalibrasi 1 titik: "ph 7.2" = air yang dicelup saat ini ber-pH 7.2 (dari pH meter/lakmus)
    float x = cmd.substring(3).toFloat();
    if (x < 1 || x > 13) {
      logp("Gagal: contoh 'ph 7.2'\n");
    } else {
      float v = readVolt(PIN_PH, DIV_PH);
      float span = cal.phV4 - cal.phV7;
      cal.phV7 = v + (x - 7.0f) * span / 3.0f;
      cal.phV4 = cal.phV7 + span;
      saveCalib();
      logp("OK: %.3f V = pH %.2f (pH7 = %.3f V)\n", v, x, cal.phV7);
    }
  } else if (cmd == "turb") {
    float v = readVolt(PIN_TURBIDITY, DIV_TURBIDITY);
    if (v > 0.2f) {
      cal.turbScale = 4.2f / v;
      saveCalib();
      logp("OK air jernih = %.3f V, turbScale = %.3f\n", v, cal.turbScale);
    } else logp("Gagal: tegangan turbidity terlalu kecil (%.3f V)\n", v);
  } else if (cmd.startsWith("tds")) {
    float ppm = cmd.substring(3).toFloat();
    float raw = calcTDSraw(readVolt(PIN_TDS, DIV_TDS), d.tempC);
    if (ppm > 0 && raw > 1) {
      cal.tdsK = ppm / raw;
      saveCalib();
      logp("OK tdsK = %.3f\n", cal.tdsK);
    } else logp("Gagal: contoh 'tds 707', pastikan probe di larutan\n");
  } else if (cmd.startsWith("tinggi")) {
    float cm = cmd.substring(6).toFloat();
    if (cm > 0) {
      cal.tankCm = cm;
      saveCalib();
      logp("OK tinggi kolam = %.1f cm\n", cal.tankCm);
    } else logp("Gagal: contoh 'tinggi 120'\n");
  } else if (cmd == "wifi") {
    if (WiFi.status() == WL_CONNECTED)
      logp("WiFi %s, IP %s, RSSI %d dBm, http://" HOSTNAME ".local/\n",
           WiFi.SSID().c_str(), WiFi.localIP().toString().c_str(), WiFi.RSSI());
    else logp("WiFi belum terhubung. Sambungkan HP ke WiFi " AP_NAME "\n");
  } else if (cmd == "wifireset") {
    logp("WiFi dihapus, restart...\n");
    wm.resetSettings();
    delay(500);
    ESP.restart();
  } else if (cmd == "ustes") {
    detectUltrasonic(true);
  } else if (cmd == "info") {
    printCalib();
  } else if (cmd == "reset") {
    prefs.begin("bioflok", false);
    prefs.clear();
    prefs.end();
    loadCalib();
    logp("Kalibrasi dikembalikan ke default\n");
    printCalib();
  } else {
    printHelp();
  }
}

String rxUsb, rxUart;
void pollSerial(Stream &s, String &buf) {
  while (s.available()) {
    char c = s.read();
    if (c == '\n' || c == '\r') {
      if (buf.length()) { handleCommand(buf); buf = ""; }
    } else if (buf.length() < 40) buf += c;
  }
}

// ===================== SETUP / LOOP =====================
void setup() {
  Serial.begin(115200);
#if ARDUINO_USB_CDC_ON_BOOT
  Serial0.begin(115200);
#endif
  delay(300);
  logp("\nIoT Kolam Bioflok ESP32-S3 v%s\n", FW_VERSION);

  loadCalib();

  analogReadResolution(12);
  analogSetPinAttenuation(PIN_PH, ADC_11db);
  analogSetPinAttenuation(PIN_TURBIDITY, ADC_11db);
  analogSetPinAttenuation(PIN_TDS, ADC_11db);

  detectUltrasonic(true);

  ds18b20.begin();
  ds18b20.setResolution(12);
  ds18b20.setWaitForConversion(false);
  logp("DS18B20 terdeteksi: %d\n", ds18b20.getDeviceCount());

  Wire.begin(PIN_I2C_SDA, PIN_I2C_SCL, 100000);
  lcdAddr = findLcdAddr();
  if (lcdAddr) {
    lcd = new LiquidCrystal_I2C(lcdAddr, LCD_COLS, LCD_ROWS);
    lcd->init();
    lcd->backlight();
    lcd->clear();
    lcdLine(0, "IoT Kolam Bioflok");
    lcdLine(1, "ESP32-S3 v" FW_VERSION);
    lcdLine(2, "Memulai sensor...");
    logp("LCD I2C di alamat 0x%02X\n", lcdAddr);
  } else {
    logp("LCD I2C tidak ditemukan! Cek kabel SDA=13 SCL=14 & VCC\n");
  }

  printCalib();
  printHelp();

  // WiFi non-blocking: sensor & LCD tetap jalan walau portal setup terbuka
  WiFi.mode(WIFI_STA);
  WiFi.setHostname(HOSTNAME);
  wm.setConfigPortalBlocking(false);
  wm.setConfigPortalTimeout(0);
  wm.setTitle("Kolam Bioflok");
  if (wm.autoConnect(AP_NAME)) {
    startWeb();
  } else {
    logp("Portal setup WiFi aktif: sambungkan HP ke WiFi %s (buka 192.168.4.1)\n", AP_NAME);
  }
  delay(1000);
}

unsigned long tRead = 0, tPage = 0;

void loop() {
  pollSerial(Serial, rxUsb);
#if ARDUINO_USB_CDC_ON_BOOT
  pollSerial(Serial0, rxUart);
#endif

  wm.process();
  if (!webOn && WiFi.status() == WL_CONNECTED) startWeb();
  if (webOn) server.handleClient();

  unsigned long now = millis();

  static unsigned long tHist = 0;
  if (now - tHist >= HIST_EVERY_MS && tRead != 0) {
    tHist = now;
    pushHistory();
  }

  if (now - tRead >= READ_INTERVAL_MS || tRead == 0) {
    tRead = now;
    readSensors();

    // Output JSON 1 baris (mudah dibaca Serial Plotter / Node-RED / Python)
    char j[7][12];
    logp("{\"ph\":%s,\"suhu\":%s,\"tds\":%s,\"ec\":%s,\"ntu\":%s,\"jarak\":%s,\"air\":%s,"
         "\"v_ph\":%.3f,\"v_turb\":%.3f,\"v_tds\":%.3f}\n",
         jnum(j[0], d.ph, 2), jnum(j[1], d.tempC, 2), jnum(j[2], d.tds, 0),
         jnum(j[3], d.ec, 0), jnum(j[4], d.ntu, 0), jnum(j[5], d.distCm, 1),
         jnum(j[6], d.levelCm, 1), d.phV, d.turbV, d.tdsV);

    drawLcd();
  }

  if (now - tPage >= LCD_PAGE_MS) {
    tPage = now;
    page = (page + 1) % PAGE_COUNT;
    drawLcd();
  }
}
