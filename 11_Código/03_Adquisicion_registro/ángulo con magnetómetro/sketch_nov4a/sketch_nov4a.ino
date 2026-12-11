#include <Wire.h>
#include <TLV493D.h> 

TLV493D sensor;

void setup() {
  Serial.begin(115200);

  // Iniciamos I2C forzando los pines D21 y D22 de tu ESP32
  Wire.begin(21, 22);
  delay(1000); 

  Serial.println("\n--- Iniciando sensor TLV493D ---");

  // Inicializamos el sensor (HIGH indica la dirección 0x5E)
  int inicio = sensor.init(HIGH);
  Serial.print("Codigo de inicio (0 significa OK): ");
  Serial.println(inicio); 
}

void loop() {
  // Pedimos datos frescos al sensor
  sensor.update();

  // Imprimimos los 3 ejes en miliTeslas (mT)
  Serial.print("X: "); 
  Serial.print(sensor.m_dBx); 
  Serial.print(" mT;  Y: "); 
  Serial.print(sensor.m_dBy); 
  Serial.print(" mT;  Z: "); 
  Serial.print(sensor.m_dBz); 
  Serial.println(" mT");

  delay(200); // 5 lecturas por segundo
}