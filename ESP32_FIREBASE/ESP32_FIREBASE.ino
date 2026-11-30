#include <WiFi.h>
#include <Firebase_ESP_Client.h>
#include <DHT.h>
#include <time.h>

// Helper untuk Firebase
#include "addons/TokenHelper.h"
#include "addons/RTDBHelper.h"

// ========================================================
// 1. KREDENSIAL WIFI & FIREBASE
// ========================================================
#define WIFI_SSID "NAMA_WIFI"
#define WIFI_PASSWORD "PASSWORD_WIFI"
#define API_KEY "API_KEY_ANDA"
#define DATABASE_URL "URL_DATABASE_ANDA"

// ========================================================
// 2. KONFIGURASI HARDWARE
// ========================================================
#define DHTPIN 14
#define DHTTYPE DHT11
#define RELAY_PIN 25
#define LED_PIN 12
#define BUTTON_PIN 32 // Tambahan: Pin untuk Pushbutton (Sesuaikan jika berbeda)

DHT dht(DHTPIN, DHTTYPE);

// Membuat 2 objek Firebase agar Uplink dan Downlink tidak tabrakan
FirebaseData fbdo;       
FirebaseData streamFbdo; 
FirebaseAuth auth;
FirebaseConfig config;

// Variabel Waktu & Kontrol Pushbutton
unsigned long sendDataPrevMillis = 0;
int currentRelayState = 0;      // Menyimpan status relay saat ini
int lastButtonState = HIGH;     // Status tombol sebelumnya (HIGH karena PULLUP)
int lastFlickerableState = HIGH;     // Status mentah tombol sebelumnya
unsigned long lastDebounceTime = 0; 
unsigned long debounceDelay = 50; // Jeda 50ms untuk menghilangkan getaran mekanis tombol

// ========================================================
// 3. FUNGSI CALLBACK UNTUK DOWNLINK (REAL-TIME KONTROL)
// ========================================================
void streamCallback(FirebaseStream data) {
  if (data.dataType() == "int") {
    int val = data.intData();
    
    // Sinkronkan variabel lokal dengan data dari Firebase/Website
    currentRelayState = val; 
    
    digitalWrite(RELAY_PIN, currentRelayState);
    digitalWrite(LED_PIN, currentRelayState);
    
    Serial.println("\n----------------------------------");
    Serial.printf("-> [WEB/DOWNLINK] Perintah dieksekusi! Relay & LED: %s\n", currentRelayState == 1 ? "ON" : "OFF");
    Serial.println("----------------------------------");
  }
}

void streamTimeoutCallback(bool timeout) {
  if (timeout) Serial.println("Stream timeout, menyambung ulang...");
}

// ========================================================
// 4. SETUP SISTEM
// ========================================================
void setup() {
  Serial.begin(115200);
  
  pinMode(RELAY_PIN, OUTPUT);
  pinMode(LED_PIN, OUTPUT);
  pinMode(BUTTON_PIN, INPUT_PULLUP); // Mengaktifkan resistor pull-up internal untuk tombol
  
  digitalWrite(RELAY_PIN, LOW);
  digitalWrite(LED_PIN, LOW);
  dht.begin();

  Serial.println("\n--- Memulai Sistem Dashboard Real-Time (Hybrid Control) ---");

  // KONEKSI WIFI
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  Serial.print("Menghubungkan ke WiFi");
  while (WiFi.status() != WL_CONNECTED) {
    Serial.print(".");
    delay(500);
  }
  Serial.println("\nWiFi Terhubung!");

  // SINKRONISASI WAKTU
  Serial.print("Menyinkronkan waktu...");
  configTime(7 * 3600, 0, "pool.ntp.org", "time.nist.gov");
  struct tm timeinfo;
  
  // WAJIB ditunggu! Jika dilewati, SSL Firebase akan menolak koneksi.
  while (!getLocalTime(&timeinfo)) {
    Serial.print(".");
    delay(1000);
  }
  Serial.println("\nWaktu berhasil disinkronisasi!");

  // KONEKSI FIREBASE
  config.api_key = API_KEY;
  config.database_url = DATABASE_URL;
  config.signer.test_mode = true; 
  
  Firebase.begin(&config, &auth);
  Firebase.reconnectWiFi(true);
  
  Firebase.RTDB.setMaxRetry(&fbdo, 3);
  Firebase.RTDB.setMaxErrorQueue(&fbdo, 10);
  
  // MENGAKTIFKAN LISTENER KONTROL
  if (!Firebase.RTDB.beginStream(&streamFbdo, "/control/relay")) {
    Serial.println("Stream begin error: " + streamFbdo.errorReason());
  } else {
    Serial.println("Listener Kontrol Real-Time Aktif!");
  }
  Firebase.RTDB.setStreamCallback(&streamFbdo, streamCallback, streamTimeoutCallback);
  
  Serial.println("Firebase Siap!");
  Serial.println("==================================");
}

// ========================================================
// 5. LOOP UTAMA
// ========================================================
void loop() {
  // -------------------------------------------------------
  // LOGIKA A: PUSHBUTTON (Hardware -> Firebase -> Website)
  // -------------------------------------------------------
  int reading = digitalRead(BUTTON_PIN);

  // Jika status mentah berubah (ada getaran atau ditekan/dilepas)
  if (reading != lastFlickerableState) {
    lastDebounceTime = millis(); // Reset timer
  }

  // Jika status stabil melewati batas waktu debounce (50ms)
  if ((millis() - lastDebounceTime) > debounceDelay) {
    
    // Jika benar-benar ada perubahan status dari sebelumnya
    if (reading != lastButtonState) {
      lastButtonState = reading; // Simpan status yang baru

      // Hanya eksekusi jika status akhirnya adalah LOW (tombol DITEKAN)
      if (lastButtonState == LOW) {
        currentRelayState = !currentRelayState; // Balikkan status
        
        // 1. Eksekusi Hardware Lokal
        digitalWrite(RELAY_PIN, currentRelayState);
        digitalWrite(LED_PIN, currentRelayState);
        
        Serial.printf("\n[TOMBOL FISIK] Ditekan! Relay: %s\n", currentRelayState == 1 ? "ON" : "OFF");
        
        // 2. Update Database Firebase (Website otomatis mengikuti)
        if (Firebase.RTDB.setInt(&fbdo, "/control/relay", currentRelayState)) {
          Serial.println("-> Status berhasil dikirim ke Website.");
        } else {
          Serial.println("-> Gagal update status: " + fbdo.errorReason());
        }
      }
    }
  }
  // Simpan pembacaan mentah untuk loop berikutnya
  lastFlickerableState = reading;

  // -------------------------------------------------------
  // LOGIKA B: UPLINK SENSOR (Firebase -> Website)
  // -------------------------------------------------------
  if (Firebase.ready() && (millis() - sendDataPrevMillis > 10000 || sendDataPrevMillis == 0)) {
    sendDataPrevMillis = millis();
    
    float t = dht.readTemperature();
    float h = dht.readHumidity();

    if (!isnan(t) && !isnan(h)) {
      
      // Ambil waktu saat ini (Timestamp)
      struct tm timeinfo;
      String timestamp_str = "Waktu_Error";
      if (getLocalTime(&timeinfo)) {
        char timeStringBuff[50];
        strftime(timeStringBuff, sizeof(timeStringBuff), "%H:%M:%S", &timeinfo);
        timestamp_str = String(timeStringBuff);
      }

      // Format JSON
      FirebaseJson json;
      json.set("suhu", t);
      json.set("kelembapan", h);
      json.set("timestamp", timestamp_str); 

      // Kirim ke Firebase RTDB
      if (Firebase.RTDB.setJSON(&fbdo, "/monitoring/latest", &json)) {
        Serial.printf("[UPLINK] Sukses -> Suhu: %.1f °C | Hum: %.1f %% | Waktu: %s\n", t, h, timestamp_str.c_str());
      } else {
        Serial.println("[UPLINK GAGAL] Error: " + fbdo.errorReason());
      }
    } else {
      Serial.println("[ERROR] Sensor DHT11 gagal dibaca!");
    }
  }
}