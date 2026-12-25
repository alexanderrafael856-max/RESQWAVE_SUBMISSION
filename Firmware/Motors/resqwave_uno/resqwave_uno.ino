/*
  ResQWave - mobility firmware for an Arduino Uno R3 + 2 DRV8871 driver boards (motor kits) + 2 JGA25-370 encoders.
  Control: USB serial at 115200 baud (Arduino IDE Serial Monitor, line ending "Newline").
  Status: written for the design submission, NOT run on hardware yet.

  Wiring (kicad/ResQWave_Arduino_Uno_Cableado.kicad_sch):
    D9 / D10  left  DRV8871 IN1 / IN2      D5 / D6  right DRV8871 IN1 / IN2
    D2 / D4   left  encoder A / B          D3 / D7  right encoder A / B      (encoders at 5 V)
    D8        E-stop NO contact to GND (optional; open = not pressed)
    The E-stop NC contact cuts all battery power in hardware. This firmware is only the second layer.

  Safety rules:
    - boots DISARMED; motors only move after ARM
    - ARM is refused while the E-stop NO contact reads pressed
    - every move has a duration (max 3 s), then the motors stop by themselves
    - duty limited to 95 % (12.6 V full battery, 12 V motors) and ramped
    - stall guard: if a motor gets more than 35 % duty but its encoder does not move for 0.7 s -> DISARM
    - hardware watchdog (500 ms) resets the board if the loop hangs (it boots DISARMED again)

  Commands (one per line):
    ARM                      arm the motors
    STOP  (or X)             stop and disarm
    J <left%> <right%> <ms>  drive each side, -100..100 %, for ms (max 3000)
    F/B/L/R [pct] [ms]       forward / back / turn left / turn right (default 50 %, 1000 ms)
    S                        status line (JSON)
    Z                        zero the encoder counters
*/
#include <avr/wdt.h>

// ---------------- pins
const uint8_t L_IN1 = 9, L_IN2 = 10, R_IN1 = 5, R_IN2 = 6;
const uint8_t L_ENC_A = 2, L_ENC_B = 4, R_ENC_A = 3, R_ENC_B = 7;
const uint8_t ESTOP_NO = 8;

// ---------------- settings (check them with the first tests in Firmware/Motors/README.md)
const bool INVERT_LEFT = false;           // flip if a track runs backwards on "F"
const bool INVERT_RIGHT = false;
const bool INVERT_ENC_LEFT = false;       // flip if forward gives negative counts
const bool INVERT_ENC_RIGHT = false;
const int MAX_DUTY_PCT = 95;
const int RAMP_PCT_PER_10MS = 4;          // 0 -> 95 % in about 0.25 s
const unsigned long MAX_MOVE_MS = 3000;
const int STALL_DUTY_PCT = 35;
const unsigned long STALL_MS = 700;
const float COUNTS_PER_OUTPUT_REV = 11.0 * 2.0 * 45.0;   // 11 PPR, both edges of A, 45:1 gearbox (check: 10 turns by hand = about 9900 counts)

// ---------------- state
volatile long cntL = 0, cntR = 0;
bool armed = false;
const char *stopReason = "BOOT";
int targetL = 0, targetR = 0;             // percent
int dutyL = 0, dutyR = 0;                 // percent, ramped
unsigned long moveUntil = 0;
unsigned long lastRamp = 0, lastStallCheck = 0, lastRpm = 0;
long stallRefL = 0, stallRefR = 0;
unsigned long stallSinceL = 0, stallSinceR = 0;
long rpmRefL = 0, rpmRefR = 0;
float rpmL = 0, rpmR = 0;
char line[40];
uint8_t lineLen = 0;

void isrLeft() {
  bool a = digitalRead(L_ENC_A), b = digitalRead(L_ENC_B);
  cntL += ((a == b) != INVERT_ENC_LEFT) ? 1 : -1;
}
void isrRight() {
  bool a = digitalRead(R_ENC_A), b = digitalRead(R_ENC_B);
  cntR += ((a == b) != INVERT_ENC_RIGHT) ? 1 : -1;
}

bool estopPressed() { return digitalRead(ESTOP_NO) == LOW; }   // NO contact closes to GND when pressed

void driveOne(uint8_t in1, uint8_t in2, int pct, bool invert) {
  if (invert) pct = -pct;
  int pwm = map(abs(pct), 0, 100, 0, 255);
  if (pct > 0) { analogWrite(in2, 0); analogWrite(in1, pwm); }        // forward: IN1 PWM, IN2 low
  else if (pct < 0) { analogWrite(in1, 0); analogWrite(in2, pwm); }   // reverse: IN2 PWM, IN1 low
  else { analogWrite(in1, 0); analogWrite(in2, 0); }                  // coast
}

void applyDuty() {
  driveOne(L_IN1, L_IN2, dutyL, INVERT_LEFT);
  driveOne(R_IN1, R_IN2, dutyR, INVERT_RIGHT);
}

void disarm(const char *why) {
  armed = false;
  stopReason = why;
  targetL = targetR = dutyL = dutyR = 0;
  moveUntil = 0;
  applyDuty();
  Serial.print(F("DISARMED (")); Serial.print(why); Serial.println(F(")"));
}

long readCount(volatile long &c) { noInterrupts(); long v = c; interrupts(); return v; }

void status() {
  Serial.print(F("{\"armed\":")); Serial.print(armed ? F("true") : F("false"));
  Serial.print(F(",\"estop\":")); Serial.print(estopPressed() ? F("true") : F("false"));
  Serial.print(F(",\"reason\":\"")); Serial.print(stopReason);
  Serial.print(F("\",\"dutyL\":")); Serial.print(dutyL);
  Serial.print(F(",\"dutyR\":")); Serial.print(dutyR);
  Serial.print(F(",\"cntL\":")); Serial.print(readCount(cntL));
  Serial.print(F(",\"cntR\":")); Serial.print(readCount(cntR));
  Serial.print(F(",\"rpmL\":")); Serial.print(rpmL, 1);
  Serial.print(F(",\"rpmR\":")); Serial.print(rpmR, 1);
  Serial.println(F("}"));
}

void startMove(int l, int r, unsigned long ms) {
  if (!armed) { Serial.println(F("ERR not armed (send ARM)")); return; }
  l = constrain(l, -100, 100); r = constrain(r, -100, 100);
  targetL = constrain(l, -MAX_DUTY_PCT, MAX_DUTY_PCT);
  targetR = constrain(r, -MAX_DUTY_PCT, MAX_DUTY_PCT);
  moveUntil = millis() + min(ms, MAX_MOVE_MS);
  stallSinceL = stallSinceR = 0;
  Serial.print(F("OK move ")); Serial.print(targetL); Serial.print(' '); Serial.print(targetR);
  Serial.print(' '); Serial.println(min(ms, MAX_MOVE_MS));
}

void handleLine(char *s) {
  while (*s == ' ') s++;
  for (char *p = s; *p; p++) *p = toupper(*p);
  char cmd[8] = {0};
  long a = 50, b = 0, c = 1000;
  int n = sscanf(s, "%7s %ld %ld %ld", cmd, &a, &b, &c);
  if (n <= 0) return;
  if (!strcmp(cmd, "ARM")) {
    if (estopPressed()) { Serial.println(F("ERR E-stop pressed")); return; }
    armed = true; stopReason = "NONE";
    Serial.println(F("ARMED"));
  } else if (!strcmp(cmd, "STOP") || !strcmp(cmd, "X")) {
    disarm("STOP");
  } else if (!strcmp(cmd, "S")) {
    status();
  } else if (!strcmp(cmd, "Z")) {
    noInterrupts(); cntL = cntR = 0; interrupts();
    Serial.println(F("OK zero"));
  } else if (!strcmp(cmd, "J")) {
    if (n < 4) { Serial.println(F("ERR use: J <left%> <right%> <ms>")); return; }
    startMove((int)a, (int)b, (unsigned long)max(c, 0L));
  } else if (strlen(cmd) == 1 && strchr("FBLR", cmd[0])) {
    long pct = (n >= 2) ? a : 50;
    unsigned long ms = (n >= 3) ? (unsigned long)max(b, 0L) : 1000UL;
    switch (cmd[0]) {
      case 'F': startMove(pct, pct, ms); break;
      case 'B': startMove(-pct, -pct, ms); break;
      case 'L': startMove(-pct, pct, ms); break;
      case 'R': startMove(pct, -pct, ms); break;
    }
  } else {
    Serial.println(F("ERR unknown command (ARM, STOP, J, F, B, L, R, S, Z)"));
  }
}

void readSerial() {
  while (Serial.available()) {
    char ch = Serial.read();
    if (ch == '\n' || ch == '\r') {
      if (lineLen) { line[lineLen] = 0; handleLine(line); lineLen = 0; }
    } else if (lineLen < sizeof(line) - 1) {
      line[lineLen++] = ch;
    }
  }
}

int rampTo(int now, int target) {
  if (now < target) return min(now + RAMP_PCT_PER_10MS, target);
  if (now > target) return max(now - RAMP_PCT_PER_10MS, target);
  return now;
}

void checkStall(unsigned long now) {
  long cl = readCount(cntL), cr = readCount(cntR);
  if (abs(dutyL) >= STALL_DUTY_PCT) {
    if (cl != stallRefL) { stallRefL = cl; stallSinceL = now; }
    else if (stallSinceL == 0) stallSinceL = now;
    else if (now - stallSinceL > STALL_MS) { disarm("STALL_LEFT"); return; }
  } else { stallRefL = cl; stallSinceL = 0; }
  if (abs(dutyR) >= STALL_DUTY_PCT) {
    if (cr != stallRefR) { stallRefR = cr; stallSinceR = now; }
    else if (stallSinceR == 0) stallSinceR = now;
    else if (now - stallSinceR > STALL_MS) { disarm("STALL_RIGHT"); return; }
  } else { stallRefR = cr; stallSinceR = 0; }
}

void setup() {
  MCUSR = 0;
  wdt_disable();
  pinMode(L_IN1, OUTPUT); pinMode(L_IN2, OUTPUT); pinMode(R_IN1, OUTPUT); pinMode(R_IN2, OUTPUT);
  applyDuty();                                            // all low: motors coast
  pinMode(L_ENC_A, INPUT_PULLUP); pinMode(L_ENC_B, INPUT_PULLUP);
  pinMode(R_ENC_A, INPUT_PULLUP); pinMode(R_ENC_B, INPUT_PULLUP);
  pinMode(ESTOP_NO, INPUT_PULLUP);
  attachInterrupt(digitalPinToInterrupt(L_ENC_A), isrLeft, CHANGE);
  attachInterrupt(digitalPinToInterrupt(R_ENC_A), isrRight, CHANGE);
  Serial.begin(115200);
  Serial.println(F("ResQWave Uno mobility - DISARMED. Commands: ARM, STOP, J l r ms, F/B/L/R pct ms, S, Z"));
  wdt_enable(WDTO_500MS);
}

void loop() {
  wdt_reset();
  unsigned long now = millis();
  readSerial();

  if (armed && estopPressed()) disarm("ESTOP");
  if (moveUntil && (long)(now - moveUntil) >= 0) { targetL = targetR = 0; moveUntil = 0; }

  if (now - lastRamp >= 10) {
    lastRamp = now;
    if (armed) { dutyL = rampTo(dutyL, targetL); dutyR = rampTo(dutyR, targetR); }
    else { dutyL = dutyR = 0; }
    applyDuty();
  }
  if (armed && now - lastStallCheck >= 50) { lastStallCheck = now; checkStall(now); }
  if (now - lastRpm >= 250) {
    long cl = readCount(cntL), cr = readCount(cntR);
    float dtMin = (now - lastRpm) / 60000.0;
    rpmL = (cl - rpmRefL) / COUNTS_PER_OUTPUT_REV / dtMin;
    rpmR = (cr - rpmRefR) / COUNTS_PER_OUTPUT_REV / dtMin;
    rpmRefL = cl; rpmRefR = cr; lastRpm = now;
  }
}
