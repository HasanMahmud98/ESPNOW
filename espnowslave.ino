/* ========= ESP-NOW SLAVE =========
   - Arduino Core 3.x
   - Sends pairing request + fake sensor data
   - Saves master MAC to NVS for persistent pairing
*/

#include <Arduino.h>
#include <WiFi.h>
#include <esp_now.h>
#include <Preferences.h>

#define PAIR_BUTTON_PIN 32
#define SENSOR_SEND_MS  100

// --- Encryption (must match master if used) ---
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

// Save master MAC to NVS
void saveMasterToNVS() {
  prefs.begin("slave-config", false);
  prefs.putBytes("master-mac", masterMac, 6);
  prefs.putBool("paired", true);
  prefs.end();
  Serial.println("Master MAC saved to NVS");
}

// Load master MAC from NVS
bool loadMasterFromNVS() {
  prefs.begin("slave-config", true);
  bool wasPaired = prefs.getBool("paired", false);
  if (wasPaired) {
    prefs.getBytes("master-mac", masterMac, 6);
    prefs.end();
    
    Serial.print("Loaded master MAC from NVS: ");
    for(int i = 0; i < 6; i++) { 
      if(i) Serial.print(":"); 
      Serial.printf("%02X", masterMac[i]); 
    }
    Serial.println();
    return true;
  }
  prefs.end();
  return false;
}

// Add master as peer for communication
bool addMasterAsPeer() {
  esp_now_peer_info_t peerInfo = {};
  memcpy(peerInfo.peer_addr, masterMac, 6);
  peerInfo.channel = 0;
  peerInfo.encrypt = USE_ENCRYPTION;
  if(USE_ENCRYPTION) {
    memcpy(peerInfo.lmk, PMK_KEY, 16);
  }
  
  // First try to delete existing peer if any
  esp_now_del_peer(masterMac);
  
  esp_err_t result = esp_now_add_peer(&peerInfo);
  if (result == ESP_OK) {
    Serial.println("Master added as peer successfully");
    return true;
  } else {
    Serial.printf("Failed to add master peer: %d\n", result);
    return false;
  }
}

void onDataRecv(const esp_now_recv_info_t *info, const uint8_t *data, int len) {
  if(len < 1) return;
  
  MsgHeader msg; 
  memcpy(&msg, data, min(len, (int)sizeof(MsgHeader)));
  
  Serial.print("Received message type: ");
  Serial.println(msg.type);
  
  if(msg.type == MSG_TYPE_PAIR_RESPONSE) {
    memcpy(masterMac, info->src_addr, 6);
    paired = true;
    
    Serial.print("Paired to master: ");
    for(int i = 0; i < 6; i++) { 
      if(i) Serial.print(":"); 
      Serial.printf("%02X", masterMac[i]); 
    }
    Serial.println();
    
    // Save master MAC to NVS
    saveMasterToNVS();
    
    // Add master as peer
    addMasterAsPeer();
  } else if (msg.type == MSG_TYPE_SENSOR_DATA || msg.type == MSG_TYPE_PING) {
    // If we're receiving any data from master, we're still connected
    if (!paired) {
      // Auto-repair if we receive data but think we're not paired
      memcpy(masterMac, info->src_addr, 6);
      paired = true;
      saveMasterToNVS();
      addMasterAsPeer();
      Serial.println("Auto-repaired with master based on incoming data");
    }
  }
}

bool addBroadcastPeer() {
  esp_now_peer_info_t peerInfo = {};
  memcpy(peerInfo.peer_addr, broadcastMac, 6);
  peerInfo.channel = 0;
  peerInfo.encrypt = false; // Broadcast doesn't use encryption
  
  esp_err_t result = esp_now_add_peer(&peerInfo);
  if (result == ESP_OK) {
    Serial.println("Broadcast peer added successfully");
    return true;
  } else {
    Serial.printf("Failed to add broadcast peer: %d\n", result);
    return false;
  }
}

void sendPairRequest() {
  if (!broadcastPeerAdded) {
    if (!addBroadcastPeer()) {
      Serial.println("Cannot send pair request - no broadcast peer");
      return;
    }
  }
  
  MsgHeader req = {};
  req.type = MSG_TYPE_PAIR_REQUEST;
  const char *name = "Slave-03";
  strncpy((char*)req.payload, name, sizeof(req.payload) - 1);
  
  esp_err_t result = esp_now_send(broadcastMac, (uint8_t*)&req, sizeof(req));
  if (result == ESP_OK) {
    Serial.println("Pair request sent successfully (broadcast)");
  } else {
    Serial.printf("Failed to send pair request: %d\n", result);
  }
}

void sendSensorData(float val, uint8_t type) {
  if(!paired) { 
    Serial.println("Not paired - cannot send sensor data"); 
    return; 
  }
  
  MsgHeader m = {};
  m.type = MSG_TYPE_SENSOR_DATA;
  m.sensorType = type;
  memcpy(m.payload, &val, sizeof(float));
  
  esp_err_t res = esp_now_send(masterMac, (uint8_t*)&m, sizeof(m));
  if(res == ESP_OK) {
    Serial.print("Sensor data sent: ");
    Serial.println(val);
  } else {
    Serial.printf("Send failed: %d\n", res);
    
    // If send fails repeatedly, we might need to repair
    static int sendFailCount = 0;
    sendFailCount++;
    if (sendFailCount > 3) {
      Serial.println("Multiple send failures - might need to repair");
      paired = false;
      sendFailCount = 0;
    }
  }
}

// Forget master and clear NVS (for testing)
void forgetMaster() {
  prefs.begin("slave-config", false);
  prefs.clear();
  prefs.end();
  
  memset(masterMac, 0, 6);
  paired = false;
  esp_now_del_peer(masterMac);
  
  Serial.println("Master forgotten. Need to pair again.");
}

void setup() {
  Serial.begin(115200);
  delay(1000); // Give serial time to initialize
  
  Serial.println("Slave starting...");
  
  pinMode(PAIR_BUTTON_PIN, INPUT_PULLUP);
  WiFi.mode(WIFI_STA);
  
  // Get MAC address for debugging
  Serial.print("Slave MAC: ");
  Serial.println(WiFi.macAddress());
  
  WiFi.disconnect();
  //Wifi.setTxPower()
 // WiFi.setTxPower(WIFI_POWER_20_5dBm);
  WiFi.setTxPower((wifi_power_t)20.5);

  if(USE_ENCRYPTION) {
    esp_now_set_pmk(PMK_KEY);
  }

  esp_err_t initResult = esp_now_init();
  if(initResult != ESP_OK) {
    Serial.printf("ESP-NOW init failed: %d\n", initResult);
    while(true) {
      delay(1000);
    }
  }
  
  esp_now_register_recv_cb(onDataRecv);
  
  // Try to load existing master from NVS
  if (loadMasterFromNVS()) {
    Serial.println("Found saved master, attempting to reconnect...");
    if (addMasterAsPeer()) {
      paired = true;
      Serial.println("Auto-reconnected with saved master!");
      
      // Send a ping to verify connection
      MsgHeader ping = {};
      ping.type = MSG_TYPE_PING;
      esp_now_send(masterMac, (uint8_t*)&ping, sizeof(ping));
      Serial.println("Sent ping to verify connection");
    } else {
      Serial.println("Failed to reconnect with saved master");
      paired = false;
    }
  }
  
  // Add broadcast peer on startup (for pairing)
  broadcastPeerAdded = addBroadcastPeer();

  Serial.println("Slave ready. Press button to pair if not auto-connected.");
  Serial.println("Hold button for 5 seconds to forget current master.");
}

void loop() {
  static bool prevButton = HIGH;
  static unsigned long lastSend = 0;
  static unsigned long lastPairAttempt = 0;
  static bool pairButtonPressed = false;
  static unsigned long buttonPressStart = 0;
  static bool buttonHeld = false;

  // Handle pair button with debouncing and long press detection
  bool curButton = digitalRead(PAIR_BUTTON_PIN);
  
  // Button pressed
  if (prevButton == HIGH && curButton == LOW) {
    buttonPressStart = millis();
    buttonHeld = false;
  }
  
  // Button released
  if (prevButton == LOW && curButton == HIGH) {
    if (!buttonHeld && (millis() - buttonPressStart < 5000)) {
      // Short press - send pair request
      pairButtonPressed = true;
    }
    buttonHeld = false;
  }
  
  // Long press detection (5 seconds)
  if (curButton == LOW && !buttonHeld && (millis() - buttonPressStart >= 5000)) {
    buttonHeld = true;
    forgetMaster();
    Serial.println("Master forgotten. Press button shortly to pair with new master.");
  }
  
  prevButton = curButton;

  // Send pair request if button was pressed (short press)
  if (pairButtonPressed) {
    pairButtonPressed = false;
    Serial.println("Pair button pressed: sending pair request");
    sendPairRequest();
  }

  // Periodically send sensor data if paired
  if (paired && millis() - lastSend > SENSOR_SEND_MS) {
    lastSend = millis();
    float temp = random(200, 350) / 10.0; // fake 20.0–35.0°C
    sendSensorData(temp, 1);
  }

  // If not paired, periodically remind user
  static unsigned long lastStatus = 0;
  if (!paired && millis() - lastStatus > 10000) {
    lastStatus = millis();
    Serial.println("Not paired. Press button to send pair request.");
  }
}