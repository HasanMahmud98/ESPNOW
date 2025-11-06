/* ========= ESP-NOW MASTER =========
   - Arduino Core 3.x (IDF v5+)
   - Stores paired peers in NVS
   - Optional encryption
*/

#include <Arduino.h>
#include <WiFi.h>
#include <esp_now.h>
#include <esp_wifi.h>
#include <Preferences.h>

#define PAIR_BUTTON_PIN 27
#define PAIR_WINDOW_MS 30000
#define MAX_PEERS 50
bool RecivedStatus;
const int Satatusled1 = 4;    // First LED pin
const int Satatusled2 = 15;   // Second LED pin
// --- Encryption (optional) ---
bool USE_ENCRYPTION = false;
//uint8_t PMK_KEY[16] = {'M','y','S','e','c','r','e','t','K','e','y','1','2','3','4','5','6'};
uint8_t PMK_KEY[20] = "MySecretKey12345";   // exactly 16 bytes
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

struct PeerInfo {
  uint8_t mac[6];
  char name[16];
  bool active;
};

PeerInfo peers[MAX_PEERS];
int peerCount = 0;

bool pairingMode = false;
unsigned long pairingStartedAt = 0;
Preferences prefs;

// ---- Helpers ----
void printMac(const uint8_t *mac) {
  for (int i=0;i<6;i++){ if(i)Serial.print(":"); Serial.printf("%02X", mac[i]); }
}

int findPeer(const uint8_t *mac) {
  for (int i=0;i<peerCount;i++) if(!memcmp(peers[i].mac,mac,6)) return i;
  return -1;
}

void savePeersToNVS(){
  prefs.begin("peers", false);
  prefs.putBytes("list", peers, sizeof(peers));
  prefs.putInt("count", peerCount);
  prefs.end();
}

void loadPeersFromNVS(){
  prefs.begin("peers", true);
  peerCount = prefs.getInt("count",0);
  prefs.getBytes("list", peers, sizeof(peers));
  prefs.end();
  for(int i=0;i<peerCount;i++){
    esp_now_peer_info_t p = {};
    memcpy(p.peer_addr, peers[i].mac,6);
    p.channel = 0;
    p.encrypt = USE_ENCRYPTION;
    if(USE_ENCRYPTION) memcpy(p.lmk, PMK_KEY, 16);
    esp_now_add_peer(&p);
  }
}

bool addPeer(const uint8_t *mac, const char *name){
  if(peerCount>=MAX_PEERS) return false;
  if(findPeer(mac)!=-1) return true;
  memcpy(peers[peerCount].mac, mac,6);
  strncpy(peers[peerCount].name,name,15);
  peers[peerCount].active=true;

  esp_now_peer_info_t p={};
  memcpy(p.peer_addr, mac,6);
  p.channel=0;
  p.encrypt=USE_ENCRYPTION;
  if(USE_ENCRYPTION) memcpy(p.lmk, PMK_KEY, 16);
  esp_now_add_peer(&p);

  peerCount++;
  savePeersToNVS();
  return true;
}

// ---- Receive callback (new signature) ----
void onDataRecv(const esp_now_recv_info_t *info, const uint8_t *data, int len){
  if(len<1) return;
  MsgHeader msg;
  memcpy(&msg, data, min(len,(int)sizeof(MsgHeader)));
  const uint8_t *mac = info->src_addr;

  Serial.print("From "); printMac(mac);
  //Serial.printf(" | RSSI=%d | Type=%d -> ", info->rssi, msg.type);
  Serial.printf(" | RSSI=%d | Type=%d -> ", info->rx_ctrl->rssi, msg.type);
  if(msg.type==MSG_TYPE_PAIR_REQUEST){
    Serial.println("PAIR_REQUEST");
    if(pairingMode){
      char fname[16]={0};
      memcpy(fname, msg.payload, 15);
      if(addPeer(mac,fname)){
        Serial.printf("Paired with %s\n",fname);
        MsgHeader resp={};
        resp.type=MSG_TYPE_PAIR_RESPONSE;
        strncpy((char*)resp.payload,"OK",sizeof(resp.payload)-1);
        esp_now_send(mac,(uint8_t*)&resp,sizeof(resp));
      }
    }else Serial.println("Pair ignored (closed)");
  }
  else if(msg.type==MSG_TYPE_SENSOR_DATA){
    float val=0; memcpy(&val,msg.payload,sizeof(float));
    Serial.printf("SensorType=%d Value=%.2f\n",msg.sensorType,val);
    RecivedStatus = true;
  }
  else if(msg.type==MSG_TYPE_PING) Serial.println("PING");
  else {Serial.println("UNKNOWN");}
}

void setup(){
  Serial.begin(115200);
  pinMode(PAIR_BUTTON_PIN, INPUT);
  pinMode(Satatusled1, OUTPUT);
  pinMode(Satatusled2, OUTPUT);
  WiFi.mode(WIFI_STA);
  WiFi.disconnect();
  esp_wifi_set_channel(1, WIFI_SECOND_CHAN_NONE); // same channel as slaves
  esp_wifi_set_protocol(WIFI_IF_STA, WIFI_PROTOCOL_LR); // enable Long Range
  //WiFi.setTxPower(WIFI_POWER_20_5dBm); // max power
  WiFi.setTxPower((wifi_power_t)20.5);
  if(USE_ENCRYPTION) esp_now_set_pmk(PMK_KEY);

  if(esp_now_init()!=ESP_OK){
    Serial.println("ESP-NOW init failed!");
    while(true);
  }
  esp_now_register_recv_cb(onDataRecv);

  loadPeersFromNVS();
  Serial.printf("Loaded %d peers from NVS\n", peerCount);
  Serial.println("Press button to open 30s pairing window.");
}

void loop(){
  static bool prevBtn=HIGH;
  bool cur=digitalRead(PAIR_BUTTON_PIN);
  if(prevBtn==LOW && cur==HIGH){
    pairingMode=true; pairingStartedAt=millis();
    Serial.println("Pairing mode ON (30s)");
  }
  prevBtn=cur;

  if(pairingMode && millis()-pairingStartedAt>PAIR_WINDOW_MS){
    pairingMode=false; Serial.println("Pairing CLOSED");
  }

  static unsigned long lastDump=0;
  if(millis()-lastDump>10000){
    lastDump=millis();
    Serial.println("Peers:");
    for(int i=0;i<peerCount;i++){
      printMac(peers[i].mac);
      Serial.printf(" | name=%s | active=%d\n",peers[i].name,peers[i].active);
    }
  }
  if(RecivedStatus){RecivedStatus = false;digitalWrite(Satatusled2, HIGH); delay(200); digitalWrite(Satatusled2, LOW);delay(200);  }
  else {digitalWrite(Satatusled1, HIGH); delay(200); digitalWrite(Satatusled1, LOW);delay(200);  }
}
