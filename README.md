# TCC – Monitoramento e Controle de Hidroponia

Projeto completo para monitorar e controlar um sistema hidropônico utilizando ESP32. O firmware inclui:

- Aquisição (mockada) de sensores de temperatura, TDS, pH, temperatura da água e luminosidade.
- Painel web responsivo acessível por smartphones, com autenticação via sessão HTTP.
- Configuração automática de Wi-Fi e parâmetros do sistema através do WiFiManager (sem valores hardcoded).
- Definição dinâmica da faixa alvo de pH e atuação em relés para correção com solução ácida ou básica.
- Envio periódico (a cada 15 minutos) da média dos valores coletados para um endpoint HTTP simples (como Google Apps Script).
- Integração para solicitação de histórico armazenado na nuvem.

> **Importante:** As leituras dos sensores são simuladas para facilitar o desenvolvimento sem o hardware físico. Substitua as funções em `readSensors()` por integrações reais quando os sensores estiverem disponíveis.

## Estrutura do repositório

```
.
├── cloud/                  # Instruções e mock do backend na nuvem
│   ├── README.md           # Tutorial para Google Sheets / Apps Script
│   └── mock_cloud_endpoint.py
├── firmware/               # Projeto PlatformIO para o ESP32
│   ├── platformio.ini
│   └── src/main.cpp
└── README.md
```

## Firmware (ESP32)

### Requisitos
- [PlatformIO Core](https://docs.platformio.org/en/latest/core/index.html) (via VSCode ou CLI).
- Placa baseada em ESP32 (ex.: ESP32-DEVKITC).

### Dependências principais
- `WiFiManager` – Provisionamento automático de Wi-Fi e parâmetros customizados.
- `ESP Async WebServer` + `AsyncTCP` – Servidor HTTP assíncrono com suporte a múltiplas conexões.
- `ArduinoJson` – Serialização/Deserialização de dados para APIs.

Todas as dependências já estão declaradas em `platformio.ini`.

### Como compilar e enviar

```bash
cd firmware
pio run -t upload
pio device monitor
```

Ao ligar o ESP32 pela primeira vez, ele abrirá um portal Wi-Fi chamado **HidroponiaSetup**. Conecte-se a esse portal e preencha:

- Usuário e senha do painel web (obrigatórios).
- Faixa de pH desejada.
- Endpoint HTTP para armazenamento em nuvem (ex.: URL do Apps Script ou do mock local).
- Credenciais da rede Wi-Fi que será utilizada posteriormente.

As configurações ficam armazenadas em NVS (Preferences) e podem ser alteradas a qualquer momento via botão "Reconfigurar Wi-Fi" no painel.

### Funcionamento em tempo real
- O painel web está disponível em `http://<ip-do-esp32>/`.
- Após login, o painel atualiza as leituras a cada 5 segundos utilizando a API interna (`/api/realtime`).
- A média de 15 minutos é calculada internamente e enviada via `POST` para o endpoint configurado.
- O histórico pode ser consultado com `GET /api/history?start=YYYY-MM-DDTHH:MM:SSZ&end=...`, que delega a consulta ao serviço de nuvem.

### Substituindo os mocks
Troque o conteúdo de `readSensors()` pela leitura real dos sensores (ex.: `DallasTemperature`, sensores de pH/TDS analógicos, BH1750 para luminosidade etc.). Mantenha a assinatura da função para continuar aproveitando o restante da lógica.

## Backend na nuvem
Consulte [`cloud/README.md`](cloud/README.md) para publicar rapidamente um endpoint gratuito no Google Sheets através do Apps Script. Também há um servidor Flask de testes (`mock_cloud_endpoint.py`) para desenvolvimento local.

## Segurança
- As credenciais do painel são definidas pelo usuário no portal de configuração e armazenadas como hash SHA-256.
- As rotas de API exigem sessão ativa (cookie `SESSION`).
- Recomenda-se colocar o ESP32 em rede protegida e, quando possível, usar HTTPS (com proxy reverso) para acesso externo.

## Próximos passos sugeridos
- Integrar sensores reais substituindo os mocks.
- Ajustar o controle das bombas (tempo de acionamento, histerese, deadband).
- Implementar TLS com certificados customizados ou proxy externo.
- Criar alertas push/WhatsApp em caso de leituras fora dos limites.
