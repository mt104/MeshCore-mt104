#pragma once

#include <Arduino.h>

#define SAMPLE_AUTOPOWER_TXLEVELS "0:5,3100:10,3600:22"

class AutoPower {
public:
  void setup();
  void recalibrate();
  void loop();
  uint16_t getBattMilliVoltsSmoothed();
  uint8_t getBattPercentSmoothed();
  uint16_t getLargestDropRecently();
  uint16_t getAverageDropRecently();
  uint16_t getLowestSafeVoltage();
  uint16_t getHighestVoltageSeen();
  float hoursRemaining();
  bool setTXVoltageRanges(char *config);
  void clearTXVoltageRanges();
  char *getTXVoltageRanges();
  bool checkTXLevel();
  uint8_t (*getCurrentTXLevel)() = nullptr;
  void (*setCurrentTXLevel)(uint8_t) = nullptr;
};

extern AutoPower autoPower;