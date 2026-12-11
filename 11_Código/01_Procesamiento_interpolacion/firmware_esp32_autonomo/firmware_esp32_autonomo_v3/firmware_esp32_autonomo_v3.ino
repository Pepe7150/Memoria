// =========================================================================
// FIRMWARE AUTÓNOMO DE TIEMPO REAL v4 (1000 Hz) — BANCO DE ENSAYOS DE ALETAS
// Integrado 100% con hardware validado (Etapas 1-3.1) + kalman_lut_data.h
// Compatible con registrar_telemetria_esp32_v2.m (921600 baudios, 48 bytes @ 200 Hz)
// =========================================================================

#include <Arduino.h>
#include <Wire.h>
#include <SPI.h>
#include <Tlv493d.h>
#include <math.h>
#include "kalman_lut_data.h"

// =========================================================================
// 1. MAPA DEFINITIVO DE PINES (VALIDADO EN HARDWARE)
// =========================================================================
// Potenciómetros manuales (ADC1): D36 = delta, D39 = Mach/U, D34 = alpha
const int PIN_POT_DELTA   = 36;  // VP  -> Deflexión comandada [-15°, +15°]
const int PIN_POT_U       = 39;  // VN  -> Mach [0.10..0.30] <=> U [34..102 m/s]
const int PIN_POT_AOA     = 34;  // D34 -> Ángulo de ataque [-12°, +12°]

// Sensores de corriente Hall ACS712 (ADC1)
const int PIN_CURR_A      = 32;  // D32 -> G2 (Motor DC emulador A)
const int PIN_CURR_B      = 35;  // D35 -> G1 (Servomotor MG996R B)

// Seguridades por hardware
const int PIN_FIN_CARRERA = 16;  // D16 -> SW1+SW2 serie NC a GND (LOW=OK, HIGH=CORTE)
const int PIN_ESTOP_BTN   = 17;  // D17 -> KEY1 pulsador NA a GND (HIGH=OK, LOW=CORTE)

// Actuadores
const int PIN_SERVO_B     = 4;   // D4  -> Servo MG996R (50 Hz, Timer 0)
const int PIN_RPWM_A      = 25;  // D25 -> BTS7960 R_PWM (+ThetaA, 20 kHz, Timer 3)
const int PIN_LPWM_A      = 26;  // D26 -> BTS7960 L_PWM (-ThetaA, 20 kHz, Timer 3)

// Bus Wire1 (D21/D22): Hall B (0x5E) + IMU MPU-6050 (0x68)
// Bus Wire  (D13/D14): Hall A (0x5E), autodetecta orden SDA/SCL
const int PIN_SDA_WIRE1   = 21;
const int PIN_SCL_WIRE1   = 22;

// Bus VSPI: ADS1256 (PDWN fijo a 3.3V, puente completo en AIN1 - AIN2)
const int PIN_ADS_CS      = 5;
const int PIN_ADS_SCLK    = 18;
const int PIN_ADS_DOUT    = 19;
const int PIN_ADS_DIN     = 23;
const int PIN_ADS_DRDY    = 33;  // D33 -> DRDY físico validado

// =========================================================================
// 2. CALIBRACIÓN FÍSICA EMPÍRICA Y CONSTANTES DE CONTROL
// =========================================================================
const uint32_t TS_US              = 1000;   // Lazo determinista: 1000 us (1000 Hz)
const uint8_t  DIV_TELEMETRIA     = 5;      // Telemetría binaria: 200 Hz (cada 5 ms)
const uint8_t  DIV_DEBUG_ASCII    = 40;     // Monitor ASCII opcional ('d'): 25 Hz

// Matrices armónicas 2x2 definitivas en plano (Y, Z) [mT -> rad]
const float HA_CY      = -1.100f,  HA_CZ      =  0.135f;
const float HA_K_COS_Y = -0.26182f, HA_K_COS_Z = -0.08883f;
const float HA_K_SIN_Y = -0.19286f, HA_K_SIN_Z =  0.08338f;

const float HB_CY      =  0.660f,  HB_CZ      = -1.280f;
const float HB_K_COS_Y =  0.04682f, HB_K_COS_Z = -0.10915f;
const float HB_K_SIN_Y = -0.24822f, HB_K_SIN_Z = -0.01302f;
const float TLV_LSB_MT =  0.098f;

// IMU MPU-6050: eje bisagra identificado = -GY (registro 0x45, +/-500 deg/s)
const uint8_t ADDR_MPU6050_DEF    = 0x68;
const float   SIGNO_GIRO_IMU      = -1.0f;

// Servo MG996R calibrado (90.0° físico = 1492.5 us)
const int   SERVO_US_MIN          = 560;
const int   SERVO_US_MAX          = 2425;
const float SERVO_US_NEUTRO       = 1492.5f;
const float SERVO_US_POR_DEG      = (2425.0f - 560.0f) / 180.0f;

// Motorreductor DC A + BTS7960 (compensación suave de zona muerta validada en Etapa 3)
const float KT_A_EJE              = 0.73f;  // [Nm/A] constante de par en el eje de salida
const float R_ARMADURA_A          = 2.40f;  // [Ohm] resistencia de armadura
const float KP_CORRIENTE_A        = 1.50f;  // [V/A] realimentación proporcional de corriente
const float V_BUS_A               = 12.0f;  // [V] fuente principal B1
const float V_DEADZONE_A          = 1.35f;  // [V] (~11.3% PWM) compensa fricción estática del reductor
const float TORQUE_BAND_MUERTA_NM = 0.008f; // [Nm] evita zumbido en delta=0, alpha=0

// Sensores de corriente ACS712-05B (185 mV/A directo)
const float ACS712_MV_POR_A       = 185.0f;

// Puente de galgas en ADS1256 con PGA = 16 (+/-312.5 mV full scale)
const float ADS_FS_MV_PGA16       = 312.5f;
const float SG_NM_PER_MV          = 0.0322f; // Escala empírica Etapa 3 (~0.106 Nm / 3.29 mV; refinar con masas patrón)

// Límites estrictos de seguridad (Fail-Safe)
const float FS_MAX_ROTOR_RAD      = 135.0f * (PI / 180.0f);
const float FS_MAX_ALETA_DEG      = 20.0f;
const float FS_MAX_TORSION_RAD    = 15.0f * (PI / 180.0f); // Torsión diferencial máxima admisible |thA - thB|
const float FS_MAX_ROTOR_RADS     = 1000.0f * (2.0f * PI / 60.0f);
const float FS_MAX_ALETA_RADS     = 18.5f;
const float FS_MAX_TORQUE_NM      = 0.95f;
const float FS_MAX_CURR_B_AMP     = 2.20f;

enum CodigoFallo : uint8_t {
  FALLO_NINGUNO       = 0,
  FALLO_FIN_CARRERA   = 1, // SW1/SW2 (D16)
  FALLO_LUT_RANGO     = 2,
  FALLO_ANGULO_ROTOR  = 3,
  FALLO_ANGULO_ALETA  = 4,
  FALLO_VEL_ROTOR     = 5,
  FALLO_VEL_ALETA     = 6,
  FALLO_SOBRETORQUE   = 7,
  FALLO_BOTON_ESTOP   = 8  // KEY1 (D17)
};

// =========================================================================
// 3. ESTADO GLOBAL DEL OBSERVADOR, SENSORES Y TELEMETRÍA
// =========================================================================
Tlv493d  magA = Tlv493d();
Tlv493d  magB = Tlv493d();
SPIClass spiADS(VSPI);

uint8_t addrHallA = 0x5E, addrHallB = 0x5E, addrIMU = ADDR_MPU6050_DEF;
int     sdaHallA_real = 13, sclHallA_real = 14;
bool    hallA_ok = false, hallB_ok = false, imu_ok = false, ads_ok = false;

float x_est[14] = {0.0f};

struct EstadoAnguloHall {
  float raw_prev;
  float acumulado;
  float offset_cero;
  bool  inicializado;
};
EstadoAnguloHall stHallA = {0.0f, 0.0f, 0.0f, false};
EstadoAnguloHall stHallB = {0.0f, 0.0f, 0.0f, false};

float   acsZeroA_mV       = 2330.0f;
float   acsZeroB_mV       = 2460.0f;
float   ia_filt_A         = 0.0f;
float   ib_filt_A         = 0.0f;
float   gyroBiasY_rads    = 0.0f;
float   wC_ultimo_rads    = 0.0f;

int32_t sgTaraCuentas     = 0;
int32_t sgUltimasCuentas  = 0;
float   sgUltimo_Nm       = 0.0f;
uint16_t ciclosSinDRDY    = 0;

float   adc_delta_f       = 2048.0f;
float   adc_U_f           = 0.0f;
float   adc_aoa_f         = 2048.0f;
const float ALPHA_POT     = 0.12f;
uint8_t turno_pot         = 0;

volatile bool isr_fin_carrera = false;
volatile bool isr_boton_estop = false;
bool          fallo_seguridad = false;
uint8_t       codigo_fallo    = FALLO_NINGUNO;

bool     modoAsciiDebug   = false; // false = Binario MATLAB 200 Hz | true = Monitor ASCII CoolTerm 25 Hz
bool     emuladorCargaOn  = true;  // '0' permite alternar carga LUT ON/OFF para ensayos comparativos
uint32_t t_prev_us        = 0;
uint32_t dt_exec_max_us   = 0;
uint8_t  cont_telem       = 0;
uint8_t  cont_ascii       = 0;

struct __attribute__((packed)) TramaTelemetria {
  uint8_t  header[2]; // 0xAA, 0x55
  uint32_t t_us;
  float    datos[10]; // [thC_deg, wC_kf, T_A_cmd, T_A_kf, T_B_kf, T_AC_kf, T_CB_kf, delta_cmd, U_ms, aoa_deg]
  uint16_t checksum;
};
static_assert(sizeof(TramaTelemetria) == 48, "TramaTelemetria debe medir exactamente 48 bytes");
TramaTelemetria telem;

// =========================================================================
// 4. INTERRUPCIONES DE SEGURIDAD POR HARDWARE
// =========================================================================
void IRAM_ATTR isrFinCarrera() {
  isr_fin_carrera = true;
}

void IRAM_ATTR isrBotonEstop() {
  isr_boton_estop = true;
}

// =========================================================================
// 5. NÚCLEO MATEMÁTICO: KALMAN (14 ESTADOS) + INTERPOLACIÓN TRILINEAL LUT
// =========================================================================
void paso_kalman(const float z[6]) {
  float x_pred[14];
  float y_innov[6];

  for (int i = 0; i < 14; i++) {
    float acc = 0.0f;
    for (int j = 0; j < 14; j++) acc += ADK[i][j] * x_est[j];
    x_pred[i] = acc;
  }

  for (int i = 0; i < 6; i++) {
    float hx = 0.0f;
    for (int j = 0; j < 14; j++) hx += H_MAT[i][j] * x_pred[j];
    y_innov[i] = z[i] - hx;
  }

  for (int i = 0; i < 14; i++) {
    float ky = 0.0f;
    for (int j = 0; j < 6; j++) ky += K_KALMAN[i][j] * y_innov[j];
    x_est[i] = x_pred[i] + ky;
  }
}

float evaluar_lut_3d_Nm(float delta_deg, float U_ms, float aoa_deg) {
  if (isnan(delta_deg) || isnan(U_ms) || isnan(aoa_deg)) return NAN;
  if (fabsf(delta_deg) > FS_MAX_ALETA_DEG) return NAN;

  float d = constrain(delta_deg, DELTA_MIN, DELTA_MAX);
  float u = constrain(U_ms,      U_MIN,     U_MAX);
  float a = constrain(aoa_deg,   AOA_MIN,   AOA_MAX);

  float fd = (d - DELTA_MIN) / DELTA_STEP;
  float fu = (u - U_MIN)     / U_STEP;
  float fa = (a - AOA_MIN)   / AOA_STEP;

  int i0 = constrain((int)floorf(fd), 0, N_DELTA - 2);
  int j0 = constrain((int)floorf(fu), 0, N_U     - 2);
  int k0 = constrain((int)floorf(fa), 0, N_AOA   - 2);

  float td = fd - (float)i0;
  float tu = fu - (float)j0;
  float ta = fa - (float)k0;

  float c00 = CH_LUT[i0][j0][k0]         * (1.0f - td) + CH_LUT[i0 + 1][j0][k0]         * td;
  float c01 = CH_LUT[i0][j0][k0 + 1]     * (1.0f - td) + CH_LUT[i0 + 1][j0][k0 + 1]     * td;
  float c10 = CH_LUT[i0][j0 + 1][k0]     * (1.0f - td) + CH_LUT[i0 + 1][j0 + 1][k0]     * td;
  float c11 = CH_LUT[i0][j0 + 1][k0 + 1] * (1.0f - td) + CH_LUT[i0 + 1][j0 + 1][k0 + 1] * td;

  float c0 = c00 * (1.0f - tu) + c10 * tu;
  float c1 = c01 * (1.0f - tu) + c11 * tu;
  float ch_interp = c0 * (1.0f - ta) + c1 * ta;

  return KU_GEOM * (u * u) * ch_interp;
}

uint16_t calcularChecksum(const uint8_t* buf, size_t len) {
  uint32_t suma = 0;
  for (size_t i = 0; i < len; i++) suma += buf[i];
  return (uint16_t)(suma & 0xFFFF);
}

// =========================================================================
// 6. DRIVERS DE POTENCIA (TIMERS SEPARADOS 50 Hz vs 20 kHz)
// =========================================================================
void configurarPWM() {
#if defined(ESP_ARDUINO_VERSION_MAJOR) && (ESP_ARDUINO_VERSION_MAJOR >= 3)
  ledcAttachChannel(PIN_SERVO_B, 50,    16, 0); // Canal 0 (Timer 0: 50 Hz, 16 bits)
  ledcAttachChannel(PIN_RPWM_A,  20000, 10, 6); // Canal 6 (Timer 3: 20 kHz, 10 bits)
  ledcAttachChannel(PIN_LPWM_A,  20000, 10, 7); // Canal 7 (Timer 3: 20 kHz, 10 bits)
  ledcWrite(PIN_SERVO_B, 0);
  ledcWrite(PIN_RPWM_A,  0);
  ledcWrite(PIN_LPWM_A,  0);
#else
  ledcSetup(0, 50,    16); ledcAttachPin(PIN_SERVO_B, 0);
  ledcSetup(6, 20000, 10); ledcAttachPin(PIN_RPWM_A,  6);
  ledcSetup(7, 20000, 10); ledcAttachPin(PIN_LPWM_A,  7);
  ledcWrite(0, 0);
  ledcWrite(6, 0);
  ledcWrite(7, 0);
#endif
}

void escribirPWM_MotorA(int rpwm10b, int lpwm10b) {
  rpwm10b = constrain(rpwm10b, 0, 1023);
  lpwm10b = constrain(lpwm10b, 0, 1023);
  if (rpwm10b > 0 && lpwm10b > 0) { rpwm10b = 0; lpwm10b = 0; } // Bloqueo cruzado
#if defined(ESP_ARDUINO_VERSION_MAJOR) && (ESP_ARDUINO_VERSION_MAJOR >= 3)
  ledcWrite(PIN_RPWM_A, rpwm10b);
  ledcWrite(PIN_LPWM_A, lpwm10b);
#else
  ledcWrite(6, rpwm10b);
  ledcWrite(7, lpwm10b);
#endif
}

void escribirServoDeltaDeg(float deltaDeg) {
  if (fallo_seguridad) return;
  float us = SERVO_US_NEUTRO + deltaDeg * SERVO_US_POR_DEG;
  us = constrain(us, (float)SERVO_US_MIN, (float)SERVO_US_MAX);
  uint32_t duty = (uint32_t)roundf((us / 20000.0f) * 65535.0f);
#if defined(ESP_ARDUINO_VERSION_MAJOR) && (ESP_ARDUINO_VERSION_MAJOR >= 3)
  ledcWrite(PIN_SERVO_B, duty);
#else
  ledcWrite(0, duty);
#endif
}

void liberarServoPWM() {
#if defined(ESP_ARDUINO_VERSION_MAJOR) && (ESP_ARDUINO_VERSION_MAJOR >= 3)
  ledcWrite(PIN_SERVO_B, 0);
#else
  ledcWrite(0, 0);
#endif
}

void desenergizarTodoPorFallo(uint8_t causa) {
  fallo_seguridad = true;
  if (codigo_fallo == FALLO_NINGUNO) codigo_fallo = causa;
  escribirPWM_MotorA(0, 0);
  liberarServoPWM();
}

void aplicarTorqueMotorA(float torque_Nm, float IA_medida) {
  if (fallo_seguridad || !emuladorCargaOn) {
    escribirPWM_MotorA(0, 0);
    return;
  }

  torque_Nm = constrain(torque_Nm, -FS_MAX_TORQUE_NM, FS_MAX_TORQUE_NM);

  // Banda neutra en reposo aerodinámico para eliminar vibración de conmutación
  if (fabsf(torque_Nm) < TORQUE_BAND_MUERTA_NM) {
    escribirPWM_MotorA(0, 0);
    return;
  }

  float I_ref     = torque_Nm / KT_A_EJE;
  float escala_dz = constrain((fabsf(torque_Nm) - TORQUE_BAND_MUERTA_NM) / 0.032f, 0.0f, 1.0f);
  float V_ff_fric = copysignf(V_DEADZONE_A * escala_dz, torque_Nm);
  float V_cmd     = V_ff_fric + (I_ref * R_ARMADURA_A) + KP_CORRIENTE_A * (I_ref - IA_medida);

  // Evita que ruido instantáneo de IA invierta el signo respecto al par aerodinámico pedido
  if (V_cmd * torque_Nm < 0.0f) V_cmd = 0.0f;

  int pwm = (int)roundf(constrain(fabsf(V_cmd) / V_BUS_A, 0.0f, 0.85f) * 1023.0f);
  if (V_cmd >= 0.0f) escribirPWM_MotorA(pwm, 0); // D25 (R_PWM) -> +Torque
  else               escribirPWM_MotorA(0, pwm); // D26 (L_PWM) -> -Torque
}

// =========================================================================
// 7. DRIVERS RÁPIDOS DE SENSORES (1000 Hz)
// =========================================================================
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

bool probarParPinesHallA(int pinSDA, int pinSCL, uint8_t &addrDet) {
  Wire.end();
  delay(5);
  Wire.setPins(pinSDA, pinSCL);
  Wire.begin(pinSDA, pinSCL);
  Wire.setTimeOut(15);
  resetBusTLV(Wire);
  if (detectarI2C(Wire, 0x5E)) { addrDet = 0x5E; return true; }
  if (detectarI2C(Wire, 0x1F)) { addrDet = 0x1F; return true; }
  return false;
}

inline float anguloCalibradoA_rad(float ya_mT, float za_mT) {
  float dy = ya_mT - HA_CY, dz = za_mT - HA_CZ;
  return atan2f(HA_K_SIN_Y * dy + HA_K_SIN_Z * dz,
                HA_K_COS_Y * dy + HA_K_COS_Z * dz);
}

inline float anguloCalibradoB_rad(float yb_mT, float zb_mT) {
  float dy = yb_mT - HB_CY, dz = zb_mT - HB_CZ;
  return atan2f(HB_K_SIN_Y * dy + HB_K_SIN_Z * dz,
                HB_K_COS_Y * dy + HB_K_COS_Z * dz);
}

// Lectura rápida I2C de 7 bytes (~210 us a 400 kHz) en plano (Y, Z) + desenvolvimiento continuo
float leerHallRapido_rad(TwoWire &bus, uint8_t addr, bool esHallA, EstadoAnguloHall &st) {
  if (bus.requestFrom(addr, (uint8_t)7) != 7) {
    return st.acumulado - st.offset_cero;
  }
  uint8_t b[7];
  for (int i = 0; i < 7; i++) b[i] = bus.read();

  int16_t rawY = (int16_t)(((uint16_t)b[1] << 4) | (b[4] & 0x0F));
  if (rawY & 0x0800) rawY |= 0xF000;
  int16_t rawZ = (int16_t)(((uint16_t)b[2] << 4) | (b[5] & 0x0F));
  if (rawZ & 0x0800) rawZ |= 0xF000;

  float y_mT = (float)rawY * TLV_LSB_MT;
  float z_mT = (float)rawZ * TLV_LSB_MT;
  float raw  = esHallA ? anguloCalibradoA_rad(y_mT, z_mT) : anguloCalibradoB_rad(y_mT, z_mT);

  if (!st.inicializado) {
    st.raw_prev     = raw;
    st.acumulado    = raw;
    st.inicializado = true;
  } else {
    float diff = raw - st.raw_prev;
    st.acumulado += atan2f(sinf(diff), cosf(diff));
    st.raw_prev   = raw;
  }
  return st.acumulado - st.offset_cero;
}

bool iniciarMPU6050(uint8_t addr) {
  if (!detectarI2C(Wire1, addr)) return false;
  Wire1.beginTransmission(addr); Wire1.write(0x6B); Wire1.write(0x00); Wire1.endTransmission();
  delay(5);
  Wire1.beginTransmission(addr); Wire1.write(0x1A); Wire1.write(0x01); Wire1.endTransmission(); // DLPF 184 Hz
  Wire1.beginTransmission(addr); Wire1.write(0x1B); Wire1.write(0x08); Wire1.endTransmission(); // +/-500 deg/s
  return true;
}

// Lee únicamente los 2 bytes del eje bisagra GY (0x45..0x46) en Wire1 (~165 us)
float leerOmegaC_IMU_rads(bool restarBiasInicial) {
  if (!imu_ok) return 0.0f;
  Wire1.beginTransmission(addrIMU);
  Wire1.write(0x45); // GYRO_YOUT_H
  if (Wire1.endTransmission(false) != 0 || Wire1.requestFrom(addrIMU, (uint8_t)2) != 2) {
    return wC_ultimo_rads;
  }
  int16_t ry = (int16_t)((Wire1.read() << 8) | Wire1.read());
  float gy_rads = ((float)ry / 65.5f) * (PI / 180.0f);
  if (restarBiasInicial) gy_rads -= gyroBiasY_rads;
  wC_ultimo_rads = SIGNO_GIRO_IMU * gy_rads;
  return wC_ultimo_rads;
}

bool iniciarADS1256_PGA16() {
  pinMode(PIN_ADS_CS, OUTPUT);
  digitalWrite(PIN_ADS_CS, HIGH);
  pinMode(PIN_ADS_DRDY, INPUT_PULLUP);
  spiADS.begin(PIN_ADS_SCLK, PIN_ADS_DOUT, PIN_ADS_DIN, PIN_ADS_CS);

  for (int intento = 0; intento < 5; intento++) {
    delay(35);
    spiADS.beginTransaction(SPISettings(1500000, MSBFIRST, SPI_MODE1));
    digitalWrite(PIN_ADS_CS, LOW);
    delayMicroseconds(2);
    spiADS.transfer(0xFE); // RESET
    delay(8);
    spiADS.transfer(0x0F); // SDATAC
    delay(2);
    digitalWrite(PIN_ADS_CS, HIGH);
    spiADS.endTransaction();

    unsigned long t0 = millis();
    while (digitalRead(PIN_ADS_DRDY) == HIGH && (millis() - t0 < 35)) {}

    // STATUS=0x00, MUX=0x12 (AIN1 - AIN2), ADCON=0x04 (PGA=16), DRATE=0xB0 (2000 SPS)
    spiADS.beginTransaction(SPISettings(1500000, MSBFIRST, SPI_MODE1));
    digitalWrite(PIN_ADS_CS, LOW);
    delayMicroseconds(2);
    spiADS.transfer(0x50);
    spiADS.transfer(0x03);
    spiADS.transfer(0x00);
    spiADS.transfer(0x12);
    spiADS.transfer(0x04);
    spiADS.transfer(0xB0);
    delayMicroseconds(10);
    digitalWrite(PIN_ADS_CS, HIGH);
    spiADS.endTransaction();
    delay(2);

    spiADS.beginTransaction(SPISettings(1500000, MSBFIRST, SPI_MODE1));
    digitalWrite(PIN_ADS_CS, LOW);
    delayMicroseconds(2);
    spiADS.transfer(0x10);
    spiADS.transfer(0x01);
    delayMicroseconds(10);
    uint8_t stOut  = spiADS.transfer(0x00);
    uint8_t muxOut = spiADS.transfer(0x00);
    delayMicroseconds(2);
    digitalWrite(PIN_ADS_CS, HIGH);
    spiADS.endTransaction();

    if (stOut != 0x00 && stOut != 0xFF && muxOut == 0x12) {
      spiADS.beginTransaction(SPISettings(1500000, MSBFIRST, SPI_MODE1));
      digitalWrite(PIN_ADS_CS, LOW);
      delayMicroseconds(2);
      spiADS.transfer(0xF0); // SELFCAL
      delayMicroseconds(5);
      digitalWrite(PIN_ADS_CS, HIGH);
      spiADS.endTransaction();
      delay(15);

      t0 = millis();
      while (digitalRead(PIN_ADS_DRDY) == HIGH && (millis() - t0 < 40)) {}
      if (digitalRead(PIN_ADS_DRDY) == LOW) return true;
    }
  }
  return false;
}

float leerStrainGauge_Nm() {
  if (!ads_ok) return 0.0f;
  if (digitalRead(PIN_ADS_DRDY) == LOW) {
    ciclosSinDRDY = 0;
    spiADS.beginTransaction(SPISettings(1500000, MSBFIRST, SPI_MODE1));
    digitalWrite(PIN_ADS_CS, LOW);
    delayMicroseconds(2);
    spiADS.transfer(0x01); // RDATA
    delayMicroseconds(8);
    uint32_t raw = ((uint32_t)spiADS.transfer(0) << 16) |
                   ((uint32_t)spiADS.transfer(0) << 8)  |
                    (uint32_t)spiADS.transfer(0);
    delayMicroseconds(2);
    digitalWrite(PIN_ADS_CS, HIGH);
    spiADS.endTransaction();

    if (raw & 0x800000) raw |= 0xFF000000;
    sgUltimasCuentas = (int32_t)raw;
    float sgNeto_mV  = (float)(sgUltimasCuentas - sgTaraCuentas) * (ADS_FS_MV_PGA16 / 8388607.0f);
    sgUltimo_Nm      = sgNeto_mV * SG_NM_PER_MV;
  } else if (++ciclosSinDRDY > 50) {
    // Protección ante jumper D33 suelto: evita inyectar un escalón congelado al Kalman
    sgUltimo_Nm *= 0.95f;
  }
  return sgUltimo_Nm;
}

// =========================================================================
// 8. CENTRADO ACTIVO COORDINADO A 90.0° Y TARA COMPLETA
// =========================================================================
void tararCorrientesSinPWM() {
  escribirPWM_MotorA(0, 0);
  liberarServoPWM();
  delay(80);
  double sA = 0.0, sB = 0.0;
  for (int i = 0; i < 120; i++) {
    sA += analogReadMilliVolts(PIN_CURR_A);
    sB += analogReadMilliVolts(PIN_CURR_B);
    delay(2);
  }
  acsZeroA_mV = (float)(sA / 120.0);
  acsZeroB_mV = (float)(sB / 120.0);
  ia_filt_A   = 0.0f;
  ib_filt_A   = 0.0f;
}

bool centrarActivo90_YTarar(bool retararSensores) {
  if (digitalRead(PIN_ESTOP_BTN) == LOW || digitalRead(PIN_FIN_CARRERA) == HIGH) {
    return false;
  }

  escribirPWM_MotorA(0, 0);
  isr_fin_carrera = false;
  isr_boton_estop = false;
  fallo_seguridad = false;
  codigo_fallo    = FALLO_NINGUNO;

  stHallA = {0.0f, 0.0f, 0.0f, false};
  stHallB = {0.0f, 0.0f, 0.0f, false};

  // Promedio inicial absoluto (0.00 rad = 90.0° físico)
  float thA_ini = 0.0f, thB_ini = 0.0f;
  for (int i = 0; i < 6; i++) {
    thA_ini = leerHallRapido_rad(Wire,  addrHallA, true,  stHallA);
    thB_ini = leerHallRapido_rad(Wire1, addrHallB, false, stHallB);
    delay(2);
  }

  float cmdServoDeg = constrain(thB_ini * (180.0f / PI), -30.0f, 30.0f);
  escribirServoDeltaDeg(cmdServoDeg);

  float thA_filtDeg = thA_ini * (180.0f / PI);
  float iTermPct    = 0.0f;
  float errPrev     = -thA_filtDeg;
  int   estables    = 0;
  unsigned long t0  = millis();

  while (millis() - t0 < 3000) {
    if (isr_boton_estop || digitalRead(PIN_ESTOP_BTN) == LOW)    { desenergizarTodoPorFallo(FALLO_BOTON_ESTOP); return false; }
    if (isr_fin_carrera || digitalRead(PIN_FIN_CARRERA) == HIGH) { desenergizarTodoPorFallo(FALLO_FIN_CARRERA); return false; }

    if (cmdServoDeg > 0.40f)       cmdServoDeg -= 0.40f;
    else if (cmdServoDeg < -0.40f) cmdServoDeg += 0.40f;
    else                           cmdServoDeg  = 0.0f;
    escribirServoDeltaDeg(cmdServoDeg);

    float thA_deg = leerHallRapido_rad(Wire, addrHallA, true, stHallA) * (180.0f / PI);
    (void)leerHallRapido_rad(Wire1, addrHallB, false, stHallB);
    thA_filtDeg   = 0.35f * thA_filtDeg + 0.65f * thA_deg;
    float omegaC  = leerOmegaC_IMU_rads(true);

    float errA = 0.0f - thA_filtDeg;
    if (fabsf(errA) <= 0.85f && fabsf(cmdServoDeg) < 0.05f) {
      escribirPWM_MotorA(0, 0);
      if (++estables >= 6) break;
    } else {
      estables = 0;
      if (errA * errPrev < 0.0f) iTermPct = 0.0f;
      errPrev  = errA;
      iTermPct = constrain(iTermPct + (4.5f * 0.02f * errA), -8.0f, 8.0f);
      float signo = (errA >= 0.0f) ? 1.0f : -1.0f;
      float uPct  = signo * 13.0f + 0.95f * errA + iTermPct - 3.5f * omegaC;
      if (uPct * signo < 0.0f) uPct = 0.0f;
      uPct = constrain(uPct, -24.0f, 24.0f);
      int duty = (int)roundf((1023.0f * fabsf(uPct)) / 100.0f);
      if (uPct >= 0.0f) escribirPWM_MotorA(duty, 0);
      else              escribirPWM_MotorA(0, duty);
    }
    delay(18);
  }

  escribirPWM_MotorA(0, 0);
  escribirServoDeltaDeg(0.0f);
  delay(180);

  if (retararSensores) {
    if (!ads_ok) ads_ok = iniciarADS1256_PGA16();
    double sumThA = 0.0, sumThB = 0.0, sumGY = 0.0;
    int64_t sumSG = 0;
    int nSG = 0;
    gyroBiasY_rads = 0.0f;

    for (int i = 0; i < 200; i++) {
      sumThA += leerHallRapido_rad(Wire,  addrHallA, true,  stHallA);
      sumThB += leerHallRapido_rad(Wire1, addrHallB, false, stHallB);
      // SIGNO_GIRO_IMU * gy_rads -> recuperamos gy_rads crudo para el bias
      sumGY  += SIGNO_GIRO_IMU * leerOmegaC_IMU_rads(false);

      if (ads_ok && digitalRead(PIN_ADS_DRDY) == LOW) {
        (void)leerStrainGauge_Nm();
        sumSG += sgUltimasCuentas;
        nSG++;
      }
      delay(2);
    }
    // Elimina únicamente el sesgo de cuerpo rígido común para conservar cualquier pretorsión real
    float sesgoComunRad = (float)(0.5 * ((sumThA / 200.0) + (sumThB / 200.0)));
    stHallA.offset_cero = sesgoComunRad;
    stHallB.offset_cero = sesgoComunRad;
    gyroBiasY_rads      = (float)(sumGY / 200.0);
    if (nSG > 0) sgTaraCuentas = (int32_t)(sumSG / nSG);
    sgUltimo_Nm = 0.0f;
  }

  // Reiniciar estado del Filtro de Kalman en equilibrio
  for (int i = 0; i < 14; i++) x_est[i] = 0.0f;
  dt_exec_max_us = 0;
  t_prev_us      = micros();
  return true;
}

// =========================================================================
// 9. SUPERVISIÓN DE FAIL-SAFES Y BUCLE DETERMINISTA DE 1000 Hz
// =========================================================================
void verificarFailSafes(float thA_rad, float thB_rad, float thetaC_deg,
                        float T_A_cmd, float IA_k, float IB_mag_k) {
  if (fallo_seguridad) return;

  if (isr_boton_estop || digitalRead(PIN_ESTOP_BTN) == LOW) {
    desenergizarTodoPorFallo(FALLO_BOTON_ESTOP);
  } else if (isr_fin_carrera || digitalRead(PIN_FIN_CARRERA) == HIGH) {
    desenergizarTodoPorFallo(FALLO_FIN_CARRERA);
  } else if (isnan(T_A_cmd)) {
    desenergizarTodoPorFallo(FALLO_LUT_RANGO);
  } else if (fabsf(thA_rad) >= FS_MAX_ROTOR_RAD || fabsf(thB_rad) >= FS_MAX_ROTOR_RAD) {
    desenergizarTodoPorFallo(FALLO_ANGULO_ROTOR);
  } else if (fabsf(thetaC_deg) >= FS_MAX_ALETA_DEG) {
    desenergizarTodoPorFallo(FALLO_ANGULO_ALETA);
  } else if (fabsf(x_est[1]) >= FS_MAX_ROTOR_RADS || fabsf(x_est[5]) >= FS_MAX_ROTOR_RADS) {
    desenergizarTodoPorFallo(FALLO_VEL_ROTOR);
  } else if (fabsf(x_est[3]) >= FS_MAX_ALETA_RADS) {
    desenergizarTodoPorFallo(FALLO_VEL_ALETA);
  } else if (fabsf(T_A_cmd) >= FS_MAX_TORQUE_NM ||
             fabsf(KT_A_EJE * IA_k) >= FS_MAX_TORQUE_NM ||
             IB_mag_k >= FS_MAX_CURR_B_AMP ||
             fabsf(thA_rad - thB_rad) >= FS_MAX_TORSION_RAD) {
    desenergizarTodoPorFallo(FALLO_SOBRETORQUE);
  }
}

void procesarComandosSerie() {
  while (Serial.available() > 0) {
    char c = Serial.read();
    if (c == 'd' || c == 'D') {
      modoAsciiDebug = !modoAsciiDebug;
      if (modoAsciiDebug) {
        Serial.println("\n# [MONITOR ASCII 25 Hz] Tiempo_ms,Delta_cmd,ThetaC_kf,TA_cmd_Nm,TA_real_Nm,TAC_kf_Nm,SG_Nm,IA_A,IB_A,U_ms,AoA_deg,Fallo,ExecMax_us");
      }
    } else if (c == 'b' || c == 'B') {
      modoAsciiDebug = false; // Fuerza retorno a trama binaria pura para MATLAB
    } else if (c == '0') {
      emuladorCargaOn = !emuladorCargaOn;
      if (!emuladorCargaOn) escribirPWM_MotorA(0, 0);
    } else if (c == 'r' || c == 'R') {
      centrarActivo90_YTarar(false);
    } else if (c == 't' || c == 'T') {
      tararCorrientesSinPWM();
      centrarActivo90_YTarar(true);
    }
  }
}

void setup() {
  Serial.setTxBufferSize(2048);
  Serial.begin(921600);
  delay(200);

  analogReadResolution(12);
  analogSetAttenuation(ADC_11db);

  pinMode(PIN_FIN_CARRERA, INPUT_PULLUP);
  pinMode(PIN_ESTOP_BTN,   INPUT_PULLUP);
  attachInterrupt(digitalPinToInterrupt(PIN_FIN_CARRERA), isrFinCarrera, RISING);
  attachInterrupt(digitalPinToInterrupt(PIN_ESTOP_BTN),   isrBotonEstop, FALLING);

  configurarPWM();

  // 1. Iniciar Hall A en Wire (autodetecta D14/D13 vs D13/D14)
  if (probarParPinesHallA(14, 13, addrHallA))      { sdaHallA_real = 14; sclHallA_real = 13; hallA_ok = true; }
  else if (probarParPinesHallA(13, 14, addrHallA)) { sdaHallA_real = 13; sclHallA_real = 14; hallA_ok = true; }

  // 2. Iniciar Hall B + IMU MPU-6050 en Wire1 (D21/D22)
  Wire1.setPins(PIN_SDA_WIRE1, PIN_SCL_WIRE1);
  Wire1.begin(PIN_SDA_WIRE1, PIN_SCL_WIRE1);
  Wire1.setTimeOut(15);
  resetBusTLV(Wire1);
  if (detectarI2C(Wire1, 0x5E))      { addrHallB = 0x5E; hallB_ok = true; }
  else if (detectarI2C(Wire1, 0x1F)) { addrHallB = 0x1F; hallB_ok = true; }

  // Configurar TLV493D en modo conversión rápida (3.3 kHz, sin pin INT en SCL)
  magA.begin(Wire);
  magB.begin(Wire1);
  magA.setAccessMode(magA.MASTERCONTROLLEDMODE); magA.disableTemp();
  magB.setAccessMode(magB.MASTERCONTROLLEDMODE); magB.disableTemp();
  Wire.setClock(400000);  Wire.setTimeOut(3);
  Wire1.setClock(400000); Wire1.setTimeOut(3);
  delay(10);
  (void)leerHallRapido_rad(Wire,  addrHallA, true,  stHallA);
  (void)leerHallRapido_rad(Wire1, addrHallB, false, stHallB);

  if (iniciarMPU6050(0x68))      { addrIMU = 0x68; imu_ok = true; }
  else if (iniciarMPU6050(0x69)) { addrIMU = 0x69; imu_ok = true; }

  // 3. Iniciar ADS1256 (AIN1-AIN2, PGA=16, DRDY=D33)
  ads_ok = iniciarADS1256_PGA16();

  // 4. Tarar ACS712 con motores desenergizados, centrar en 90.0° y tarar cinemática + galgas
  tararCorrientesSinPWM();
  if (digitalRead(PIN_ESTOP_BTN) == LOW)        desenergizarTodoPorFallo(FALLO_BOTON_ESTOP);
  else if (digitalRead(PIN_FIN_CARRERA) == HIGH) desenergizarTodoPorFallo(FALLO_FIN_CARRERA);
  else                                           centrarActivo90_YTarar(true);

  adc_delta_f = (float)analogRead(PIN_POT_DELTA);
  adc_U_f     = (float)analogRead(PIN_POT_U);
  adc_aoa_f   = (float)analogRead(PIN_POT_AOA);

  telem.header[0] = 0xAA;
  telem.header[1] = 0x55;
  t_prev_us       = micros();
}

void loop() {
  procesarComandosSerie();

  uint32_t t_now = micros();
  if ((uint32_t)(t_now - t_prev_us) >= TS_US) {
    // Evita ráfagas acumuladas si acaba de salir de una rutina de centrado ('r'/'t')
    if ((uint32_t)(t_now - t_prev_us) > 5 * TS_US) t_prev_us = t_now;
    else                                           t_prev_us += TS_US;

    // 1. Lectura rotativa de potenciómetros (333 Hz por canal: D36=delta, D39=Mach/U, D34=alpha)
    if (turno_pot == 0) {
      adc_delta_f += ALPHA_POT * ((float)analogRead(PIN_POT_DELTA) - adc_delta_f);
      turno_pot = 1;
    } else if (turno_pot == 1) {
      adc_U_f     += ALPHA_POT * ((float)analogRead(PIN_POT_U)     - adc_U_f);
      turno_pot = 2;
    } else {
      adc_aoa_f   += ALPHA_POT * ((float)analogRead(PIN_POT_AOA)   - adc_aoa_f);
      turno_pot = 0;
    }

    float delta_cmd_deg = DELTA_MIN + (adc_delta_f / 4095.0f) * (DELTA_MAX - DELTA_MIN);
    float U_cmd_ms      = U_MIN     + (adc_U_f     / 4095.0f) * (U_MAX     - U_MIN);
    float aoa_cmd_deg   = AOA_MIN   + (adc_aoa_f   / 4095.0f) * (AOA_MAX   - AOA_MIN);

    // 2. Adquisición síncrona de los 6 canales del observador
    float thA_k   = leerHallRapido_rad(Wire,  addrHallA, true,  stHallA);
    float thB_k   = leerHallRapido_rad(Wire1, addrHallB, false, stHallB);

    float ia_raw  = ((float)analogReadMilliVolts(PIN_CURR_A) - acsZeroA_mV) / ACS712_MV_POR_A;
    float ib_raw  = ((float)analogReadMilliVolts(PIN_CURR_B) - acsZeroB_mV) / ACS712_MV_POR_A;
    ia_filt_A    += 0.35f * (ia_raw - ia_filt_A);
    ib_filt_A    += 0.25f * (ib_raw - ib_filt_A);

    // G1 mide corriente de riel DC del servo: magnitud real con signo torsional coherente con Bc6
    float ib_mag    = fabsf(ib_filt_A);
    float ib_signed = ib_mag * tanhf((thA_k - thB_k) * 40.0f);

    float wC_k    = leerOmegaC_IMU_rads(true);
    float SG_k    = leerStrainGauge_Nm();

    float z[6] = {
      thA_k,
      thB_k,
      KT_A_MODELO * ia_filt_A,
      KT_B_MODELO * ib_signed,
      wC_k,
      SG_k
    };

    // 3. Paso del Filtro de Kalman de 14 estados (1000 Hz)
    paso_kalman(z);

    float T_AC_kf = 0.0f, T_CB_kf = 0.0f;
    for (int j = 0; j < 6; j++) {
      T_AC_kf += C_TORQUE[0][j] * x_est[j];
      T_CB_kf += C_TORQUE[1][j] * x_est[j];
    }

    // 4. Evaluación de momento de charnela aerodinámico M_h(theta_C, U, alpha)
    float thetaC_deg = x_est[2] * (180.0f / PI);
    float T_A_cmd    = evaluar_lut_3d_Nm(thetaC_deg, U_cmd_ms, aoa_cmd_deg);

    // 5. Supervisión de protecciones por hardware y software
    verificarFailSafes(thA_k, thB_k, thetaC_deg, T_A_cmd, ia_filt_A, ib_mag);

    // 6. Actuación simultánea sobre Servo B (posición) y Motor DC A (carga aerodinámica)
    if (!fallo_seguridad) {
      escribirServoDeltaDeg(delta_cmd_deg);
      aplicarTorqueMotorA(T_A_cmd, ia_filt_A);
    }

    uint32_t dt_exec = micros() - t_now;
    if (dt_exec > dt_exec_max_us) dt_exec_max_us = dt_exec;

    // 7. Salida de telemetría (Binaria 200 Hz para MATLAB, o Monitor ASCII 25 Hz en CoolTerm)
    if (!modoAsciiDebug) {
      if (++cont_telem >= DIV_TELEMETRIA) {
        cont_telem = 0;

        telem.t_us     = t_now;
        telem.datos[0] = thetaC_deg;
        telem.datos[1] = x_est[3];
        telem.datos[2] = (fallo_seguridad || !emuladorCargaOn) ? 0.0f : T_A_cmd;
        telem.datos[3] = x_est[6];
        telem.datos[4] = x_est[7];
        telem.datos[5] = T_AC_kf;
        telem.datos[6] = T_CB_kf;
        telem.datos[7] = delta_cmd_deg;
        telem.datos[8] = U_cmd_ms;
        telem.datos[9] = fallo_seguridad ? -(float)codigo_fallo * 100.0f : aoa_cmd_deg;

        telem.checksum = calcularChecksum((const uint8_t*)&telem, 46);
        Serial.write((const uint8_t*)&telem, sizeof(TramaTelemetria));
      }
    } else {
      if (++cont_ascii >= DIV_DEBUG_ASCII) {
        cont_ascii = 0;
        Serial.printf("%lu,%+.2f,%+.2f,%+.3f,%+.3f,%+.3f,%+.3f,%+.2f,%+.2f,%.1f,%+.2f,%u,%lu\n",
                      millis(), delta_cmd_deg, thetaC_deg,
                      emuladorCargaOn ? T_A_cmd : 0.0f, KT_A_EJE * ia_filt_A, T_AC_kf, SG_k,
                      ia_filt_A, ib_filt_A, U_cmd_ms, aoa_cmd_deg,
                      codigo_fallo, (unsigned long)dt_exec_max_us);
        dt_exec_max_us = 0;
      }
    }
  }
}