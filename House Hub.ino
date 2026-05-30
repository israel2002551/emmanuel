#include <esp_now.h>
#include <WiFi.h>
#include <Wire.h>
#include <LiquidCrystal_I2C.h>
#include <RTClib.h>
#include <PubSubClient.h>
#include <LittleFS.h>
#include <WiFiManager.h>
#include <time.h>

// Pin Definitions for ESP32-C3
#define I2C_SDA 8
#define I2C_SCL 9
#define LED_YELLOW 2
#define LED_BLUE 3
#define BTN_TOGGLE 6

// --- UPDATED MQTT SETUP (EMQX Public Broker) ---
const char* mqtt_server = "broker.emqx.io";
const int mqtt_port = 1883; // ESP32 uses standard TCP port 1883
// CRITICAL: This topic MUST exactly match the topic in your HTML Web Dashboard
const char* mqtt_topic = "my_custom_home/solar/telemetry_99X"; 

// System Objects
LiquidCrystal_I2C lcd(0x27, 16, 2); 
RTC_DS3231 rtc;
WiFiClient espClient;
PubSubClient mqttClient(espClient);

// Data Structures
typedef struct struct_message {
    float voltage;
    float current;
    float power;
    float temperature;
    float light_intensity;
} struct_message;

struct_message incomingData;
volatile bool newDataAvailable = false;
int displayScreen = 0;

// NTP configuration
const char* ntpServer = "pool.ntp.org";
unsigned long lastNtpSync = 0;
const unsigned long syncInterval = 86400000; // 24 Hours

void syncRTCwithNTP() {
    struct tm timeinfo;
    if (WiFi.status() == WL_CONNECTED && getLocalTime(&timeinfo, 5000)) {
        rtc.adjust(DateTime(timeinfo.tm_year + 1900, timeinfo.tm_mon + 1, timeinfo.tm_mday, timeinfo.tm_hour, timeinfo.tm_min, timeinfo.tm_sec));
        Serial.println("RTC Synced with NTP.");
    }
}

// Write buffer to local flash file system if WiFi/MQTT drops
void saveBufferToFile(String jsonPayload) {
    File file = LittleFS.open("/buffer.txt", FILE_APPEND);
    if (file) {
        file.println(jsonPayload);
        file.close();
        Serial.println("Offline! Data buffered to flash memory securely.");
    }
}

// Process stored files when connectivity returns
void processBufferedData() {
    if (!LittleFS.exists("/buffer.txt")) return;
    
    File file = LittleFS.open("/buffer.txt", FILE_READ);
    if (!file) return;

    Serial.println("Processing offline buffered data strings...");
    while (file.available()) {
        String line = file.readStringUntil('\n');
        line.trim();
        if (line.length() > 0) {
            mqttClient.publish(mqtt_topic, line.c_str());
            delay(50); // Small delay to prevent flooding the broker
        }
    }
    file.close();
    LittleFS.remove("/buffer.txt");
    Serial.println("Local backup queue cleared successfully.");
}

// ESP-NOW Callback
void OnDataRecv(const uint8_t * mac, const uint8_t *incomingDataRaw, int len) {
    digitalWrite(LED_YELLOW, HIGH);
    memcpy(&incomingData, incomingDataRaw, sizeof(incomingData));
    newDataAvailable = true;
    digitalWrite(LED_YELLOW, LOW);
}

void setup() {
    Serial.begin(115200);
    pinMode(LED_YELLOW, OUTPUT);
    pinMode(LED_BLUE, OUTPUT);
    pinMode(BTN_TOGGLE, INPUT_PULLUP);

    // Initialize I2C for both RTC and LCD
    Wire.begin(I2C_SDA, I2C_SCL);
    lcd.init();
    lcd.backlight();

    if (!rtc.begin()) {
        Serial.println("RTC Error! Check wiring.");
        lcd.print("RTC Error!");
        while(1);
    }

    if (!LittleFS.begin(true)) {
        Serial.println("LittleFS Mount Failed!");
    }

    // WiFiManager Setup
    WiFiManager wm;
    lcd.setCursor(0, 0);
    lcd.print("WiFi Setup Mode");
    lcd.setCursor(0, 1);
    lcd.print("Connect to AP");
    
    // Auto-connect or mount temporary AP ("SolarHub_Setup")
    if(!wm.autoConnect("SolarHub_Setup")) {
        Serial.println("Failed to connect and hit timeout");
    } else {
        digitalWrite(LED_BLUE, HIGH); // Successfully connected indicator
        lcd.clear();
        lcd.print("WiFi Connected!");
        configTime(3600, 0, ntpServer); // GMT +1 Configuration for West Africa Time
        syncRTCwithNTP();
        delay(2000);
    }

    // Initialize ESP-NOW
    WiFi.mode(WIFI_AP_STA);
    if (esp_now_init() != ESP_OK) {
        Serial.println("Error initializing ESP-NOW");
    }
    esp_now_register_recv_cb(OnDataRecv);

    mqttClient.setServer(mqtt_server, mqtt_port);
    lcd.clear();
}

void loop() {
    // 1. Screen Layout Toggling Interface
    if (digitalRead(BTN_TOGGLE) == LOW) {
        displayScreen = (displayScreen + 1) % 2;
        lcd.clear();
        delay(300); // debounce
    }

    // 2. WiFi & MQTT Connection Management
    if (WiFi.status() == WL_CONNECTED) {
        digitalWrite(LED_BLUE, HIGH);
        if (!mqttClient.connected()) {
            // Generate a random client ID to avoid EMQX disconnects
            String clientId = "ESP32Hub-";
            clientId += String(random(0xffff), HEX);
            
            if (mqttClient.connect(clientId.c_str())) {
                Serial.println("Connected to EMQX broker");
                processBufferedData(); // Push missed data once connected
            }
        }
        mqttClient.loop();
        
        // Background time synchronization management loop
        if (millis() - lastNtpSync >= syncInterval) {
            syncRTCwithNTP();
            lastNtpSync = millis();
        }
    } else {
        digitalWrite(LED_BLUE, LOW);
    }

    // 3. Handle New Data from ESP-NOW Node
    if (newDataAvailable) {
        newDataAvailable = false;
        DateTime now = rtc.now();
        
        // Constructing standard structured JSON string payload
        String payload = "{\"timestamp\":\"" + String(now.year()) + "-" + String(now.month()) + "-" + String(now.day()) + " " +
                         String(now.hour()) + ":" + String(now.minute()) + ":" + String(now.second()) + "\"," +
                         "\"v\":" + String(incomingData.voltage) + "," +
                         "\"i\":" + String(incomingData.current) + "," +
                         "\"w\":" + String(incomingData.power) + "," +
                         "\"t\":" + String(incomingData.temperature) + "," +
                         "\"l\":" + String(incomingData.light_intensity) + "}";

        // Push to EMQX if online, else save to EEPROM equivalent (LittleFS)
        if (WiFi.status() == WL_CONNECTED && mqttClient.connected()) {
            mqttClient.publish(mqtt_topic, payload.c_str());
        } else {
            saveBufferToFile(payload);
        }
    }

    // 4. Dynamic LCD Display State Updates
    lcd.setCursor(0, 0);
    if (displayScreen == 0) {
        lcd.print("V:" + String(incomingData.voltage, 1) + "V W:" + String(incomingData.power, 1) + "W  ");
        lcd.setCursor(0, 1);
        lcd.print("A:" + String(incomingData.current, 2) + "A T:" + String(incomingData.temperature, 1) + "C  ");
    } else {
        lcd.print("Light: " + String(incomingData.light_intensity, 1) + "%     ");
        lcd.setCursor(0, 1);
        DateTime now = rtc.now();
        
        // Format time properly with leading zeros
        char timeBuffer[10];
        sprintf(timeBuffer, "%02d:%02d:%02d", now.hour(), now.minute(), now.second());
        lcd.print("Time: ");
        lcd.print(timeBuffer);
        lcd.print("    ");
    }
    
    delay(100);
}
