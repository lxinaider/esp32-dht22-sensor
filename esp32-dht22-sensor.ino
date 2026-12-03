#include <DHT.h>
#include <DallasTemperature.h>
#include <LiquidCrystal_I2C.h>
#include <OneWire.h>
#include <SD.h>
#include <SPI.h>
#include <WebServer.h>
#include <WiFi.h>
#include <Wire.h>
#include <math.h>
#include <sys/time.h>
#include <time.h>

// 192.168.4.1
const char *AP_SSID = "ESP32-Logger";
const char *AP_PASS = "12345678";

// --------------------------------------------------
// PINOS
// --------------------------------------------------

#define VENT_PIN 18
#define DHT_PIN 16
#define ONE_WIRE_BUS 14

#define SD_CS 5
#define SD_SCK 25
#define SD_MISO 19
#define SD_MOSI 23

DHT dht(DHT_PIN, DHT22);
OneWire oneWire(ONE_WIRE_BUS);
DallasTemperature ds18b20(&oneWire);
LiquidCrystal_I2C lcd(0x27, 16, 2);
WebServer server(80);

const char *ARQUIVO = "/log.csv";

const unsigned long INTERVALO_LEITURA = 2000; // ciclo de leitura / LCD
const unsigned long TEMPO_CONVERSAO_DS = 800; // DS18B20 12 bits: ~750 ms
const unsigned long INTERVALO_LOG = 60000;
const unsigned long INTERVALO_ESPACO = 600000; // recalcula espaco livre do SD
const uint64_t MARGEM_LIVRE = 4096;

unsigned long tLeitura = 0;
unsigned long tPedidoDS = 0;
unsigned long tLog = 0;
unsigned long tEspaco = 0;

bool dsAguardando = false;

float tempDS = NAN;  // DS18B20
float tempDHT = NAN; // DHT22
float umid = NAN;    // DHT22

float limiteUmidade = 55.0; // DHT22 (umidade)
float limiteTempDHT = 30.0; // DHT22 (temperatura)
float limiteTempDS = 30.0;  // DS18B20 (temperatura)

bool altoUmid = false;
bool altoDHT = false;
bool altoDS = false;

bool sdOk = false;
bool cheia = false;
bool ventLigado = false;
uint64_t livreBytes = 0;

// --------------------------------------------------
// HORA, TEMPERATURA E SD
// --------------------------------------------------

String agora() {
  struct tm t;

  if (getLocalTime(&t, 0)) {
    char b[20];
    strftime(b, sizeof(b), "%Y-%m-%d %H:%M:%S", &t);
    return String(b);
  }

  return "sem-hora-" + String(millis() / 1000);
}

String fmt(float v) { return isnan(v) ? String("") : String(v, 1); }

bool montarSD() {
  SD.end();
  SPI.begin(SD_SCK, SD_MISO, SD_MOSI, SD_CS);

  if (!SD.begin(SD_CS, SPI))
    return false;

  return SD.cardType() != CARD_NONE;
}

// usedBytes() percorre a FAT e pode demorar em cartões grandes,
// por isso o valor fica em cache e não é calculado a cada /dados.
void atualizarEspaco() {
  if (!sdOk)
    return;

  livreBytes = SD.totalBytes() - SD.usedBytes();
  cheia = livreBytes < MARGEM_LIVRE;
}

// --------------------------------------------------
// PAGINA HTML
// --------------------------------------------------

const char CSS[] PROGMEM = R"css(
* {
    box-sizing: border-box;
}

body {
    font-family: system-ui, sans-serif;
    background: #131313;
    color: #ffffff;
    margin: 0;
    padding: 1rem;
}

.wrap {
    max-width: 480px;
    margin: 0 auto;
}

h2 {
    margin-bottom: 1rem;
}

.card {
    background: #252525;
    border: 1px solid #1f1f1f;
    border-radius: .5rem;
    padding: 1rem;
    margin-bottom: 1rem;
}

.big {
    font-size: 2rem;
    font-weight: 600;
}

.btn {
    display: block;
    width: 100%;
    text-align: center;
    padding: .75rem;
    border: 0;
    border-radius: .4rem;
    text-decoration: none;
    color: #fff;
    background: #0d6efd;
    margin-top: .75rem;
    font-size: 1rem;
    cursor: pointer;
}

.btn.red {
    background: #dc3545;
}

.btn.green {
    background: #198754;
}

small {
    color: #dfdfdf;
}

input {
    display: block;
    width: 100%;
    padding: .7rem;
    margin-top: .5rem;
    border: 1px solid #1f1f1f;
    border-radius: .4rem;
    font-size: 1rem;
}

.status {
    margin-bottom: 1rem;
}

.status.error {
    color: #dc3545;
}

.status.ok {
    color: #198754;
}

.alto {
    color: #dc3545;
}
)css";

const char JS[] PROGMEM = R"js(
const $ = id => document.getElementById(id);

const num = (v, casas) => v === null ? '--' : Number(v).toFixed(casas);

async function atualizar() {
    try {
        const resposta = await fetch('/dados', {
            cache: 'no-store'
        });

        if (!resposta.ok) {
            throw new Error('Falha ao consultar o ESP32');
        }

        const d = await resposta.json();

        $('tds').textContent = num(d.tds, 1);
        $('tdht').textContent = num(d.tdht, 1);
        $('h').textContent = num(d.h, 1);

        // Valor fica vermelho quando passa do limite
        $('bigDS').classList.toggle('alto', d.altoDS === true);
        $('bigDHT').classList.toggle('alto', d.altoDHT === true);
        $('bigUmid').classList.toggle('alto', d.altoUmid === true);

        if (!d.sd) {
            $('livre').textContent = 'SD indisponível!';
        } else {
            $('livre').textContent =
                d.livre + (d.cheia ? ' MB (cartão cheio!)' : ' MB');
        }

        // Mantem os limites sincronizados entre navegadores.
        // Nao sobrescreve um campo enquanto estiver sendo editado.
        const campos = [
            ['limiteUmid', d.limiteUmid, 'exibeLimiteUmid'],
            ['limiteTempDS', d.limiteTempDS, 'exibeLimiteTempDS'],
            ['limiteTempDHT', d.limiteTempDHT, 'exibeLimiteTempDHT']
        ];

        for (const [id, valor, exibe] of campos) {
            $(exibe).textContent = Number(valor).toFixed(1);

            if (document.activeElement.id !== id) {
                $(id).value = valor;
            }
        }

        if (d.ventLigado === true) {
            $('vent').textContent = 'LIGADO';
            $('vent').style.color = '#198754';
        } else {
            $('vent').textContent = 'DESLIGADO';
            $('vent').style.color = '#dc3545';
        }

        $('st').textContent = 'Conectado ao ESP32';
        $('st').className = 'status ok';

    } catch (erro) {
        $('st').textContent =
            'Sem conexão com o ESP32...';

        $('st').className = 'status error';
    }
}

setInterval(atualizar, 2000);
atualizar();

// Ajusta a hora do ESP32 uma vez por sessao do navegador.
// Necessario para manter os registros com data e hora.
if (!sessionStorage.hora) {
    fetch(
        '/hora?t=' +
        Math.floor(
            Date.now() / 1000 -
            new Date().getTimezoneOffset() * 60
        )
    ).then(() => {
        sessionStorage.hora = '1';
    }).catch(() => {});
}
)js";

const char HTML[] PROGMEM = R"html(
<!DOCTYPE html>
<html lang="pt-BR">
<head>
    <meta charset="UTF-8">
    <meta name="viewport" content="width=device-width, initial-scale=1">
    <meta name="theme-color" content="#131313">
    <title>Logger ESP32</title>

    <style>
        %CSS%
    </style>
</head>

<body>
    <main class="wrap">

        <div id="st" class="status" aria-live="polite"></div>

        <section class="card">
            <small>DS18B20 &mdash; temperatura</small>
            <div class="big" id="bigDS">
                <span id="tds">--</span> &deg;C
            </div>
            <small>
                Limite: <span id="exibeLimiteTempDS">--</span> °C
            </small>

            <form action="/limite/temp-ds" method="POST">
                <label for="limiteTempDS">
                    Limite para ligar o ventilador (°C)
                </label>

                <input
                    type="number"
                    name="valor"
                    id="limiteTempDS"
                    min="-55"
                    max="125"
                    step="0.1"
                    required
                >

                <button class="btn" type="submit">
                    Salvar limite do DS18B20
                </button>
            </form>
        </section>

        <section class="card">
            <small>DHT22 &mdash; temperatura</small>
            <div class="big" id="bigDHT">
                <span id="tdht">--</span> &deg;C
            </div>
            <small>
                Limite: <span id="exibeLimiteTempDHT">--</span> °C
            </small>

            <form action="/limite/temp-dht" method="POST">
                <label for="limiteTempDHT">
                    Limite para ligar o ventilador (°C)
                </label>

                <input
                    type="number"
                    name="valor"
                    id="limiteTempDHT"
                    min="-40"
                    max="80"
                    step="0.1"
                    required
                >

                <button class="btn" type="submit">
                    Salvar limite de temperatura do DHT22
                </button>
            </form>
        </section>

        <section class="card">
            <small>DHT22 &mdash; umidade</small>
            <div class="big" id="bigUmid">
                <span id="h">--</span> %
            </div>
            <small>
                Limite: <span id="exibeLimiteUmid">--</span> %
            </small>

            <form action="/limite/umid" method="POST">
                <label for="limiteUmid">
                    Limite para ligar o ventilador (%)
                </label>

                <input
                    type="number"
                    name="valor"
                    id="limiteUmid"
                    min="0"
                    max="100"
                    step="0.1"
                    required
                >

                <button class="btn" type="submit">
                    Salvar limite de umidade
                </button>
            </form>
        </section>

        <section class="card">
            <small>
                Espaço livre no SD: <span id="livre">--</span>
                <br>
                Ventilador:
                <strong id="vent">--</strong>
            </small>
        </section>

        <a class="btn" href="/log.csv">Baixar log.csv</a>

        <a
            class="btn red"
            href="/apagar"
            onclick="return confirm('Apagar todo o log?')"
        >Apagar log</a>

    </main>

    <script>
        %JS%
    </script>

</body>
</html>
)html";

// --------------------------------------------------
// PAGINA INICIAL
// --------------------------------------------------

void paginaInicial() {
  String pagina = FPSTR(HTML);
  pagina.replace("%CSS%", FPSTR(CSS));
  pagina.replace("%JS%", FPSTR(JS));

  server.sendHeader("Cache-Control", "no-store");
  server.send(200, "text/html; charset=utf-8", pagina);
}

// --------------------------------------------------
// DADOS ENVIADOS
// --------------------------------------------------

void dados() {
  String j = "{\"tds\":";
  j += isnan(tempDS) ? String("null") : String(tempDS, 1);

  j += ",\"tdht\":";
  j += isnan(tempDHT) ? String("null") : String(tempDHT, 1);

  j += ",\"h\":";
  j += isnan(umid) ? String("null") : String(umid, 1);

  j += ",\"hora\":\"" + agora() + "\"";
  j += ",\"sd\":" + String(sdOk ? "true" : "false");
  j +=
      ",\"livre\":" + String((unsigned long)(livreBytes / (1024ULL * 1024ULL)));
  j += ",\"cheia\":" + String(cheia ? "true" : "false");

  j += ",\"limiteUmid\":" + String(limiteUmidade, 1);
  j += ",\"limiteTempDS\":" + String(limiteTempDS, 1);
  j += ",\"limiteTempDHT\":" + String(limiteTempDHT, 1);

  j += ",\"altoUmid\":" + String(altoUmid ? "true" : "false");
  j += ",\"altoDS\":" + String(altoDS ? "true" : "false");
  j += ",\"altoDHT\":" + String(altoDHT ? "true" : "false");

  j += ",\"ventLigado\":";
  j += ventLigado ? "true" : "false";

  j += "}";

  server.sendHeader("Cache-Control", "no-store");
  server.send(200, "application/json", j);
}

// --------------------------------------------------
// AJUSTE DA HORA
// --------------------------------------------------

void acertarHora() {
  if (!server.hasArg("t")) {
    server.send(400, "text/plain", "Falta parametro t");
    return;
  }

  struct timeval tv;
  tv.tv_sec = server.arg("t").toInt();
  tv.tv_usec = 0;

  settimeofday(&tv, nullptr);

  server.send(200, "text/plain", "ok");
}

// --------------------------------------------------
// SALVAR LIMITES
// --------------------------------------------------

void salvarLimite(float &alvo, float minimo, float maximo, const char *erro) {
  if (!server.hasArg("valor") || server.arg("valor").length() == 0) {
    server.send(400, "text/plain", "Valor ausente");
    return;
  }

  String valor = server.arg("valor");
  char *fim = nullptr;
  float novo = strtof(valor.c_str(), &fim);

  if (fim == valor.c_str() || *fim != '\0' || !isfinite(novo) ||
      novo < minimo || novo > maximo) {
    server.send(400, "text/plain", erro);
    return;
  }

  alvo = novo;

  server.sendHeader("Location", "/");
  server.send(303, "text/plain", "Limite atualizado");
}

// --------------------------------------------------
// BAIXAR CSV
// --------------------------------------------------

void baixarLog() {
  if (!sdOk) {
    server.send(503, "text/plain", "Cartao SD indisponivel.");
    return;
  }

  File f = SD.open(ARQUIVO, FILE_READ);

  if (!f) {
    server.send(404, "text/plain", "Sem log ainda.");
    return;
  }

  server.sendHeader("Content-Disposition", "attachment; filename=log.csv");

  server.streamFile(f, "text/csv");
  f.close();
}

// --------------------------------------------------
// APAGAR CSV
// --------------------------------------------------

void apagarLog() {
  if (sdOk) {
    SD.remove(ARQUIVO);
    atualizarEspaco();
  }

  server.sendHeader("Location", "/");
  server.send(303);
}

// --------------------------------------------------
// GRAVAR REGISTRO
// --------------------------------------------------

void gravarRegistro() {
  // Grava se pelo menos um dos sensores tiver leitura válida.
  if (isnan(tempDS) && isnan(tempDHT) && isnan(umid))
    return;

  // Cartão removido ou com falha, tenta montar de novo.
  if (!sdOk) {
    sdOk = montarSD();

    if (!sdOk)
      return;

    atualizarEspaco();
  }

  if (cheia)
    return;

  bool novo = !SD.exists(ARQUIVO);

  File f = SD.open(ARQUIVO, FILE_APPEND);

  if (!f) {
    sdOk = false; // tenta remontar no próximo ciclo
    return;
  }

  if (novo)
    f.println(
        "data_hora,temperatura_ds18b20_c,temperatura_dht22_c,umidade_pct");

  f.printf("%s,%s,%s,%s\n", agora().c_str(), fmt(tempDS).c_str(),
           fmt(tempDHT).c_str(), fmt(umid).c_str());
  f.close();
}

// --------------------------------------------------
// LCD
// --------------------------------------------------

void atualizarLcd() {
  char l0[17];
  char l1[17];
  char ds[8];
  char dh[8];
  char tmp[24];

  if (isnan(tempDS)) {
    snprintf(ds, sizeof(ds), "--.-");
  } else {
    snprintf(ds, sizeof(ds), "%.1f", tempDS);
  }

  if (isnan(tempDHT)) {
    snprintf(dh, sizeof(dh), "--.-");
  } else {
    snprintf(dh, sizeof(dh), "%.1f", tempDHT);
  }

  // Ex.: "DS:25.3 DHT:25.1"
  snprintf(tmp, sizeof(tmp), "DS:%s DHT:%s", ds, dh);
  snprintf(l0, sizeof(l0), "%-16s", tmp);

  if (!sdOk) {
    snprintf(l1, sizeof(l1), "Erro no SD!     ");
  } else if (cheia) {
    snprintf(l1, sizeof(l1), "SD cheio!       ");
  } else if (isnan(umid)) {
    snprintf(l1, sizeof(l1), "Umid: --.- %%    ");
  } else {
    snprintf(l1, sizeof(l1), "Umid: %5.1f %%   ", umid);
  }

  lcd.setCursor(0, 0);
  lcd.print(l0);

  lcd.setCursor(0, 1);
  lcd.print(l1);
}

// --------------------------------------------------
// LEITURA DOS SENSORES E CONTROLE DO VENTILADOR
// --------------------------------------------------

// DHT22: umidade e temperatura reserva.
// Também dispara a conversão do DS18B20 sem bloquear o loop.
void iniciarLeitura() {
  float t = dht.readTemperature();
  float h = dht.readHumidity();

  if (!isnan(t)) {
    tempDHT = t;
  }

  if (!isnan(h)) {
    umid = h;
  }

  ds18b20.requestTemperatures();
  tPedidoDS = millis();
  dsAguardando = true;
}

void finalizarLeitura() {
  float t = ds18b20.getTempCByIndex(0);

  // -127 = sensor desconectado; 85.0 = leitura inválida
  if (t == DEVICE_DISCONNECTED_C || t == 85.0) {
    tempDS = NAN;
  } else {
    tempDS = t;
  }

  // Cada sensor tem seu proprio limite.
  // Qualquer um deles liga o ventilador.
  altoDS = !isnan(tempDS) && tempDS >= limiteTempDS;
  altoDHT = !isnan(tempDHT) && tempDHT >= limiteTempDHT;
  altoUmid = !isnan(umid) && umid >= limiteUmidade;

  ventLigado = altoDS || altoDHT || altoUmid;

  digitalWrite(VENT_PIN, ventLigado ? HIGH : LOW);

  atualizarLcd();
}

// --------------------------------------------------
// SETUP
// --------------------------------------------------

void setup() {
  Serial.begin(115200);

  pinMode(VENT_PIN, OUTPUT);
  digitalWrite(VENT_PIN, LOW);

  Wire.begin(21, 22);

  lcd.init();
  lcd.backlight();
  lcd.print("Iniciando...");

  dht.begin();

  ds18b20.begin();
  ds18b20.setResolution(12);
  ds18b20.setWaitForConversion(false); // leitura nao bloqueante

  Serial.print("DS18B20 encontrados: ");
  Serial.println(ds18b20.getDeviceCount());

  // Se o SD falhar, o sistema continua funcionando (sem gravar)
  // e tenta montar o cartao de novo a cada registro.
  sdOk = montarSD();

  if (sdOk) {
    atualizarEspaco();
    Serial.println("Cartao SD inicializado.");
  } else {
    Serial.println("Falha ao inicializar o SD.");
    lcd.clear();
    lcd.print("Erro no SD!");
    delay(2000);
  }

  WiFi.mode(WIFI_AP);
  WiFi.softAP(AP_SSID, AP_PASS);

  Serial.print("Rede: ");
  Serial.println(AP_SSID);

  Serial.print("Acesse: http://");
  Serial.println(WiFi.softAPIP());

  lcd.clear();
  lcd.print(AP_SSID);
  lcd.setCursor(0, 1);
  lcd.print(WiFi.softAPIP());

  delay(3000);

  server.on("/", HTTP_GET, paginaInicial);
  server.on("/dados", HTTP_GET, dados);
  server.on("/hora", HTTP_GET, acertarHora);
  server.on("/log.csv", HTTP_GET, baixarLog);
  server.on("/apagar", HTTP_GET, apagarLog);

  server.on("/limite/umid", HTTP_POST, []() {
    salvarLimite(limiteUmidade, 0, 100, "Umidade deve estar entre 0 e 100");
  });

  server.on("/limite/temp-ds", HTTP_POST, []() {
    salvarLimite(limiteTempDS, -55, 125,
                 "Temperatura do DS18B20 deve estar entre -55 e 125");
  });

  server.on("/limite/temp-dht", HTTP_POST, []() {
    salvarLimite(limiteTempDHT, -40, 80,
                 "Temperatura do DHT22 deve estar entre -40 e 80");
  });

  server.begin();

  Serial.println("Servidor iniciado.");
}

// --------------------------------------------------
// LOOP
// --------------------------------------------------

void loop() {
  server.handleClient();

  if (!dsAguardando && millis() - tLeitura >= INTERVALO_LEITURA) {
    tLeitura = millis();
    iniciarLeitura();
  }

  if (dsAguardando && millis() - tPedidoDS >= TEMPO_CONVERSAO_DS) {
    dsAguardando = false;
    finalizarLeitura();
  }

  if (millis() - tLog >= INTERVALO_LOG) {
    tLog = millis();
    gravarRegistro();
  }

  if (millis() - tEspaco >= INTERVALO_ESPACO) {
    tEspaco = millis();
    atualizarEspaco();
  }
}