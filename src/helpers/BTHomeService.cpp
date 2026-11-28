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
  Serial.printf("BTHomeService setType called with type=%d\n", type);
  _type = type;
}

void BTHomeService::setAutoPower(AutoPower *autoPower) {
  Serial.printf("BTHomeService setAutoPower called with autoPower=%p\n", autoPower);
  _autoPower = autoPower;
}

// Allow caller to set a delegate that will provide MCU temperature
void BTHomeService::setMCUTemperatureDelegate(float (*delegate)()) {
  Serial.printf("BTHomeService setMCUTemperatureDelegate called with delegate=%p\n", delegate);
  getMCUTemperature = delegate;
}

void BTHomeService::setTXPowerDelegate(int8_t (*delegate)()) {
  Serial.printf("BTHomeService setTXPowerDelegate called with delegate=%p\n", delegate);
  getTXPower = delegate;
}

void BTHomeService::setNoiseFloorDelegate(int8_t (*delegate)()) {
  Serial.printf("BTHomeService setNoiseFloorDelegate called with delegate=%p\n", delegate);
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
  Serial.printf("BTHomeService init called with deviceName=%s, nodeIdStr=%s\n", deviceName, nodeIdStr);
  // Store the device name for later use
  if (_name != nullptr) {
    free(_name);
  }
  _name = strdup(deviceName);
  Serial.printf("Device name: %s\n", _name);
  if (_nodeIdStr != nullptr) {
    free(_nodeIdStr);
  }
  _nodeIdStr = strdup(nodeIdStr);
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

  if (isInitialized) return;

#if defined(ESP32)
  BLEDevice::init(_name);

  // Disable address privacy so the MAC remains static across advert cycles
  esp_ble_gap_config_local_privacy(false);

  pAdvertising = BLEDevice::getAdvertising();

  // Configure advertising parameters
  pAdvertising->setScanResponse(false);
  pAdvertising->setMinInterval(0x20); // 20ms advertising interval
  pAdvertising->setMaxInterval(0x40); // 40ms advertising interval

  // Ensure scan responses are completely disabled so the entire 13-byte array goes out in a single primary
  // advertisement frame
  pAdvertising->setScanResponse(false);
#endif

#if defined(NRF52_PLATFORM)
  if (_type == BTHOME_REPEATER) {
    // Initialize Bluefruit, but only if this device is a repeater. Companions already have BLuetooth handled elsewhere.
    Bluefruit.begin();
    Bluefruit.setTxPower(8); // Set transmit power (dBm)
  }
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
  if (_type == BTHOME_REPEATER) {
    Bluefruit.Advertising.stop();
  }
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
    neighbours[i].id = 0;
    neighbours[i].snr = 0.0f;
  }
}

void BTHomeService::removeFirstNeighbour() {
  for (int i = 0; i < BTHOME_MAX_NEIGHBOURS - 1; i++) {
    neighbours[i] = neighbours[i + 1];
  }
  neighbours[BTHOME_MAX_NEIGHBOURS - 1].id = 0;
  neighbours[BTHOME_MAX_NEIGHBOURS - 1].snr = 0.0f;
}

void BTHomeService::updateNeighboursSNR(uint8_t from, float snr) {
  bool handled = false;
  // If we already know about this neighbour, update its SNR; otherwise, add it to the list
  for (int i = 0; i < BTHOME_MAX_NEIGHBOURS; i++) {
    if (neighbours[i].id == from) {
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
    if (neighbours[i].id == 0) {
      neighbours[i].id = from;
      neighbours[i].snr = snr;
      break;
    }
  }
}

unsigned long last_bthome_send = 0;
void BTHomeService::loop() {
  // Send BTHome sensor data periodically
  if (millis() - last_bthome_send >= bthomeService.getIntervalSeconds() * 1000 ||
      last_bthome_send > millis()) {
    if (bthomeService.isEnabled()) {
      // Update advertisment
      bthomeService.sendSensorData();
    }
    last_bthome_send = millis();
  }
}

unsigned long _lastTxPowerSent = 0;
unsigned long _lastTemperatureSent = 0;
unsigned long _lastNodeIdSent = 0;
unsigned long _lastLowestVoltageSent = 0;
unsigned long _lastHighestVoltageSent = 0;
unsigned long _lastSafeVoltageSent = 0;
void BTHomeService::sendSensorData() {

  if (!isEnabled()) return;

  uint8_t payload[100]; // Should really keep track of how much we need rather than having an arbitrary large buffer

  int pos = 0;

#if defined(NRF52_PLATFORM)
  payload[pos++] = 0xd2;
  payload[pos++] = 0xfc;
#endif

  payload[pos++] = 0x40;

  payload[pos++] = 0x01;
  payload[pos++] = _autoPower->getBattPercentCalibrated();
  payload[pos++] = 0x0c;
  uint16_t batteryVoltage = _autoPower->getBattMilliVoltsSmoothed();
  payload[pos++] = (uint8_t)(batteryVoltage & 0xFF);
  payload[pos++] = (uint8_t)((batteryVoltage >> 8) & 0xFF);
  // Generic 8 bit signed integer sensor (noise floor)
  if (getNoiseFloor != nullptr) {
    payload[pos++] = 0x59;
    payload[pos++] = (int8_t)(getNoiseFloor() & 0xFF);
  }

  // Packets per minute, if we're in repeater mode
  if (_type == BTHOME_REPEATER) {
    float minutesSinceReset = (millis() - lastResetTime) / 60000.0f;
    uint8_t packetsPerMinute;
    if (minutesSinceReset > 0) {
      packetsPerMinute = (uint8_t)(packetsSinceReset / minutesSinceReset);
    } else {
      packetsPerMinute = 0;
    }
    resetPacketCounter();
    // Generic 8 bit unsigned integer sensor (packets per minute)
    payload[pos++] = 0x09;
    payload[pos++] = packetsPerMinute;
  }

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

  // Somewhere to build neighbour data, or something special, as text for the advertisement payload
  char neighbourData[10];
  sprintf(neighbourData, "");

  // If TX power has changed send that in neighbourData instead of SNR
  if (_type == BTHOME_REPEATER && getTXPower != nullptr && (now - _lastTxPowerSent > msIntervalTXPower || _lastTxPowerSent > now)) {
    sprintf(neighbourData, "TX %d", getTXPower());
    _lastTxPowerSent = now;
  }
  else if (_type == BTHOME_REPEATER && getMCUTemperature != nullptr && (now - _lastTemperatureSent > msIntervalTemperature || _lastTemperatureSent > now)) {
    sprintf(neighbourData, "TC %.2f", getMCUTemperature());
    _lastTemperatureSent = now;
  }
  else if (now - _lastNodeIdSent > msIntervalNodeId || _lastNodeIdSent > now) {
    sprintf(neighbourData, "I %s", _nodeIdStr);
    _lastNodeIdSent = now;
  } else if (now - _lastHighestVoltageSent > msIntervalHighestVoltage || _lastHighestVoltageSent > now) {
    sprintf(neighbourData, "HV %d", autoPower.getHighestVoltageSeen());
    _lastHighestVoltageSent = now;
  } else if (now - _lastSafeVoltageSent > msIntervalSafeVoltage || _lastSafeVoltageSent > now) {
    sprintf(neighbourData, "SV %d", autoPower.getLowestSafeVoltage());
    _lastSafeVoltageSent = now;
  }
  else if (neighbours[0].id != 0) {
    // Neighbours' SNR data as text, one at once using first in array
    sprintf(neighbourData, "%02X %0.2f", neighbours[0].id, neighbours[0].snr);
    removeFirstNeighbour();
  }
  else {
    return; // Bail out if there's nothing to report
  }

  // Maybe add neighbour data to the payload
  if (strlen(neighbourData) > 0) {
    payload[pos++] = 0x53;
    payload[pos++] = strlen(neighbourData);
    for (int i = 0; i < strlen(neighbourData); i++) {
      payload[pos++] = neighbourData[i];
    }
  }

#if defined(ESP32)
  BLEAdvertisementData advData;
  advData.setFlags(0x06); // General Discoverable + BR/EDR Not Supported

  String payloadStr = "";
  for (int i = 0; i < pos; i++) {
    payloadStr += (char)payload[i];
  }

  advData.setServiceData(BLEUUID((uint16_t)0xFCD2), payloadStr.c_str());
  advData.setName(_name);

  pAdvertising->stop();
  pAdvertising->setAdvertisementData(advData);
  pAdvertising->start();
#endif

#if defined(NRF52_PLATFORM)
  if (_type == BTHOME_REPEATER) {
    Bluefruit.Advertising.clearData();

    // Flags: General Discoverable, BR/EDR Not Supported
    Bluefruit.Advertising.addFlags(BLE_GAP_ADV_FLAGS_LE_ONLY_GENERAL_DISC_MODE);

    // Add Service Data (0x16) containing the BTHome payload
    Bluefruit.Advertising.addData(BLE_GAP_AD_TYPE_SERVICE_DATA, payload, pos);

    // Device Name in scan response to save payload space
    Bluefruit.ScanResponse.addName();

    /*
    * Advertising interval:
    * Fast Advertising: 100ms for quick discovery
    * Slow Advertising: 1000ms for battery savings
    */
    Bluefruit.Advertising.restartOnDisconnect(true);
    Bluefruit.Advertising.setInterval(160, 160); // units of 0.625ms -> 1600 * 0.625ms = 1000ms (1 second)
    Bluefruit.Advertising.setFastTimeout(0);

    if (!_bluefruitAdvertising) {
      Bluefruit.Advertising.start(0);
      _bluefruitAdvertising = true;
    }
  } else if (_type == BTHOME_COMPANION) {
    //TODO: Need to tie into existing advertising logic for companion devices
  }
#endif
}
#endif