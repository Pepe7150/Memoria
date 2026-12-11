#include <Wire.h>

const int MPU_ADDR = 0x68;
int16_t GyX, GyY, GyZ;

void setup() {
  Serial.begin(115200);
  Wire.begin(21, 22);
  
  // Despertar el sensor
  Wire.beginTransmission(MPU_ADDR);
  Wire.write(0x6B); // Registro de gestión de energía
  Wire.write(0);    // 0 para despertar
  Wire.endTransmission(true);
  
  Serial.println("\n--- Midiendo Velocidad Angular (Giroscopio) ---");
}

void loop() {
  // Apuntar al primer registro del giroscopio (0x43)
  Wire.beginTransmission(MPU_ADDR);
  Wire.write(0x43);
  Wire.endTransmission(false);
  
  // Solicitar 6 bytes (2 por cada eje X, Y, Z)
  Wire.requestFrom(MPU_ADDR, 6, true); 

  GyX = Wire.read()<<8 | Wire.read();
  GyY = Wire.read()<<8 | Wire.read();
  GyZ = Wire.read()<<8 | Wire.read();

  // Convertir el valor crudo a grados por segundo (°/s)
  float velX = GyX / 131.0;
  float velY = GyY / 131.0;
  float velZ = GyZ / 131.0;

  Serial.print("Rotacion X: "); Serial.print(velX);
  Serial.print(" °/s  |  Y: "); Serial.print(velY);
  Serial.print(" °/s  |  Z: "); Serial.print(velZ);
  Serial.println(" °/s");

  delay(100); // 10 lecturas por segundo
}