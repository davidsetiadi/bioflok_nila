# IoT Kolam Bioflok — ESP32-S3

Firmware monitoring kualitas air kolam bioflok (nila) berbasis **ESP32-S3**. Semua hasil baca sensor tampil di **LCD karakter I2C 3 baris** (2 halaman bergantian tiap 3 detik) ditampilkan di **dashboard web** lewat WiFi, serta dikirim ke Serial dalam format JSON.

| Halaman 1 | Halaman 2 |
|---|---|
| `pH   : 7.12` | `Keruh: 850 NTU` |
| `Suhu : 28.5 C` | `Air  : 64.8 cm` |
| `TDS  : 450 ppm` | `Jarak: 35.2 cm` |

## Dashboard web (WiFi lokal)
1. Saat pertama menyala, LCD menampilkan **Setup via HP**. Sambungkan HP ke WiFi **Bioflok-Setup**, halaman setup terbuka otomatis (atau buka `192.168.4.1`), pilih WiFi kolam/rumah, isi password, Save.
2. Setelah terhubung, halaman ke-3 LCD menampilkan **IP** perangkat.
3. Buka `http://bioflok.local` atau `http://<IP>` dari HP/laptop yang **satu WiFi**. Data diperbarui tiap 2 detik, grafik 10 menit terakhir.

Sensor tetap terbaca dan tampil di LCD walau WiFi belum diatur. Ganti WiFi: ketik `wifireset` di Serial Monitor.

API JSON untuk aplikasi lain: `GET /api/data` (nilai terkini) dan `GET /api/history` (120 sampel terakhir per 5 detik).

## Wiring
| Sensor | Pin sensor | GPIO ESP32-S3 |
|---|---|---|
| pH (PH-4502C / DFRobot) | Po / A | **4** |
| Turbidity (SEN0189) | A / OUT | **5** |
| TDS (Gravity TDS) | A | **6** |
| Suhu DS18B20 (waterproof) | DATA (+ resistor 4.7k ke 3.3V) | **7** |
| Ultrasonik (HC-SR04 / JSN-SR04T) | TRIG | **16** |
| | ECHO | **17** |
| LCD I2C (PCF8574) | SDA | **13** |
| | SCL | **14** |

Semua GND disatukan. Alamat LCD (0x27 / 0x3F, dll.) dideteksi otomatis.

> ⚠️ **Pin ESP32-S3 maksimal 3.3V.** Sensor pH, turbidity, dan ECHO ultrasonik yang diberi daya 5V bisa mengeluarkan sampai ±4.5V.
> Pasang pembagi tegangan (mis. R1 = 10k seri, R2 = 20k ke GND) lalu isi rasionya di `src/main.cpp`:
> `DIV_PH`, `DIV_TURBIDITY` sudah diset **1.5** (mulai v1.0.1); `DIV_TDS` = 1.0. Untuk ECHO cukup pembagi tanpa perubahan kode.
> Sensor TDS Gravity aman di 3.3V.

LCD dengan 16 kolom? Ubah `LCD_COLS` menjadi `16`.

## Flash firmware (tanpa install apa pun)
**Cara 1: Web Flasher.** Buka halaman GitHub Pages repo ini di Chrome/Edge → **Install ke ESP32-S3** → pilih port.

**Cara 2: ESP Web Flasher.** Unduh `iot-kolam-bioflok-esp32s3.bin` dari **Releases**, buka https://espressif.github.io/esptool-js/, Connect, isi alamat `0x0`, pilih file, Program.

**Cara 3: esptool**
```
esptool.py --chip esp32s3 write_flash 0x0 iot-kolam-bioflok-esp32s3.bin
```
Board tidak terdeteksi? Tahan **BOOT**, tekan **RST**, lepas BOOT.

## Kalibrasi (Serial Monitor 115200, ketik lalu Enter)
| Perintah | Kegunaan |
|---|---|
| `ph7` | Probe di buffer pH 7, tunggu stabil ±1 menit, lalu ketik |
| `ph4` | Probe di buffer pH 4 (bilas dulu), lalu ketik |
| `ph 7.3` | Kalibrasi 1 titik bila tidak punya buffer: isi pH air saat ini menurut pH meter/lakmus |
| `turb` | Sensor turbidity di air jernih (0 NTU) |
| `tds 707` | Probe TDS di larutan standar (isi sesuai nilai ppm larutan) |
| `tinggi 120` | Jarak sensor ultrasonik ke dasar kolam (cm) → tinggi air = tinggi − jarak |
| `info` | Lihat nilai kalibrasi |
| `ustes` | Diagnosa ultrasonik: tes mode pulsa, UART (A02YYUW), dan pin tertukar |
| `wifi` | Status WiFi & alamat dashboard |
| `wifireset` | Hapus WiFi tersimpan, buka portal setup |
| `reset` | Kembalikan ke default |

Nilai kalibrasi disimpan di flash, tidak hilang saat listrik mati. TDS otomatis dikompensasi suhu dari DS18B20.

## Output Serial
Setiap detik:
```json
{"ph":7.12,"suhu":28.50,"tds":450,"ec":900,"ntu":850,"jarak":35.2,"air":64.8,"v_ph":2.476,"v_turb":3.512,"v_tds":0.623}
```
Nilai `null` artinya sensor tidak terbaca.

## Build sendiri
```
pip install platformio
pio run -t upload
```
GitHub Actions membangun firmware tiap push ke `main`. Release `.bin` dibuat otomatis dari `FW_VERSION` di `src/main.cpp` (naikkan versinya untuk release baru).
Supaya Web Flasher aktif: **Settings → Pages → Source: GitHub Actions**.

## Catatan sensor
- Rumus turbidity memakai kurva DFRobot SEN0189 (0–3000 NTU). Air bioflok pekat bisa mentok di 3000 NTU.
- JSN-SR04T punya jarak minimum ±20 cm; pasang sensor minimal 25 cm di atas permukaan air tertinggi.
