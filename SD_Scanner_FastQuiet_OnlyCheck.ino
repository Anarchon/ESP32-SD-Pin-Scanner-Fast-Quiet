/* SD_Scanner_FastQuiet_OnlyCheck.ino
   SD (SD_MMC + SPI) Pin-Scanner (schnell & leise, ohne Kamera)
   - Fast/Quiet Variante (nur Erfolg ausgeben)
   - Progress save via Preferences (skip on crash)
   - Speichert Erfolge in Preferences (+ optional /scan_results.txt)
   - Serielle Ausgabe: 115200 Baud
*/

#include <Arduino.h>
#include "FS.h"
#include "SD_MMC.h"
#include <SPI.h>
#include <SD.h>
#include <Preferences.h>

// ---- Ausgabe-Optionen ----
#define QUIET_MODE 1      // 1 = nur bei Erfolg ausgeben; 0 = verbose
#define USE_MONITOR 0     // 0 = MonitorTask aus; 1 = an

#if QUIET_MODE
  #define LOGI(...)  do{ Serial.printf(__VA_ARGS__); }while(0)  // Erfolg/Info
  #define LOGV(...)  ((void)0)                                   // Stille
#else
  #define LOGI(...)  do{ Serial.printf(__VA_ARGS__); }while(0)
  #define LOGV(...)  do{ Serial.printf(__VA_ARGS__); }while(0)
#endif

// ---------- Konfiguration ----------
static const char* PREF_NAMESPACE = "sdscan";
Preferences prefs;

static const char* MOUNT_POINT = "/sdcard";
static const uint32_t SD_MMC_MOUNT_TIMEOUT_MS = 400;  // straff für Speed
static const uint32_t SD_SPI_MOUNT_TIMEOUT_MS  = 300; // straff für Speed
static const uint32_t SPI_TEST_FREQ = 20000000;       // 20 MHz
static const uint32_t DELAY_BETWEEN_TESTS_MS = 0;     // keine Pause

// ---------- Tasks / Synchronisation ----------
TaskHandle_t scannerTaskHandle = NULL;
TaskHandle_t monitorTaskHandle = NULL;
SemaphoreHandle_t serialMutex = NULL;  // nur für MonitorTask nötig

// ---------- SD_MMC Konfigurationen (gängige ESP32-CAM Varianten) ----------
struct SDMMCConfig {
  const char* name;
  int clk, cmd, d0, d1, d2, d3;
};

SDMMCConfig sdmmcConfigs[] = {
  { "AI-Thinker standard (4-bit)",    14, 15,  2,  4, 12, 13 },
  { "Clone alt D1/D3 vertauscht",     14, 15,  2, 13, 12,  4 },
  { "AI-Thinker minimal (1-bit)",     14, 15,  2, -1, -1, -1 },
  { "Alt-Variante A (4-bit)",         14, 15,  2,  4, 13, 12 },
  { "Alt-Variante B (4-bit)",         14, 15,  4,  2, 12, 13 },
  { "Alt-Variante C (1-bit D0=4)",    14, 15,  4, -1, -1, -1 },
};
const size_t SDMMC_CFG_COUNT = sizeof(sdmmcConfigs) / sizeof(sdmmcConfigs[0]);

// ---------- SPI Pinpool (zulässige GPIOs) ----------
// 6..11 (Flash) fehlen bewusst. 34..39 sind input-only (nur als MISO erlaubt).
int allPins[] = {
  0,1,2,3,4,5,
  // 6..11 ausgelassen (Flash)
  12,13,14,15,16,17,18,19,
  21,22,23,25,26,27,
  32,33,34,35,36,37,38,39
};
const size_t N_ALLPINS = sizeof(allPins) / sizeof(int);

// ---------- Pin-Regeln ----------
bool isFlashPin(int pin) { return (pin >= 6 && pin <= 11); }
bool isBootStrapPin(int pin) { return (pin == 0 || pin == 2 || pin == 12 || pin == 15); }
bool isInputOnly(int pin) { return (pin >= 34 && pin <= 39); }

bool pinValidForMOSIorSCK(int pin) {
  if (isFlashPin(pin)) return false;
  if (isBootStrapPin(pin)) return false; // Boot-Risiko minimieren
  if (isInputOnly(pin)) return false;    // MOSI/SCK brauchen Output
  return true;
}
bool pinValidForMISO(int pin) {
  if (isFlashPin(pin)) return false;
  return true; // input-only ok
}
bool pinValidForCS(int pin) {
  if (isFlashPin(pin)) return false;
  if (isBootStrapPin(pin)) return false;
  if (isInputOnly(pin)) return false;
  return true;
}

// ---------- Preferences: Fortschritt & Erfolg ----------
void saveSDMMCIndex(size_t idx) {
  prefs.putUInt("mode", 0);        // 0 = sdmmc
  prefs.putUInt("sd_idx", (unsigned)idx);
  prefs.putUInt("spi_i", 0);
  prefs.putUInt("spi_j", 0);
  prefs.putUInt("spi_k", 0);
  prefs.putUInt("spi_l", 0);
}
void saveSPIIndices(unsigned si, unsigned sj, unsigned sk, unsigned sl) {
  prefs.putUInt("mode", 1); // 1 = spi
  prefs.putUInt("spi_i", si);
  prefs.putUInt("spi_j", sj);
  prefs.putUInt("spi_k", sk);
  prefs.putUInt("spi_l", sl);
  prefs.putUInt("sd_idx", 0xFFFFFFFF);
}
void clearProgress() {
  prefs.putUInt("mode", 0xFFFFFFFF);
  prefs.putUInt("sd_idx", 0);
  prefs.putUInt("spi_i", 0);
  prefs.putUInt("spi_j", 0);
  prefs.putUInt("spi_k", 0);
  prefs.putUInt("spi_l", 0);
}

// Erfolg speichern: Preferences + optional Log-Datei
void saveSuccessSDMMC(size_t cfgIndex) {
  prefs.putUInt("last_success_mode", 0); // 0 = sdmmc
  prefs.putUInt("last_success_sd_idx", (unsigned)cfgIndex);
  // Optional SD-Log (nur wenn gemountet)
  File f = SD_MMC.open("/scan_results.txt", FILE_APPEND);
  if (f) {
    char buf[128];
    snprintf(buf, sizeof(buf), "SUCCESS SD_MMC cfg=%u time=%lu\n",
             (unsigned)cfgIndex, millis());
    f.print(buf);
    f.close();
  }
}
void saveSuccessSPI(int mosi, int miso, int sck, int cs) {
  prefs.putUInt("last_success_mode", 1); // 1 = spi
  prefs.putInt("last_success_mosi", mosi);
  prefs.putInt("last_success_miso", miso);
  prefs.putInt("last_success_sck", sck);
  prefs.putInt("last_success_cs", cs);
  // Optional SD-Log (nur wenn SD schon gemountet)
  File f = SD.open("/scan_results.txt", FILE_APPEND);
  if (f) {
    char buf[160];
    snprintf(buf, sizeof(buf),
             "SUCCESS SPI MOSI=%d MISO=%d SCK=%d CS=%d time=%lu\n",
             mosi, miso, sck, cs, millis());
    f.print(buf);
    f.close();
  }
}

// ---------- Filesystem Helper (nur bei Erfolg genutzt) ----------
void listDirFS(fs::FS &fs, const char * dirname, uint8_t levels) {
  File root = fs.open(dirname);
  if(!root) { LOGI(" (Verzeichnis %s nicht offen)\n", dirname); return; }
  if(!root.isDirectory()) { LOGI(" (%s ist kein Verzeichnis)\n", dirname); return; }
  File file = root.openNextFile();
  while(file){
    if(file.isDirectory()){
      LOGI("  [DIR]  %s\n", file.name());
      if(levels) listDirFS(fs, file.name(), levels - 1);
    } else {
      LOGI("  [FILE] %s  (%u Bytes)\n", file.name(), (unsigned)file.size());
    }
    file = root.openNextFile();
  }
}

// ---------- SD mount helpers ----------
bool tryMountSDMMC(bool oneBit) {
  unsigned long t0 = millis();
  bool ok = SD_MMC.begin(MOUNT_POINT, oneBit);
  while(!ok && (millis() - t0) < SD_MMC_MOUNT_TIMEOUT_MS) {
    ok = SD_MMC.begin(MOUNT_POINT, oneBit);
  }
  return ok;
}
bool tryMountSD_SPI(int csPin) {
  unsigned long t0 = millis();
  bool ok = SD.begin(csPin, SPI, SPI_TEST_FREQ);
  while(!ok && (millis() - t0) < SD_SPI_MOUNT_TIMEOUT_MS) {
    ok = SD.begin(csPin, SPI, SPI_TEST_FREQ);
  }
  return ok;
}

// ---------- SD_MMC Test (eine Config) ----------
bool testSingleSDMMCConfig(const SDMMCConfig &c, size_t cfgIndex) {
  SD_MMC.end();
  SD.end();
  SPI.end();
  delay(1);

  SD_MMC.setPins(c.clk, c.cmd, c.d0, c.d1, c.d2, c.d3);
  delay(1);

  // 1-Bit dann 4-Bit
  bool mounted = tryMountSDMMC(true);
  if (!mounted) mounted = tryMountSDMMC(false);
  if (!mounted) return false;

  // Erfolg: Ausgabe minimal
  uint64_t cardSize = SD_MMC.cardSize() / (1024ULL * 1024ULL);
  LOGI("✅ SD_MMC OK (cfg=%u)  ~%llu MB\n", (unsigned)cfgIndex, cardSize);
  LOGI("  Inhalt von /sdcard:\n");
  listDirFS(SD_MMC, "/", 1);

  saveSuccessSDMMC(cfgIndex);
  clearProgress();
  return true;
}

// ---------- SPI Vollscan ----------
bool testSPIFromIndices(unsigned si_start, unsigned sj_start, unsigned sk_start, unsigned sl_start) {
  for (unsigned i = si_start; i < N_ALLPINS; ++i) {
    int mosi = allPins[i];
    if (!pinValidForMOSIorSCK(mosi)) continue;

    for (unsigned j = (i==si_start ? sj_start : 0); j < N_ALLPINS; ++j) {
      int miso = allPins[j];
      if (!pinValidForMISO(miso) || miso == mosi) continue;

      for (unsigned k = (i==si_start && j==sj_start ? sk_start : 0); k < N_ALLPINS; ++k) {
        int sck = allPins[k];
        if (!pinValidForMOSIorSCK(sck) || sck == mosi || sck == miso) continue;

        for (unsigned l = (i==si_start && j==sj_start && k==sk_start ? sl_start : 0); l < N_ALLPINS; ++l) {
          int cs = allPins[l];
          if (!pinValidForCS(cs)) continue;
          if (cs == mosi || cs == miso || cs == sck) continue;

          // Fortschritt VOR dem Versuch speichern (skip on crash)
          saveSPIIndices(i, j, k, l);

          SD_MMC.end();
          SD.end();
          SPI.end();
          delay(1);

          SPI.begin(sck, miso, mosi, cs);

          if (tryMountSD_SPI(cs)) {
            uint64_t sz = SD.cardSize() / (1024ULL * 1024ULL);
            LOGI("✅ SD (SPI) OK  MOSI=%d MISO=%d SCK=%d CS=%d  ~%llu MB\n",
                 mosi, miso, sck, cs, sz);
            LOGI("  Inhalt von /:\n");
            listDirFS(SD, "/", 1);

            saveSuccessSPI(mosi, miso, sck, cs);
            clearProgress();
            return true;
          }

          if (DELAY_BETWEEN_TESTS_MS) delay(DELAY_BETWEEN_TESTS_MS);
        }
      }
    }
  }
  return false;
}

// ---------- Scanner Task ----------
void ScannerTask(void *pvParameters) {
  // Gespeicherten Status laden
  unsigned savedMode = prefs.getUInt("mode", 0xFFFFFFFF);
  unsigned savedSdIdx = prefs.getUInt("sd_idx", 0);
  unsigned spi_i = prefs.getUInt("spi_i", 0);
  unsigned spi_j = prefs.getUInt("spi_j", 0);
  unsigned spi_k = prefs.getUInt("spi_k", 0);
  unsigned spi_l = prefs.getUInt("spi_l", 0);

  // 1) SD_MMC Konfigurationen testen (ab gespeichertem Index fortsetzen)
  bool sdmmcFound = false;
  size_t startSdIdx = 0;
  if (savedMode == 0 && savedSdIdx < SDMMC_CFG_COUNT) {
    startSdIdx = savedSdIdx;
  }

  for (size_t idx = startSdIdx; idx < SDMMC_CFG_COUNT; ++idx) {
    // Fortschritt vorab speichern (nächster Index -> aktuelle wird bei Crash übersprungen)
    saveSDMMCIndex(idx + 1);
    vTaskDelay(pdMS_TO_TICKS(1));
    if (testSingleSDMMCConfig(sdmmcConfigs[idx], idx)) {
      sdmmcFound = true;
      break;
    }
  }

  // 2) SPI-Scan, falls SD_MMC erfolglos
  if (!sdmmcFound) {
    SD_MMC.end();
    vTaskDelay(pdMS_TO_TICKS(1));

    unsigned start_i = 0, start_j = 0, start_k = 0, start_l = 0;
    if (savedMode == 1) {
      start_i = spi_i; start_j = spi_j; start_k = spi_k; start_l = spi_l;
    }

    bool spiFound = testSPIFromIndices(start_i, start_j, start_k, start_l);
    if (!spiFound) {
      LOGI("❌ Keine SD über SD_MMC oder SPI erkannt.\n");
    }
  }

  LOGI("Scan fertig.\n");
  vTaskDelete(NULL);
}

// ---------- Monitor Task (optional) ----------
void MonitorTask(void *pvParameters) {
  uint32_t counter = 0;
  for (;;) {
    if (serialMutex && xSemaphoreTake(serialMutex, portMAX_DELAY)) {
      Serial.printf("[Monitor] heartbeat %lu\n", (unsigned long)counter++);
      xSemaphoreGive(serialMutex);
    }
    vTaskDelay(pdMS_TO_TICKS(2000));
  }
}

// ---------- setup / loop ----------
void setup() {
  Serial.begin(115200);
  while(!Serial) { delay(10); }

  #if USE_MONITOR
    serialMutex = xSemaphoreCreateMutex();
  #endif

  LOGI("\n=== SD (SD_MMC + SPI) Pin-Scanner (FAST/QUIET) ===\n");
  prefs.begin(PREF_NAMESPACE, false);

  #if USE_MONITOR
    xTaskCreatePinnedToCore(
      MonitorTask, "MonitorTask",
      2048, NULL, 1, &monitorTaskHandle, 1); // Core 1
  #endif

  xTaskCreatePinnedToCore(
    ScannerTask, "ScannerTask",
    8192, NULL, 2, &scannerTaskHandle, 0);   // Core 0
}

void loop() {
  vTaskDelay(pdMS_TO_TICKS(1000)); // idle
}
