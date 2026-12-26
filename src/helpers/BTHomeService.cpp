#include "BTHomeService.h"

#if defined(ESP32) or defined(NRF52_PLATFORM)

#include "TagHelper.h"
#include "AutoPower.h"

BTHomeService bthomeService;

char *_name = nullptr;
char *_nodeIdStr = nullptr;
bool _isEnabled = false;
uint32_t _interval_seconds = 10;
BTHomeType _type = BTHOME_NONE;
AutoPower *_autoPower = nullptr;

static char *keyIsEnabled = "bthome.enabled";
static char *keyInterval = "bthome.interval";

#if defined(NRF52_PLATFORM)
bool _bluefruitAdvertising = false;
#endif

void BTHomeService::setType(BTHomeType type) {
  _type = type;
}

void BTHomeService::setAutoPower(AutoPower *autoPower) {
  _autoPower = autoPower;
}

// Allow caller to set a delegate that will provide MCU temperature
void BTHomeService::setMCUTemperatureDelegate(float (*delegate)()) {
  getMCUTemperature = delegate;
}

void BTHomeService::setTXPowerDelegate(int8_t (*delegate)()) {
  getTXPower = delegate;
}

void BTHomeService::setNoiseFloorDelegate(int8_t (*delegate)()) {
  getNoiseFloor = delegate;
}

void BTHomeService::on() {
  if (isEnabled()) {
    return;
  }
  tagHelper.setValue(keyIsEnabled, "1");
  resetPacketCounter();
  resetNeighboursSNR();
  init(_name, _nodeIdStr);
}

void BTHomeService::off() {
  if (!isEnabled()) {
    return;
  }
  tagHelper.setValue(keyIsEnabled, "0");
  deinit();
}

bool BTHomeService::isEnabled() {
  return _isEnabled;
}

uint32_t BTHomeService::getIntervalSeconds() {
  return _interval_seconds;
}

void BTHomeService::setIntervalSeconds(uint32_t interval) {
  _interval_seconds = interval;
  char buffer[10];
  sprintf(buffer, "%u", interval);
  tagHelper.setValue(keyInterval, buffer);
}

void BTHomeService::init(const char *deviceName, const char *nodeIdStr) {
  // Check for null deviceName
  if (deviceName == nullptr) {
    Serial.println("Error: deviceName is null");
    return;
  }
  // Check for null nodeIdStr
  if (nodeIdStr == nullptr) {
    Serial.println("Error: nodeIdStr is null");
    return;
  }
  // Store the device name for later use
  if (_name != nullptr) {
    free(_name);
  }
  _name = strdup(deviceName);
  if (_nodeIdStr != nullptr) {
    free(_nodeIdStr);
  }
  _nodeIdStr = strdup(nodeIdStr);

  Serial.printf("Initializing BTHomeService with deviceName=%s\n", _name);
  Serial.printf("Node ID string: %s\n", _nodeIdStr);

  // Load the interval from tagHelper
  _interval_seconds = atoi(tagHelper.getValue(keyInterval, "10"));
  Serial.printf("Interval seconds: %u\n", _interval_seconds);

  // Initialise _isEnabled based on the value stored in tagHelper, needed for first call
  _isEnabled = strcmp(tagHelper.getValue(keyIsEnabled, "1"), "1") == 0;
  Serial.printf("BTHomeService isEnabled: %d\n", _isEnabled);

  // If the service is not enabled, we should not proceed with initialization
  if (!isEnabled()) {
    return;
  }

  // Clear old adverts and add ourselves
  clearAdverts();
  onAdvertReceived(_nodeIdStr, _name);

  if (isInitialized) return;

#if defined(ESP32)
  BLEDevice::init(_name);

  // Disable address privacy so the MAC remains static across advert cycles
  esp_ble_gap_config_local_privacy(false);

  pAdvertising = BLEDevice::getAdvertising();
  if (pAdvertising == nullptr) {
    Serial.println("Failed to get BLE advertising instance");
    return;
  }

  // Configure advertising parameters
  pAdvertising->setScanResponse(false);
  pAdvertising->setMinInterval(0x20); // 20ms advertising interval
  pAdvertising->setMaxInterval(0x40); // 40ms advertising interval

  // Ensure scan responses are completely disabled so the entire 13-byte array goes out in a single primary
  // advertisement frame
  pAdvertising->setScanResponse(false);
#endif

#if defined(NRF52_PLATFORM)
  static bool bluefruitBegun = false;
  if (!bluefruitBegun) {
    Bluefruit.begin();
    bluefruitBegun = true;
  }

  Bluefruit.setName(_name);
  Bluefruit.setTxPower(8); // Max +8 dBm on nRF52840 (+4 dBm on nRF52832)

  // Configure static two-stage advertising parameters:
  // Fast mode: 32 * 0.625ms = 20ms (for 2 seconds)
  // Slow mode: 320 * 0.625ms = 200ms (after 2 seconds)
  Bluefruit.Advertising.restartOnDisconnect(true);
  Bluefruit.Advertising.setInterval(32, 320);
  Bluefruit.Advertising.setFastTimeout(2);
#endif

  resetPacketCounter();
  resetNeighboursSNR();
  isInitialized = true;
  Serial.printf("BTHomeService initialized: %d\n", isInitialized);
}

// Opposite of init
void BTHomeService::deinit() {
  if (!isEnabled()) return;

#if defined(ESP32)
  BLEDevice::deinit();
#endif

#if defined(NRF52_PLATFORM)
  Bluefruit.Advertising.stop();
#endif

  isInitialized = false;
  _isEnabled = false;
}

void BTHomeService::resetPacketCounter() {
  packetsSinceReset = 0;
  lastResetTime = millis();
}

void BTHomeService::incrementPacketCounter() {
  packetsSinceReset++;
}

void BTHomeService::resetNeighboursSNR() {
  // Zero out id and SNR for all neighbours
  for (int i = 0; i < BTHOME_MAX_NEIGHBOURS; i++) {
    neighbours[i].id[0] = '\0';
    neighbours[i].snr = 0.0f;
  }
}

void BTHomeService::removeFirstNeighbour() {
  for (int i = 0; i < BTHOME_MAX_NEIGHBOURS - 1; i++) {
    neighbours[i] = neighbours[i + 1];
  }
  neighbours[BTHOME_MAX_NEIGHBOURS - 1].id[0] = '\0';
  neighbours[BTHOME_MAX_NEIGHBOURS - 1].snr = 0.0f;
}

void BTHomeService::updateNeighboursSNR(char *from, float snr) {
  // Bail out early if from is 0 (invalid)
  if (from == 0) return;
  bool handled = false;
  // If we already know about this neighbour, update its SNR; otherwise, add it to the list
  for (int i = 0; i < BTHOME_MAX_NEIGHBOURS; i++) {
    if (strcmp(neighbours[i].id, from) == 0) {
      // Only update if higher SNR than previously recorded
      if (snr > neighbours[i].snr) {
        neighbours[i].snr = snr;
      }
      handled = true;
      break;
    }
  }
  if (handled) return;
  // If we didn't find the neighbour, add it to the first empty slot
  for (int i = 0; i < BTHOME_MAX_NEIGHBOURS; i++) {
    if (neighbours[i].id[0] == '\0') {
      snprintf(neighbours[i].id, sizeof(neighbours[i].id), "%s", from);
      neighbours[i].id[sizeof(neighbours[i].id) - 1] = '\0';
      neighbours[i].snr = snr;
      break;
    }
  }
}

uint8_t BTHomeService::numRecentNeighbours() {
  uint8_t count = 0;
  for (int i = 0; i < BTHOME_MAX_NEIGHBOURS; i++) {
    if (neighbours[i].id[0] != '\0') {
      count++;
    }
  }
  return count;
}

void BTHomeService::onAdvertReceived(const char* keyHex, const char* name) {
  Serial.printf("BTHomeService::onAdvertReceived(): keyHex=%s, name=%s\n", keyHex, name);
  expireAdverts();
  // If we already know about this advert, update it; otherwise, add it to the list
  bool handled = false;
  for (int i = 0; i < BTHOME_MAX_ADVERTS; i++) {
    if (strcmp(adverts[i].keyHex, keyHex) == 0) {
      snprintf(adverts[i].name, sizeof(adverts[i].name), "%s", name);
      adverts[i].name[sizeof(adverts[i].name) - 1] = '\0';
      adverts[i].lastSeen = millis();
      adverts[i].lastSent = 0;
      handled = true;
      break;
    }
  }
  if (handled) return;
  for (int i = 0; i < BTHOME_MAX_ADVERTS; i++) {
    if (adverts[i].keyHex[0] == '\0') {
      snprintf(adverts[i].keyHex, sizeof(adverts[i].keyHex), "%s", keyHex);
      adverts[i].keyHex[sizeof(adverts[i].keyHex) - 1] = '\0';
      snprintf(adverts[i].name, sizeof(adverts[i].name), "%s", name);
      adverts[i].name[sizeof(adverts[i].name) - 1] = '\0';
      adverts[i].lastSeen = millis();
      adverts[i].lastSent = 0;
      break;
    }
  }
}

void BTHomeService::clearAdverts() {
  for (int i = 0; i < BTHOME_MAX_ADVERTS; i++) {
    adverts[i].keyHex[0] = '\0';
    adverts[i].name[0] = '\0';
    adverts[i].lastSeen = 0;
    adverts[i].lastSent = 0;
  }
}

void BTHomeService::expireAdverts() {
  unsigned long now = millis();
  for (int i = 0; i < BTHOME_MAX_ADVERTS; i++) {
    if (adverts[i].keyHex[0] != '\0' && ((now - adverts[i].lastSeen > 86400000) || (now - adverts[i].lastSent < 0))) { // Expire after 24 hours or if lastSent is in the future
      adverts[i].keyHex[0] = '\0';
      adverts[i].name[0] = '\0';
      adverts[i].lastSeen = 0;
      adverts[i].lastSent = 0;
    }
  }
}

int8_t BTHomeService::indexOfLeastRecentlySentAdvert() {
  int8_t index = 0;
  unsigned long oldest = millis();
  bool found = false;
  for (int i = 0; i < BTHOME_MAX_ADVERTS; i++) {
    if (adverts[i].keyHex[0] != '\0' && adverts[i].lastSent < oldest) {
      oldest = adverts[i].lastSent;
      index = i;
      found = true;
    }
  }
  return found ? index : -1;
}

unsigned long _lastTxPowerSent = 0;
unsigned long _lastTemperatureSent = 0;
unsigned long _lastNodeIdSent = 0;
unsigned long _lastLowestVoltageSent = 0;
unsigned long _lastHighestVoltageSent = 0;
unsigned long _lastSafeVoltageSent = 0;
unsigned long _lastRecentNeighboursSent = 0;
unsigned long _lastPPMSent = 0;
unsigned long _lastVoltageSent = 0;

unsigned long last_bthome_send = 0;
unsigned long lastBTHomeLoopMillis = 0;
void BTHomeService::loop() {
  // See if the time went backwards and reset timers if necessary
  if (millis() < lastBTHomeLoopMillis) {
    _lastTxPowerSent = 0;
    _lastTemperatureSent = 0;
    _lastNodeIdSent = 0;
    _lastLowestVoltageSent = 0;
    _lastHighestVoltageSent = 0;
    _lastSafeVoltageSent = 0;
    _lastRecentNeighboursSent = 0;
    _lastPPMSent = 0;
    _lastVoltageSent = 0;
  }
  lastBTHomeLoopMillis = millis();
  // Send BTHome sensor data periodically
  uint32_t now = millis();
  if (now - last_bthome_send >= (uint32_t)bthomeService.getIntervalSeconds() * 1000UL) {
    last_bthome_send = now;
    if (bthomeService.isEnabled()) {
      // Update advertisment
      bthomeService.sendSensorData();
    }
  }
}

bool _firstSendSinceReboot = true;
bool _nodeIdSentSinceReboot = false;
uint8_t _sendsSinceNeighbourSent = 0;
int8_t _advertIndexInProgress = -1;
uint8_t _advertChunkThisTime = - 1;
void BTHomeService::sendSensorData() {

  if (!isEnabled()) return;

  uint8_t payload[100]; // Should really keep track of how much we need rather than having an arbitrary large buffer
  int pos = 0; // How big the payload is so far
  char neighbourData[20]; // Somewhere to build neighbour data, or something special, as text for the advertisement payload

#if defined(NRF52_PLATFORM)
  payload[pos++] = 0xd2;
  payload[pos++] = 0xfc;
#endif

  payload[pos++] = 0x40;

  // What type of packet are we sending this time?
  BTHomePacketType bthomepackettype = BTHOME_PACKET_TYPE_NORMAL;
  if (_sendsSinceNeighbourSent >= BTHOME_ADVERT_INTERVAL_SENDS || _advertIndexInProgress != -1) {
    if (_advertIndexInProgress == -1) {
      _advertIndexInProgress = indexOfLeastRecentlySentAdvert();
      _advertChunkThisTime = 0;
    }
    if (_advertIndexInProgress != -1) {
      bthomepackettype = BTHOME_PACKET_TYPE_NEIGHBOUR;
    } else {
      _sendsSinceNeighbourSent = 0; // Reset the counter if we couldn't find an advert to send
    }
  }
  if (bthomepackettype != BTHOME_PACKET_TYPE_NEIGHBOUR) {
    _sendsSinceNeighbourSent++;
  }

  //TODO: Remove this and make HA automation derive the battery percentage from the voltage instead
  if (bthomepackettype == BTHOME_PACKET_TYPE_NORMAL) {
    payload[pos++] = 0x01;
    payload[pos++] = autoPower.getBattPercentSmoothed();

    payload[pos++] = 0x0c;
    uint16_t batteryVoltage = _autoPower->getBattMilliVoltsSmoothed();
    payload[pos++] = (uint8_t)(batteryVoltage & 0xFF);
    payload[pos++] = (uint8_t)((batteryVoltage >> 8) & 0xFF);

// Neighbours' SNR to serial port for debugging, converting the 3 bytes in id to a string in hex
#if false
  for (int i = 0; i < BTHOME_MAX_NEIGHBOURS; i++) {
    if (neighbours[i].id != 0) {
      char idStr[3];
      snprintf(idStr, sizeof(idStr), "%02X", neighbours[i].id);
      Serial.print("Neighbour ID: ");
      Serial.print(idStr);
      Serial.print(" SNR: ");
      Serial.println(neighbours[i].snr);
    }
  }
  Serial.println("");
#endif

    uint32_t now = millis();

    const uint32_t msIntervalTemperature = 90000;
    const uint32_t msIntervalHighestVoltage = 101000;
    const uint32_t msIntervalSafeVoltage = 112000;
    const uint32_t msIntervalTXPower = 123000;
    const uint32_t msIntervalNodeId = 600000;
    const uint32_t msIntervalRecentNeighbours = 130000;
    const uint32_t msIntervalPPM = 121000;
    const uint32_t msIntervalVoltage = 150000;

    if (_firstSendSinceReboot) {
      // Saying that we rebooted is most important, so we report it first
      sprintf(neighbourData, "reboot");
      _firstSendSinceReboot = false;
    } else if (!_nodeIdSentSinceReboot ||
               (now - _lastNodeIdSent > msIntervalNodeId || _lastNodeIdSent > now)) {
      // If we haven't sent the node ID since reboot, we report it next
      sprintf(neighbourData, "I %s", _nodeIdStr);
      _nodeIdSentSinceReboot = true;
      _lastNodeIdSent = now;
    } else if (_type == BTHOME_REPEATER && getTXPower != nullptr &&
               (now - _lastTxPowerSent > msIntervalTXPower || _lastTxPowerSent > now)) {
      sprintf(neighbourData, "TX %d", getTXPower());
      _lastTxPowerSent = now;
    } else if (_type == BTHOME_REPEATER && getMCUTemperature != nullptr &&
               (now - _lastTemperatureSent > msIntervalTemperature || _lastTemperatureSent > now)) {
      sprintf(neighbourData, "TC %.2f", getMCUTemperature());
      _lastTemperatureSent = now;
    } else if (now - _lastHighestVoltageSent > msIntervalHighestVoltage || _lastHighestVoltageSent > now) {
      sprintf(neighbourData, "HV %d", autoPower.getHighestVoltageSeen());
      _lastHighestVoltageSent = now;
    } else if (now - _lastSafeVoltageSent > msIntervalSafeVoltage || _lastSafeVoltageSent > now) {
      sprintf(neighbourData, "SV %d", autoPower.getLowestSafeVoltage());
      _lastSafeVoltageSent = now;
    } else if (now - _lastRecentNeighboursSent > msIntervalRecentNeighbours ||
               _lastRecentNeighboursSent > now) {
      sprintf(neighbourData, "RN %d", numRecentNeighbours());
      _lastRecentNeighboursSent = now;
    } else if (now - _lastPPMSent > msIntervalPPM || _lastPPMSent > now) {
      float minutesSinceReset = (millis() - lastResetTime) / 60000.0f;
      uint8_t packetsPerMinute =
          (minutesSinceReset > 0.0001f) ? (uint8_t)(packetsSinceReset / minutesSinceReset) : 0;
      resetPacketCounter();
      sprintf(neighbourData, "PPM %d", packetsPerMinute);
      _lastPPMSent = now;
    } else if (now - _lastVoltageSent > msIntervalVoltage || _lastVoltageSent > now) {
      sprintf(neighbourData, "V %d", autoPower.getBattMilliVoltsSmoothed());
      _lastVoltageSent = now;
    } else if (neighbours[0].id[0] != '\0') {
      // Neighbours' SNR data as text, one at once using first in array
      snprintf(neighbourData, sizeof(neighbourData), "%s %0.2f", neighbours[0].id, neighbours[0].snr);
      Serial.printf("Reporting neighbour: ID=%s SNR=%.2f\n", neighbours[0].id, neighbours[0].snr);
      removeFirstNeighbour();
    } else {
      Serial.println("No neighbour data to report");
      return; // Bail out if there's nothing to report
    }

    // Add neighbour data to the payload
    payload[pos++] = 0x53;
    payload[pos++] = strlen(neighbourData);
    for (int i = 0; i < strlen(neighbourData); i++) {
      payload[pos++] = neighbourData[i];
    }

    // TODO: Change this to be periodically sent via the neighbour data field instead, freeing up 2 bytes in
    // the payload
    //  Generic 8 bit signed integer sensor (noise floor)
    payload[pos++] = 0x59;
    payload[pos++] = (getNoiseFloor != nullptr) ? (int8_t)(getNoiseFloor() & 0xFF) : 0;

  } else if (bthomepackettype == BTHOME_PACKET_TYPE_NEIGHBOUR) {
    //sprintf(neighbourData, "N000000Test01234567");

    // Basic header for the neighbour packet, with key which we're expecting to be 3 bytes as a 6 character hex string
    sprintf(neighbourData, "N%s", adverts[_advertIndexInProgress].keyHex);

    // Append which chunk we're on
    sprintf(neighbourData + strlen(neighbourData), "%d", _advertChunkThisTime + 1);
    // Append how many chunks there are in total
    uint8_t advertChunkTotal = strlen(adverts[_advertIndexInProgress].name) / BTHOME_ADVERT_CHUNK_SIZE + 1;
    sprintf(neighbourData + strlen(neighbourData), "%d", advertChunkTotal);
    // Append this chunk of the advert name
    strncpy(neighbourData + strlen(neighbourData), adverts[_advertIndexInProgress].name + _advertChunkThisTime * BTHOME_ADVERT_CHUNK_SIZE, BTHOME_ADVERT_CHUNK_SIZE);
    neighbourData[strlen(neighbourData)] = '\0'; // Ensure null-termination

    // Add neighbour data to the payload
    payload[pos++] = 0x53;
    payload[pos++] = strlen(neighbourData);
    for (int i = 0; i < strlen(neighbourData); i++) {
      payload[pos++] = neighbourData[i];
    }

    // Is this the last chunk for this advert?
    if (_advertChunkThisTime >= advertChunkTotal - 1) {
      adverts[_advertIndexInProgress].lastSent = millis(); // Update the last sent time for this advert
      _advertIndexInProgress = -1; // Reset the advert in progress
      _sendsSinceNeighbourSent = 0; // Reset the counter for neighbour sends
    } else {
      _advertChunkThisTime++; // Move to the next chunk for the next time
    }
  }

  // Output whole payload as hex for debugging
  /*
  Serial.print("Payload: ");
  for (int i = 0; i < pos; i++) {
    Serial.printf("%02X ", payload[i]);
  }
  Serial.println();
  */






#if defined(ESP32)
  BLEAdvertisementData advData;
  advData.setFlags(0x06); // 3 bytes: General Discoverable + BR/EDR Not Supported
  advData.setServiceData(
      BLEUUID((uint16_t)0xFCD2),
      std::string(reinterpret_cast<const char *>(payload), pos) // 4 + 20 = 24 bytes (preserves 0x00 bytes)
  );

  BLEAdvertisementData scanRespData;
  scanRespData.setName(_name); // 10 bytes moved out of primary 31-byte packet

  pAdvertising->stop();
  pAdvertising->setScanResponse(true);
  pAdvertising->setAdvertisementData(advData);
  pAdvertising->setScanResponseData(scanRespData);
  pAdvertising->start();
#endif

#if defined(NRF52_PLATFORM)
  // Stop active advertising so the SoftDevice accepts the updated payload
  // and resets the 2-second fast-burst window for the new packet
  if (Bluefruit.Advertising.isRunning()) {
    Bluefruit.Advertising.stop();
  }

  Bluefruit.Advertising.clearData();
  Bluefruit.ScanResponse.clearData();

  // Flags: General Discoverable, BR/EDR Not Supported (3 bytes)
  Bluefruit.Advertising.addFlags(BLE_GAP_ADV_FLAGS_LE_ONLY_GENERAL_DISC_MODE);

  // Add Service Data (0x16) containing the BTHome payload
  bool ok = Bluefruit.Advertising.addData(BLE_GAP_AD_TYPE_SERVICE_DATA, payload, pos);
  if (!ok) {
    Serial.printf("ERROR: BTHome addData failed (pos=%d)\n", pos);
  }

  // Device Name in scan response to save primary payload space
  Bluefruit.ScanResponse.addName();

  // Start advertising indefinitely (2s @ 20ms burst, then 200ms slow until next update)
  Bluefruit.Advertising.start(0);
#endif
}
#endif