#include <WiFi.h>
#include <WebServer.h>
#include "mbedtls/sha256.h"

/////////////////////
// WIFI CONFIG
/////////////////////
const char* ssid = "SSID";
const char* password = "PASS";

IPAddress STATIC_IP(192,168,0,2);
IPAddress GATEWAY(192,168,0,1);
IPAddress SUBNET(255,255,255,0);
IPAddress primaryDNS(9,9,9,9);
IPAddress secondaryDNS(8,8,8,8);

WebServer server(80);

/////////////////////
// ENTROPY CONFIG
/////////////////////
int floatingPins[] = {32,33,34,35,36,37,38,39};
const int numPins = 8;

#define POOL_SIZE 1024
uint8_t entropyPool[POOL_SIZE];
uint16_t poolIndex = 0;

/////////////////////
// HEALTH VARIABLES
/////////////////////
uint32_t lastRaw = 0;
bool fipsFail = false;
bool rctFail = false;

uint32_t totalBits = 0;
uint32_t totalOnes = 0;
float bitBias = 0;

uint32_t currentRandom = 0;
uint32_t previousRandom = 0;

uint32_t generationCounter = 0;
unsigned long lastReport = 0;

#define ENTROPY_HISTORY 60
float entropyHistory[ENTROPY_HISTORY];
int entropyIndex = 0;

/////////////////////
// GPIO LED MAPPING
/////////////////////
const int ledMonobit = 12;
const int ledRuns = 13;
const int ledFreq = 14;
const int ledAutoCorr = 15;
const int ledCumSum = 16;
const int ledRCT = 17;
const int ledFlicker = 18;
const int ledBlink = 19;
const int ledWiFi = 2;
const int ledHealth = 21;
const int ledWeb = 4;

/////////////////////
// NOISE COLLECTION
/////////////////////
uint32_t gatherNoise(){
  uint32_t mix = 0;
  for(int i=0;i<numPins;i++){
    mix ^= analogRead(floatingPins[i]);
  }
  mix ^= esp_random() ^ micros();
  return mix;
}

/////////////////////
// POOL MANAGEMENT
/////////////////////
void addToPool(uint32_t v){
  for(int i=0;i<4;i++){
    entropyPool[poolIndex++] ^= (v>>(8*i)) & 0xFF;
    if(poolIndex >= POOL_SIZE) poolIndex = 0;
  }
}

void whitenPool(){
  uint8_t hash[32];
  mbedtls_sha256(entropyPool, POOL_SIZE, hash, 0);
  for(int i=0;i<32;i++)
    entropyPool[i] ^= hash[i];
}

/////////////////////
// RANDOM EXTRACTION
/////////////////////
String generateSecureString(int len){
  whitenPool();
  String s="";
  for(int i=0;i<len;i++){
    uint8_t b = entropyPool[(poolIndex+i)%POOL_SIZE];
    s += char((b%94)+33); // printable ASCII
  }
  poolIndex = (poolIndex+len)%POOL_SIZE;
  return s;
}

/////////////////////
// TEST FUNCTIONS
/////////////////////
bool testMonobit(uint32_t val){
  int ones=0;
  for(int i=0;i<32;i++) if(val & (1<<i)) ones++;
  return ones>=12 && ones<=20; // simplified threshold
}

bool testRuns(uint32_t val){
  int prev=(val&1);
  int runs=1;
  for(int i=1;i<32;i++){
    int b=(val>>i)&1;
    if(b!=prev) runs++;
    prev=b;
  }
  return runs>=6 && runs<=26; // example threshold
}

bool testFrequency(uint32_t val){
  int ones=0;
  for(int i=0;i<32;i++) if(val & (1<<i)) ones++;
  float freq=(float)ones/32.0;
  return freq>=0.4 && freq<=0.6;
}

bool testAutocorr(uint32_t val){
  int count=0;
  for(int i=0;i<31;i++){
    int b1=(val>>i)&1;
    int b2=(val>>(i+1))&1;
    if(b1==b2) count++;
  }
  return count<20;
}

bool testCumSum(uint32_t val){
  int sum=0;
  for(int i=0;i<32;i++){
    sum += ((val>>i)&1)?1:-1;
    if(abs(sum)>20) return false;
  }
  return true;
}

/////////////////////
// HEALTH CHECKS
/////////////////////
void healthTests(uint32_t raw){
  // FIPS repeated value check
  if(raw == lastRaw) fipsFail = true;
  lastRaw = raw;

  // Bias calculation
  for(int i=0;i<32;i++) if(raw & (1<<i)) totalOnes++;
  totalBits += 32;
  bitBias = (float)totalOnes/totalBits;

  // RCT test: check if bit bias is within threshold
  rctFail = (bitBias>0.6 || bitBias<0.4);

  // Update LEDs
  digitalWrite(ledMonobit,testMonobit(raw)?HIGH:LOW);
  digitalWrite(ledRuns,testRuns(raw)?HIGH:LOW);
  digitalWrite(ledFreq,testFrequency(raw)?HIGH:LOW);
  digitalWrite(ledAutoCorr,testAutocorr(raw)?HIGH:LOW);
  digitalWrite(ledCumSum,testCumSum(raw)?HIGH:LOW);
  digitalWrite(ledRCT,!rctFail?HIGH:LOW);

  // General health LED
  digitalWrite(ledHealth,(!(fipsFail||rctFail))?HIGH:LOW);

  // Blink on generation
  digitalWrite(ledBlink,HIGH);
  delay(10);
  digitalWrite(ledBlink,LOW);

  // Flicker LED
  digitalWrite(ledFlicker,HIGH);
  delay(2);
  digitalWrite(ledFlicker,LOW);
}

/////////////////////
// WEB DASHBOARD
/////////////////////
void handleRoot() {
  String page = R"rawliteral(
<!DOCTYPE html>
<html>
<head>
<title>ESP32 TRNG Dashboard</title>
</head>
<body>
<h2>ESP32 Advanced TRNG</h2>
<p><b>Pool Fill:</b> <span id="pool"></span></p>
<p><b>Bit Bias:</b> <span id="bias"></span></p>
<p><b>Entropy/bit:</b> <span id="entropy"></span></p>
<p><b>FIPS:</b> <span id="fips"></span></p>
<p><b>RCT:</b> <span id="rct"></span></p>
<p><b>Monobit Test:</b> <span id="mono"></span> <span id="monoProof"></span></p>
<p><b>Runs Test:</b> <span id="runs"></span> <span id="runsProof"></span></p>
<p><b>Frequency Test:</b> <span id="freq"></span></p>
<p><b>Autocorrelation Test:</b> <span id="autocorr"></span></p>
<p><b>Cumulative Sum Test:</b> <span id="cumsum"></span></p>
<p><b>Current Number:</b> <span id="current"></span></p>

<input id="len" value="16">
<button onclick="gen()">Generate String</button>
<p id="out"></p>
<button onclick="coinFlip()">Coin Flip</button>
<p id="coin"></p>

<script>
async function update(){
  const r=await fetch("/api/realtime");
  const j=await r.json();

  document.getElementById("pool").innerText = j.pool;
  document.getElementById("bias").innerText = j.bias;
  document.getElementById("entropy").innerText = j.entropy;
  document.getElementById("fips").innerText = j.fips;
  document.getElementById("rct").innerText = j.rct;

  document.getElementById("mono").innerText = j.monobit;
  document.getElementById("monoProof").innerText = j.monobitProof;

  document.getElementById("runs").innerText = j.runs;
  document.getElementById("runsProof").innerText = j.runsProof;

  document.getElementById("freq").innerText = j.freq;
  document.getElementById("autocorr").innerText = j.autocorr;
  document.getElementById("cumsum").innerText = j.cumsum;
  document.getElementById("current").innerText = j.current;
}

setInterval(update,1000);

async function gen(){
 const l = document.getElementById("len").value;
 const r = await fetch("/api/gen?len=" + l);
 const j = await r.json();
 document.getElementById("out").innerText = j.string;
}

async function coinFlip(){
 const r = await fetch("/api/coin");
 const j = await r.json();
 document.getElementById("coin").innerText = j.result;
}
</script>
</body>
</html>
)rawliteral";
  server.send(200,"text/html",page);
}

/////////////////////
// API ENDPOINTS
/////////////////////
void handleStatus(){
  float entropyPerBit = -bitBias*log2(bitBias) - (1-bitBias)*log2(1-bitBias);
  String health = (fipsFail||rctFail)?"FAIL":"OK";

  String json="{";
  json+="\"pool\":\""+String(poolIndex*100/POOL_SIZE)+"%\",";
  json+="\"bias\":\""+String(bitBias,4)+"\",";
  json+="\"entropy\":\""+String(entropyPerBit,4)+"\",";
  json+="\"rate\":\""+String(generationCounter)+" samples/sec\",";
  json+="\"fips\":\""+String(fipsFail?"FAIL":"OK")+"\",";
  json+="\"rct\":\""+String(rctFail?"FAIL":"OK")+"\",";
  json+="\"health\":\""+health+"\",";
  json+="\"current\":\""+String(currentRandom)+"\"";
  json+="}";
  server.send(200,"application/json",json);
  generationCounter=0;
}

void handleRealtime(){
  float entropyPerBit = -bitBias*log2(bitBias) - (1-bitBias)*log2(1-bitBias);
  String json="{";
  json+="\"pool\":\""+String(poolIndex*100/POOL_SIZE)+"%\",";
  json+="\"bias\":\""+String(bitBias,4)+"\",";
  json+="\"entropy\":\""+String(entropyPerBit,4)+"\",";
  json+="\"fips\":\""+String(fipsFail?"FAIL":"OK")+"\",";
  json+="\"rct\":\""+String(rctFail?"FAIL":"OK")+"\",";
  json+="\"monobit\":\""+String(testMonobit(currentRandom)?"PASS":"FAIL")+"\",";
  json+="\"monobitProof\":\""+String(currentRandom,HEX)+"\",";
  json+="\"runs\":\""+String(testRuns(currentRandom)?"PASS":"FAIL")+"\",";
  json+="\"runsProof\":\""+String(currentRandom,HEX)+"\",";
  json+="\"freq\":\""+String(testFrequency(currentRandom)?"PASS":"FAIL")+"\",";
  json+="\"autocorr\":\""+String(testAutocorr(currentRandom)?"PASS":"FAIL")+"\",";
  json+="\"cumsum\":\""+String(testCumSum(currentRandom)?"PASS":"FAIL")+"\",";
  json+="\"current\":\""+String(currentRandom)+"\"";
  json+="}";
  server.send(200,"application/json",json);
}

void handleGen(){
  if(!server.hasArg("len")) {
    server.send(400,"text/plain","Missing len");
    return;
  }
  int len = server.arg("len").toInt();
  String s = generateSecureString(len);
  server.send(200,"application/json","{\"string\":\""+s+"\"}");
}

void handleCoin(){
  bool flip = false;
  uint32_t compare = previousRandom;
  flip = (currentRandom & 1) ^ (compare & 1);
  previousRandom = currentRandom;
  server.send(200,"application/json","{\"result\":\""+String(flip?"TRUE":"FALSE")+"\"}");
}

/////////////////////
// SETUP
/////////////////////
void setup(){
  Serial.begin(115200);
  delay(1500);

  Serial.println("\n===== ESP32 TRNG BOOT =====");
  Serial.printf("Chip Revision: %d\n", ESP.getChipRevision());
  Serial.printf("Free Heap: %d bytes\n", ESP.getFreeHeap());

  Serial.println("Initializing floating GPIOs...");
  for(int i=0;i<numPins;i++){
    pinMode(floatingPins[i],INPUT);
    Serial.printf("GPIO %d ready\n", floatingPins[i]);
  }

  Serial.println("Initializing LEDs...");
  for(int i=12;i<=22;i++) pinMode(i,OUTPUT);

  Serial.println("Connecting to WiFi with static IP...");
  WiFi.mode(WIFI_STA);
  WiFi.config(STATIC_IP,GATEWAY,SUBNET,primaryDNS,secondaryDNS);
  WiFi.begin(ssid,password);

  unsigned long startAttempt = millis();
  while(WiFi.status() != WL_CONNECTED){
    Serial.printf("WiFi Status: %d\n", WiFi.status());
    digitalWrite(ledWiFi,LOW);
    delay(1000);
    if(millis() - startAttempt > 20000){
      Serial.println("WiFi FAILED after 20s.");
      break;
    }
  }

  if(WiFi.status() == WL_CONNECTED){
    Serial.println("WiFi CONNECTED");
    digitalWrite(ledWiFi,HIGH);
    Serial.print("IP: "); Serial.println(WiFi.localIP());
  } else {
    Serial.println("WiFi connection failed.");
  }

  server.on("/",handleRoot);
  server.on("/api/status",handleStatus);
  server.on("/api/realtime",handleRealtime);
  server.on("/api/gen",handleGen);
  server.on("/api/coin",handleCoin);
  server.begin();
  digitalWrite(ledWeb,HIGH);

  Serial.println("Webserver started.");
  Serial.println("===== SYSTEM READY =====\n");
}

/////////////////////
// LOOP
/////////////////////
void loop(){
  server.handleClient();

  uint32_t raw = gatherNoise();
  currentRandom = raw;
  healthTests(raw);
  addToPool(raw);

  generationCounter++;

  float entropyPerBit = -bitBias*log2(bitBias) - (1-bitBias)*log2(1-bitBias);
  entropyHistory[entropyIndex++] = entropyPerBit;
  if(entropyIndex >= ENTROPY_HISTORY) entropyIndex = 0;

  if(millis()-lastReport>1000){
    Serial.println("----- ENTROPY STATUS -----");
    Serial.printf("Current Number: %u\n", currentRandom);
    Serial.printf("Pool Fill: %d%%\n", poolIndex*100/POOL_SIZE);
    Serial.printf("Bit Bias: %.5f\n", bitBias);
    Serial.printf("Entropy/bit: %.5f\n", entropyPerBit);
    Serial.printf("Samples/sec: %lu\n", generationCounter);
    Serial.printf("FIPS: %s\n", fipsFail?"FAIL":"OK");
    Serial.printf("RCT: %s\n", rctFail?"FAIL":"OK");
    Serial.printf("Monobit: %s\n", testMonobit(currentRandom)?"PASS":"FAIL");
    Serial.printf("Runs: %s\n", testRuns(currentRandom)?"PASS":"FAIL");
    Serial.printf("Frequency: %s\n", testFrequency(currentRandom)?"PASS":"FAIL");
    Serial.printf("Autocorrelation: %s\n", testAutocorr(currentRandom)?"PASS":"FAIL");
    Serial.printf("Cumulative Sum: %s\n", testCumSum(currentRandom)?"PASS":"FAIL");
    Serial.println("--------------------------\n");

    generationCounter = 0;
    lastReport = millis();
  }
}