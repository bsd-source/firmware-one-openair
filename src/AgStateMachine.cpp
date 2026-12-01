#include "AgStateMachine.h"
#include "AgOledDisplay.h"
#include "Main/GoIaqs.h"
#include "Main/utils.h"

#define LED_TEST_BLINK_DELAY 50   /** ms */
#define LED_FAST_BLINK_DELAY 250  /** ms */
#define LED_SLOW_BLINK_DELAY 1000 /** ms */
#define LED_SHORT_BLINK_DELAY 500 /** ms */
#define LED_LONG_BLINK_DELAY 2000 /** ms */

#define SENSOR_CO2_CALIB_COUNTDOWN_MAX 5 /** sec */

#define RGB_COLOR_R 255, 0, 0   /** Red */
#define RGB_COLOR_G 0, 255, 0   /** Green */
#define RGB_COLOR_Y 255, 255, 0 /** Yellow */
#define RGB_COLOR_O 255, 128, 0 /** Orange */
#define RGB_COLOR_CLEAR 0, 0, 0 /** No color */

/** Warning colors: kept distinct from the air quality colors above */
#define RGB_WARN_WIFI 0, 255, 255     /** Cyan: WiFi lost / connect failed */
#define RGB_WARN_SERVER 255, 255, 255 /** White: server unreachable */
#define RGB_WARN_CONFIG 180, 0, 255   /** Purple: sensor config failed */

/**
 * @brief Animation LED bar with color
 *
 * @param r
 * @param g
 * @param b
 */
void StateMachine::ledBarSingleLedAnimation(uint8_t r, uint8_t g, uint8_t b) {
  if (ledBarAnimationCount < 0) {
    ledBarAnimationCount = 0;
    ag->ledBar.setColor(r, g, b, ledBarAnimationCount);
  } else {
    ledBarAnimationCount++;
    if (ledBarAnimationCount >= ag->ledBar.getNumberOfLeds()) {
      ledBarAnimationCount = 0;
    }
    ag->ledBar.setColor(r, g, b, ledBarAnimationCount);
  }
}

/**
 * @brief LED status blink with delay
 *
 * @param ms Miliseconds
 */
void StateMachine::ledStatusBlinkDelay(uint32_t ms) {
  ag->statusLed.setOn();
  delay(ms);
  ag->statusLed.setOff();
  delay(ms);
}

/**
 * @brief Led bar show PM or CO2 led color status
 *
 * @return true if all led bar are used, false othwerwise
 */
bool StateMachine::sensorhandleLeds(void) {
  int totalLedUsed = 0;
  switch (config.getLedBarMode()) {
  case LedBarMode::LedBarModeCO2:
    totalLedUsed = co2handleLeds();
    break;
  case LedBarMode::LedBarModePm:
    totalLedUsed = pm25handleLeds();
    break;
  case LedBarMode::LedBarModeIaqs:
    totalLedUsed = iaqsHandleLeds();
    break;
  case LedBarMode::LedBarModeVoc:
    totalLedUsed = vocHandleLeds();
    break;
  default:
    ag->ledBar.clear();
    break;
  }

  if (totalLedUsed == ag->ledBar.getNumberOfLeds()) {
    return true;
  }

  // Clear the rest of unused led
  int startIndex = totalLedUsed + 1;
  for (int i = startIndex; i <= ag->ledBar.getNumberOfLeds(); i++) {
    ag->ledBar.setColor(RGB_COLOR_CLEAR, ag->ledBar.getNumberOfLeds() - i);
  }

  return false;
}

/**
 * @brief Fill the whole LED bar with one color. Status warnings (WiFi lost,
 * server lost, etc.) overwrite the far-left LED (index 0) afterwards.
 *
 * @return total number of LEDs used (always all of them)
 */
int StateMachine::fillLedBar(uint8_t r, uint8_t g, uint8_t b) {
  int numLeds = ag->ledBar.getNumberOfLeds();
  for (int i = 0; i < numLeds; i++) {
    ag->ledBar.setColor(r, g, b, i);
  }
  return numLeds;
}

/**
 * @brief Show CO2 LED status: whole bar in the color of the current level
 *
 * @return return total number of led that are used on the monitor
 */
int StateMachine::co2handleLeds(void) {
  int co2Value = round(value.getAverage(Measurements::CO2));
  if (!utils::isValidCO2(co2Value)) {
    return 0; /** No data (sensor warming up or failed): empty bar */
  }
  if (co2Value <= 800) {
    return fillLedBar(RGB_COLOR_G);
  } else if (co2Value <= 1000) {
    return fillLedBar(RGB_COLOR_Y);
  } else if (co2Value <= 1500) {
    return fillLedBar(RGB_COLOR_O);
  }
  return fillLedBar(RGB_COLOR_R);
}

/**
 * @brief Show PM2.5 LED status: whole bar in the color of the current level
 *
 * @return return total number of led that are used on the monitor
 */
int StateMachine::pm25handleLeds(void) {
  int pm25Value = round(value.getAverage(Measurements::PM25));
  if (config.hasSensorSHT && config.isPMCorrectionEnabled()) {
    pm25Value = round(value.getCorrectedPM25(true));
  }

  if (!utils::isValidPm(pm25Value)) {
    return 0; /** No data (sensor warming up or failed): empty bar */
  }
  if (pm25Value <= 9) {
    return fillLedBar(RGB_COLOR_G);
  } else if (pm25Value <= 35) {
    return fillLedBar(RGB_COLOR_Y);
  } else if (pm25Value <= 55) {
    return fillLedBar(RGB_COLOR_O);
  }
  return fillLedBar(RGB_COLOR_R);
}

/**
 * @brief Show GO IAQS Starter Score LED status.
 *
 * Computes the score from PM2.5 (corrected when enabled) and CO2 averages,
 * then lights a number of LEDs (from the right end) proportional to the
 * severity, all painted with the category color (Good/Moderate/Unhealthy).
 *
 * Mapping is 1:1 between LEDs and score: ledsLit = numLeds - totalScore,
 * so score 10 lights 1 LED (LED 10) and score 0 lights all 11 LEDs.
 * Connectivity-status overlays (WiFiLost, ServerLost, SensorConfigFailed)
 * are handled at the dispatcher level for IAQS mode: the entire bar is
 * turned off and only LED 0 is lit with the notification color, so the
 * notification is always unambiguous regardless of the IAQS score.
 *
 * @return number of LEDs used on the bar.
 */
int StateMachine::iaqsHandleLeds(void) {
  float pm25Value = value.getAverage(Measurements::PM25);
  if (config.hasSensorSHT && config.isPMCorrectionEnabled()) {
    pm25Value = value.getCorrectedPM25(true);
  }
  float co2Value = value.getAverage(Measurements::CO2);

  /** An invalid reading (-1) would otherwise clamp to the best score and
   * show "Good". Use whichever pollutant is valid; empty bar if neither. */
  bool pmValid = utils::isValidPm(round(pm25Value));
  bool co2Valid = utils::isValidCO2(round(co2Value));
  if (!pmValid && !co2Valid) {
    return 0;
  }
  int pmScore = GoIaqs::pm25Score(pm25Value);
  int coScore = GoIaqs::co2Score(co2Value);
  int total;
  if (pmValid && co2Valid) {
    total = GoIaqs::totalScore(pmScore, coScore);
  } else {
    total = pmValid ? pmScore : coScore;
  }
  GoIaqs::Rgb color = GoIaqs::colorOf(GoIaqs::categoryOf(total));

  int numLeds = ag->ledBar.getNumberOfLeds();
  /** 1:1 LED-per-score mapping: worse score -> more LEDs lit. */
  int ledsLit = numLeds - total;
  if (ledsLit < 1) {
    ledsLit = 1;
  }
  if (ledsLit > numLeds) {
    ledsLit = numLeds;
  }

  for (int i = 0; i < ledsLit; i++) {
    ag->ledBar.setColor(color.r, color.g, color.b, numLeds - 1 - i);
  }

  Serial.printf("GO IAQS = %d [pm25 score %d, co2 score %d, leds %d]\n", total,
                pmScore, coScore, ledsLit);

  return ledsLit;
}

/**
 * @brief Show TVOC index LED status: whole bar in the color of the current
 * level
 *
 * The Sensirion VOC index is relative to the recent baseline of the room
 * (100 = typical). While the index is invalid (SGP41 warming up or failed)
 * no LED is lit.
 *
 * The first time the index enters the red band, the bar flashes red for 5
 * seconds. It flashes again only after the index has dropped back to yellow
 * or green (<= 250), so hovering around the red threshold doesn't keep
 * flashing.
 *
 * @return return total number of led that are used on the monitor
 */
int StateMachine::vocHandleLeds(void) {
  int vocValue = round(value.getAverage(Measurements::TVOC));
  if (!utils::isValidVOC(vocValue)) {
    return 0;
  }

  if (vocValue <= 250) {
    vocRedFlashed = false; /** re-arm the red flash */
  }

  if (vocValue <= 150) {
    return fillLedBar(RGB_COLOR_G);
  } else if (vocValue <= 250) {
    return fillLedBar(RGB_COLOR_Y);
  } else if (vocValue <= 350) {
    return fillLedBar(RGB_COLOR_O);
  }

  if (!vocRedFlashed) {
    vocRedFlashed = true;
    logInfo("VOC entered red, flashing LED bar");
    flashLedBar(RGB_COLOR_R, 5000);
  }
  return fillLedBar(RGB_COLOR_R);
}

/**
 * @brief Blink the whole bar in one color (250 ms on / 250 ms off). Blocks
 * for durationMs; leaves the bar cleared.
 */
void StateMachine::flashLedBar(uint8_t r, uint8_t g, uint8_t b,
                               uint32_t durationMs) {
  const uint32_t halfPeriodMs = 250;
  for (uint32_t t = 0; t < durationMs; t += 2 * halfPeriodMs) {
    fillLedBar(r, g, b);
    ag->ledBar.show();
    delay(halfPeriodMs);
    ag->ledBar.clear();
    ag->ledBar.show();
    delay(halfPeriodMs);
  }
}

void StateMachine::co2Calibration(void) {
  if (config.isCo2CalibrationRequested() && config.hasSensorS8) {
    logInfo("CO2 Calibration");

    /** Count down to 0 then start */
    for (int i = 0; i < SENSOR_CO2_CALIB_COUNTDOWN_MAX; i++) {
      if (ag->isOne() || (ag->isPro4_2()) || ag->isPro3_3()) {
        String str =
            "after " + String(SENSOR_CO2_CALIB_COUNTDOWN_MAX - i) + " sec";
        disp.setText("Start CO2 calib", str.c_str(), "");
      } else if (ag->isBasic()) {
        String str = String(SENSOR_CO2_CALIB_COUNTDOWN_MAX - i) + " sec";
        disp.setText("CO2 Calib", "after", str.c_str());
      } else {
        logInfo("Start CO2 calib after " +
                String(SENSOR_CO2_CALIB_COUNTDOWN_MAX - i) + " sec");
      }
      delay(1000);
    }

    if (ag->s8.setBaselineCalibration()) {
      if (ag->isOne() || (ag->isPro4_2()) || ag->isPro3_3()) {
        disp.setText("Calibration", "success", "");
      } else if (ag->isBasic()) {
        disp.setText("CO2 Calib", "success", "");
      } else {
        logInfo("CO2 Calibration: success");
      }
      delay(1000);
      if (ag->isOne() || (ag->isPro4_2()) || ag->isPro3_3() || ag->isBasic()) {
        disp.setText("Wait for", "calib done", "...");
      } else {
        logInfo("CO2 Calibration: Wait for calibration finish...");
      }

      /** Count down wait for finish */
      /** Bounded: a failed S8 read never reports done, and an endless wait
       * here would let the watchdog reset the board mid-calibration. */
      const int calibTimeoutSec = 30;
      int count = 0;
      while (ag->s8.isBaseLineCalibrationDone() == false &&
             count < calibTimeoutSec) {
        delay(1000);
        count++;
      }
      bool calibDone = count < calibTimeoutSec;
      if (ag->isOne() || (ag->isPro4_2()) || ag->isPro3_3() || ag->isBasic()) {
        if (calibDone) {
          String str = "after " + String(count);
          disp.setText("Calib done", str.c_str(), "sec");
        } else {
          disp.setText("Calib", "timed out", "");
        }
      } else if (calibDone) {
        logInfo("CO2 Calibration: finish after " + String(count) + " sec");
      } else {
        logInfo("CO2 Calibration: timed out waiting for sensor");
      }
      delay(2000);
    } else {
      if (ag->isOne() || (ag->isPro4_2()) || ag->isPro3_3()) {
        disp.setText("Calibration", "failure!!!", "");
      } else if (ag->isBasic()) {
        disp.setText("CO2 calib", "failure!!!", "");
      } else {
        logInfo("CO2 Calibration: failure!!!");
      }
      delay(2000);
    }
  }

  if (config.getCO2CalibrationAbcDays() >= 0 && config.hasSensorS8) {
    int newHour = config.getCO2CalibrationAbcDays() * 24;
    int curHour = ag->s8.getAbcPeriod();
    if (curHour != newHour) {
      String resultStr = "failure";
      if (ag->s8.setAbcPeriod(config.getCO2CalibrationAbcDays() * 24)) {
        resultStr = "successful";
      }
      String fromStr = String(curHour / 24) + " days";
      if (curHour == 0) {
        fromStr = "off";
      }
      String toStr = String(config.getCO2CalibrationAbcDays()) + " days";
      if (config.getCO2CalibrationAbcDays() == 0) {
        toStr = "off";
      }
      String msg =
          "Setting S8 from " + fromStr + " to " + toStr + " " + resultStr;
      logInfo(msg);
    }
  } else {
    logWarning("CO2 S8 not available, set 'abcDays' ignored");
  }
}

void StateMachine::ledBarTest(void) {
  if (config.isLedBarTestRequested()) {
    if (ag->isOne()) {
      ag->ledBar.clear();
      if (config.getCountry() == "TH") {
        uint32_t tstart = millis();
        logInfo("Start run LED test for 2 min");
        while (1) {
          ledBarRunTest();
          uint32_t ms = (uint32_t)(millis() - tstart);
          if (ms >= (60 * 1000 * 2)) {
            logInfo("LED test after 2 min finish");
            break;
          }
        }
      } else {
        ledBarRunTest();
      }
    } else if (ag->isOpenAir()) {
      ledBarRunTest();
    }
  }
}

void StateMachine::ledBarPowerUpTest(void) {
  if (ag->isOne()) {
    ag->ledBar.clear();
  }
  ledBarRunTest();
}

void StateMachine::ledBarRunTest(void) {
  if (ag->isOne()) {
    disp.setText("LED Test", "running", ".....");
    runLedTest('r');
    ag->ledBar.show();
    delay(1000);
    runLedTest('g');
    ag->ledBar.show();
    delay(1000);
    runLedTest('b');
    ag->ledBar.show();
    delay(1000);
    runLedTest('w');
    ag->ledBar.show();
    delay(1000);
    runLedTest('n');
    ag->ledBar.show();
    delay(1000);
  } else if (ag->isOpenAir()) {
    for (int i = 0; i < 100; i++) {
      ag->statusLed.setOn();
      delay(LED_TEST_BLINK_DELAY);
      ag->statusLed.setOff();
      delay(LED_TEST_BLINK_DELAY);
    }
  }
}

void StateMachine::runLedTest(char color) {
  int r = 0;
  int g = 0;
  int b = 0;
  switch (color) {
  case 'g':
    g = 255;
    break;
  case 'y':
    r = 255;
    g = 255;
    break;
  case 'o':
    r = 255;
    g = 128;
    break;
  case 'r':
    r = 255;
    break;
  case 'b':
    b = 255;
    break;
  case 'w':
    r = 255;
    g = 255;
    b = 255;
    break;
  case 'p':
    r = 153;
    b = 153;
    break;
  case 'z':
    r = 102;
    break;
  case 'n':
  default:
    break;
  }
  ag->ledBar.setColor(r, g, b);
}

/**
 * @brief Construct a new Ag State Machine:: Ag State Machine object
 *
 * @param disp OledDisplay
 * @param log Serial Stream
 * @param value Measurements
 * @param config Configuration
 */
StateMachine::StateMachine(OledDisplay &disp, Stream &log, Measurements &value,
                           Configuration &config)
    : PrintLog(log, "StateMachine"), disp(disp), value(value), config(config) {}

StateMachine::~StateMachine() {}

/**
 * @brief OLED display show content from state value
 *
 * @param state
 */
void StateMachine::displayHandle(AgStateMachineState state) {
  // Ignore handle if not support display
  if (!(ag->isOne() || (ag->isPro4_2()) || ag->isPro3_3() || ag->isBasic())) {
    if (state == AgStateMachineCo2Calibration) {
      co2Calibration();
    }
    return;
  }

  if (state > AgStateMachineNormal) {
    logError("displayHandle: State invalid");
    return;
  }

  dispState = state;

  switch (state) {
  case AgStateMachineWiFiManagerMode:
  case AgStateMachineWiFiManagerPortalActive: {
    if (wifiConnectCountDown >= 0) {
      if (ag->isBasic()) {
        String ssid = "\"airgradient-" + ag->deviceId() + "\"    " +
                      String(wifiConnectCountDown) + String("s");
        disp.setText("Connect to hotspot:", ssid.c_str(), "");
      } else {
        // NOTE: This bool is hardcoded!
        disp.showWiFiProvisioning((wifiConnectCountDown == 180), wifiConnectCountDown);
      }
      wifiConnectCountDown--;
    }
    break;
  }
  case AgStateMachineWiFiManagerStaConnecting: {
    disp.setText("Trying to", "connect to WiFi", "...");
    break;
  }
  case AgStateMachineWiFiManagerStaConnected: {
    disp.setText("WiFi connection", "successful", "");
    break;
  }
  case AgStateMachineWiFiOkServerConnecting: {
    if (ag->isBasic()) {
      disp.setText("Connecting", "to", "Server...");
    } else {
      disp.setText("Connecting to", "Server", "...");
    }

    break;
  }
  case AgStateMachineWiFiOkServerConnected: {
    disp.setText("Server", "connection", "successful");
    break;
  }
  case AgStateMachineWiFiManagerConnectFailed: {
    disp.setText("WiFi not", "connected", "");
    break;
  }
  case AgStateMachineWiFiOkServerConnectFailed: {
    // displayShowText("Server not", "reachable", "");
    break;
  }
  case AgStateMachineWiFiOkServerOkSensorConfigFailed: {
    if (ag->isBasic()) {
      disp.setText("Monitor", "not on", "dashboard");
    } else {
      disp.setText("Monitor not", "setup on", "dashboard");
    }
    break;
  }
  case AgStateMachineWiFiLost: {
    disp.showDashboard(OledDisplay::DashBoardStatusWiFiIssue);
    break;
  }
  case AgStateMachineServerLost: {
    disp.showDashboard(OledDisplay::DashBoardStatusServerIssue);
    break;
  }
  case AgStateMachineSensorConfigFailed: {
    if (addToDashBoard) {
      uint32_t ms = (uint32_t)(millis() - addToDashboardTime);
      if (ms >= 5000) {
        addToDashboardTime = millis();
        if (addToDashBoardToggle) {
          disp.showDashboard(OledDisplay::DashBoardStatusAddToDashboard);
        } else {
          disp.showDashboard(OledDisplay::DashBoardStatusDeviceId);
        }
        addToDashBoardToggle = !addToDashBoardToggle;
      }
    } else {
      disp.showDashboard();
    }
    break;
  }
  case AgStateMachineNormal: {
    if (config.isOfflineMode()) {
      disp.showDashboard(
          OledDisplay::DashBoardStatusOfflineMode);
    } else {
      disp.showDashboard();
    }
    break;
  }
  case AgStateMachineCo2Calibration:
    co2Calibration();
    break;
  default:
    break;
  }
}

/**
 * @brief OLED display show content as previous state updated
 *
 */
void StateMachine::displayHandle(void) { displayHandle(dispState); }

/**
 * @brief Update status add to dashboard
 *
 */
void StateMachine::displaySetAddToDashBoard(void) {
  if (addToDashBoard == false) {
    addToDashboardTime = 0;
    addToDashBoardToggle = true;
  }
  addToDashBoard = true;
}

void StateMachine::displayClearAddToDashBoard(void) { addToDashBoard = false; }

/**
 * @brief Set WiFi connection coundown on dashboard
 *
 * @param count Seconds
 */
void StateMachine::displayWiFiConnectCountDown(int count) {
  wifiConnectCountDown = count;
}

/**
 * @brief Init before start LED bar animation
 *
 */
void StateMachine::ledAnimationInit(void) { ledBarAnimationCount = -1; }

/**
 * @brief Handle LED from state, only handle LED if board type is: One Indoor or
 * Open Air
 *
 * @param state
 */
void StateMachine::handleLeds(AgStateMachineState state) {
  /** Ignore if board type if not ONE_INDOOR or OPEN_AIR_OUTDOOR */
  if ((ag->getBoardType() != BoardType::ONE_INDOOR) &&
      (ag->getBoardType() != BoardType::OPEN_AIR_OUTDOOR)) {
    return;
  }

  if (state > AgStateMachineNormal) {
    logError("ledHandle: state invalid");
    return;
  }

  ledState = state;
  switch (state) {
  case AgStateMachineWiFiManagerMode: {
    /** In WiFi Manager Mode */
    /** Turn LED OFF */
    /** Turn middle LED Color */
    if (ag->isOne()) {
      ag->ledBar.clear();
      ag->ledBar.setColor(0, 0, 255, ag->ledBar.getNumberOfLeds() / 2);
    } else {
      ag->statusLed.setStep();
    }
    break;
  }
  case AgStateMachineWiFiManagerPortalActive: {
    /** WiFi Manager has connected to mobile phone */
    if (ag->isOne()) {
      ag->ledBar.clear();
      ag->ledBar.setColor(0, 0, 255);
    } else {
      ag->statusLed.setOn();
    }
    break;
  }
  case AgStateMachineWiFiManagerStaConnecting: {
    /** after SSID and PW entered and OK clicked, connection to WiFI network is
     * attempted */
    if (ag->isOne()) {
      ag->ledBar.clear();
      ledBarSingleLedAnimation(255, 255, 255);
    } else {
      ag->statusLed.setOff();
    }
    break;
  }
  case AgStateMachineWiFiManagerStaConnected: {
    /** Connecting to WiFi worked */
    if (ag->isOne()) {
      ag->ledBar.clear();
      ag->ledBar.setColor(255, 255, 255);
    } else {
      ag->statusLed.setOff();
    }
    break;
  }
  case AgStateMachineWiFiOkServerConnecting: {
    /** once connected to WiFi an attempt to reach the server is performed */
    if (ag->isOne()) {
      ag->ledBar.clear();
      ledBarSingleLedAnimation(0, 255, 0);
    } else {
      ag->statusLed.setOff();
    }
    break;
  }
  case AgStateMachineWiFiOkServerConnected: {
    /** Server is reachable, all ﬁne */
    if (ag->isOne()) {
      ag->ledBar.clear();
      ag->ledBar.setColor(0, 255, 0);
    } else {
      ag->statusLed.setOff();

      /** two time slow blink, then off */
      for (int i = 0; i < 2; i++) {
        ledStatusBlinkDelay(LED_SLOW_BLINK_DELAY);
      }

      ag->statusLed.setOff();
    }
    break;
  }
  case AgStateMachineWiFiManagerConnectFailed: {
    /** Cannot connect to WiFi (e.g. wrong password, WPA Enterprise etc.) */
    if (ag->isOne()) {
      ag->ledBar.clear();
      ag->ledBar.setColor(RGB_WARN_WIFI);
    } else {
      ag->statusLed.setOff();

      for (int j = 0; j < 3; j++) {
        for (int i = 0; i < 3; i++) {
          ledStatusBlinkDelay(LED_FAST_BLINK_DELAY);
        }
        delay(2000);
      }
      ag->statusLed.setOff();
    }
    break;
  }
  case AgStateMachineWiFiOkServerConnectFailed: {
    /** Connected to WiFi but server not reachable, e.g. firewall block/
     * whitelisting needed etc. */
    if (ag->isOne()) {
      ag->ledBar.clear();
      ag->ledBar.setColor(RGB_WARN_SERVER);
    } else {
      ag->statusLed.setOff();
      for (int j = 0; j < 3; j++) {
        for (int i = 0; i < 4; i++) {
          ledStatusBlinkDelay(LED_FAST_BLINK_DELAY);
        }
        delay(2000);
      }
      ag->statusLed.setOff();
    }
    break;
  }
  case AgStateMachineWiFiOkServerOkSensorConfigFailed: {
    /** Server reachable but sensor not configured correctly */
    if (ag->isOne()) {
      ag->ledBar.clear();
      ag->ledBar.setColor(RGB_WARN_CONFIG);
    } else {
      ag->statusLed.setOff();
      for (int j = 0; j < 3; j++) {
        for (int i = 0; i < 5; i++) {
          ledStatusBlinkDelay(LED_FAST_BLINK_DELAY);
        }
        delay(2000);
      }
      ag->statusLed.setOff();
    }
    break;
  }
  case AgStateMachineWiFiLost: {
    /** Connection to WiFi network failed credentials incorrect encryption not
     * supported etc. */
    if (ag->isOne()) {
      if (config.getLedBarMode() == LedBarMode::LedBarModeIaqs) {
        /** IAQS mode: suppress the score bar so only the notification LED
         *  is visible. */
        ag->ledBar.clear();
        ag->ledBar.setColor(RGB_WARN_WIFI, 0);
      } else {
        sensorhandleLeds();
        /** Warning always overwrites the far-left LED */
        ag->ledBar.setColor(RGB_WARN_WIFI, 0);
      }
    } else {
      ag->statusLed.setOff();
    }
    break;
  }
  case AgStateMachineServerLost: {
    /** Connected to WiFi network but the server cannot be reached through the
     * internet, e.g. blocked by firewall */
    if (ag->isOne()) {
      if (config.getLedBarMode() == LedBarMode::LedBarModeIaqs) {
        ag->ledBar.clear();
        ag->ledBar.setColor(RGB_WARN_SERVER, 0);
      } else {
        sensorhandleLeds();
        /** Warning always overwrites the far-left LED */
        ag->ledBar.setColor(RGB_WARN_SERVER, 0);
      }
    } else {
      ag->statusLed.setOff();
    }
    break;
  }
  case AgStateMachineSensorConfigFailed: {
    /** Server is reachable but there is some configuration issue to be fixed on
     * the server side */
    if (ag->isOne()) {
      if (config.getLedBarMode() == LedBarMode::LedBarModeIaqs) {
        ag->ledBar.clear();
        ag->ledBar.setColor(RGB_WARN_CONFIG, 0);
      } else {
        sensorhandleLeds();
        /** Warning always overwrites the far-left LED */
        ag->ledBar.setColor(RGB_WARN_CONFIG, 0);
      }
    } else {
      ag->statusLed.setOff();
    }
    break;
  }
  case AgStateMachineNormal: {
    if (ag->isOne()) {
      sensorhandleLeds();
    } else {
      ag->statusLed.setOff();
    }
    break;
  }
  case AgStateMachineLedBarTest:
    ledBarTest();
    break;
  case AgStateMachineLedBarPowerUpTest:
    ledBarPowerUpTest();
  default:
    break;
  }

  // Show LED bar color
  if (ag->isOne()) {
    ag->ledBar.show();
  }
}

/**
 * @brief Handle LED as previous state updated
 *
 */
void StateMachine::handleLeds(void) { handleLeds(ledState); }

/**
 * @brief Set display state
 *
 * @param state
 */
void StateMachine::setDisplayState(AgStateMachineState state) {
  dispState = state;
}

/**
 * @brief Get current display state
 *
 * @return AgStateMachineState
 */
AgStateMachineState StateMachine::getDisplayState(void) { return dispState; }

/**
 * @brief Set AirGradient instance
 *
 * @param ag Point to AirGradient instance
 */
void StateMachine::setAirGradient(AirGradient *ag) { this->ag = ag; }

/**
 * @brief Get current LED state
 *
 * @return AgStateMachineState
 */
AgStateMachineState StateMachine::getLedState(void) { return ledState; }

void StateMachine::executeCo2Calibration(void) {
  displayHandle(AgStateMachineCo2Calibration);
}

void StateMachine::executeLedBarTest(void) {
  handleLeds(AgStateMachineLedBarTest);
}

/**
 * @brief Show every LED bar color used by the firmware, then restore the bar.
 *
 * Whole bar green, yellow, orange, red (air quality levels), then a green bar
 * with the far-left LED cyan, white, purple (status warnings). ~3 s per step.
 */
void StateMachine::executeLedBarPreview(void) {
  if (!config.isLedBarPreviewRequested() || !ag->isOne()) {
    return;
  }

  struct Rgb {
    uint8_t r, g, b;
  };
  static const Rgb levels[] = {
      {RGB_COLOR_G}, {RGB_COLOR_Y}, {RGB_COLOR_O}, {RGB_COLOR_R}};
  static const Rgb warnings[] = {
      {RGB_WARN_WIFI}, {RGB_WARN_SERVER}, {RGB_WARN_CONFIG}};
  const uint32_t stepMs = 3000;

  logInfo("LED bar color preview");
  disp.setText("LED colors", "preview", "...");
  for (const Rgb &c : levels) {
    fillLedBar(c.r, c.g, c.b);
    ag->ledBar.show();
    delay(stepMs);
  }
  for (const Rgb &c : warnings) {
    fillLedBar(RGB_COLOR_G);
    ag->ledBar.setColor(c.r, c.g, c.b, 0);
    ag->ledBar.show();
    delay(stepMs);
  }
  /** VOC red alert flash */
  flashLedBar(RGB_COLOR_R, 5000);

  /** Restore the bar for the current state */
  ag->ledBar.clear();
  handleLeds(ledState);
  ag->ledBar.show();
}

/**
 * @brief Show a requested RGB color on the whole bar or on one LED, then
 * restore the bar.
 */
void StateMachine::executeLedBarColorTest(void) {
  uint8_t r, g, b;
  int led, seconds;
  if (!config.getLedBarColorTest(r, g, b, led, seconds) || !ag->isOne()) {
    return;
  }

  int numLeds = ag->ledBar.getNumberOfLeds();
  if (led >= numLeds) {
    logWarning("LED color test: led " + String(led) + " out of range 0-" +
               String(numLeds - 1));
    return;
  }

  ag->ledBar.clear();
  if (led < 0) {
    fillLedBar(r, g, b);
  } else {
    ag->ledBar.setColor(r, g, b, led);
  }
  ag->ledBar.show();
  delay((uint32_t)seconds * 1000);

  /** Restore the bar for the current state */
  ag->ledBar.clear();
  handleLeds(ledState);
  ag->ledBar.show();
}

void StateMachine::executeLedBarPowerUpTest(void) {
  handleLeds(AgStateMachineLedBarPowerUpTest);
}
