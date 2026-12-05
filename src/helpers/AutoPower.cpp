#include "AutoPower.h"
#include "TagHelper.h"
#include <target.h>

// For smoothing battery voltage readings
unsigned long lastUpdate = 0;
uint16_t mvLatest = 0;
uint16_t mvSmoothed = 0;
const int NUM_SAMPLES = 12;
uint16_t samples[NUM_SAMPLES] = {0};
int sampleIndex = 0;

// For tracking Voltage drop per hour ovr the last N hours
unsigned long nextHourlyUpdateDue = 0;
uint16_t lowestVoltageSoFarThisHour = 0;
uint16_t highestVoltageSoFarThisHour = 0;
int hourIndex = 0;
const int NUM_HOURS = 48;
uint16_t lowestVoltagePerHour[NUM_HOURS] = {0};
uint16_t highestVoltagePerHour[NUM_HOURS] = {0};
uint16_t mvDropPerHour[NUM_HOURS] = {0};
uint16_t mvLargestDropRecently = 0;
const char *tagHighestMvDropPerHour = "autopower.highestdropperhourmv";
uint16_t mvAverageDropRecently = 0;
const char *tagAverageMvDropRecently = "autopower.averagedroprecently";

// For tracking lowest safe Voltage
uint16_t lowestSafeVoltage = 0;
const uint16_t DEFAULT_LOWEST_SAFE_VOLTAGE = 3200;
const char *tagLowestSafeVoltage = "autopower.lowestsafevoltage";

// Highest Voltage seen, i.e. "full charge" voltage
uint16_t mvHighestVoltageSeen = 0;
const uint16_t DEFAULT_HIGHEST_VOLTAGE_SEEN = 4100;
const char *tagHighestVoltageSeen = "autopower.highestvoltageseen";

// For defining TX levels above Voltage thresholds
bool txVoltageRangesConfigured = false;
const char *tagTxVoltageRanges = "autopower.txvoltageranges";
unsigned long lastTXLevelUpdate = 0;
const unsigned long TX_LEVEL_UPDATE_INTERVAL = 60000; // 1 minute
// Delegate for caller to provide current TX level
uint8_t (*getCurrentTXLevel)() = nullptr;
// Delagate for caller to set current TX level for us
void (*setCurrentTXLevel)(uint8_t) = nullptr;

typedef struct {
    uint16_t voltageThreshold;
    int8_t txLevel;
} TxLevelAboveVoltage;

const int NUM_TX_LEVELS = 10;
TxLevelAboveVoltage txLevels[NUM_TX_LEVELS] = {};

void AutoPower::setup() {
    mvLatest = board.getBattMilliVolts();
    for (int i = 0; i < NUM_SAMPLES; i++) {
        samples[i] = mvLatest;
    }
    nextHourlyUpdateDue = millis() + 3600000; // set next hourly update due in 1 hour
    mvLargestDropRecently = tagHelper.getIntValue((char *)tagHighestMvDropPerHour, 0);
    mvAverageDropRecently = tagHelper.getIntValue((char *)tagAverageMvDropRecently, 0);
    for (int i = 0; i < NUM_HOURS; i++) {
        mvDropPerHour[i] = mvAverageDropRecently;
    }
    lowestSafeVoltage = tagHelper.getIntValue((char *)tagLowestSafeVoltage, DEFAULT_LOWEST_SAFE_VOLTAGE);
    mvHighestVoltageSeen = tagHelper.getIntValue((char *)tagHighestVoltageSeen, DEFAULT_HIGHEST_VOLTAGE_SEEN);
    char *txConfig = tagHelper.getValue((char *)tagTxVoltageRanges, "");
    if (txConfig != nullptr && strlen(txConfig) > 0) {
        setTXVoltageRanges(txConfig);
    } else {
      txVoltageRangesConfigured = false;
    }
}

void AutoPower::recalibrate() {
    mvLatest = board.getBattMilliVolts();
    for (int i = 0; i < NUM_SAMPLES; i++) {
        samples[i] = mvLatest;
    }
    mvSmoothed = mvLatest;
    lowestVoltageSoFarThisHour = mvSmoothed;
    highestVoltageSoFarThisHour = mvSmoothed;
    for (int i = 0; i < NUM_HOURS; i++) {
        lowestVoltagePerHour[i] = 0;
        highestVoltagePerHour[i] = 0;
        mvDropPerHour[i] = 0;
    }
    lowestSafeVoltage = DEFAULT_LOWEST_SAFE_VOLTAGE;
    tagHelper.setIntValue((char *)tagLowestSafeVoltage, lowestSafeVoltage);
    mvLargestDropRecently = 0;
    tagHelper.setIntValue((char *)tagHighestMvDropPerHour, mvLargestDropRecently);
    mvAverageDropRecently = 0;
    tagHelper.setIntValue((char *)tagAverageMvDropRecently, mvAverageDropRecently);
    mvHighestVoltageSeen = DEFAULT_HIGHEST_VOLTAGE_SEEN;
    tagHelper.setIntValue((char *)tagHighestVoltageSeen, mvHighestVoltageSeen);
}

unsigned long lastAAutoPowerLoopMillis = 0;
void AutoPower::loop() {
  unsigned long now = millis();

  // See if the time went backwards and reset timers if necessary
  if (now < lastAAutoPowerLoopMillis) {
    lastAAutoPowerLoopMillis = 0;
    lastTXLevelUpdate = 0;
  }
  lastAAutoPowerLoopMillis = now;

  // Use safe millis rollover subtraction
  if (now - lastUpdate >= 10000) {
    mvLatest = board.getBattMilliVolts();

    // Safety bounds check for sampleIndex
    if (sampleIndex < NUM_SAMPLES) {
      samples[sampleIndex] = mvLatest;
    }
    sampleIndex = (sampleIndex + 1) % NUM_SAMPLES;

    // Update smoothed value
    uint32_t sum = 0;
    for (int i = 0; i < NUM_SAMPLES; i++) {
      sum += samples[i];
    }
    mvSmoothed = sum / NUM_SAMPLES;
    lastUpdate = now;

    if (lowestVoltageSoFarThisHour == 0 || mvSmoothed < lowestVoltageSoFarThisHour) {
      lowestVoltageSoFarThisHour = mvSmoothed;
    }
    if (mvSmoothed > highestVoltageSoFarThisHour) {
      highestVoltageSoFarThisHour = mvSmoothed;
    }
    if (mvSmoothed > mvHighestVoltageSeen) {
      mvHighestVoltageSeen = mvSmoothed;
      tagHelper.setIntValue((char *)tagHighestVoltageSeen, mvHighestVoltageSeen);
    }

    // Hourly update check using safe subtraction
    if ((long)(now - nextHourlyUpdateDue) >= 0) {
      nextHourlyUpdateDue = now + 3600000;

      if (hourIndex < NUM_HOURS) {
        lowestVoltagePerHour[hourIndex] = lowestVoltageSoFarThisHour;
        highestVoltagePerHour[hourIndex] = highestVoltageSoFarThisHour;

        // Prevent underflow if high/low got inverted
        if (highestVoltageSoFarThisHour >= lowestVoltageSoFarThisHour) {
          mvDropPerHour[hourIndex] = highestVoltageSoFarThisHour - lowestVoltageSoFarThisHour;
        } else {
          mvDropPerHour[hourIndex] = 0;
        }

        // Calculate the average drop over recent hours
        uint32_t sumDrops = 0;
        for (int i = 0; i < NUM_HOURS; i++) {
          sumDrops += mvDropPerHour[i];
        }
        mvAverageDropRecently = sumDrops / NUM_HOURS;
        tagHelper.setIntValue((char *)tagAverageMvDropRecently, mvAverageDropRecently);

        hourIndex = (hourIndex + 1) % NUM_HOURS;
      }

      lowestVoltageSoFarThisHour = mvSmoothed;
      highestVoltageSoFarThisHour = mvSmoothed;

      uint16_t previousMaxDrop = mvLargestDropRecently;
      mvLargestDropRecently = 0;

      for (int i = 0; i < NUM_HOURS; i++) {
        if (mvDropPerHour[i] > mvLargestDropRecently) {
          mvLargestDropRecently = mvDropPerHour[i];
        }
      }

      // Only write to storage if the value actually changed to prevent WDT / flash wear
      if (mvLargestDropRecently != previousMaxDrop) {
        tagHelper.setIntValue((char *)tagHighestMvDropPerHour, mvLargestDropRecently);
      }

      uint16_t newLowestSafeVoltage = lowestVoltageSoFarThisHour + (mvLargestDropRecently / 2);
      if (newLowestSafeVoltage < lowestSafeVoltage) {
        lowestSafeVoltage = newLowestSafeVoltage;
        tagHelper.setIntValue((char *)tagLowestSafeVoltage, lowestSafeVoltage);
      }
    }
  }

  checkTXLevel();

}

uint16_t AutoPower::getBattMilliVoltsSmoothed() {
    if (mvSmoothed == 0) {
        return board.getBattMilliVolts();
    }
    return mvSmoothed;
}

const uint16_t _voltage_empty_mv = 3000;
const uint16_t _voltage_full_mv = 4200;
uint8_t AutoPower::getBattPercentSmoothed() {
  // Handle overshoot above and below known Voltage range
  if (getBattMilliVoltsSmoothed() <= _voltage_empty_mv) {
      return 0;
  }
  if (getBattMilliVoltsSmoothed() >= _voltage_full_mv) {
      return 100;
  }
  uint16_t mvCurrent = getBattMilliVoltsSmoothed();
  uint16_t mvHighestMinusLowest = _voltage_full_mv - _voltage_empty_mv;
  uint16_t mvCurrentMinusLowest = mvCurrent - _voltage_empty_mv;
  uint8_t battPercent = (uint8_t)(mvCurrentMinusLowest * 100 / mvHighestMinusLowest);

  /*
  Serial.println();
  Serial.print("Batt mV Smoothed: ");
  Serial.println(getBattMilliVoltsSmoothed());
  Serial.print("Lowest Safe Voltage: ");
  Serial.println(lowestSafeVoltage);
  Serial.print("Highest Voltage Seen: ");
  Serial.println(mvHighestVoltageSeen);
  Serial.print("Voltage Above Safe: ");
  Serial.println(getBattMilliVoltsSmoothed() - lowestSafeVoltage);
  Serial.print("mvHighestMinusLowest: ");
  Serial.println(mvHighestMinusLowest);
  Serial.print("mvCurrentMinusLowest: ");
  Serial.println(mvCurrentMinusLowest);
  Serial.print("Batt Percent: ");
  Serial.println(battPercent);
  */

  // Make sure battPercent is within 0-100 range
  if (battPercent > 100) battPercent = 100;
  if (battPercent < 0) battPercent = 0;
  return battPercent;
}

uint16_t AutoPower::getLargestDropRecently() {
    if ((mvLargestDropRecently > 0)) {
        return mvLargestDropRecently;
    }
    return highestVoltageSoFarThisHour - lowestVoltageSoFarThisHour;
}

uint16_t AutoPower::getAverageDropRecently() {
    return mvAverageDropRecently;
}

uint16_t AutoPower::getLowestSafeVoltage() {
    return lowestSafeVoltage;
}

uint16_t AutoPower::getHighestVoltageSeen() {
    return mvHighestVoltageSeen;
}

float AutoPower::hoursRemaining() {
    // Estimate hours remaining based on the largest drop recently and the lowest safe voltage
    uint16_t mvAverageDropRecently = getAverageDropRecently(); 
    if (mvAverageDropRecently == 0) {
        return -1.0; // Unknown
    }
    uint16_t voltageAboveSafe = getBattMilliVoltsSmoothed() - _voltage_empty_mv;
    float hours = (float)voltageAboveSafe / (float)mvAverageDropRecently;
    return hours;
}

bool AutoPower::setTXVoltageRanges(char *config) {
  // Parse the config string to set the TX voltage ranges
  // Expected format: "0:5,3100:10,3600:22"
  if (!config) return false;
  char *configCopy = strdup(config);
  txVoltageRangesConfigured = false;
  for (int i = 0; i < NUM_TX_LEVELS; i++) {
    txLevels[i].voltageThreshold = 0;
    txLevels[i].txLevel = 0;
  }
    char *token = strtok(configCopy, ",");
    int index = 0;
    int previousVoltage = 0;
    bool voltageReduced = false;
    while (token && index < NUM_TX_LEVELS) {
        char *colon = strchr(token, ':');
        if (!colon) {
            free(configCopy);
            return false;
        }
        *colon = 0;
        txLevels[index].voltageThreshold = atoi(token);
        txLevels[index].txLevel = atoi(colon + 1);
        if (txLevels[index].voltageThreshold < previousVoltage) {
            voltageReduced = true;
        }
        previousVoltage = txLevels[index].voltageThreshold;
        token = strtok(NULL, ",");
        index++;
    }
    free(configCopy);
    txVoltageRangesConfigured = txLevels[0].voltageThreshold == 0 && txLevels[0].txLevel != 0 && index > 0 && !voltageReduced;
    if (txVoltageRangesConfigured) {
      Serial.print("TX Voltage levels set: ");
      Serial.println(config);
      tagHelper.setValue((char *)tagTxVoltageRanges, config);
      lastTXLevelUpdate = 0;
      return true;
    } else {
      Serial.println("TX Voltage levels not configured correctly.");
      tagHelper.setValue((char *)tagTxVoltageRanges, "");
      return false;
    }
}

void AutoPower::clearTXVoltageRanges() {
    txVoltageRangesConfigured = false;
    tagHelper.setValue((char *)tagTxVoltageRanges, "");
}

char *AutoPower::getTXVoltageRanges() {
    if (!txVoltageRangesConfigured) return nullptr;
    static char buffer[128];
    buffer[0] = 0;
    for (int i = 0; i < NUM_TX_LEVELS; i++) {
        char temp[16];
        if (txLevels[i].voltageThreshold == 0 && txLevels[i].txLevel == 0) {
            continue;
        }
        if (i > 0) strcat(buffer, ",");
        sprintf(temp, "%u:%d", txLevels[i].voltageThreshold, txLevels[i].txLevel);
        strcat(buffer, temp);
    }
    return buffer;
}

bool AutoPower::checkTXLevel() {
  if (getCurrentTXLevel && setCurrentTXLevel && txVoltageRangesConfigured
    && ( lastTXLevelUpdate == 0 || millis() - lastTXLevelUpdate > TX_LEVEL_UPDATE_INTERVAL)) {
    lastTXLevelUpdate = millis();
    uint8_t newTXLevel = txLevels[0].txLevel; // Start with the lowest TX level as default
    for (int i = 0; i < NUM_TX_LEVELS; i++) {
      if (txLevels[i].txLevel != 0 && mvSmoothed >= txLevels[i].voltageThreshold) {
        newTXLevel = txLevels[i].txLevel;
      }
    }
    // Is new TX level different from the current one?
    if (newTXLevel != getCurrentTXLevel()) {
      Serial.printf("Changing TX level from %u to %u.\n", getCurrentTXLevel(), newTXLevel);
      setCurrentTXLevel(newTXLevel);
      return true;
    } else {
      Serial.println("TX level remains unchanged.");
    }
  }
  return false;
}
