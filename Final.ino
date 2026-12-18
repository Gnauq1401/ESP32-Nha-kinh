#define BLYNK_TEMPLATE_ID ""
#define BLYNK_TEMPLATE_NAME "Sạc MPPT"
#define BLYNK_AUTH_TOKEN ""
#define BLYNK_PRINT Serial

#include <WiFi.h>
#include <BlynkSimpleEsp32.h>
#include <Wire.h>
#include <LiquidCrystal_I2C.h>
#include <DHT.h>
#include <Preferences.h>

/******** WIFI ********/
char ssid[] = "NHA KINH";
char pass[] = "88888888";

/******** CAM BIEN ********/
#define DHTPIN 4
#define DHTTYPE DHT11
#define LIGHT_SENSOR 34   // CBAS-A0  (anh sang)
#define SOIL_SENSOR  35   // CBDAD-A0 (do am dat)
#define BUZZER 14

/******** THIET BI ********/
#define PUMP  27          // BOM
#define LIGHT 25          // DEN
#define FAN   26          // QUAT

/******** ENCODER HW-040 ********/
#define ENC_CLK 18
#define ENC_DT  19
#define ENC_SW  23
#define ENC_STEPS_PER_CLICK 4   // so xung moi nac xoay: 4 
#define ENC_REVERSE         0   // doi thanh 1 neu xoay nguoc chieu

/******** HIEU CHUAN CAM BIEN (gia tri ADC 0-4095) ********/
#define LIGHT_ADC_DARK   4095   // gia tri ADC khi hoan toan toi  (0%)
#define LIGHT_ADC_BRIGHT 0      // gia tri ADC khi sang nhat     (100%)
#define SOIL_ADC_DRY     4095   // gia tri ADC khi dat kho / de ngoai khong khi (0%)
#define SOIL_ADC_WET     1500   // gia tri ADC khi dat uot / nhung nuoc        (100%)

/******** NGUONG (don vi %) ********/
int lightThreshold = 50;   // anh sang < 50%  -> bat den
int soilThreshold  = 40;   // do am dat < 40% -> bat bom
int tempThreshold  = 30;   // nhiet do > 30C  -> bat quat

/******** LCD 20x4 ********/
#define LCD_COLS 20
#define LCD_ROWS 4

LiquidCrystal_I2C lcd(0x27, LCD_COLS, LCD_ROWS);

/******** DHT ********/
DHT dht(DHTPIN, DHTTYPE);

/******** TIMER ********/
BlynkTimer timer;

/******** LUU TRU ********/
Preferences prefs;

/******** TRANG THAI ********/
bool pumpState  = 0;
bool lightState = 0;
bool fanState   = 0;
bool autoMode = 1;   // 1 = AUTO , 0 = MANUAL

float temp = NAN;
float hum  = NAN;

int lightValue = 0;   // gia tri ADC tho
int soilValue  = 0;
int lightPct   = 0;   // cuong do anh sang (%)
int soilPct    = 0;   // do am dat (%)

/************************************************************
 ENCODER (doc bang ngat)
************************************************************/
volatile int8_t  encState = 0;
volatile int16_t encAcc   = 0;
portMUX_TYPE encMux = portMUX_INITIALIZER_UNLOCKED;

// bang giai ma quadrature
const int8_t encTable[16] = {0,-1,1,0, 1,0,0,-1, -1,0,0,1, 0,1,-1,0};

void IRAM_ATTR encoderISR()
{
  portENTER_CRITICAL_ISR(&encMux);
  encState = ((encState << 2) | (digitalRead(ENC_CLK) << 1) | digitalRead(ENC_DT)) & 0x0F;
  encAcc += encTable[encState];
  portEXIT_CRITICAL_ISR(&encMux);
}

// tra ve so nac da xoay (+ / -)
int readEncoderSteps()
{
  int steps;
  portENTER_CRITICAL(&encMux);
  steps = encAcc / ENC_STEPS_PER_CLICK;
  encAcc -= steps * ENC_STEPS_PER_CLICK;
  portEXIT_CRITICAL(&encMux);

#if ENC_REVERSE
  steps = -steps;
#endif
  return steps;
}

// tra ve true khi vua nhan nut (co chong doi)
bool readButtonPressed()
{
  static bool lastRead = HIGH;
  static bool stable   = HIGH;
  static unsigned long lastChange = 0;
  bool now = digitalRead(ENC_SW);
  if(now != lastRead)
  {
    lastRead = now;
    lastChange = millis();
  }

  if((millis() - lastChange) > 30 && now != stable)
  {
    stable = now;
    if(stable == LOW) return true;
  }
  return false;
}

/************************************************************
 MENU
************************************************************/
enum Screen { SCREEN_MAIN, SCREEN_MENU, SCREEN_EDIT };
void changeScreen(Screen s);
Screen screen = SCREEN_MAIN;
#define MENU_COUNT 5

enum MenuItem { M_LIGHT, M_SOIL, M_TEMP, M_MODE, M_EXIT };
int menuIndex = 0;
int menuTop   = 0;
int editBackup = 0;
unsigned long lastActivity = 0;

#define MENU_TIMEOUT 15000UL
char lineCache[LCD_ROWS][LCD_COLS + 1];
void lcdLine(uint8_t row, const char *text)
{
  char buf[LCD_COLS + 1];
  snprintf(buf, sizeof(buf), "%-20s", text);
  if(strcmp(buf, lineCache[row]) != 0)
  {
    strcpy(lineCache[row], buf);
    lcd.setCursor(0, row);
    lcd.print(buf);
  }
}

void lcdForceRefresh()
{
  for(int i = 0; i < LCD_ROWS; i++) lineCache[i][0] = '\0';
}


const char* menuName(int i)
{
  switch(i)
  {
    case M_LIGHT: return "Nguong sang";
    case M_SOIL:  return "Nguong dat";
    case M_TEMP:  return "Nguong nhiet";
    case M_MODE:  return "Che do";
    default:      return "Thoat";
  }
}

void menuValue(int i, char *out, size_t n, bool editing)
{
  char v[12] = "";
  switch(i)
  {
    case M_LIGHT: snprintf(v, sizeof(v), "%d%%", lightThreshold); break;
    case M_SOIL:  snprintf(v, sizeof(v), "%d%%", soilThreshold);  break;
    case M_TEMP:  snprintf(v, sizeof(v), "%dC", tempThreshold); break;
    case M_MODE:  snprintf(v, sizeof(v), "%s", autoMode ? "AUTO" : "TAY"); break;
    default: break;
  }
  if(editing) snprintf(out, n, "<%s>", v);
  else        snprintf(out, n, "%s", v);
}

void saveSettings()
{
  prefs.putInt("lightp", lightThreshold);
  prefs.putInt("soilp",  soilThreshold);
  prefs.putInt("temp",   tempThreshold);
  prefs.putBool("auto",  autoMode);
}

// chi dong bo che do AUTO/MANUAL len app (nguong chi chinh bang HW-040)
void syncSettingsToBlynk()
{
  if(!Blynk.connected()) return;
  Blynk.virtualWrite(V10, autoMode);
}

void drawMain()
{
  char line[32];
  if(isnan(temp) || isnan(hum))
    snprintf(line, sizeof(line), "T:--.-C H:--%%");
  else
    snprintf(line, sizeof(line), "T:%4.1fC H:%3.0f%%", temp, hum);
  lcdLine(0, line);
  snprintf(line, sizeof(line), "Sang:%3d%% Dat:%3d%%", lightPct, soilPct);
  lcdLine(1, line);
  snprintf(line, sizeof(line), "Bom:%d Den:%d Quat:%d", pumpState, lightState, fanState);
  lcdLine(2, line);
  snprintf(line, sizeof(line), "%-4s | Nhan: Cai dat", autoMode ? "AUTO" : "TAY");
  lcdLine(3, line);
}

void drawMenu()
{
  char line[32];
  char val[16];
  lcdLine(0, screen == SCREEN_EDIT ? "== DANG CHINH ==" : "== CAI DAT ==");
  for(int r = 0; r < 3; r++)
  {
    int i = menuTop + r;
    if(i >= MENU_COUNT)
    {
      lcdLine(r + 1, "");
      continue;
    }
    bool selected = (i == menuIndex);
    bool editing  = selected && (screen == SCREEN_EDIT);
    menuValue(i, val, sizeof(val), editing);
    char cursor = ' ';
    if(selected) cursor = editing ? '*' : '>';
    snprintf(line, sizeof(line), "%c%-12s %6s", cursor, menuName(i), val);
    lcdLine(r + 1, line);
  }
}

void drawUI()
{
  if(screen == SCREEN_MAIN) drawMain();
  else                      drawMenu();
}

void changeScreen(Screen s)
{
  screen = s;
  lcdForceRefresh();
  drawUI();
}

// chinh gia tri dang chon
void adjustValue(int steps)
{
  switch(menuIndex)
  {
    case M_LIGHT:
      lightThreshold = constrain(lightThreshold + steps, 0, 100);
      break;
    case M_SOIL:
      soilThreshold = constrain(soilThreshold + steps, 0, 100);
      break;
    case M_TEMP:
      tempThreshold = constrain(tempThreshold + steps, 0, 60);
      break;
    case M_MODE:
      if(steps != 0) autoMode = !autoMode;
      break;
  }
}


int getValue(int item)
{
  switch(item)
  {
    case M_LIGHT: return lightThreshold;
    case M_SOIL:  return soilThreshold;
    case M_TEMP:  return tempThreshold;
    case M_MODE:  return autoMode;
  }
  return 0;
}

void setValue(int item, int v)
{
  switch(item)
  {
    case M_LIGHT: lightThreshold = v; break;
    case M_SOIL:  soilThreshold  = v; break;
    case M_TEMP:  tempThreshold  = v; break;
    case M_MODE:  autoMode       = v; break;
  }
}
void handleUI()
{
  int  steps   = readEncoderSteps();
  bool pressed = readButtonPressed();
  if(steps != 0 || pressed) lastActivity = millis();
  switch(screen)
  {
    /******** MAN HINH CHINH ********/
    case SCREEN_MAIN:
      if(pressed)
      {
        menuIndex = 0;
        menuTop = 0;
        changeScreen(SCREEN_MENU);
      }
      break;
    /******** CHON MUC ********/
    case SCREEN_MENU:
      if(steps != 0)
      {
        menuIndex = constrain(menuIndex + (steps > 0 ? 1 : -1), 0, MENU_COUNT - 1);
        // cuon man hinh (3 dong hien thi)
        if(menuIndex < menuTop)      menuTop = menuIndex;
        if(menuIndex > menuTop + 2)  menuTop = menuIndex - 2;
        drawUI();
      }
      if(pressed)
      {
        if(menuIndex == M_EXIT)
        {
          changeScreen(SCREEN_MAIN);
        }
        else
        {
          editBackup = getValue(menuIndex);
          changeScreen(SCREEN_EDIT);
        }
      }
      // het thoi gian khong thao tac -> ve man hinh chinh
      if(millis() - lastActivity > MENU_TIMEOUT)
        changeScreen(SCREEN_MAIN);
      break;
    /******** CHINH GIA TRI ********/
    case SCREEN_EDIT:
      if(steps != 0)
      {
        adjustValue(steps);
        drawUI();
      }
      if(pressed)
      {
        // luu gia tri
        saveSettings();
        syncSettingsToBlynk();
        changeScreen(SCREEN_MENU);
      }
      // het thoi gian -> huy thay doi
      if(millis() - lastActivity > MENU_TIMEOUT)
      {
        setValue(menuIndex, editBackup);
        changeScreen(SCREEN_MAIN);
      }
      break;
  }
}

/************************************************************
 DIEU KHIEN TU APP (MANUAL)
************************************************************/
BLYNK_CONNECTED()
{
  // dong bo che do AUTO/MANUAL len app
  syncSettingsToBlynk();
}

BLYNK_WRITE(V7)
{
  if(!autoMode)
  {
    pumpState = param.asInt();
    digitalWrite(PUMP,pumpState);
  }
}

BLYNK_WRITE(V8)
{
  if(!autoMode)
  {
    lightState = param.asInt();
    digitalWrite(LIGHT,lightState);
  }
}

BLYNK_WRITE(V9)
{
  if(!autoMode)
  {
    fanState = param.asInt();
    digitalWrite(FAN,fanState);
  }
}
/******** CHON CHE DO ********/
BLYNK_WRITE(V10)
{
  autoMode = param.asInt();
  prefs.putBool("auto", autoMode);
}

/************************************************************
 DOC CAM BIEN + DIEU KHIEN
************************************************************/
void readSensor()
{
  float t = dht.readTemperature();
  float h = dht.readHumidity();

  // chi cap nhat khi doc thanh cong
  if(!isnan(t)) temp = t;
  if(!isnan(h)) hum  = h;

  lightValue = analogRead(LIGHT_SENSOR);
  soilValue  = analogRead(SOIL_SENSOR);

  // doi sang %
  lightPct = constrain(map(lightValue, LIGHT_ADC_DARK, LIGHT_ADC_BRIGHT, 0, 100), 0, 100);
  soilPct  = constrain(map(soilValue,  SOIL_ADC_DRY,   SOIL_ADC_WET,     0, 100), 0, 100);

/******** AUTO MODE ********/
  if(autoMode)
  {
    if(lightPct < lightThreshold)
    {
      lightState = 1;
      digitalWrite(LIGHT,HIGH);
    }
    else
    {
      lightState = 0;
      digitalWrite(LIGHT,LOW);
    }

    if(soilPct < soilThreshold)
    {
      pumpState = 1;
      digitalWrite(PUMP,HIGH);
    }
    else
    {
      pumpState = 0;
      digitalWrite(PUMP,LOW);
    }
    if(!isnan(temp) && temp > tempThreshold)
    {
      fanState = 1;
      digitalWrite(FAN,HIGH);
    }
    else
    {
      fanState = 0;
      digitalWrite(FAN,LOW);
    }

  }

/******** CANH BAO COI ********/
if ((!isnan(temp) && temp > tempThreshold) ||
    soilPct < soilThreshold)
{
    digitalWrite(BUZZER, HIGH);
}
else

{
    digitalWrite(BUZZER, LOW);
}
/******** GUI LEN BLYNK ********/
  if(Blynk.connected())
  {
    if(!isnan(temp)) Blynk.virtualWrite(V0,temp);
    if(!isnan(hum))  Blynk.virtualWrite(V1,hum);
    Blynk.virtualWrite(V2,lightPct);
    Blynk.virtualWrite(V3,soilPct);
  }

/******** CAP NHAT LCD ********/
  drawUI();
}

/************************************************************
 KET NOI BLYNK (khong chan chuong trinh khi mat mang)
************************************************************/
void checkBlynk()
{
  if(WiFi.status() == WL_CONNECTED && !Blynk.connected())
  {
    Blynk.connect(3000);
  }
}

/************************************************************
 SETUP
************************************************************/
void setup()
{
  Serial.begin(115200);
  pinMode(PUMP,OUTPUT);
  pinMode(LIGHT,OUTPUT);
  pinMode(FAN,OUTPUT);
  pinMode(LIGHT_SENSOR,INPUT);
  pinMode(SOIL_SENSOR,INPUT);
  pinMode(BUZZER, OUTPUT);

  digitalWrite(BUZZER, LOW);
  digitalWrite(PUMP,LOW);
  digitalWrite(LIGHT,LOW);
  digitalWrite(FAN,LOW);

  /******** ENCODER ********/
  pinMode(ENC_CLK,INPUT_PULLUP);
  pinMode(ENC_DT,INPUT_PULLUP);
  pinMode(ENC_SW,INPUT_PULLUP);

  encState = ((digitalRead(ENC_CLK) << 1) | digitalRead(ENC_DT)) & 0x0F;
  attachInterrupt(digitalPinToInterrupt(ENC_CLK), encoderISR, CHANGE);
  attachInterrupt(digitalPinToInterrupt(ENC_DT),  encoderISR, CHANGE);

  /******** DOC NGUONG DA LUU ********/
  prefs.begin("farm", false);
  lightThreshold = prefs.getInt("lightp", lightThreshold);
  soilThreshold  = prefs.getInt("soilp",  soilThreshold);
  tempThreshold  = prefs.getInt("temp",  tempThreshold);
  autoMode       = prefs.getBool("auto", autoMode);
  dht.begin();
  Wire.begin(21,22);
  lcd.init();
  lcd.backlight();
  lcd.setCursor(0,1);
  lcd.print("     SMART FARM     ");
  lcd.setCursor(0,2);
  lcd.print("    SYSTEM START    ");
  delay(2000);
  lcd.clear();
  lcdForceRefresh();

  /******** WIFI + BLYNK (khong chan) ********/
  WiFi.begin(ssid, pass);
  Blynk.config(BLYNK_AUTH_TOKEN);
  lastActivity = millis();
  timer.setInterval(2000L, readSensor);
  timer.setInterval(10000L, checkBlynk);
  readSensor();
}

/************************************************************

 LOOP

************************************************************/
void loop()
{
  if(Blynk.connected()) Blynk.run();
  timer.run();
  handleUI();
}
