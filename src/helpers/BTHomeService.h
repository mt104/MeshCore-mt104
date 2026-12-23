#pragma once

#include <Arduino.h>
#include "AutoPower.h"

#if defined(ESP32)
#include <BLEAdvertising.h>
#include <BLEDevice.h>
#include <BLEUtils.h>
#endif

#if defined(NRF52_PLATFORM)
#include <bluefruit.h>
#endif

typedef enum {
  BTHOME_NONE,
  BTHOME_REPEATER,
  BTHOME_COMPANION,
} BTHomeType;

typedef enum {
  BTHOME_PACKET_TYPE_NORMAL,
  BTHOME_PACKET_TYPE_NEIGHBOUR,
} BTHomePacketType;


#if defined(ESP32) or defined(NRF52_PLATFORM)

#define BTHOME_MAX_NEIGHBOURS 40
#define BTHOME_MAX_ADVERTS 40
#define BTHOME_ADVERT_CHUNK_SIZE 10
#define BTHOME_ADVERT_INTERVAL_SENDS 100

class BTHomeService {
private:
  BLEAdvertising *pAdvertising;
  bool isInitialized = false;
  uint8_t packetsSinceReset = 0;
  unsigned long lastResetTime = 0;

  // Struct to hold neighbour information
  struct Neighbour {
    char id[9];
    float snr;
  };
  Neighbour neighbours[BTHOME_MAX_NEIGHBOURS];

  // Strcut to hold received repeater advert information
  struct RepeaterAdvert {
    char keyHex[7];
    char name[32];
    unsigned long lastSeen;
    unsigned long lastSent;
  };
  RepeaterAdvert adverts[BTHOME_MAX_ADVERTS];

public:
  void setType(BTHomeType type);
  void setAutoPower(AutoPower *autoPower);
  void setMCUTemperatureDelegate(float (*delegate)());
  void setTXPowerDelegate(int8_t (*delegate)());
  void setNoiseFloorDelegate(int8_t (*delegate)());
  void on();
  void off();
  bool isEnabled();
  uint32_t getIntervalSeconds();
  void setIntervalSeconds(uint32_t interval);
  void init(const char *deviceName, const char *nodeIdStr);
  void deinit();
  void resetPacketCounter();
  void incrementPacketCounter();
  void resetNeighboursSNR();
  void removeFirstNeighbour();
  void updateNeighboursSNR(char *from, float snr);
  uint8_t numRecentNeighbours();
  void onAdvertReceived(const char *keyHex, const char *name);
  void clearAdverts();
  void expireAdverts();
  int8_t indexOfLeastRecentlySentAdvert();
  void loop();
  void sendSensorData();

  // Delegate to provide MCU temperature
  float (*getMCUTemperature)() = nullptr;
  // Delegate to provide TX power
  int8_t (*getTXPower)() = nullptr;
  // Delegate to provide noise floor
  int8_t (*getNoiseFloor)() = nullptr;
};

extern BTHomeService bthomeService;

#endif