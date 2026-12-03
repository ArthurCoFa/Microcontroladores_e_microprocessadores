#include <SPI.h>
#include <RF24.h>
#include <Wire.h>
#include <LiquidCrystal_I2C.h>

#define ID 2   // 1 a 6, diferente em cada placa
static_assert(ID >= 1 && ID <= 6, "ID deve ser de 1 a 6");

// Endereco comum: 0x27 ou 0x3F. Rode um "I2C scanner" se nao aparecer nada.
LiquidCrystal_I2C lcd(0x27, 16, 2);

RF24 radioTX(7, 8);    // CE, CSN
RF24 radioRX(9, 10);

const uint8_t ASSINATURA = 0xC7;
const uint8_t REDE = 42;
const uint8_t CABECALHO = 5;      // assinatura, rede, origem, destino, seq
const uint8_t MAX_TEXTO = 26;

char linha[30];
uint8_t pos = 0;
bool estourou = false;
uint8_t minhaSeq = 0;
uint8_t ultimaSeq[7] = {0};
unsigned long ultimaChecagem = 0;

// ---------- LCD ----------
// Escreve um trecho numa linha do LCD, completando com espacos
// e trocando caracteres nao imprimiveis (acentos UTF-8 etc.) por '?'
void lcdLinha(uint8_t lin, const char *prefixo, const uint8_t *txt, uint8_t n) {
  lcd.setCursor(0, lin);
  uint8_t col = 0;
  while (prefixo && *prefixo && col < 16) { lcd.write(*prefixo++); col++; }
  for (uint8_t i = 0; i < n && col < 16; i++, col++) {
    uint8_t c = txt[i];
    lcd.write((c >= 32 && c < 127) ? c : '?');
  }
  while (col++ < 16) lcd.write(' ');
}

void lcdMensagem(uint8_t origem, const uint8_t *txt, uint8_t n) {
  char pre[6] = "De X:";
  pre[3] = '0' + origem;
  uint8_t n1 = n > 11 ? 11 : n;            // 5 do prefixo + 11 = 16
  lcdLinha(0, pre, txt, n1);
  lcdLinha(1, nullptr, txt + n1, n - n1);  // resto (ate 16)
}

void lcdStatus(const char *msg) {
  lcdLinha(1, msg, nullptr, 0);
}

// ---------- Radio ----------
uint8_t canalDoID(uint8_t id) {
  return 10 + (id - 1) * 12;
}

void enderecoDoID(uint8_t id, uint8_t *end) {
  const uint8_t base[4] = {0xC3, 0x5E, 0x91, 0x2D};
  end[0] = id;
  memcpy(end + 1, base, 4);
}

uint8_t crc8(const uint8_t *dados, uint8_t n) {
  uint8_t crc = 0xFF;
  while (n--) {
    crc ^= *dados++;
    for (uint8_t i = 0; i < 8; i++)
      crc = (crc & 0x80) ? (crc << 1) ^ 0x07 : crc << 1;
  }
  return crc;
}

void configurar(RF24 &r) {
  r.setAddressWidth(5);
  r.setDataRate(RF24_1MBPS);
  r.setPALevel(RF24_PA_LOW);
  r.setCRCLength(RF24_CRC_16);
  r.setAutoAck(true);
  r.enableDynamicPayloads();
}

bool iniciarRadios() {
  bool okTX = radioTX.begin();
  bool okRX = radioRX.begin();
  if (!okTX || !okRX) {
    Serial.print(F("Falha: TX=")); Serial.print(okTX);
    Serial.print(F(" RX="));       Serial.println(okRX);
    lcd.clear();
    lcd.print(F("Falha radio"));
    lcd.setCursor(0, 1);
    lcd.print(F("TX=")); lcd.print(okTX);
    lcd.print(F(" RX=")); lcd.print(okRX);
    return false;
  }

  configurar(radioTX);
  configurar(radioRX);

  radioTX.setRetries(3 + ID, 15);
  radioTX.stopListening();

  uint8_t meuEndereco[5];
  enderecoDoID(ID, meuEndereco);
  radioRX.setChannel(canalDoID(ID));
  radioRX.openReadingPipe(1, meuEndereco);
  radioRX.flush_rx();
  radioRX.startListening();
  return true;
}

bool radioOK(RF24 &r) {
  return r.isChipConnected() && r.getCRCLength() == RF24_CRC_16
         && r.getDataRate() == RF24_1MBPS;
}

void verificarRadios() {
  if (millis() - ultimaChecagem < 1000) return;
  ultimaChecagem = millis();

  if (!radioOK(radioTX) || !radioOK(radioRX)
      || radioRX.getChannel() != canalDoID(ID)) {
    Serial.println(F("! Radio perdeu a configuracao. Reiniciando..."));
    lcdStatus("Reiniciando...");
    iniciarRadios();
  }
}

void mostrarRejeitado(const uint8_t *p, uint8_t n) {
  Serial.print(F("! Pacote rejeitado:"));
  for (uint8_t i = 0; i < n; i++) {
    Serial.print(' ');
    Serial.print(p[i], HEX);
  }
  Serial.println();
}

void receber() {
  for (uint8_t k = 0; k < 6 && radioRX.available(); k++) {
    uint8_t len = radioRX.getDynamicPayloadSize();
    if (len < 1 || len > 32) return;

    uint8_t p[32];
    radioRX.read(p, len);

    if (len < CABECALHO + 2 || p[0] != ASSINATURA || p[1] != REDE
        || p[2] < 1 || p[2] > 6 || p[2] == ID || p[3] != ID
        || crc8(p, len - 1) != p[len - 1]) {
      mostrarRejeitado(p, len);
      continue;
    }

    if (ultimaSeq[p[2]] == p[4]) continue;   // repetida
    ultimaSeq[p[2]] = p[4];

    uint8_t n = len - CABECALHO - 1;
    Serial.print(F("De ")); Serial.print(p[2]);
    Serial.print(F(": "));
    Serial.write(p + CABECALHO, n);
    Serial.println();

    lcdMensagem(p[2], p + CABECALHO, n);
  }
}

void processarLinha() {
  if (pos < 3 || linha[1] != ':' || linha[0] < '1' || linha[0] > '6'
      || linha[0] - '0' == ID) {
    Serial.println(F("Use destino:mensagem (1 a 6, diferente do seu ID)"));
    return;
  }

  uint8_t destino = linha[0] - '0';
  uint8_t tam = pos - 2;
  if (++minhaSeq == 0) minhaSeq = 1;

  uint8_t p[32];
  p[0] = ASSINATURA;
  p[1] = REDE;
  p[2] = ID;
  p[3] = destino;
  p[4] = minhaSeq;
  memcpy(p + CABECALHO, linha + 2, tam);
  uint8_t total = CABECALHO + tam + 1;
  p[total - 1] = crc8(p, total - 1);

  uint8_t endDestino[5];
  enderecoDoID(destino, endDestino);
  radioTX.setChannel(canalDoID(destino));
  radioTX.openWritingPipe(endDestino);

  char st[17];
  for (uint8_t tentativa = 1; tentativa <= 5; tentativa++) {
    if (radioTX.write(p, total)) {
      Serial.print(F("Entregue, tentativa "));
      Serial.println(tentativa);
      snprintf(st, sizeof(st), "->%u entregue", destino);
      lcdStatus(st);
      return;
    }
    unsigned long inicio = millis();
    unsigned long espera = random(5, 40);
    while (millis() - inicio < espera) receber();
  }
  Serial.println(F("Sem ACK apos 5 tentativas"));
  snprintf(st, sizeof(st), "->%u sem ACK", destino);
  lcdStatus(st);
}

void enviar() {
  while (Serial.available()) {
    char c = Serial.read();
    if (c == '\r') continue;

    if (c == '\n') {
      if (estourou) Serial.println(F("Texto longo demais (max. 26 bytes)"));
      else if (pos > 0) processarLinha();
      pos = 0;
      estourou = false;
      return;
    }

    if (pos < 28) linha[pos++] = c;
    else estourou = true;
  }
}

void setup() {
  Serial.begin(115200);

  lcd.init();
  lcd.backlight();
  lcd.print(F("Iniciando..."));

#if defined(_AVR_ATmega2560_)
  pinMode(53, OUTPUT);
#endif

  pinMode(8, OUTPUT);  digitalWrite(8, HIGH);
  pinMode(10, OUTPUT); digitalWrite(10, HIGH);

  if (!iniciarRadios()) {
    while (true) {}
  }

  randomSeed(micros() + analogRead(A0) + ID);
  minhaSeq = random(1, 256);

  Serial.print(F("Pronto, ID "));
  Serial.println(ID);

  lcd.clear();
  lcd.print(F("Pronto, ID "));
  lcd.print(ID);
  lcd.setCursor(0, 1);
  lcd.print(F("Aguardando..."));
}

void loop() {
  verificarRadios();
  receber();
  enviar();
}