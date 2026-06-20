/*
 * ============================================================
 *  SISTEMA AUTOMATIZADO DE IRRIGACAO - PROJETO DE EXTENSAO
 *  Programacao de Microcontroladores - Ciencia da Computacao
 *  Plataforma: Arduino Uno (simulacao no Wokwi)
 * ------------------------------------------------------------
 *  Rega as plantas apenas quando necessario, no horario certo,
 *  considerando umidade do solo, chuva e clima. Reduz o
 *  desperdicio de agua e a dependencia de rega manual.
 * ============================================================
 */

#include <Wire.h>                 // Comunicacao I2C (LCD e RTC)
#include <LiquidCrystal_I2C.h>    // Display LCD 16x2 via I2C
#include <RTClib.h>               // Relogio de tempo real DS3231
#include <DHT.h>                  // Sensor de temperatura e umidade do ar

// ----------------- MAPA DE PINOS -----------------
#define PINO_SOLO      A0   // Sensor de umidade do solo (analogico)
#define PINO_CHUVA     A1   // Sensor de chuva (analogico)
#define PINO_DHT       2    // Sensor DHT22 (digital)
#define PINO_BOTAO     3    // Botao de modo manual (com pull-up interno)
#define PINO_LED_VERDE 4    // Solo OK
#define PINO_LED_VERM  5    // Regando
#define PINO_LED_AMAR  6    // Reservatorio baixo
#define PINO_RELE      7    // Aciona a bomba d'agua
#define PINO_NIVEL     8    // Boia do reservatorio (digital)

// ----------------- PARAMETROS DE CONTROLE -----------------
// Limiares de umidade do solo em porcentagem (logica de histerese):
// liga a bomba abaixo de SOLO_SECO e so desliga ao atingir SOLO_UMIDO.
// Isso evita que a bomba fique ligando/desligando perto do limite.
const int SOLO_SECO  = 30;   // % - abaixo disso, precisa regar
const int SOLO_UMIDO = 60;   // % - ao chegar aqui, para de regar

// Janelas de horario permitidas para irrigacao (evita o sol do meio-dia).
const int MANHA_INICIO = 5;  // 05h
const int MANHA_FIM    = 8;  // ate 08h
const int TARDE_INICIO = 17; // 17h
const int TARDE_FIM    = 19; // ate 19h

// Limiar do sensor de chuva (valor analogico). Quanto mais molhado,
// menor o valor lido; abaixo do limiar consideramos que esta chovendo.
const int LIMIAR_CHUVA = 500;

// Calibracao do sensor de solo (ajuste conforme o sensor real).
// No Wokwi, o potenciometro do sensor vai de 0 (seco) a 1023 (encharcado).
const int SOLO_VALOR_SECO  = 0;
const int SOLO_VALOR_MOLHADO = 1023;

// ----------------- OBJETOS -----------------
LiquidCrystal_I2C lcd(0x27, 16, 2);  // Endereco 0x27, 16 colunas, 2 linhas
RTC_DS3231 rtc;
DHT dht(PINO_DHT, DHT22);

// ----------------- VARIAVEIS DE ESTADO -----------------
bool bombaLigada   = false;  // estado atual da bomba
bool modoManual    = false;  // rega manual ativada pelo botao
int  umidadeSolo   = 0;      // % de umidade do solo
bool estaChovendo  = false;
bool reservatorioBaixo = false;
float tempAr = 0, umidadeAr = 0;

// Controle do botao (debounce simples)
bool estadoBotaoAnterior = HIGH;
unsigned long ultimoToque = 0;
const unsigned long DEBOUNCE = 250; // ms

// Atualizacao periodica do display
unsigned long ultimoUpdate = 0;
const unsigned long INTERVALO_UPDATE = 1000; // 1 segundo

void setup() {
  Serial.begin(9600);

  pinMode(PINO_BOTAO, INPUT_PULLUP);
  pinMode(PINO_NIVEL, INPUT_PULLUP);
  pinMode(PINO_LED_VERDE, OUTPUT);
  pinMode(PINO_LED_VERM, OUTPUT);
  pinMode(PINO_LED_AMAR, OUTPUT);
  pinMode(PINO_RELE, OUTPUT);
  digitalWrite(PINO_RELE, LOW); // bomba desligada ao iniciar

  lcd.init();
  lcd.backlight();
  lcd.setCursor(0, 0);
  lcd.print("Irrigacao Auto");
  lcd.setCursor(0, 1);
  lcd.print("Iniciando...");

  dht.begin();

  if (!rtc.begin()) {
    Serial.println("Erro: RTC nao encontrado!");
    lcd.clear();
    lcd.print("Erro no RTC");
    while (1); // trava: sem relogio nao ha agendamento confiavel
  }

  // Ajusta o relogio para a hora de compilacao (faca uma vez).
  // Comente esta linha apos o primeiro upload para nao reajustar.
  if (rtc.lostPower()) {
    rtc.adjust(DateTime(F(__DATE__), F(__TIME__)));
  }

  delay(1500);
  lcd.clear();
}

void loop() {
  lerBotao();          // verifica o modo manual
  lerSensores();       // atualiza umidade, chuva, clima e nivel
  decidirIrrigacao();  // aplica a logica de controle

  // Atualiza display e LEDs uma vez por segundo
  if (millis() - ultimoUpdate >= INTERVALO_UPDATE) {
    ultimoUpdate = millis();
    atualizarDisplay();
    atualizarLeds();
  }
}

// ============================================================
//  LEITURA DOS SENSORES
// ============================================================
void lerSensores() {
  // Umidade do solo: le o valor bruto e converte para porcentagem
  int bruto = analogRead(PINO_SOLO);
  umidadeSolo = map(bruto, SOLO_VALOR_SECO, SOLO_VALOR_MOLHADO, 0, 100);
  umidadeSolo = constrain(umidadeSolo, 0, 100);

  // Chuva: valor baixo indica superficie molhada
  int chuva = analogRead(PINO_CHUVA);
  estaChovendo = (chuva < LIMIAR_CHUVA);

  // Nivel do reservatorio: boia aberta (HIGH) indica nivel baixo
  reservatorioBaixo = (digitalRead(PINO_NIVEL) == HIGH);

  // Clima (DHT22): leitura mais lenta, pode retornar NaN ocasionalmente
  float t = dht.readTemperature();
  float h = dht.readHumidity();
  if (!isnan(t)) tempAr = t;
  if (!isnan(h)) umidadeAr = h;
}

// ============================================================
//  LEITURA DO BOTAO DE MODO MANUAL (com debounce)
// ============================================================
void lerBotao() {
  bool estadoAtual = digitalRead(PINO_BOTAO);
  if (estadoBotaoAnterior == HIGH && estadoAtual == LOW) {
    if (millis() - ultimoToque > DEBOUNCE) {
      modoManual = !modoManual; // alterna liga/desliga manual
      ultimoToque = millis();
      Serial.print("Modo manual: ");
      Serial.println(modoManual ? "LIGADO" : "DESLIGADO");
    }
  }
  estadoBotaoAnterior = estadoAtual;
}

// ============================================================
//  LOGICA DE CONTROLE DA IRRIGACAO
// ============================================================
void decidirIrrigacao() {
  // Seguranca: nunca liga a bomba com o reservatorio vazio
  if (reservatorioBaixo) {
    desligarBomba();
    return;
  }

  // Modo manual ignora horario e umidade, mas respeita o reservatorio
  if (modoManual) {
    ligarBomba();
    return;
  }

  // Bloqueia a rega se estiver chovendo
  if (estaChovendo) {
    desligarBomba();
    return;
  }

  // So rega dentro das janelas de horario permitidas
  if (!horarioPermitido()) {
    desligarBomba();
    return;
  }

  // Logica de histerese sobre a umidade do solo
  if (!bombaLigada && umidadeSolo < SOLO_SECO) {
    ligarBomba();                 // solo seco -> comeca a regar
  } else if (bombaLigada && umidadeSolo >= SOLO_UMIDO) {
    desligarBomba();              // atingiu o nivel ideal -> para
  }
}

// Retorna true se a hora atual esta dentro de uma janela de rega
bool horarioPermitido() {
  DateTime agora = rtc.now();
  int h = agora.hour();
  bool manha = (h >= MANHA_INICIO && h < MANHA_FIM);
  bool tarde = (h >= TARDE_INICIO && h < TARDE_FIM);
  return manha || tarde;
}

void ligarBomba() {
  bombaLigada = true;
  digitalWrite(PINO_RELE, HIGH);
}

void desligarBomba() {
  bombaLigada = false;
  digitalWrite(PINO_RELE, LOW);
}

// ============================================================
//  INTERFACE: DISPLAY LCD
// ============================================================
void atualizarDisplay() {
  DateTime agora = rtc.now();

  lcd.setCursor(0, 0);
  lcd.print("Solo:");
  lcd.print(umidadeSolo);
  lcd.print("%  ");

  // Mostra o horario no canto direito da primeira linha
  lcd.setCursor(11, 0);
  if (agora.hour() < 10) lcd.print("0");
  lcd.print(agora.hour());
  lcd.print(":");
  if (agora.minute() < 10) lcd.print("0");
  lcd.print(agora.minute());

  // Segunda linha: status do sistema
  lcd.setCursor(0, 1);
  if (reservatorioBaixo) {
    lcd.print("Reservatorio BX ");
  } else if (modoManual) {
    lcd.print("MANUAL: regando ");
  } else if (estaChovendo) {
    lcd.print("Chovendo: pausa ");
  } else if (bombaLigada) {
    lcd.print("Regando...      ");
  } else {
    lcd.print("Solo OK         ");
  }
}

// ============================================================
//  INTERFACE: LEDS DE SINALIZACAO
// ============================================================
void atualizarLeds() {
  // Amarelo: reservatorio baixo (prioridade de alerta)
  digitalWrite(PINO_LED_AMAR, reservatorioBaixo ? HIGH : LOW);
  // Vermelho: bomba ligada (regando)
  digitalWrite(PINO_LED_VERM, bombaLigada ? HIGH : LOW);
  // Verde: solo em condicao adequada e sem regar
  digitalWrite(PINO_LED_VERDE, (!bombaLigada && !reservatorioBaixo) ? HIGH : LOW);
}

