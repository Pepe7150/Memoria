#include <ESP32Servo.h>
#include <Wire.h>
#include <SPI.h>
#include <Tlv493d.h>

// ================= PINES SEGÚN ESQUEMÁTICO DEFINITIVO =================
const int PIN_SERVO_B       = 4;   // U1 MG996R OUT (D) -> D4
const int PIN_LIMIT_LOOP    = 16;  // SW1 + SW2 serie NC a GND -> D16 (LOW=OK, HIGH=corte)
const int PIN_ESTOP_BTN     = 17;  // KEY1 pulsador NA a GND -> D17 (HIGH=OK, LOW=corte)
const int PIN_RPWM_A        = 25;  // U5 BTS7960 R_PWM -> D25 (sentido +ThetaA confirmado)
const int PIN_LPWM_A        = 26;  // U5 BTS7960 L_PWM -> D26 (sentido -ThetaA confirmado)

const int PIN_SDA_WIRE1     = 21;  // Hall B (0x5E) + IMU MPU6050 (0x68)
const int PIN_SCL_WIRE1     = 22;

const int PIN_ADS_SCLK      = 18;
const int PIN_ADS_DOUT      = 19;
const int PIN_ADS_DIN       = 23;
const int PIN_ADS_CS        = 5;
const int PIN_ADS_DRDY      = 33;  // U4 pin 14 (DRDY) -> D33

// Mapa definitivo de potenciómetros confirmado
const int PIN_POT_DELTA     = 36;  // VP  -> Consigna delta
const int PIN_POT_MACH      = 39;  // VN  -> Mach (M)
const int PIN_POT_ALPHA     = 34;  // D34 -> Ángulo de ataque (alpha)

const int PIN_ACS_SERVO_B   = 35;  // G1 ACS712 (Servo B)
const int PIN_ACS_MOTOR_A   = 32;  // G2 ACS712 (Motor DC A)
const float ACS712_MV_POR_A = 185.0f;

// Escalado de referencia para visualización de potenciómetros
const float DELTA_MIN_DEG   = -15.0f, DELTA_MAX_DEG = 15.0f;
const float MACH_MIN_VAL    =   0.00f, MACH_MAX_VAL =  0.80f;
const float ALPHA_MIN_DEG   = -10.0f, ALPHA_MAX_DEG = 15.0f;

// ================= CALIBRACIÓN CINEMÁTICA ABSOLUTA (0.00 deg = 90.0 deg físico) =================
const float HA_CY      = -1.100f,  HA_CZ      =  0.135f;
const float HA_K_COS_Y = -0.26182f, HA_K_COS_Z = -0.08883f;
const float HA_K_SIN_Y = -0.19286f, HA_K_SIN_Z =  0.08338f;

const float HB_CY      =  0.660f,  HB_CZ      = -1.280f;
const float HB_K_COS_Y =  0.04682f, HB_K_COS_Z = -0.10915f;
const float HB_K_SIN_Y = -0.24822f, HB_K_SIN_Z = -0.01302f;

const float SIGNO_GIRO_IMU   = -1.0f; // OmegaC = -GY (0x45)

const int   SERVO_US_MIN     = 560;
const int   SERVO_US_MAX     = 2425;
const float SERVO_US_NEUTRO  = 1492.5f;
const float SERVO_US_POR_DEG = (2425.0f - 560.0f) / 180.0f;

// Límites de protección por software
const float FS_ANG_PRUEBA_DEG = 18.0f;
const float FS_ANG_HOMING_DEG = 45.0f;
const float FS_IA_MAX_AMP     = 1.80f;
const float FS_IB_MAX_AMP     = 2.20f;

// ================= OBJETOS Y ESTADO =================
Servo    servoB;
Tlv493d  magA = Tlv493d();
Tlv493d  magB = Tlv493d();
SPIClass spiADS(VSPI);

volatile bool    emergencia_enclavada = false;
volatile uint8_t causa_emergencia     = 0; // 1=D17, 2=D16, 3=Failsafe SW
bool             emergencia_reportada = false;

int  sdaHallA_real = 13, sclHallA_real = 14;
bool hallA_ok = false, hallB_ok = false, imu_ok = false, ads_ok = false;
uint8_t addrIMU = 0x68;

const int   adsPGA   = 16;
const float adsFS_mV = 312.5f;
int32_t sgCuentas = 0, sgTara = 0;

// Cero fino adicional sobre el cero absoluto magnético (0.0 rad por defecto)
float ceroA_rad = 0.0f, ceroB_rad = 0.0f;
float gyroBiasX = 0.0f, gyroBiasY = 0.0f, gyroBiasZ = 0.0f;
float acsZeroB_mV = 2460.0f, acsZeroA_mV = 2330.0f;

bool          pulsoActivo    = false;
int           dirPulso       = 0;
int           pwmPruebaPct   = 20;
unsigned long tInicioPulsoMs = 0;
unsigned long tPrevMuestraMs = 0;

int   nMeseta = 0;
float sumThA = 0.0f, sumThB = 0.0f, sumTor = 0.0f;
float sumSG  = 0.0f, sumIA  = 0.0f, sumIB  = 0.0f;

// ================= INTERRUPCIONES DE SEGURIDAD =================
void IRAM_ATTR isrBotonEmergencia() {
  if (!emergencia_enclavada) {
    causa_emergencia = 1;
    emergencia_enclavada = true;
  }
}

void IRAM_ATTR isrFinDeCarrera() {
  if (!emergencia_enclavada) {
    causa_emergencia = 2;
    emergencia_enclavada = true;
  }
}

// ================= CONTROL PWM BTS7960 Y SERVO =================
void iniciarPWM_MotorA() {
#if defined(ESP_ARDUINO_VERSION_MAJOR) && (ESP_ARDUINO_VERSION_MAJOR >= 3)
  ledcAttachChannel(PIN_RPWM_A, 20000, 8, 6);
  ledcAttachChannel(PIN_LPWM_A, 20000, 8, 7);
  ledcWrite(PIN_RPWM_A, 0);
  ledcWrite(PIN_LPWM_A, 0);
#else
  ledcSetup(6, 20000, 8);
  ledcSetup(7, 20000, 8);
  ledcAttachPin(PIN_RPWM_A, 6);
  ledcAttachPin(PIN_LPWM_A, 7);
  ledcWrite(6, 0);
  ledcWrite(7, 0);
#endif
}

void aplicarPWM_MotorA(int dutyR, int dutyL) {
  if (emergencia_enclavada) { dutyR = 0; dutyL = 0; }
  dutyR = constrain(dutyR, 0, 255);
  dutyL = constrain(dutyL, 0, 255);
  if (dutyR > 0 && dutyL > 0) { dutyR = 0; dutyL = 0; }
#if defined(ESP_ARDUINO_VERSION_MAJOR) && (ESP_ARDUINO_VERSION_MAJOR >= 3)
  ledcWrite(PIN_RPWM_A, dutyR);
  ledcWrite(PIN_LPWM_A, dutyL);
#else
  ledcWrite(6, dutyR);
  ledcWrite(7, dutyL);
#endif
}

// Aplica porcentaje con signo (-100..+100%): + -> D25 (R_PWM), - -> D26 (L_PWM)
void comandarMotorAPct(float pctConSigno) {
  if (emergencia_enclavada) { aplicarPWM_MotorA(0, 0); return; }
  pctConSigno = constrain(pctConSigno, -35.0f, 35.0f);
  int duty = (int)roundf((255.0f * fabsf(pctConSigno)) / 100.0f);
  if (pctConSigno > 0.2f)       aplicarPWM_MotorA(duty, 0);
  else if (pctConSigno < -0.2f) aplicarPWM_MotorA(0, duty);
  else                          aplicarPWM_MotorA(0, 0);
}

void escribirServoDelta(float deltaDeg) {
  if (emergencia_enclavada || !servoB.attached()) return;
  int pulsoUs = (int)roundf(SERVO_US_NEUTRO + deltaDeg * SERVO_US_POR_DEG);
  pulsoUs = constrain(pulsoUs, SERVO_US_MIN, SERVO_US_MAX);
  servoB.writeMicroseconds(pulsoUs);
}

void ejecutarCorteSeguro() {
  aplicarPWM_MotorA(0, 0);
  if (servoB.attached()) servoB.detach();
  pinMode(PIN_SERVO_B, OUTPUT);
  digitalWrite(PIN_SERVO_B, LOW);
  pulsoActivo = false;
}

// ================= LECTURAS ADC1, I2C Y SPI =================
int leerADC_Limpio(int pin) {
  (void)analogRead(pin);
  long suma = 0;
  for (int i = 0; i < 4; i++) suma += analogRead(pin);
  return (int)(suma >> 2);
}

float leerMilliVolts_Limpio(int pin) {
  (void)analogReadMilliVolts(pin);
  float suma = 0.0f;
  for (int i = 0; i < 4; i++) suma += analogReadMilliVolts(pin);
  return suma * 0.25f;
}

float mapearPot(int cuentas, float vMin, float vMax) {
  return vMin + ((float)constrain(cuentas, 0, 4095) / 4095.0f) * (vMax - vMin);
}

void resetBusTLV(TwoWire &bus) {
  bus.beginTransmission(0x00);
  bus.write(0xFF);
  bus.endTransmission();
  delay(10);
}

bool detectarI2C(TwoWire &bus, uint8_t addr) {
  bus.beginTransmission(addr);
  return (bus.endTransmission() == 0);
}

bool probarParPinesHallA(int pinSDA, int pinSCL) {
  Wire.end();
  delay(5);
  Wire.setPins(pinSDA, pinSCL);
  Wire.begin(pinSDA, pinSCL);
  Wire.setTimeOut(15);
  resetBusTLV(Wire);
  return detectarI2C(Wire, 0x5E) || detectarI2C(Wire, 0x1F);
}

float anguloCalibradoA_rad(float ya, float za) {
  float dy = ya - HA_CY, dz = za - HA_CZ;
  return atan2f(HA_K_SIN_Y * dy + HA_K_SIN_Z * dz,
                HA_K_COS_Y * dy + HA_K_COS_Z * dz);
}

float anguloCalibradoB_rad(float yb, float zb) {
  float dy = yb - HB_CY, dz = zb - HB_CZ;
  return atan2f(HB_K_SIN_Y * dy + HB_K_SIN_Z * dz,
                HB_K_COS_Y * dy + HB_K_COS_Z * dz);
}

float envolverGrados180(float angRad) {
  float deg = angRad * (180.0f / PI);
  while (deg >  180.0f) deg -= 360.0f;
  while (deg < -180.0f) deg += 360.0f;
  return deg;
}

// Promedio vectorial corto para reducir el paso de 1.4 deg (1 LSB) del TLV493D
void leerAngulosPromediadosDeg(int nMuestras, bool usarCeroFino, float &thADeg, float &thBDeg) {
  float sA = 0.0f, cA = 0.0f, sB = 0.0f, cB = 0.0f;
  float offA = usarCeroFino ? ceroA_rad : 0.0f;
  float offB = usarCeroFino ? ceroB_rad : 0.0f;
  for (int i = 0; i < nMuestras; i++) {
    magA.updateData();
    magB.updateData();
    float aA = anguloCalibradoA_rad(magA.getY(), magA.getZ()) - offA;
    float aB = anguloCalibradoB_rad(magB.getY(), magB.getZ()) - offB;
    sA += sinf(aA); cA += cosf(aA);
    sB += sinf(aB); cB += cosf(aB);
    if (i + 1 < nMuestras) delayMicroseconds(1200);
  }
  thADeg = atan2f(sA, cA) * (180.0f / PI);
  thBDeg = atan2f(sB, cB) * (180.0f / PI);
}

bool iniciarMPU6050(uint8_t addr) {
  if (!detectarI2C(Wire1, addr)) return false;
  Wire1.beginTransmission(addr); Wire1.write(0x6B); Wire1.write(0x00); Wire1.endTransmission();
  delay(5);
  Wire1.beginTransmission(addr); Wire1.write(0x1A); Wire1.write(0x02); Wire1.endTransmission();
  Wire1.beginTransmission(addr); Wire1.write(0x1B); Wire1.write(0x08); Wire1.endTransmission();
  return true;
}

void leerGyroXYZ_rads(float &gx, float &gy, float &gz) {
  if (!imu_ok) { gx = gy = gz = 0.0f; return; }
  Wire1.beginTransmission(addrIMU);
  Wire1.write(0x43);
  if (Wire1.endTransmission(false) != 0 || Wire1.requestFrom(addrIMU, (uint8_t)6) != 6) {
    gx = gy = gz = 0.0f;
    return;
  }
  int16_t rx = (int16_t)((Wire1.read() << 8) | Wire1.read());
  int16_t ry = (int16_t)((Wire1.read() << 8) | Wire1.read());
  int16_t rz = (int16_t)((Wire1.read() << 8) | Wire1.read());
  const float ESCALA = (PI / 180.0f) / 65.5f;
  gx = rx * ESCALA - gyroBiasX;
  gy = ry * ESCALA - gyroBiasY;
  gz = rz * ESCALA - gyroBiasZ;
}

bool iniciarADS1256_PGA16(uint8_t &stOut, uint8_t &muxOut) {
  pinMode(PIN_ADS_CS, OUTPUT);
  digitalWrite(PIN_ADS_CS, HIGH);
  pinMode(PIN_ADS_DRDY, INPUT_PULLUP);
  spiADS.begin(PIN_ADS_SCLK, PIN_ADS_DOUT, PIN_ADS_DIN, PIN_ADS_CS);

  for (int intento = 0; intento < 5; intento++) {
    delay(40);
    spiADS.beginTransaction(SPISettings(1000000, MSBFIRST, SPI_MODE1));
    digitalWrite(PIN_ADS_CS, LOW);
    delayMicroseconds(2);
    spiADS.transfer(0xFE);
    delay(10);
    spiADS.transfer(0x0F);
    delay(2);
    digitalWrite(PIN_ADS_CS, HIGH);
    spiADS.endTransaction();

    unsigned long t0 = millis();
    while (digitalRead(PIN_ADS_DRDY) == HIGH && (millis() - t0 < 35)) {}

    spiADS.beginTransaction(SPISettings(1000000, MSBFIRST, SPI_MODE1));
    digitalWrite(PIN_ADS_CS, LOW);
    delayMicroseconds(2);
    spiADS.transfer(0x50);
    spiADS.transfer(0x03);
    spiADS.transfer(0x00);
    spiADS.transfer(0x12);
    spiADS.transfer(0x04); // PGA = 16 (+/-312.5 mV)
    spiADS.transfer(0xA1); // 1000 SPS
    delayMicroseconds(10);
    digitalWrite(PIN_ADS_CS, HIGH);
    spiADS.endTransaction();
    delay(2);

    spiADS.beginTransaction(SPISettings(1000000, MSBFIRST, SPI_MODE1));
    digitalWrite(PIN_ADS_CS, LOW);
    delayMicroseconds(2);
    spiADS.transfer(0x10);
    spiADS.transfer(0x01);
    delayMicroseconds(10);
    stOut  = spiADS.transfer(0x00);
    muxOut = spiADS.transfer(0x00);
    delayMicroseconds(2);
    digitalWrite(PIN_ADS_CS, HIGH);
    spiADS.endTransaction();

    if (stOut != 0x00 && stOut != 0xFF && muxOut == 0x12) {
      spiADS.beginTransaction(SPISettings(1000000, MSBFIRST, SPI_MODE1));
      digitalWrite(PIN_ADS_CS, LOW);
      delayMicroseconds(2);
      spiADS.transfer(0xF0);
      delayMicroseconds(5);
      digitalWrite(PIN_ADS_CS, HIGH);
      spiADS.endTransaction();
      delay(15);

      t0 = millis();
      while (digitalRead(PIN_ADS_DRDY) == HIGH) {
        if (millis() - t0 > 40) break;
      }
      if (digitalRead(PIN_ADS_DRDY) == LOW) return true;
    }
  }
  return false;
}

int32_t leerADS1256Cuentas() {
  if (!ads_ok) return 0;
  unsigned long t0 = micros();
  while (digitalRead(PIN_ADS_DRDY) == HIGH) {
    if (micros() - t0 > 2000) return sgCuentas;
  }
  spiADS.beginTransaction(SPISettings(1000000, MSBFIRST, SPI_MODE1));
  digitalWrite(PIN_ADS_CS, LOW);
  delayMicroseconds(2);
  spiADS.transfer(0x01);
  delayMicroseconds(10);
  uint32_t raw = ((uint32_t)spiADS.transfer(0) << 16) |
                 ((uint32_t)spiADS.transfer(0) << 8)  |
                 (uint32_t)spiADS.transfer(0);
  delayMicroseconds(2);
  digitalWrite(PIN_ADS_CS, HIGH);
  spiADS.endTransaction();

  if (raw & 0x800000) raw |= 0xFF000000;
  sgCuentas = (int32_t)raw;
  return sgCuentas;
}

// ================= REARME Y CENTRADO ACTIVO COORDINADO A 90.0 DEG =================
bool rearmarYCentrarActivo90(bool usarCeroAbsoluto) {
  if (digitalRead(PIN_ESTOP_BTN) == LOW || digitalRead(PIN_LIMIT_LOOP) == HIGH) {
    Serial.println("# No se puede rearmar: libera primero KEY1 (D17) y SW1/SW2 (D16).");
    return false;
  }
  if (!hallA_ok || !hallB_ok) {
    Serial.println("# Error: se requieren Hall A y Hall B operativos para centrar Motor A.");
    return false;
  }

  aplicarPWM_MotorA(0, 0);
  emergencia_enclavada = false;
  emergencia_reportada = false;
  causa_emergencia     = 0;

  float thA_ini = 0.0f, thB_ini = 0.0f;
  leerAngulosPromediadosDeg(5, !usarCeroAbsoluto, thA_ini, thB_ini);

  // Enganchar Servo B en la posición actual para no dar un latigazo torsional al eje
  float cmdServoDeg = constrain(thB_ini, -35.0f, 35.0f);
  if (!servoB.attached()) {
    servoB.setPeriodHertz(50);
    servoB.attach(PIN_SERVO_B, SERVO_US_MIN, SERVO_US_MAX);
  }
  escribirServoDelta(cmdServoDeg);

  Serial.printf("# [CENTRADO ACTIVO] Llevando Motor A (%+.2f deg) y Servo B (%+.2f deg) -> 90.0 deg...\n",
                thA_ini, thB_ini);

  float thA_filt   = thA_ini;
  float iTermPct   = 0.0f;
  float errPrev    = -thA_ini;
  int   estables   = 0;
  bool  convergido = false;
  unsigned long t0 = millis();

  while (millis() - t0 < 3000) {
    if (digitalRead(PIN_ESTOP_BTN) == LOW)        { causa_emergencia = 1; emergencia_enclavada = true; }
    else if (digitalRead(PIN_LIMIT_LOOP) == HIGH) { causa_emergencia = 2; emergencia_enclavada = true; }
    if (emergencia_enclavada) { ejecutarCorteSeguro(); return false; }

    // 1. Rampa suave del Servo B hacia 0.0 deg (20 deg/s = 0.40 deg cada 20 ms)
    if (cmdServoDeg > 0.40f)       cmdServoDeg -= 0.40f;
    else if (cmdServoDeg < -0.40f) cmdServoDeg += 0.40f;
    else                           cmdServoDeg  = 0.0f;
    escribirServoDelta(cmdServoDeg);

    // 2. Medición filtrada de Hall A, velocidad IMU y corrientes
    float thA_med = 0.0f, thB_med = 0.0f;
    leerAngulosPromediadosDeg(3, !usarCeroAbsoluto, thA_med, thB_med);
    thA_filt = 0.35f * thA_filt + 0.65f * thA_med;

    float gx, gy, gz;
    leerGyroXYZ_rads(gx, gy, gz);
    float omegaC = SIGNO_GIRO_IMU * gy;

    float iA = (leerMilliVolts_Limpio(PIN_ACS_MOTOR_A) - acsZeroA_mV) / ACS712_MV_POR_A;
    float iB = (leerMilliVolts_Limpio(PIN_ACS_SERVO_B) - acsZeroB_mV) / ACS712_MV_POR_A;

    if (fabsf(thA_filt) > FS_ANG_HOMING_DEG || fabsf(iA) > FS_IA_MAX_AMP || fabsf(iB) > FS_IB_MAX_AMP) {
      causa_emergencia = 3;
      emergencia_enclavada = true;
      ejecutarCorteSeguro();
      return false;
    }

    // 3. Control PI + compensación de fricción estática (13% PWM) del reductor DC A
    float errA = 0.0f - thA_filt;

    if (fabsf(errA) <= 0.85f && fabsf(cmdServoDeg) < 0.05f) {
      aplicarPWM_MotorA(0, 0);
      iTermPct = 0.0f;
      estables++;
      if (estables >= 6) { // 120 ms asentado dentro de +/-0.85 deg
        convergido = true;
        break;
      }
    } else {
      estables = 0;
      if (errA * errPrev < 0.0f) iTermPct = 0.0f; // Limpia integrador al cruzar por cero
      errPrev  = errA;
      iTermPct = constrain(iTermPct + (4.5f * 0.02f * errA), -8.0f, 8.0f);

      float signo = (errA >= 0.0f) ? 1.0f : -1.0f;
      float uPct  = signo * 13.0f + 0.95f * errA + iTermPct - 3.5f * omegaC;

      // Evita invertir sentido por ruido del giroscopio antes de cruzar la banda muerta
      if (uPct * signo < 0.0f) uPct = 0.0f;
      uPct = constrain(uPct, -24.0f, 24.0f);
      comandarMotorAPct(uPct);
    }

    delay(16); // + ~4 ms de lecturas I2C/ADC = ciclo de ~20 ms (50 Hz)
  }

  aplicarPWM_MotorA(0, 0);
  escribirServoDelta(0.0f);
  delay(120);

  float thA_fin = 0.0f, thB_fin = 0.0f;
  leerAngulosPromediadosDeg(5, !usarCeroAbsoluto, thA_fin, thB_fin);
  Serial.printf("# [%s] Rearme finalizado -> ThetaA=%+.2f deg | ThetaB=%+.2f deg | Torsion=%+.2f deg\n",
                convergido ? "OK" : "TIMEOUT", thA_fin, thB_fin, thA_fin - thB_fin);
  return convergido;
}

// ================= TARA Y DIAGNÓSTICO =================
void tararCorrientesSinEnergia() {
  aplicarPWM_MotorA(0, 0);
  if (servoB.attached()) servoB.detach();
  pinMode(PIN_SERVO_B, OUTPUT);
  digitalWrite(PIN_SERVO_B, LOW);
  delay(80);

  float sA = 0.0f, sB = 0.0f;
  for (int i = 0; i < 50; i++) {
    sA += leerMilliVolts_Limpio(PIN_ACS_MOTOR_A);
    sB += leerMilliVolts_Limpio(PIN_ACS_SERVO_B);
    delay(3);
  }
  acsZeroA_mV = sA / 50.0f;
  acsZeroB_mV = sB / 50.0f;
}

void tararSensoresEnReposo(bool ajustarCeroFinoAngulos) {
  aplicarPWM_MotorA(0, 0);
  if (!ads_ok) {
    uint8_t st = 0, mx = 0;
    ads_ok = iniciarADS1256_PGA16(st, mx);
  }

  const int N = 60;
  float sinA = 0.0f, cosA = 0.0f, sinB = 0.0f, cosB = 0.0f;
  float sumGX = 0.0f, sumGY = 0.0f, sumGZ = 0.0f;
  int64_t sumSG64 = 0;
  gyroBiasX = gyroBiasY = gyroBiasZ = 0.0f;

  for (int i = 0; i < N; i++) {
    magA.updateData();
    magB.updateData();
    float aA = anguloCalibradoA_rad(magA.getY(), magA.getZ());
    float aB = anguloCalibradoB_rad(magB.getY(), magB.getZ());
    sinA += sinf(aA); cosA += cosf(aA);
    sinB += sinf(aB); cosB += cosf(aB);

    if (imu_ok) {
      float gx, gy, gz;
      leerGyroXYZ_rads(gx, gy, gz);
      sumGX += gx; sumGY += gy; sumGZ += gz;
    }
    if (ads_ok) sumSG64 += leerADS1256Cuentas();
    delay(5);
  }

  if (ajustarCeroFinoAngulos) {
    ceroA_rad = atan2f(sinA, cosA);
    ceroB_rad = atan2f(sinB, cosB);
  }
  if (imu_ok) { gyroBiasX = sumGX / N; gyroBiasY = sumGY / N; gyroBiasZ = sumGZ / N; }
  if (ads_ok) { sgTara = (int32_t)(sumSG64 / N); }
}

void imprimirEstadoInstantaneo() {
  float thA = 0.0f, thB = 0.0f;
  leerAngulosPromediadosDeg(4, true, thA, thB);
  float gx, gy, gz;
  leerGyroXYZ_rads(gx, gy, gz);
  float omegaC  = SIGNO_GIRO_IMU * gy;
  int32_t cSG   = leerADS1256Cuentas();
  float sgBruto = cSG * (adsFS_mV / 8388607.0f);
  float sgNeto  = (cSG - sgTara) * (adsFS_mV / 8388607.0f);
  float iA      = (leerMilliVolts_Limpio(PIN_ACS_MOTOR_A) - acsZeroA_mV) / ACS712_MV_POR_A;
  float iB      = (leerMilliVolts_Limpio(PIN_ACS_SERVO_B) - acsZeroB_mV) / ACS712_MV_POR_A;

  int rawDelta = leerADC_Limpio(PIN_POT_DELTA);
  int rawMach  = leerADC_Limpio(PIN_POT_MACH);
  int rawAlpha = leerADC_Limpio(PIN_POT_ALPHA);

  Serial.printf("# [ESTADO] thA=%+.2f deg | thB=%+.2f deg | Torsion=%+.2f deg | OmegaC=%+.3f rad/s\n",
                thA, thB, thA - thB, omegaC);
  Serial.printf("#          SG_neto=%+.4f mV (bruto=%+.2f mV) | I_A=%+.2f A, I_B=%+.2f A\n",
                sgNeto, sgBruto, iA, iB);
  Serial.printf("#          Consignas -> Delta(D36)=%+.2f deg [%d] | Mach(D39)=%.2f [%d] | Alpha(D34)=%+.2f deg [%d]\n",
                mapearPot(rawDelta, DELTA_MIN_DEG, DELTA_MAX_DEG), rawDelta,
                mapearPot(rawMach,  MACH_MIN_VAL,  MACH_MAX_VAL),  rawMach,
                mapearPot(rawAlpha, ALPHA_MIN_DEG, ALPHA_MAX_DEG), rawAlpha);
}

void iniciarPulsoMotorA(int direccion) {
  if (emergencia_enclavada) return;
  if (!servoB.attached()) {
    servoB.setPeriodHertz(50);
    servoB.attach(PIN_SERVO_B, SERVO_US_MIN, SERVO_US_MAX);
    escribirServoDelta(0.0f);
  }
  dirPulso       = direccion;
  pulsoActivo    = true;
  tInicioPulsoMs = millis();
  tPrevMuestraMs = tInicioPulsoMs - 20;
  nMeseta        = 0;
  sumThA = sumThB = sumTor = sumSG = sumIA = sumIB = 0.0f;

  Serial.printf("\n# >>> INICIANDO PULSO SUAVE MOTOR A: %s al %d%% PWM (1.2 s) <<<\n",
                (dirPulso > 0) ? "R_PWM (D25)" : "L_PWM (D26)", pwmPruebaPct);
  Serial.println("Tiempo_ms,Pin_PWM,PWM_pct,ThetaA_deg,ThetaB_deg,Torsion_AB_deg,OmegaC_rads,SG_neto_mV,IA_amp,IB_amp");
}

void setup() {
  Serial.begin(115200);
  delay(300);

  ESP32PWM::allocateTimer(0);
  pinMode(PIN_SERVO_B, OUTPUT);
  digitalWrite(PIN_SERVO_B, LOW);
  iniciarPWM_MotorA();

  analogReadResolution(12);
  analogSetAttenuation(ADC_11db);

  pinMode(PIN_ESTOP_BTN, INPUT_PULLUP);
  pinMode(PIN_LIMIT_LOOP, INPUT_PULLUP);
  attachInterrupt(digitalPinToInterrupt(PIN_ESTOP_BTN), isrBotonEmergencia, FALLING);
  attachInterrupt(digitalPinToInterrupt(PIN_LIMIT_LOOP), isrFinDeCarrera, RISING);

  if (digitalRead(PIN_ESTOP_BTN) == LOW)        { emergencia_enclavada = true; causa_emergencia = 1; }
  else if (digitalRead(PIN_LIMIT_LOOP) == HIGH) { emergencia_enclavada = true; causa_emergencia = 2; }

  Serial.println("\n# === ETAPA 3.1: REARME ACTIVO COMPLETO A 90 DEG + POTS MAPEADOS ===");

  // 1. Iniciar buses I2C
  if (probarParPinesHallA(14, 13))      { sdaHallA_real = 14; sclHallA_real = 13; hallA_ok = true; }
  else if (probarParPinesHallA(13, 14)) { sdaHallA_real = 13; sclHallA_real = 14; hallA_ok = true; }

  Wire1.setPins(PIN_SDA_WIRE1, PIN_SCL_WIRE1);
  Wire1.begin(PIN_SDA_WIRE1, PIN_SCL_WIRE1);
  Wire1.setTimeOut(15);
  resetBusTLV(Wire1);
  hallB_ok = detectarI2C(Wire1, 0x5E) || detectarI2C(Wire1, 0x1F);

  magA.begin(Wire);
  magB.begin(Wire1);
  Wire.setClock(400000);  Wire.setTimeOut(10);
  Wire1.setClock(400000); Wire1.setTimeOut(10);
  magA.setAccessMode(magA.MASTERCONTROLLEDMODE); magA.disableTemp();
  magB.setAccessMode(magB.MASTERCONTROLLEDMODE); magB.disableTemp();
  delay(15); magA.updateData(); magB.updateData();
  delay(15); magA.updateData(); magB.updateData();

  if (iniciarMPU6050(0x68))      { addrIMU = 0x68; imu_ok = true; }
  else if (iniciarMPU6050(0x69)) { addrIMU = 0x69; imu_ok = true; }

  // 2. Iniciar ADS1256 en PGA = 16 (+/-312.5 mV)
  uint8_t stADS = 0, muxADS = 0;
  ads_ok = iniciarADS1256_PGA16(stADS, muxADS);

  // 3. Tarar ACS712 con motores apagados
  tararCorrientesSinEnergia();

  // 4. Verificar si el Motor A quedó desplazado respecto al neutro absoluto de 90 deg
  ceroA_rad = 0.0f;
  ceroB_rad = 0.0f;
  float thA_arr = 0.0f, thB_arr = 0.0f;
  leerAngulosPromediadosDeg(5, false, thA_arr, thB_arr);

  if (!emergencia_enclavada) {
    servoB.setPeriodHertz(50);
    servoB.attach(PIN_SERVO_B, SERVO_US_MIN, SERVO_US_MAX);
    // Si el Motor A quedó desplazado > 3 deg de una corrida previa, engancha suave sin torcer el eje
    if (fabsf(thA_arr) > 3.0f) {
      escribirServoDelta(constrain(thB_arr, -35.0f, 35.0f));
      delay(300);
      tararSensoresEnReposo(false); // No sobreescribe el cero magnético absoluto
      Serial.printf("# [AVISO] Motor A arrancó en %+.2f deg. Envia 'c' (o 't') para centrarlo en 90.0 deg.\n", thA_arr);
    } else {
      escribirServoDelta(0.0f);
      delay(500);
      tararSensoresEnReposo(false);
    }
  } else {
    tararSensoresEnReposo(false);
  }

  Serial.printf("# [Seguridad] D17=%s | D16=%s\n",
                (digitalRead(PIN_ESTOP_BTN) == HIGH) ? "OK" : "CORTE",
                (digitalRead(PIN_LIMIT_LOOP) == LOW)  ? "OK" : "CORTE");
  Serial.printf("# [Sensores]  HallA=%s (%+.2f deg) | HallB=%s (%+.2f deg) | IMU=%s | ADS1256=%s (Offset=%+.2f mV)\n",
                hallA_ok ? "OK" : "FALLO", thA_arr, hallB_ok ? "OK" : "FALLO", thB_arr,
                imu_ok ? "OK" : "FALLO", ads_ok ? "OK" : "FALLO", sgTara * (adsFS_mV / 8388607.0f));
  Serial.println("# -------------------------------------------------------------------------");
  Serial.println("# Comandos: '1' = Pulso R_PWM (D25) | '2' = Pulso L_PWM (D26) | '+/-' = PWM%");
  Serial.println("#           'r' = Rearme COMPLETO (centra Motor A y Servo B en 90.0 deg)");
  Serial.println("#           'c' = Centrar Motor A y Servo B en 90.0 deg sin emergencia");
  Serial.println("#           't' = Centrar en 90.0 deg + retarar cero fino y puente SG");
  Serial.println("#           's' = Estado + consignas (Delta, Mach, Alpha) | 'p' = Parar");
  Serial.println("# -------------------------------------------------------------------------");
}

void loop() {
  if (!emergencia_enclavada) {
    if (digitalRead(PIN_ESTOP_BTN) == LOW)        { causa_emergencia = 1; emergencia_enclavada = true; }
    else if (digitalRead(PIN_LIMIT_LOOP) == HIGH) { causa_emergencia = 2; emergencia_enclavada = true; }
  }

  if (emergencia_enclavada) {
    if (!emergencia_reportada) {
      ejecutarCorteSeguro();
      emergencia_reportada = true;
      const char* txtCausa = (causa_emergencia == 1) ? "KEY1 (D17)" :
                             (causa_emergencia == 2) ? "SW1/SW2 (D16)" :
                                                       "FAILSAFE SOFTWARE (angulo/corriente)";
      Serial.printf("\n# [EMERGENCIA ENCLAVADA] Corte instantaneo por %s. Envia 'r' para rearme completo a 90 deg.\n", txtCausa);
    }
  }

  if (Serial.available() > 0) {
    char c = Serial.read();
    if (c == 'p' || c == 'P') {
      aplicarPWM_MotorA(0, 0);
      pulsoActivo = false;
      Serial.println("# Motor A detenido (0% PWM). Envia 'c' si deseas devolverlo a 90.0 deg.");
    } else if (c == 'r' || c == 'R') {
      pulsoActivo = false;
      rearmarYCentrarActivo90(false);
    } else if (!emergencia_enclavada && !pulsoActivo) {
      if (c == 'c' || c == 'C') {
        rearmarYCentrarActivo90(false);
      } else if (c == 't' || c == 'T') {
        if (rearmarYCentrarActivo90(true)) {
          delay(250);
          tararSensoresEnReposo(true);
          Serial.printf("# [OK] Sistema centrado en 90.0 deg y retarado (Offset SG=%+.2f mV).\n",
                        sgTara * (adsFS_mV / 8388607.0f));
        }
      } else if (c == '1') {
        iniciarPulsoMotorA(+1);
      } else if (c == '2') {
        iniciarPulsoMotorA(-1);
      } else if (c == '+') {
        pwmPruebaPct = constrain(pwmPruebaPct + 5, 10, 35);
        Serial.printf("# Nivel de pulso ajustado a %d%% PWM.\n", pwmPruebaPct);
      } else if (c == '-') {
        pwmPruebaPct = constrain(pwmPruebaPct - 5, 10, 35);
        Serial.printf("# Nivel de pulso ajustado a %d%% PWM.\n", pwmPruebaPct);
      } else if (c == 's' || c == 'S') {
        imprimirEstadoInstantaneo();
      }
    }
  }

  if (emergencia_enclavada || !pulsoActivo) return;

  unsigned long ahoraMs = millis();
  unsigned long dtMs    = ahoraMs - tInicioPulsoMs;

  float factor = 0.0f;
  if (dtMs < 200)       factor = (float)dtMs / 200.0f;
  else if (dtMs < 1000) factor = 1.0f;
  else if (dtMs < 1200) factor = (float)(1200 - dtMs) / 200.0f;
  else                  factor = 0.0f;

  int pctActual  = (int)roundf(pwmPruebaPct * factor);
  int dutyActual = (int)roundf((255.0f * pctActual) / 100.0f);

  if (dirPulso > 0) aplicarPWM_MotorA(dutyActual, 0);
  else              aplicarPWM_MotorA(0, dutyActual);

  if (ahoraMs - tPrevMuestraMs >= 20) {
    tPrevMuestraMs = ahoraMs;

    magA.updateData();
    magB.updateData();
    float thA = envolverGrados180(anguloCalibradoA_rad(magA.getY(), magA.getZ()) - ceroA_rad);
    float thB = envolverGrados180(anguloCalibradoB_rad(magB.getY(), magB.getZ()) - ceroB_rad);
    float tor = thA - thB;

    float gx, gy, gz;
    leerGyroXYZ_rads(gx, gy, gz);
    float omegaC = SIGNO_GIRO_IMU * gy;

    float sgNeto = (leerADS1256Cuentas() - sgTara) * (adsFS_mV / 8388607.0f);
    float iA     = (leerMilliVolts_Limpio(PIN_ACS_MOTOR_A) - acsZeroA_mV) / ACS712_MV_POR_A;
    float iB     = (leerMilliVolts_Limpio(PIN_ACS_SERVO_B) - acsZeroB_mV) / ACS712_MV_POR_A;

    if (fabsf(thA) > FS_ANG_PRUEBA_DEG || fabsf(thB) > FS_ANG_PRUEBA_DEG ||
        fabsf(iA)  > FS_IA_MAX_AMP     || fabsf(iB)  > FS_IB_MAX_AMP) {
      causa_emergencia = 3;
      emergencia_enclavada = true;
      ejecutarCorteSeguro();
      return;
    }

    if (dtMs >= 250 && dtMs <= 1000) {
      sumThA += thA; sumThB += thB; sumTor += tor;
      sumSG  += sgNeto; sumIA += iA; sumIB += iB;
      nMeseta++;
    }

    Serial.printf("%lu,%s,%d,%.2f,%.2f,%.2f,%.3f,%.4f,%.2f,%.2f\n",
                  dtMs, (dirPulso > 0) ? "D25_R" : "D26_L", pctActual,
                  thA, thB, tor, omegaC, sgNeto, iA, iB);
  }

  if (dtMs >= 1600) {
    aplicarPWM_MotorA(0, 0);
    pulsoActivo = false;
    if (nMeseta > 0) {
      Serial.printf("# [RESUMEN %s @ %d%%] ThetaA=%+.2f deg | ThetaB=%+.2f deg | Torsion_AB=%+.2f deg | SG_neto=%+.4f mV | IA=%+.2f A | IB=%+.2f A\n",
                    (dirPulso > 0) ? "D25 (R_PWM)" : "D26 (L_PWM)", pwmPruebaPct,
                    sumThA / nMeseta, sumThB / nMeseta, sumTor / nMeseta,
                    sumSG / nMeseta, sumIA / nMeseta, sumIB / nMeseta);
    }
  }
}