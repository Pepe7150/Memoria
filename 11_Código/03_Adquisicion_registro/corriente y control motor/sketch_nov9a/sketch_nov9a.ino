#include <SPI.h>
#include <ADS1256.h>

// --- Pines del Motor (BTS7960) ---
const int RPWM_PIN = 25;
const int LPWM_PIN = 26;
const int EN_PIN = 32;

// --- Configuración del ADC (ADS1256) ---
const int DRDY_PIN = 22;
const int RESET_PIN = ADS1256::PIN_UNUSED; 
const int SYNC_PIN = ADS1256::PIN_UNUSED;  
const int CS_PIN = 5;
const float VREF = 2.5; 

ADS1256 adc(DRDY_PIN, RESET_PIN, SYNC_PIN, CS_PIN, VREF);

// Variables de sensado
float voltaje_cero = 2.5; 
const float sensibilidad = 0.185; // 185 mV/A (ACS712-05A)

// --- Variables del Filtro EMA ---
float corriente_filtrada = 0.0;
const float alpha = 0.15; // Factor de suavizado (0.0 a 1.0). Menor = más suave pero más retraso.

void setup() {
  Serial.begin(115200);

  pinMode(EN_PIN, OUTPUT);
  digitalWrite(EN_PIN, HIGH);
  ledcAttach(RPWM_PIN, 5000, 8);
  ledcAttach(LPWM_PIN, 5000, 8);
  detenerMotor();

  SPI.begin();
  adc.InitializeADC();
  adc.setMUX(0x08); 
  
  delay(1500); 
  long raw_zero = adc.readSingle(); 
  voltaje_cero = adc.convertToVoltage(raw_zero); 
  
  // Imprimimos la calibración una sola vez
  Serial.println("Calibracion_OK"); 
  delay(2000);
  
  // Arrancamos el motor a velocidad media-alta para la prueba
  moverAdelante(180); 
}

void loop() {
  long raw_data = adc.readSingle(); 
  float voltaje_leido = adc.convertToVoltage(raw_data);
  
  // Corriente instantánea (cruda)
  float corriente_A = (voltaje_leido - voltaje_cero) / sensibilidad;

  // Aplicar filtro paso bajo (EMA)
  corriente_filtrada = (alpha * corriente_A) + ((1.0 - alpha) * corriente_filtrada);

  // Formato compatible con el Trazador Serie (Serial Plotter) de Arduino IDE
  Serial.print("Cruda:");
  Serial.print(corriente_A, 3);
  Serial.print(",");
  Serial.print("Filtrada:");
  Serial.println(corriente_filtrada, 3);

  delay(20); // Pequeño delay para no saturar el puerto serie (50 Hz de muestreo aprox)
}

void moverAdelante(int velocidad) {
  ledcWrite(LPWM_PIN, 0);       
  ledcWrite(RPWM_PIN, velocidad);
}

void detenerMotor() {
  ledcWrite(RPWM_PIN, 0);
  ledcWrite(LPWM_PIN, 0);
}