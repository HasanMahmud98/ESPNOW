/* ========= ESP-NOW SLAVE (Long Range Mode) =========
   - Arduino Core 3.x
   - Supports 802.11 LR mode for extended range
   - Sends pairing request + fake sensor data
   - Saves master MAC to NVS for persistent pairing
*/

#include <Arduino.h>
#include <WiFi.h>
#include <esp_now.h>
#include <esp_wifi.h>
#include <Preferences.h>

#define PAIR_BUTTON_PIN 32
#define SENSOR_SEND_MS  100

// --- Encryption (optional, must match master) ---
bool USE_ENCRYPTION = false;
uint8_t PMK_KEY[16] = {'M','y','S','e','c','r','e','t','K','e','y','1','2','3','4','5'};

// --- Message types ---
#define MSG_TYPE_PAIR_REQUEST   1
#define MSG_TYPE_PAIR_RESPONSE  2
#define MSG_TYPE_SENSOR_DATA    3
#define MSG_TYPE_PING           4

struct __attribute__((packed)) MsgHeader {
  uint8_t type;
  uint8_t sensorType;
  uint8_t payload[28];
};

uint8_t masterMac[6] = {0};
bool paired = false;
bool broadcastPeerAdded = false;
Preferences prefs;

// Fixed broadcast address
uint8_t broadcastMac[] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};

// =====================================================================
// NVS helpers
// =====================================================================
void saveMasterToNVS() {
  prefs.begin("slave-config", false);
  prefs.putBytes("master-mac", masterMac, 6);
  prefs.putBool("paired", true);
  prefs.end();
  Serial.println("💾 Master MAC saved to NVS");
}

bool loadMasterFromNVS() {
  prefs.begin("slave-config", true);
  bool wasPaired = prefs.getBool("paired", false);
  if (wasPaired) {
    prefs.getBytes("master-mac", masterMac, 6);
    prefs.end();
    Serial.print("📂 Loaded master MAC from NVS: ");
    for (int i = 0; i < 6; i++) {
      if (i) Serial.print(":");
      Serial.printf("%02X", masterMac[i]);
    }
    Serial.println();
    return true;
  }
  prefs.end();
  return false;
}

// =====================================================================
// ESP-NOW peer handling
// =====================================================================
bool addMasterAsPeer() {
  esp_now_peer_info_t peerInfo = {};
  memcpy(peerInfo.peer_addr, masterMac, 6);
  peerInfo.channel = 1;                     // ⚙️ Ensure channel 1 (must match master)
  peerInfo.encrypt = USE_ENCRYPTION;
  if (USE_ENCRYPTION) memcpy(peerInfo.lmk, PMK_KEY, 16);

  esp_now_del_peer(masterMac); // remove if exists
  esp_err_t result = esp_now_add_peer(&peerInfo);
  if (result == ESP_OK) {
    Serial.println("✅ Master added as peer successfully");
    return true;
  } else {
    Serial.printf("❌ Failed to add master peer: %d\n", result);
    return false;
  }
}

bool addBroadcastPeer() {
  esp_now_peer_info_t peerInfo = {};
  memcpy(peerInfo.peer_addr, broadcastMac, 6);
  peerInfo.channel = 1; // LR requires matching channel
  peerInfo.encrypt = false;
  esp_err_t result = esp_now_add_peer(&peerInfo);
  if (result == ESP_OK) {
    Serial.println("✅ Broadcast peer added successfully");
    return true;
  } else {
    Serial.printf("❌ Failed to add broadcast peer: %d\n", result);
    return false;
  }
}

// =====================================================================
// ESP-NOW receive callback
// =====================================================================
void onDataRecv(const esp_now_recv_info_t *info, const uint8_t *data, int len) {
  if (len < 1) return;

  MsgHeader msg;
  memcpy(&msg, data, min(len, (int)sizeof(MsgHeader)));

  Serial.print("📩 Received message type: ");
  Serial.println(msg.type);

  if (msg.type == MSG_TYPE_PAIR_RESPONSE) {
    memcpy(masterMac, info->src_addr, 6);
    paired = true;

    Serial.print("🤝 Paired to master: ");
    for (int i = 0; i < 6; i++) {
      if (i) Serial.print(":");
      Serial.printf("%02X", masterMac[i]);
    }
    Serial.println();

    saveMasterToNVS();
    addMasterAsPeer();
  } else if (msg.type == MSG_TYPE_SENSOR_DATA || msg.type == MSG_TYPE_PING) {
    if (!paired) {
      memcpy(masterMac, info->src_addr, 6);
      paired = true;
      saveMasterToNVS();
      addMasterAsPeer();
      Serial.println("🔄 Auto-repaired with master based on incoming data");
    }
  }
}

// =====================================================================
// Send functions
// =====================================================================
void sendPairRequest() {
  if (!broadcastPeerAdded) {
    if (!addBroadcastPeer()) {
      Serial.println("❌ Cannot send pair request - no broadcast peer");
      return;
    }
  }
  MsgHeader req = {};
  req.type = MSG_TYPE_PAIR_REQUEST;
  const char *name = "Slave-LR";
  strncpy((char*)req.payload, name, sizeof(req.payload) - 1);

  esp_err_t result = esp_now_send(broadcastMac, (uint8_t*)&req, sizeof(req));
  if (result == ESP_OK) Serial.println("📡 Pair request sent (broadcast)");
  else Serial.printf("❌ Failed to send pair request: %d\n", result);
}

void sendSensorData(float val, uint8_t type) {
  if (!paired) {
    Serial.println("⚠️ Not paired - cannot send sensor data");
    return;
  }
  MsgHeader m = {};
  m.type = MSG_TYPE_SENSOR_DATA;
  m.sensorType = type;
  memcpy(m.payload, &val, sizeof(float));

  esp_err_t res = esp_now_send(masterMac, (uint8_t*)&m, sizeof(m));
  if (res == ESP_OK) {
    Serial.printf("📤 Sensor data sent: %.2f\n", val);
  } else {
    Serial.printf("❌ Send failed: %d\n", res);
  }
}

// =====================================================================
// Forget and reset pairing
// =====================================================================
void forgetMaster() {
  prefs.begin("slave-config", false);
  prefs.clear();
  prefs.end();

  memset(masterMac, 0, 6);
  paired = false;
  esp_now_del_peer(masterMac);

  Serial.println("🧹 Master forgotten. Need to pair again.");
}

// =====================================================================
// Setup
// =====================================================================
void setup() {
  Serial.begin(115200);
  delay(1000);
  Serial.println("🔧 ESP-NOW SLAVE (Long Range Mode)");

  pinMode(PAIR_BUTTON_PIN, INPUT_PULLUP);
  WiFi.mode(WIFI_STA);
  WiFi.disconnect();

  // Set Wi-Fi channel (must match master)
  esp_wifi_set_channel(1, WIFI_SECOND_CHAN_NONE);

  // Enable Long Range mode
  esp_err_t lr = esp_wifi_set_protocol(WIFI_IF_STA, WIFI_PROTOCOL_LR);
  if (lr == ESP_OK)
    Serial.println("✅ Long Range mode enabled (802.11 LR)");
  else
    Serial.printf("⚠️ Failed to enable LR mode: %d\n", lr);

  // Boost TX Power
  //WiFi.setTxPower(WIFI_POWER_20_5dBm);
   WiFi.setTxPower((wifi_power_t)20.5);
  // Initialize ESP-NOW
  if (esp_now_init() != ESP_OK) {
    Serial.println("❌ ESP-NOW init failed!");
    while (true) delay(1000);
  }

  if (USE_ENCRYPTION) esp_now_set_pmk(PMK_KEY);

  esp_now_register_recv_cb(onDataRecv);

  // Try to reconnect to saved master
  if (loadMasterFromNVS()) {
    if (addMasterAsPeer()) {
      paired = true;
      Serial.println("🔁 Auto-reconnected with saved master!");
      MsgHeader ping = {};
      ping.type = MSG_TYPE_PING;
      esp_now_send(masterMac, (uint8_t*)&ping, sizeof(ping));
      Serial.println("📡 Sent ping to verify connection");
    }
  }

  // Add broadcast peer
  broadcastPeerAdded = addBroadcastPeer();
  Serial.println("✅ Slave ready. Short press = pair, long press = forget master.");
}

// =====================================================================
// Loop
// =====================================================================
void loop() {
  static bool prevButton = HIGH;
  static unsigned long lastSend = 0;
  static unsigned long lastPairAttempt = 0;
  static bool pairButtonPressed = false;
  static unsigned long buttonPressStart = 0;
  static bool buttonHeld = false;

  bool curButton = digitalRead(PAIR_BUTTON_PIN);

  // Button press detect
  if (prevButton == HIGH && curButton == LOW) {
    buttonPressStart = millis();
    buttonHeld = false;
  }

  if (prevButton == LOW && curButton == HIGH) {
    if (!buttonHeld && (millis() - buttonPressStart < 5000))
      pairButtonPressed = true;
    buttonHeld = false;
  }

  if (curButton == LOW && !buttonHeld && (millis() - buttonPressStart >= 5000)) {
    buttonHeld = true;
    forgetMaster();
  }

  prevButton = curButton;

  if (pairButtonPressed) {
    pairButtonPressed = false;
    Serial.println("🔘 Pair button pressed: sending pair request...");
    sendPairRequest();
  }

  // Send fake sensor data every SENSOR_SEND_MS
  if (paired && millis() - lastSend > SENSOR_SEND_MS) {
    lastSend = millis();
    float temp = random(200, 350) / 10.0;
    sendSensorData(temp, 1);
  }

  static unsigned long lastStatus = 0;
  if (!paired && millis() - lastStatus > 10000) {
    lastStatus = millis();
    Serial.println("⚙️ Not paired. Press button to send pair request.");
  }
}
