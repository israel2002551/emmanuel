#include <esp_now.h>
#include <WiFi.h>
#include <Wire.h>
#include <OneWire.h>
#include <DallasTemperature.h>

// Pin Definitions
#define ONE_WIRE_BUS 4  // DS18B20 Data Pin
#define LDR_PIN 0       // Analog Pin for LDR
#define I2C_SDA 8
#define I2C_SCL 9

// INA228 Registers & Config (Simplified Basic Read)
#define INA228_ADDR 0x40
#define INA228_VBUS 0x05
#define INA228_CURRENT 0x07
#define INA228_POWER 0x08

// Receiver MAC Address (Replace with your Inside Hub's actual MAC address)
uint8_t broadcastAddress[] = {0x24, 0xDC, 0xC3, 0xAA, 0xBB, 0xCC};

// Data Structure matching the Hub
typedef struct struct_message {
    float voltage;
    float current;
    float power;
    float temperature;
    float light_intensity;
} struct_message;

struct_message sensorData;
esp_now_peer_info_t peerInfo;

OneWire oneWire(ONE_WIRE_BUS);
DallasTemperature sensors(&oneWire);

// Helper function to read INA228 via I2C
float readINA228Register(uint8_t reg, float conversionFactor) {
    Wire.beginTransmission(INA228_ADDR);
    Wire.write(reg);
    if (Wire.endTransmission() != 0) return 0.0;
    
    Wire.requestFrom(INA228_ADDR, 3); // INA228 uses 24-bit registers
    if (Wire.available() == 3) {
        long value = (Wire.read() << 16) | (Wire.read() << 8) | Wire.read();
        // Handle sign extension if negative for bidirectional current
        if (value & 0x800000) value |= 0xFF000000; 
        return value * conversionFactor;
    }
    return 0.0;
}

void OnDataSent(const uint8_t *mac_addr, esp_now_send_status_t status) {
    Serial.print("\r\nLast Packet Send Status:\t");
    Serial.println(status == ESP_NOW_SEND_SUCCESS ? "Delivery Success" : "Delivery Fail");
}

void setup() {
    Serial.begin(115200);
    Wire.begin(I2C_SDA, I2C_SCL);
    sensors.begin();
    
    WiFi.mode(WIFI_STA);

    if (esp_now_init() != ESP_OK) {
        Serial.println("Error initializing ESP-NOW");
        return;
    }

    esp_now_register_send_cb(OnDataSent);
    
    memcpy(peerInfo.peer_addr, broadcastAddress, 6);
    peerInfo.channel = 0;  
    peerInfo.encrypt = false;
    
    if (esp_now_add_peer(&peerInfo) != ESP_OK) {
        Serial.println("Failed to add peer");
        return;
    }
}

void loop() {
    // 1. Read DS18B20 Temperature
    sensors.requestTemperatures();
    sensorData.temperature = sensors.getTempCByIndex(0);

    // 2. Read LDR and convert to percentage (Assuming 12-bit ADC: 0-4095)
    int ldrRaw = analogRead(LDR_PIN);
    sensorData.light_intensity = (1.0 - ((float)ldrRaw / 4095.0)) * 100.0; // Invert depending on circuit wiring

    // 3. Read Telemetry from INA228 (Conversion values depend on your shunt resistor calibration)
    sensorData.voltage = readINA228Register(INA228_VBUS, 0.0001953125); // Example LSB scaling
    sensorData.current = readINA228Register(INA228_CURRENT, 0.00001);   
    sensorData.power = readINA228Register(INA228_POWER, 0.0002);

    // Send packet via ESP-NOW
    esp_err_t result = esp_now_send(broadcastAddress, (uint8_t *) &sensorData, sizeof(sensorData));
    
    if (result == ESP_OK) {
        Serial.println("Sent with success");
    } else {
        Serial.println("Error sending the data");
    }

    delay(5000); // Sample transmission pace
}
