/* 
Sarah Al mamoun
A short piezo performance in three parts, played with the IMU + two piezos + an OLED. The OLED shows the name of the part (and a countdown)
libraries needed: Adafruit LSM6DS, Madgwick, Adafruit SSD1306, Adafruit GFX, DFPongController, NimBLE-Arduino, Plaquette (0.9.4) used only to smooth (filter) the tilts that drive the sound. 
Open the Serial Monitor or the Serial Plotter at 115200 baud 
*/

#include <Wire.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <Adafruit_LSM6DS3TRC.h>
#include <MadgwickAHRS.h>
#include <DFPongController.h>
#include <PlaquetteLib.h>  
using pq::constrain; //Plaquette's version of constrain() and degrees()
using pq::degrees;

#define SCREEN_ADDRESS 0x3C

Adafruit_SSD1306 display(128, 64, &Wire, -1);
Adafruit_LSM6DS3TRC imu;
Madgwick filter;
DFPongController controller;

int controllerNumber = 4; //DFpong controller ID 

//IMU readings
sensors_event_t accel; 
sensors_event_t gyro;
sensors_event_t temp;

float roll; //tilt in degrees, from the filter
float pitch;

int minAngle = -90;       //X axis pointing up
int maxAngle = 90;        //X axis pointing down
bool flipPaddle = false;  //true if the paddle goes the wrong way

// smoothing (Plaquette)
pq::Smoother noteSmoother(0.3f);  //seconds: bigger = smoother, slower
pq::Smoother sideSmoother(0.3f);
float soundAngle = 0;  //smoothed tilt
float sideAngle = 0;   //smoothed side tilt

//  the three parts  
enum { MODE_OFF,
       MODE_TWINKLE,
       MODE_PONG,
       MODE_COUNT };
const char* modeNames[] = { "OFF", "TWINKLE", "PONG" };
int buzzerMode = MODE_OFF;

int buttonPin = BUTTON;  //LOW when pressed
int lastButtonState = HIGH;

//  fades in ms  
int fadeInTime = 3000;        //OFF > TWINKLE
int crossfadeTime = 5000;     //TWINKLE > PONG (button)
int fadeOutTime = 3000;       //PONG > OFF
int timerFadeOutTime = 3000;  //countdown: TWINKLE out..
int timerFadeInTime = 4000;   //then PONG in

enum { T_NONE,
       T_FADE_TO_OFF,
       T_CROSSFADE,
       T_TIMER_OUT };
int transition = T_NONE;

//  countdown while flat  
int flatTolerance = 15;          //degrees
unsigned long flatHold = 10000;  //ms to hold flat
unsigned long flatSince = 0;     //0 = not flat
int countdown = -1;              //-1 = no countdown

//  the two buzzers (index 0 = buzzer 1, 1 = buzzer 2)  
const int pins[2] = { 27, 33 };
int owner[2] = { MODE_OFF, MODE_OFF };  //which part each buzzer plays
float vol[2] = { 0, 0 };                //0 = silent, 1 = full
float volTarget[2] = { 0, 0 };
float volRate[2] = { 0, 0 };  //per ms
unsigned long lastFadeUpdate = 0;
unsigned long offAt[2] = { 0, 0 };  //when each beep ends
int freq[2] = { 0, 0 };             //0 = silent, -1 = replay
unsigned long lastContinuous = 0;

//  PONG  
int mirrorScale[] = { 523, 587, 784, 880 };  //C5 D5 G5 A5
int mirrorLength = 4;
int noteFadeTime = 120;  //ms per note change
float noteGain[2] = { 1, 1 };

int slowestTwinkle = 350;  //ms per step
int fastestTwinkle = 50;
int beatMs = slowestTwinkle * 2;  //pulse beat (700 ms)
int pulseStart = 10;              //degrees sideways before pulsing
int pulseFull = 45;               //degrees for the deepest pulse
float pulseDepth = 0;
float pulseGain[2] = { 1, 1 };

//  TWINKLE  
int twinkleScale[] = { 1047, 1175, 1319, 1568, 1760 };  //C6 pentatonic
int twinkleLength = 5;
int twinkleIndex = 0;  //0 to 9 (two octaves)
int seqStep = 0;
unsigned long nextStepAt = 0;

//  the cut (TWINKLE only)  
int shakeAmount = 10;   //1 - 63: lower = easier
int cutCooldown = 300;  //ms
unsigned long lastCutAt = 0;

int cutHigh = 3000;      //Hz, start of the slash
int cutLow = 300;        //Hz, end of the slash
int cutShortest = 80;    //ms
int cutLongest = 260;    //ms
int cutSmallTurn = 150;  //deg/s
int cutBigTurn = 1200;   //deg/s
int cutEcho = 40;        //ms delay on buzzer 2
bool cutActive = false;
unsigned long cutStart = 0;
int cutLength = 0;
unsigned long lastCutUpdate = 0;

unsigned long lastUpdate = 0;  //timers for loop()
unsigned long lastSend = 0;
unsigned long lastScreen = 0;

//starts everything: Serial, Bluetooth, screen, IMU, filter and the two buzzers
void setup() {
  pq::Plaquette.begin();
  Serial.begin(115200);
  delay(1000);  //time to open the port

  Serial.println();
  Serial.println("Starting...");

  pinMode(buttonPin, INPUT);

  controller.setControllerNumber(controllerNumber);
  controller.begin();
  Serial.println("BLE started, ready to pair");

  pinMode(NEOPIXEL_I2C_POWER, OUTPUT);
  digitalWrite(NEOPIXEL_I2C_POWER, HIGH);  //powers the STEMMA QT port
  delay(100);
  rgbLedWrite(RGB_BUILTIN, 0, 0, 0);  //NeoPixel off

  if (!display.begin(SSD1306_SWITCHCAPVCC, SCREEN_ADDRESS)) {
    Serial.println("Screen not found: try 0x3D or check the wiring");
  }
  display.setTextColor(SSD1306_WHITE);

  if (!imu.begin_I2C()) {
    Serial.println("No IMU found: check the STEMMA QT cable");
  }
  imu.enableWakeup(true, 0, shakeAmount);  //shake detector, for the cut

  filter.begin(100);  //100 readings a second

  ledcAttachChannel(pins[0], 1000, 10, 8);  //one LEDC channel per buzzer
  ledcAttachChannel(pins[1], 1001, 10, 9);
  silence(0);
  silence(1);
}

//the main flow: read the IMU, update the sound, then check the button / paddle, then the screen
void loop() {
  pq::Plaquette.step();
  controller.update();  //keeps the Bluetooth connection going

  if (millis() - lastUpdate >= 10)  //every 10 ms: read the tilt
  {
    lastUpdate = millis();
    readIMU();
  }

  updateFades();       //move the volumes
  updateTransition();  //finish a fade between parts
  checkFlat();         //the 10-second countdown
  updateSound();       //play the current part

  if (millis() - lastSend >= 50)  //every 50 ms: button, paddle, Serial
  {
    lastSend = millis();
    checkButton();
    if (buzzerMode == MODE_PONG) movePaddle();
    printReadings();
  }

  for (int i = 0; i < 2; i++)  //end beeps whose time is up
  {
    if (offAt[i] != 0 && millis() >= offAt[i]) {
      silence(i);
      offAt[i] = 0;
    }
  }

  if (millis() - lastScreen >= 200)  //every 200 ms: the screen
  {
    lastScreen = millis();
    showOnScreen();
  }
}

//reads the IMU, updates the tilt and the smoothed angles, and checks for a cut
void readIMU() {
  imu.getEvent(&accel, &gyro, &temp);

  filter.updateIMU(degrees(gyro.gyro.x), degrees(gyro.gyro.y), degrees(gyro.gyro.z),
                   accel.acceleration.x, accel.acceleration.y, accel.acceleration.z);
  roll = filter.getRoll();
  pitch = filter.getPitch();

  soundAngle = noteSmoother.put(constrain(pitch, (float)minAngle, (float)maxAngle));

  float ax = accel.acceleration.x;  //side tilt from gravity (works when vertical)
  float ay = accel.acceleration.y;
  float az = accel.acceleration.z;
  float g = sqrt(ax * ax + ay * ay + az * az);
  float yTilt = (g > 0) ? degrees(asin(constrain(ay / g, -1.0f, 1.0f))) : 0;
  sideAngle = sideSmoother.put(yTilt);

  if (imu.shake() && millis() - lastCutAt > (unsigned long)cutCooldown) {
    lastCutAt = millis();
    startCut();
  }
}

//sends the paddle position to the game (DFPongController keeps it in range)
void movePaddle() {
  if (flipPaddle) controller.sendPosition((long)pitch, maxAngle, minAngle);
  else controller.sendPosition((long)pitch, minAngle, maxAngle);
}

//the button moves to the next part: OFF -> TWINKLE -> PONG -> OFF
void checkButton() {
  int buttonState = digitalRead(buttonPin);

  if (buttonState == LOW && lastButtonState == HIGH && transition == T_NONE) {
    int next = (buzzerMode + 1) % MODE_COUNT;
    Serial.print("Button: ");
    Serial.print(modeNames[buzzerMode]);
    Serial.print(" -> ");
    Serial.println(modeNames[next]);

    if (buzzerMode == MODE_OFF)  //OFF -> TWINKLE: fade in
    {
      switchTo(next);
      fadeBoth(1, fadeInTime);
    } else if (next == MODE_OFF)  //PONG -> OFF: fade out
    {
      fadeBoth(0, fadeOutTime);
      transition = T_FADE_TO_OFF;
    } else  //TWINKLE -> PONG: crossfade
    {
      buzzerMode = next;
      owner[1] = next;  //buzzer 2 starts PONG...
      resetBuzzer(1);
      vol[1] = 0;
      fadeTo(1, 1, crossfadeTime);
      fadeTo(0, 0, crossfadeTime);  //...buzzer 1 fades out its TWINKLE
      transition = T_CROSSFADE;
    }
  }
  lastButtonState = buttonState;
}

//jumps straight to a part, on both buzzers
void switchTo(int newMode) {
  buzzerMode = newMode;
  owner[0] = newMode;
  owner[1] = newMode;
  resetBuzzer(0);
  resetBuzzer(1);
  seqStep = 0;
  nextStepAt = 0;
  cutActive = false;
  flatSince = 0;
  countdown = -1;
  Serial.print("Mode: ");
  Serial.println(modeNames[newMode]);
}

//silences a buzzer and gets it ready for a new note
void resetBuzzer(int i) {
  silence(i);
  offAt[i] = 0;
  freq[i] = -1;
}

//starts fading one buzzer to a volume (0 to 1) over some ms
void fadeTo(int i, float target, int ms) {
  volTarget[i] = target;
  volRate[i] = (ms > 0) ? abs(target - vol[i]) / ms : 1;
}

//the same, for both buzzers
void fadeBoth(float target, int ms) {
  fadeTo(0, target, ms);
  fadeTo(1, target, ms);
}

//moves the volumes a little towards their targets
void updateFades() {
  if (millis() - lastFadeUpdate < 10) return;
  unsigned long dt = millis() - lastFadeUpdate;
  lastFadeUpdate = millis();

  for (int i = 0; i < 2; i++) {
    float step = volRate[i] * dt;
    if (vol[i] < volTarget[i]) vol[i] = min(vol[i] + step, volTarget[i]);
    if (vol[i] > volTarget[i]) vol[i] = max(vol[i] - step, volTarget[i]);
  }
}

//finishes a transition once the fade out is done
void updateTransition() {
  if (transition == T_FADE_TO_OFF && vol[0] <= 0 && vol[1] <= 0)  //now OFF
  {
    switchTo(MODE_OFF);
    transition = T_NONE;
  } else if (transition == T_CROSSFADE && vol[0] <= 0)  //buzzer 1 joins PONG
  {
    owner[0] = buzzerMode;
    resetBuzzer(0);
    fadeTo(0, 1, crossfadeTime / 2);
    transition = T_NONE;
  } else if (transition == T_TIMER_OUT && vol[0] <= 0 && vol[1] <= 0)  //PONG fades in
  {
    switchTo(MODE_PONG);
    fadeBoth(1, timerFadeInTime);
    transition = T_NONE;
  }
}

//in TWINKLE, held flat for 10 s: counts down, then fades out to PONG
void checkFlat() {
  bool flat = (abs(pitch) < flatTolerance && abs(roll) < flatTolerance);

  if (buzzerMode != MODE_TWINKLE || transition != T_NONE || !flat) {
    flatSince = 0;
    if (transition != T_TIMER_OUT) countdown = -1;
    return;
  }
  if (flatSince == 0) flatSince = millis();

  unsigned long held = millis() - flatSince;
  countdown = (flatHold - held + 999) / 1000;  //10, 9 ... 1

  if (held >= flatHold) {
    countdown = 0;
    flatSince = 0;
    fadeBoth(0, timerFadeOutTime);
    transition = T_TIMER_OUT;
    Serial.println("Countdown done: fading out TWINKLE, then PONG");
  }
}

//a buzzer's volume, as a PWM duty cycle (512 = loudest)
int duty(int i) {
  float level = vol[i];
  if (owner[i] == MODE_PONG) level = level * noteGain[i] * pulseGain[i];
  return 512 * level * level;  //squared: fades sound even
}

//plays a note on a buzzer at its current volume
void playTone(int i, int note) {
  ledcWriteTone(pins[i], note);
  ledcWrite(pins[i], duty(i));
  freq[i] = note;
}

//stops a buzzer
void silence(int i) {
  ledcWriteTone(pins[i], 0);
  freq[i] = 0;
}

//plays a short note; loop() stops it after ms
void beep(int i, int note, int ms) {
  playTone(i, note);
  offAt[i] = millis() + ms;
}

//how far from flat, 0 to 90 degrees
int tiltAmount() {
  return abs((int)soundAngle);
}

//plays the slash if there is one, otherwise TWINKLE and PONG on their own buzzers
void updateSound() {
  if (cutActive) {
    updateCut();
    return;
  }

  twinkle();
  mirror();

  for (int i = 0; i < 2; i++)  //OFF buzzers stay silent
  {
    if (owner[i] == MODE_OFF && freq[i] != 0) silence(i);
  }
}

//TWINKLE: the buzzers take turns on a pentatonic run; tilt = speed, side tilt = direction
void twinkle() {
  int mine[2];  //which buzzers are twinkling
  int count = 0;
  for (int i = 0; i < 2; i++) {
    if (owner[i] == MODE_TWINKLE) mine[count++] = i;
  }
  if (count == 0) return;
  if (millis() < nextStepAt) return;

  int stepMs = map(tiltAmount(), 0, maxAngle, fastestTwinkle, slowestTwinkle);

  int runLength = twinkleLength * 2;
  if (sideAngle > 15) {
    twinkleIndex = (twinkleIndex + 1) % runLength;  //right: up
  } else if (sideAngle < -15) {
    twinkleIndex = (twinkleIndex + runLength - 1) % runLength;  //left: down
  } else {
    twinkleIndex = random(runLength);  //middle: random
  }

  int note = twinkleScale[twinkleIndex % twinkleLength];
  if (twinkleIndex >= twinkleLength) note = note * 2;  //second octave

  int i = mine[seqStep % count];  //take turns
  beep(i, note, constrain(stepMs / 2, 15, 60));

  seqStep++;
  nextStepAt = millis() + stepMs;
}

//PONG: the tilt picks a note, buzzer 1 up the scale and buzzer 2 down, with smooth note changes
void mirror() {
  if (millis() - lastContinuous < 5) return;
  float step = (millis() - lastContinuous) / (float)noteFadeTime;
  lastContinuous = millis();

  updatePulse();

  int key = map((int)soundAngle, minAngle, maxAngle, 0, mirrorLength);
  key = constrain(key, 0, mirrorLength - 1);

  for (int i = 0; i < 2; i++) {
    if (owner[i] != MODE_PONG) continue;

    int note = (i == 0) ? mirrorScale[key] : mirrorScale[mirrorLength - 1 - key];

    if (freq[i] <= 0)  //nothing playing: start silent
    {
      noteGain[i] = 0;
      startNoteSilently(i, note);
    } else if (note == freq[i])  //same note: fade in
    {
      noteGain[i] = min(noteGain[i] + step, 1.0f);
    } else  //new note: fade out, then switch
    {
      noteGain[i] = max(noteGain[i] - step, 0.0f);
      if (noteGain[i] <= 0) startNoteSilently(i, note);
    }
    ledcWrite(pins[i], duty(i));
  }
}

//PONG: the sideways pulse, buzzer 1 on the beat and buzzer 2 on the off-beat
void updatePulse() {
  int sideways = abs((int)sideAngle);
  pulseDepth = constrain((sideways - pulseStart) / (float)(pulseFull - pulseStart), 0.0f, 1.0f);

  float phase = (millis() % beatMs) / (float)beatMs;  //0 to 1
  float wave1 = 0.5 + 0.5 * cos(2 * PI * phase);
  float wave2 = 1 - wave1;
  pulseGain[0] = 1 - pulseDepth * (1 - wave1);
  pulseGain[1] = 1 - pulseDepth * (1 - wave2);
}

//changes a buzzer's note at volume 0, so there's no click
void startNoteSilently(int i, int note) {
  ledcWrite(pins[i], 0);
  ledcChangeFrequency(pins[i], note, 10);
  freq[i] = note;
}

//a cut was detected: starts a slash, longer for a bigger cut
void startCut() {
  if (owner[0] != MODE_TWINKLE || owner[1] != MODE_TWINKLE || transition != T_NONE) return;

  float gx = degrees(gyro.gyro.x);  //how fast it was turning
  float gy = degrees(gyro.gyro.y);
  float gz = degrees(gyro.gyro.z);
  float turn = sqrt(gx * gx + gy * gy + gz * gz);
  cutLength = map(constrain((int)turn, cutSmallTurn, cutBigTurn),
                  cutSmallTurn, cutBigTurn, cutShortest, cutLongest);

  silence(0);
  silence(1);
  offAt[0] = 0;
  offAt[1] = 0;

  cutActive = true;
  cutStart = millis();
  Serial.print("CUT! turn: ");
  Serial.print(turn);
  Serial.print(" deg/s, slash: ");
  Serial.print(cutLength);
  Serial.println(" ms");
}

//plays the slash: a downward swoop on buzzer 1, echoed on buzzer 2
void updateCut() {
  if (millis() - lastCutUpdate < 5) return;
  lastCutUpdate = millis();

  unsigned long t = millis() - cutStart;
  int note1 = slashNote(t);
  int note2 = (t >= (unsigned long)cutEcho) ? slashNote(t - cutEcho) * 4 / 5 : 0;

  if (note1 > 0) playTone(0, note1);
  else silence(0);
  if (note2 > 0) playTone(1, note2);
  else silence(1);

  if (t >= (unsigned long)(cutLength + cutEcho)) cutActive = false;  //done
}

//the slash's note t ms after it started (0 when over)
int slashNote(unsigned long t) {
  if (t >= (unsigned long)cutLength) return 0;
  float progress = t / (float)cutLength;
  return cutHigh * pow((float)cutLow / cutHigh, progress);
}

//prints the readings for the Serial Monitor / Plotter
void printReadings() {
  printField("roll", roll);
  printField("pitch", pitch);
  printField("soundAngle", soundAngle);
  printField("sideAngle", sideAngle);
  printField("buzzer1", max(freq[0], 0));
  printField("buzzer2", max(freq[1], 0));
  printField("volume1", vol[0]);
  printField("volume2", vol[1]);
  printField("pulse", pulseDepth);
  printField("countdown", countdown);
  Serial.print("mode:");
  Serial.println(buzzerMode);
}

//prints "name:value,"
void printField(const char* name, float value) {
  Serial.print(name);
  Serial.print(':');
  Serial.print(value);
  Serial.print(',');
}
void printField(const char* name, int value) {
  Serial.print(name);
  Serial.print(':');
  Serial.print(value);
  Serial.print(',');
}

//shows the part's name, or the countdown, big and centred
void showOnScreen() {
  display.clearDisplay();

  if (countdown >= 0) {
    char text[4];
    snprintf(text, sizeof(text), "%d", countdown);
    display.setTextSize(5);
    display.setCursor((128 - strlen(text) * 30) / 2, (64 - 40) / 2);
    display.print(text);
  } else {
    const char* name = modeNames[buzzerMode];
    display.setTextSize(3);
    display.setCursor((128 - strlen(name) * 18) / 2, (64 - 24) / 2);
    display.print(name);
  }

  display.display();
}