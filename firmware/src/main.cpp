#include <Arduino.h>
#include <WiFi.h>
#include <HTTPClient.h>
#include <WiFiManager.h>
#include <Preferences.h>
#include <ESPAsyncWebServer.h>
#include <AsyncTCP.h>
#include <ArduinoJson.h>
#include <time.h>
#include <cstring>
#include <esp_system.h>
#include "mbedtls/md.h"

// ---- Hardware mappings ----
static constexpr uint8_t ACID_RELAY_PIN = 26;
static constexpr uint8_t BASE_RELAY_PIN = 27;

// ---- Timing configuration ----
static constexpr unsigned long SENSOR_SAMPLE_INTERVAL_MS = 5000;      // 5 seconds for mocked realtime
static constexpr unsigned long AGGREGATION_WINDOW_MS = 15UL * 60UL * 1000UL; // 15 minutes
static constexpr unsigned long RELAY_ACTIVATION_MS = 5000;            // 5 seconds pulse for each correction

// ---- WiFi / Web configuration ----
static constexpr uint16_t WEB_SERVER_PORT = 80;
static constexpr char CONFIG_NAMESPACE[] = "hidroponia";
static constexpr char WIFI_AP_NAME[] = "HidroponiaSetup";

struct SensorReading {
  float airTemperature = 0.f;
  float tds = 0.f;
  float ph = 0.f;
  float waterTemperature = 0.f;
  float luminosity = 0.f;
  time_t timestamp = 0;
};

struct AggregatedMetrics {
  double airTemperatureSum = 0.0;
  double tdsSum = 0.0;
  double phSum = 0.0;
  double waterTemperatureSum = 0.0;
  double luminositySum = 0.0;
  uint32_t samples = 0;

  void reset() {
    airTemperatureSum = 0.0;
    tdsSum = 0.0;
    phSum = 0.0;
    waterTemperatureSum = 0.0;
    luminositySum = 0.0;
    samples = 0;
  }
};

struct AppConfig {
  char username[32];
  char passwordHash[65];
  float phLower = 5.5f;
  float phUpper = 6.5f;
  char cloudEndpoint[256];
};

Preferences preferences;
AppConfig config;
WiFiManager wifiManager;
AsyncWebServer server(WEB_SERVER_PORT);
SensorReading latestReading;
AggregatedMetrics aggregates;

unsigned long lastSensorSample = 0;
unsigned long lastAggregationFlush = 0;
unsigned long acidRelayUntil = 0;
unsigned long baseRelayUntil = 0;
String activeSessionToken;

// Forward declarations
void ensureWiFi();
void startConfigPortal();
void startWebServer();
SensorReading readSensors();
void handleRelayControl(const SensorReading &reading);
void attemptCloudSync();
String sha256(const String &input);
String generateSessionToken();
bool saveConfig();
bool loadConfig();
bool isAuthenticated(AsyncWebServerRequest *request);
String isoTimestamp(time_t value);
void configureTime();

const char DASHBOARD_PAGE[] PROGMEM = R"rawliteral(
<!DOCTYPE html>
<html lang=\"pt-BR\">
<head>
  <meta charset=\"utf-8\" />
  <meta name=\"viewport\" content=\"width=device-width, initial-scale=1\" />
  <title>Hidroponia - Monitoramento</title>
  <style>
    :root { font-family: 'Segoe UI', Tahoma, sans-serif; background: #0f172a; color: #e2e8f0; }
    body { margin: 0; padding: 0; display: flex; min-height: 100vh; align-items: center; justify-content: center; }
    .card { background: rgba(15, 23, 42, 0.9); border-radius: 18px; padding: 1.5rem; box-shadow: 0 20px 40px rgba(15, 23, 42, 0.45); width: min(960px, 92vw); }
    h1 { text-align: center; margin-bottom: 1rem; }
    .grid { display: grid; gap: 1rem; grid-template-columns: repeat(auto-fit, minmax(160px, 1fr)); margin-top: 1.5rem; }
    .metric { background: rgba(30, 41, 59, 0.92); padding: 1rem; border-radius: 14px; text-align: center; }
    .metric span { display: block; font-size: 2rem; font-weight: 700; margin-top: 0.5rem; }
    button { background: #38bdf8; color: #0f172a; border: none; padding: 0.8rem 1.2rem; border-radius: 12px; font-weight: 600; cursor: pointer; width: 100%; margin-top: 1rem; }
    button.secondary { background: transparent; border: 2px solid #38bdf8; color: #38bdf8; }
    form { display: grid; gap: 0.75rem; }
    input { padding: 0.75rem; border-radius: 10px; border: 1px solid rgba(148, 163, 184, 0.3); background: rgba(15, 23, 42, 0.6); color: #e2e8f0; }
    label { font-size: 0.95rem; }
    #login-card { max-width: 420px; }
    #dashboard-card { display: none; }
    .row { display: grid; grid-template-columns: 1fr 1fr; gap: 0.75rem; }
    @media (max-width: 640px) { .row { grid-template-columns: 1fr; } }
    .status-ok { color: #4ade80; }
    .status-alert { color: #f97316; }
    .status-danger { color: #f87171; }
  </style>
</head>
<body>
  <div class=\"card\" id=\"login-card\">
    <h1>Entrar</h1>
    <form id=\"login-form\">
      <div>
        <label for=\"username\">Usuário</label>
        <input id=\"username\" name=\"username\" required />
      </div>
      <div>
        <label for=\"password\">Senha</label>
        <input id=\"password\" name=\"password\" type=\"password\" required />
      </div>
      <button type=\"submit\">Acessar painel</button>
      <p id=\"login-error\" style=\"display:none;color:#f87171;\">Usuário ou senha inválidos.</p>
    </form>
  </div>

  <div class=\"card\" id=\"dashboard-card\">
    <h1>Hidroponia - Monitoramento em tempo real</h1>
    <div class=\"grid\">
      <div class=\"metric\"><strong>Temperatura do ar</strong><span id=\"airTemperature\">--</span></div>
      <div class=\"metric\"><strong>Qualidade da água (TDS)</strong><span id=\"tds\">--</span></div>
      <div class=\"metric\"><strong>pH atual</strong><span id=\"ph\">--</span></div>
      <div class=\"metric\"><strong>Temperatura da água</strong><span id=\"waterTemperature\">--</span></div>
      <div class=\"metric\"><strong>Luminosidade</strong><span id=\"luminosity\">--</span></div>
      <div class=\"metric\"><strong>Última atualização</strong><span id=\"timestamp\">--</span></div>
    </div>

    <h2>Faixa alvo do pH</h2>
    <form id=\"ph-form\">
      <div class=\"row\">
        <div>
          <label for=\"phMin\">pH mínimo</label>
          <input id=\"phMin\" name=\"phMin\" type=\"number\" step=\"0.1\" min=\"0\" max=\"14\" required />
        </div>
        <div>
          <label for=\"phMax\">pH máximo</label>
          <input id=\"phMax\" name=\"phMax\" type=\"number\" step=\"0.1\" min=\"0\" max=\"14\" required />
        </div>
      </div>
      <button type=\"submit\">Atualizar faixa de pH</button>
    </form>

    <button class=\"secondary\" id=\"wifi-button\">Reconfigurar Wi-Fi</button>
    <button class=\"secondary\" id=\"logout-button\">Sair</button>
    <p id=\"status\"></p>
  </div>

  <script>
    const loginCard = document.getElementById('login-card');
    const dashboardCard = document.getElementById('dashboard-card');
    const loginForm = document.getElementById('login-form');
    const phForm = document.getElementById('ph-form');
    const statusLabel = document.getElementById('status');

    function showLogin() {
      dashboardCard.style.display = 'none';
      loginCard.style.display = 'block';
    }

    function showDashboard() {
      loginCard.style.display = 'none';
      dashboardCard.style.display = 'block';
    }

    async function fetchRealtime() {
      const response = await fetch('/api/realtime');
      if (response.status === 401) {
        showLogin();
        return;
      }
      const payload = await response.json();
      document.getElementById('airTemperature').innerText = payload.airTemperature.toFixed(1) + ' °C';
      document.getElementById('tds').innerText = payload.tds.toFixed(0) + ' ppm';
      document.getElementById('ph').innerText = payload.ph.toFixed(2);
      document.getElementById('waterTemperature').innerText = payload.waterTemperature.toFixed(1) + ' °C';
      document.getElementById('luminosity').innerText = payload.luminosity.toFixed(0) + ' lx';
      document.getElementById('timestamp').innerText = payload.timestamp;
      showDashboard();
    }

    async function fetchConfig() {
      const response = await fetch('/api/config');
      if (response.ok) {
        const cfg = await response.json();
        document.getElementById('phMin').value = cfg.phLower;
        document.getElementById('phMax').value = cfg.phUpper;
      }
    }

    loginForm.addEventListener('submit', async (event) => {
      event.preventDefault();
      const formData = new FormData(loginForm);
      const response = await fetch('/login', {
        method: 'POST',
        body: new URLSearchParams(formData),
        headers: { 'Content-Type': 'application/x-www-form-urlencoded' }
      });
      if (response.ok) {
        document.getElementById('login-error').style.display = 'none';
        loginForm.reset();
        await fetchConfig();
        await fetchRealtime();
      } else {
        document.getElementById('login-error').style.display = 'block';
      }
    });

    phForm.addEventListener('submit', async (event) => {
      event.preventDefault();
      const body = {
        phLower: parseFloat(document.getElementById('phMin').value),
        phUpper: parseFloat(document.getElementById('phMax').value)
      };
      const response = await fetch('/api/config/ph-target', {
        method: 'POST',
        headers: { 'Content-Type': 'application/json' },
        body: JSON.stringify(body)
      });
      statusLabel.textContent = response.ok ? 'Faixa de pH atualizada.' : 'Não foi possível atualizar a faixa de pH.';
      statusLabel.className = response.ok ? 'status-ok' : 'status-alert';
      setTimeout(() => statusLabel.textContent = '', 4000);
    });

    document.getElementById('logout-button').addEventListener('click', async () => {
      await fetch('/logout', { method: 'POST' });
      showLogin();
    });

    document.getElementById('wifi-button').addEventListener('click', async () => {
      const response = await fetch('/api/wifi/reconfigure', { method: 'POST' });
      statusLabel.textContent = response.ok ? 'Portal de configuração iniciado. Conecte-se ao Wi-Fi HidroponiaSetup.' : 'Não foi possível iniciar a configuração.';
      statusLabel.className = response.ok ? 'status-alert' : 'status-danger';
      setTimeout(() => statusLabel.textContent = '', 6000);
    });

    setInterval(() => fetchRealtime(), 5000);
    fetchRealtime();
    fetchConfig();
  </script>
</body>
</html>
)rawliteral";

String sha256(const String &input) {
  mbedtls_md_context_t ctx;
  mbedtls_md_init(&ctx);
  const mbedtls_md_info_t *info = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
  if (info == nullptr) {
    return String();
  }
  mbedtls_md_setup(&ctx, info, 0);
  mbedtls_md_starts(&ctx);
  mbedtls_md_update(&ctx, reinterpret_cast<const unsigned char *>(input.c_str()), input.length());
  unsigned char hash[32];
  mbedtls_md_finish(&ctx, hash);
  mbedtls_md_free(&ctx);

  char hexOutput[65];
  for (int i = 0; i < 32; ++i) {
    sprintf(&hexOutput[i * 2], "%02x", hash[i]);
  }
  hexOutput[64] = '\0';
  return String(hexOutput);
}

String generateSessionToken() {
  uint32_t part1 = esp_random();
  uint32_t part2 = esp_random();
  char buffer[33];
  snprintf(buffer, sizeof(buffer), "%08lx%08lx%08lx%08lx", (unsigned long)esp_random(), (unsigned long)part1, (unsigned long)esp_random(), (unsigned long)part2);
  return String(buffer);
}

bool saveConfig() {
  preferences.begin(CONFIG_NAMESPACE, false);
  bool success = true;
  success &= preferences.putString("username", config.username) > 0;
  success &= preferences.putString("pwdHash", config.passwordHash) > 0;
  success &= preferences.putFloat("phLow", config.phLower) > 0;
  success &= preferences.putFloat("phHigh", config.phUpper) > 0;
  success &= preferences.putString("cloud", config.cloudEndpoint) >= 0;
  preferences.end();
  return success;
}

bool loadConfig() {
  preferences.begin(CONFIG_NAMESPACE, true);
  String storedUser = preferences.getString("username", "");
  String storedHash = preferences.getString("pwdHash", "");
  config.phLower = preferences.getFloat("phLow", 5.5f);
  config.phUpper = preferences.getFloat("phHigh", 6.5f);
  String storedCloud = preferences.getString("cloud", "");
  preferences.end();

  storedUser.toCharArray(config.username, sizeof(config.username));
  storedHash.toCharArray(config.passwordHash, sizeof(config.passwordHash));
  storedCloud.toCharArray(config.cloudEndpoint, sizeof(config.cloudEndpoint));

  return storedUser.length() > 0 && storedHash.length() > 0;
}

void startConfigPortal() {
  Serial.println("Iniciando portal de configuração Wi-Fi...");

  wifiManager.setClass("invert");
  wifiManager.setShowStaticFields(false);
  wifiManager.setBreakAfterConfig(true);

  // Prepare buffers for parameters
  static char usernameBuffer[32];
  static char phLowBuffer[10];
  static char phHighBuffer[10];
  static char cloudBuffer[256];
  strlcpy(usernameBuffer, config.username, sizeof(usernameBuffer));
  dtostrf(config.phLower, 4, 2, phLowBuffer);
  dtostrf(config.phUpper, 4, 2, phHighBuffer);
  strlcpy(cloudBuffer, config.cloudEndpoint, sizeof(cloudBuffer));

  WiFiManagerParameter usernameParam("username", "Usuário do painel", usernameBuffer, sizeof(usernameBuffer));
  WiFiManagerParameter passwordParam("password", "Senha do painel", "", 64, "type='password'");
  WiFiManagerParameter phLowParam("phLower", "pH mínimo", phLowBuffer, sizeof(phLowBuffer));
  WiFiManagerParameter phHighParam("phUpper", "pH máximo", phHighBuffer, sizeof(phHighBuffer));
  WiFiManagerParameter cloudParam("cloud", "Endpoint de armazenamento (Apps Script/HTTP)", cloudBuffer, sizeof(cloudBuffer));

  wifiManager.addParameter(&usernameParam);
  wifiManager.addParameter(&passwordParam);
  wifiManager.addParameter(&phLowParam);
  wifiManager.addParameter(&phHighParam);
  wifiManager.addParameter(&cloudParam);

  wifiManager.setConfigPortalBlocking(true);
  if (!wifiManager.startConfigPortal(WIFI_AP_NAME)) {
    Serial.println("Portal de configuração encerrado sem sucesso ou tempo esgotado.");
  }

  strlcpy(config.username, usernameParam.getValue(), sizeof(config.username));
  if (strlen(passwordParam.getValue()) > 0) {
    String hashed = sha256(String(passwordParam.getValue()));
    hashed.toCharArray(config.passwordHash, sizeof(config.passwordHash));
  }
  config.phLower = atof(phLowParam.getValue());
  config.phUpper = atof(phHighParam.getValue());
  strlcpy(config.cloudEndpoint, cloudParam.getValue(), sizeof(config.cloudEndpoint));

  saveConfig();
}

void ensureWiFi() {
  if (WiFi.status() == WL_CONNECTED) {
    return;
  }
  Serial.println("Conexão Wi-Fi perdida. Tentando reconectar...");
  WiFi.reconnect();
  unsigned long startAttempt = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - startAttempt < 10000) {
    delay(250);
  }
  if (WiFi.status() != WL_CONNECTED) {
    Serial.println("Falha ao reconectar automaticamente. Abrindo portal.");
    startConfigPortal();
  } else {
    Serial.println("Reconectado ao Wi-Fi.");
  }
}

void configureTime() {
  configTime(0, 0, "pool.ntp.org", "time.google.com");
  struct tm timeinfo;
  int retries = 0;
  while (!getLocalTime(&timeinfo) && retries < 10) {
    Serial.println("Sincronizando horário via NTP...");
    delay(500);
    retries++;
  }
}

String isoTimestamp(time_t value) {
  struct tm timeinfo;
  gmtime_r(&value, &timeinfo);
  char buffer[25];
  strftime(buffer, sizeof(buffer), "%Y-%m-%dT%H:%M:%SZ", &timeinfo);
  return String(buffer);
}

SensorReading readSensors() {
  SensorReading reading;
  reading.timestamp = time(nullptr);

  // Mocked sensor values using pseudo-random noise
  reading.airTemperature = 22.0f + static_cast<float>(esp_random() % 400) / 10.0f;   // 22.0 - 61.9
  reading.tds = 500.0f + static_cast<float>(esp_random() % 400) ;                   // 500 - 899 ppm
  reading.ph = 5.0f + static_cast<float>(esp_random() % 60) / 10.0f;                 // 5.0 - 10.9
  reading.waterTemperature = 18.0f + static_cast<float>(esp_random() % 250) / 10.0f; // 18.0 - 42.4
  reading.luminosity = 10000.0f + static_cast<float>(esp_random() % 5000);           // 10000 - 14999 lux

  return reading;
}

void handleRelayControl(const SensorReading &reading) {
  unsigned long now = millis();
  if (acidRelayUntil > 0 && now > acidRelayUntil) {
    digitalWrite(ACID_RELAY_PIN, LOW);
    acidRelayUntil = 0;
  }
  if (baseRelayUntil > 0 && now > baseRelayUntil) {
    digitalWrite(BASE_RELAY_PIN, LOW);
    baseRelayUntil = 0;
  }

  if (reading.ph > config.phUpper && acidRelayUntil == 0) {
    Serial.println("pH acima do limite. Ativando bomba ácida.");
    digitalWrite(ACID_RELAY_PIN, HIGH);
    acidRelayUntil = now + RELAY_ACTIVATION_MS;
  } else if (reading.ph < config.phLower && baseRelayUntil == 0) {
    Serial.println("pH abaixo do limite. Ativando bomba básica.");
    digitalWrite(BASE_RELAY_PIN, HIGH);
    baseRelayUntil = now + RELAY_ACTIVATION_MS;
  }
}

void accumulateReading(const SensorReading &reading) {
  aggregates.airTemperatureSum += reading.airTemperature;
  aggregates.tdsSum += reading.tds;
  aggregates.phSum += reading.ph;
  aggregates.waterTemperatureSum += reading.waterTemperature;
  aggregates.luminositySum += reading.luminosity;
  aggregates.samples++;
}

bool sendAverageToCloud(const SensorReading &avg) {
  if (strlen(config.cloudEndpoint) == 0) {
    Serial.println("Nenhum endpoint configurado para envio à nuvem.");
    return false;
  }

  WiFiClient client;
  HTTPClient http;
  Serial.println("Enviando média de 15 minutos para a nuvem...");
  if (!http.begin(client, config.cloudEndpoint)) {
    Serial.println("Não foi possível iniciar a requisição HTTP.");
    return false;
  }

  http.addHeader("Content-Type", "application/json");

  DynamicJsonDocument doc(512);
  doc["timestamp"] = isoTimestamp(avg.timestamp);
  doc["airTemperature"] = avg.airTemperature;
  doc["tds"] = avg.tds;
  doc["ph"] = avg.ph;
  doc["waterTemperature"] = avg.waterTemperature;
  doc["luminosity"] = avg.luminosity;

  String payload;
  serializeJson(doc, payload);

  int statusCode = http.POST(payload);
  http.end();

  if (statusCode > 0) {
    Serial.printf("Resposta do servidor: %d\n", statusCode);
  } else {
    Serial.printf("Erro ao enviar dados: %s\n", http.errorToString(statusCode).c_str());
  }
  return statusCode > 0 && statusCode < 400;
}

void attemptCloudSync() {
  if (aggregates.samples == 0) {
    return;
  }
  SensorReading avg;
  avg.airTemperature = aggregates.airTemperatureSum / aggregates.samples;
  avg.tds = aggregates.tdsSum / aggregates.samples;
  avg.ph = aggregates.phSum / aggregates.samples;
  avg.waterTemperature = aggregates.waterTemperatureSum / aggregates.samples;
  avg.luminosity = aggregates.luminositySum / aggregates.samples;
  avg.timestamp = time(nullptr);

  if (sendAverageToCloud(avg)) {
    aggregates.reset();
  }
}

bool isAuthenticated(AsyncWebServerRequest *request) {
  if (!request->hasHeader("Cookie")) {
    return false;
  }
  AsyncWebHeader *cookie = request->getHeader("Cookie");
  String cookieValue = cookie->value();
  int index = cookieValue.indexOf("SESSION=");
  if (index == -1) {
    return false;
  }
  String token = cookieValue.substring(index + 8);
  int semicolon = token.indexOf(';');
  if (semicolon != -1) {
    token = token.substring(0, semicolon);
  }
  token.trim();
  return token == activeSessionToken && token.length() > 0;
}

void setup() {
  Serial.begin(115200);
  delay(1000);
  Serial.println("Inicializando sistema de monitoramento de hidroponia...");

  pinMode(ACID_RELAY_PIN, OUTPUT);
  pinMode(BASE_RELAY_PIN, OUTPUT);
  digitalWrite(ACID_RELAY_PIN, LOW);
  digitalWrite(BASE_RELAY_PIN, LOW);

  bool hasStoredConfig = loadConfig();
  if (!hasStoredConfig) {
    Serial.println("Nenhuma configuração encontrada. Abrindo portal inicial...");
    startConfigPortal();
  } else {
    wifiManager.autoConnect(WIFI_AP_NAME);
  }

  if (WiFi.status() != WL_CONNECTED) {
    Serial.println("Sem Wi-Fi configurado. Abrindo portal...");
    startConfigPortal();
  }

  configureTime();
  startWebServer();

  lastSensorSample = millis();
  lastAggregationFlush = millis();
}

void loop() {
  ensureWiFi();

  unsigned long now = millis();
  if (now - lastSensorSample >= SENSOR_SAMPLE_INTERVAL_MS) {
    lastSensorSample = now;
    latestReading = readSensors();
    handleRelayControl(latestReading);
    accumulateReading(latestReading);
  }

  if (now - lastAggregationFlush >= AGGREGATION_WINDOW_MS) {
    lastAggregationFlush = now;
    attemptCloudSync();
  }

  delay(10);
}

void startWebServer() {
  server.on("/", HTTP_GET, [](AsyncWebServerRequest *request) {
    request->send_P(200, "text/html", DASHBOARD_PAGE);
  });

  server.on("/login", HTTP_POST, [](AsyncWebServerRequest *request) {
    if (!request->hasParam("username", true) || !request->hasParam("password", true)) {
      request->send(400, "application/json", "{\"error\":\"Credenciais ausentes\"}");
      return;
    }
    String username = request->getParam("username", true)->value();
    String password = request->getParam("password", true)->value();

    if (username.equals(String(config.username)) && sha256(password).equals(String(config.passwordHash))) {
      activeSessionToken = generateSessionToken();
      AsyncWebServerResponse *response = request->beginResponse(200, "application/json", "{\"success\":true}");
      response->addHeader("Set-Cookie", "SESSION=" + activeSessionToken + "; Path=/; HttpOnly");
      request->send(response);
    } else {
      request->send(401, "application/json", "{\"error\":\"Credenciais inválidas\"}");
    }
  });

  server.on("/logout", HTTP_POST, [](AsyncWebServerRequest *request) {
    activeSessionToken = "";
    AsyncWebServerResponse *response = request->beginResponse(200, "application/json", "{\"success\":true}");
    response->addHeader("Set-Cookie", "SESSION=; Path=/; Max-Age=0");
    request->send(response);
  });

  server.on("/api/realtime", HTTP_GET, [](AsyncWebServerRequest *request) {
    if (!isAuthenticated(request)) {
      request->send(401, "application/json", "{\"error\":\"Não autorizado\"}");
      return;
    }
    DynamicJsonDocument doc(256);
    doc["airTemperature"] = latestReading.airTemperature;
    doc["tds"] = latestReading.tds;
    doc["ph"] = latestReading.ph;
    doc["waterTemperature"] = latestReading.waterTemperature;
    doc["luminosity"] = latestReading.luminosity;
    doc["timestamp"] = isoTimestamp(latestReading.timestamp);
    String payload;
    serializeJson(doc, payload);
    request->send(200, "application/json", payload);
  });

  server.on("/api/config", HTTP_GET, [](AsyncWebServerRequest *request) {
    if (!isAuthenticated(request)) {
      request->send(401, "application/json", "{\"error\":\"Não autorizado\"}");
      return;
    }
    DynamicJsonDocument doc(256);
    doc["phLower"] = config.phLower;
    doc["phUpper"] = config.phUpper;
    doc["cloudEndpoint"] = String(config.cloudEndpoint);
    String payload;
    serializeJson(doc, payload);
    request->send(200, "application/json", payload);
  });

  server.on("/api/config/ph-target", HTTP_POST, [](AsyncWebServerRequest *request) {
    if (!isAuthenticated(request)) {
      request->send(401, "application/json", "{\"error\":\"Não autorizado\"}");
      return;
    }
    DynamicJsonDocument doc(256);
    if (!request->hasParam("body", true)) {
      request->send(400, "application/json", "{\"error\":\"Payload ausente\"}");
      return;
    }
    DeserializationError error = deserializeJson(doc, request->getParam("body", true)->value());
    if (error) {
      request->send(400, "application/json", "{\"error\":\"JSON inválido\"}");
      return;
    }
    float newLower = doc["phLower"] | config.phLower;
    float newUpper = doc["phUpper"] | config.phUpper;
    if (newLower >= newUpper || newLower < 0.f || newUpper > 14.f) {
      request->send(422, "application/json", "{\"error\":\"Faixa inválida\"}");
      return;
    }
    config.phLower = newLower;
    config.phUpper = newUpper;
    saveConfig();
    request->send(200, "application/json", "{\"success\":true}");
  });

  server.on("/api/wifi/reconfigure", HTTP_POST, [](AsyncWebServerRequest *request) {
    if (!isAuthenticated(request)) {
      request->send(401, "application/json", "{\"error\":\"Não autorizado\"}");
      return;
    }
    request->send(200, "application/json", "{\"success\":true}");
    delay(100);
    startConfigPortal();
  });

  server.on("/api/history", HTTP_GET, [](AsyncWebServerRequest *request) {
    if (!isAuthenticated(request)) {
      request->send(401, "application/json", "{\"error\":\"Não autorizado\"}");
      return;
    }
    if (strlen(config.cloudEndpoint) == 0) {
      request->send(400, "application/json", "{\"error\":\"Endpoint de nuvem não configurado\"}");
      return;
    }

    String start = request->getParam("start", false) ? request->getParam("start", false)->value() : "";
    String end = request->getParam("end", false) ? request->getParam("end", false)->value() : "";

    WiFiClient client;
    HTTPClient http;
    String url = String(config.cloudEndpoint) + "?mode=history";
    if (start.length() > 0) {
      url += "&start=" + start;
    }
    if (end.length() > 0) {
      url += "&end=" + end;
    }

    if (!http.begin(client, url)) {
      request->send(500, "application/json", "{\"error\":\"Falha ao contactar nuvem\"}");
      return;
    }

    int code = http.GET();
    if (code > 0) {
      String response = http.getString();
      request->send(code, "application/json", response);
    } else {
      request->send(502, "application/json", "{\"error\":\"Sem resposta do servidor de nuvem\"}");
    }
    http.end();
  });

  server.onNotFound([](AsyncWebServerRequest *request) {
    request->send(404, "application/json", "{\"error\":\"Rota não encontrada\"}");
  });

  server.begin();
  Serial.println("Servidor web iniciado na porta 80.");
}
