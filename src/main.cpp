/*
 * IoT Kolam Bioflok - ESP32-S3
 * ------------------------------------------------------------
 * Sensor  : pH (GPIO4), Turbidity (GPIO5), TDS (GPIO6),
 *           Suhu DS18B20 (GPIO7), Ultrasonik TRIG/ECHO (GPIO16/17)
 * Tampilan: LCD karakter I2C (SDA GPIO13, SCL GPIO14), 3 baris
 *
 * Kalibrasi lewat Serial Monitor 115200 (ketik "help").
 * Nilai kalibrasi disimpan di flash (Preferences), tidak hilang saat mati.
 */
#include <Arduino.h>
#include <Wire.h>
#include <LiquidCrystal_I2C.h>
#include <OneWire.h>
#include <DallasTemperature.h>
#include <Preferences.h>

#define FW_VERSION "1.0.0"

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
#define DIV_PH        1.0f
#define DIV_TURBIDITY 1.0f
#define DIV_TDS       1.0f

// ===================== INTERVAL =====================
#define READ_INTERVAL_MS 1000

// ===================== OBJEK =====================
LiquidCrystal_I2C *lcd = nullptr;
uint8_t lcdAddr = 0;
OneWire oneWire(PIN_DS18B20);
DallasTemperature ds18b20(&oneWire);
Preferences prefs;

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

float readDistanceCm() {
  float r[5];
  int n = 0;
  for (int i = 0; i < 5; i++) {
    digitalWrite(PIN_US_TRIG, LOW);
    delayMicroseconds(4);
    digitalWrite(PIN_US_TRIG, HIGH);
    delayMicroseconds(20);           // JSN-SR04T butuh pulsa lebih panjang dari 10us
    digitalWrite(PIN_US_TRIG, LOW);
    unsigned long us = pulseIn(PIN_US_ECHO, HIGH, 30000UL); // maks ~5 m
    if (us > 0) r[n++] = us * 0.0343f / 2.0f;
    delay(15);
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
const uint8_t PAGE_COUNT = 2;

void drawLcd() {
  char a[12], line[LCD_COLS + 8];
  if (page == 0) {
    snprintf(line, sizeof(line), "pH   : %s", fmtNum(a, sizeof(a), d.ph, 2));
    lcdLine(0, line);
    snprintf(line, sizeof(line), "Suhu : %s C", fmtNum(a, sizeof(a), d.tempC, 1));
    lcdLine(1, line);
    snprintf(line, sizeof(line), "TDS  : %s ppm", fmtNum(a, sizeof(a), d.tds, 0));
    lcdLine(2, line);
  } else {
    snprintf(line, sizeof(line), "Keruh: %s NTU", fmtNum(a, sizeof(a), d.ntu, 0));
    lcdLine(0, line);
    snprintf(line, sizeof(line), "Air  : %s cm", fmtNum(a, sizeof(a), d.levelCm, 1));
    lcdLine(1, line);
    snprintf(line, sizeof(line), "Jarak: %s cm", fmtNum(a, sizeof(a), d.distCm, 1));
    lcdLine(2, line);
  }
}

// ===================== SERIAL COMMAND =====================
void printHelp() {
  logp("\n=== Perintah kalibrasi (ketik lalu Enter) ===\n");
  logp("ph7          : celup probe di buffer pH 7, lalu ketik ph7\n");
  logp("ph4          : celup probe di buffer pH 4, lalu ketik ph4\n");
  logp("turb         : celup sensor turbidity di air jernih\n");
  logp("tds <ppm>    : celup probe TDS di larutan standar, mis. tds 707\n");
  logp("tinggi <cm>  : jarak sensor ultrasonik ke dasar kolam, mis. tinggi 120\n");
  logp("info         : tampilkan nilai kalibrasi\n");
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
    cal.phV7 = readVolt(PIN_PH, DIV_PH);
    saveCalib();
    logp("OK pH7 = %.3f V\n", cal.phV7);
  } else if (cmd == "ph4") {
    cal.phV4 = readVolt(PIN_PH, DIV_PH);
    saveCalib();
    logp("OK pH4 = %.3f V\n", cal.phV4);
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

  pinMode(PIN_US_TRIG, OUTPUT);
  pinMode(PIN_US_ECHO, INPUT);
  digitalWrite(PIN_US_TRIG, LOW);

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
  delay(1500);
}

unsigned long tRead = 0, tPage = 0;

void loop() {
  pollSerial(Serial, rxUsb);
#if ARDUINO_USB_CDC_ON_BOOT
  pollSerial(Serial0, rxUart);
#endif

  unsigned long now = millis();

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
