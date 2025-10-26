# Armazenamento em nuvem dos dados (Google Apps Script + Google Sheets)

Este diretório contém instruções para criar um endpoint HTTP gratuito utilizando o Google Apps Script. O ESP32 enviará médias a cada 15 minutos para esse endpoint, que será responsável por persistir os dados em uma planilha do Google Sheets e disponibilizar o histórico sob demanda.

## 1. Criando a planilha

1. Acesse o [Google Sheets](https://sheets.google.com) e crie uma planilha em branco chamada `Hidroponia` (o nome é apenas uma sugestão).
2. Renomeie a aba padrão para `leituras` e crie a primeira linha com os seguintes cabeçalhos:
   - `timestamp`
   - `airTemperature`
   - `tds`
  - `ph`
   - `waterTemperature`
   - `luminosity`

## 2. Publicando o Apps Script

1. Na planilha recém criada, acesse `Extensões` > `Apps Script`.
2. Substitua o conteúdo do editor pelo script abaixo e salve o projeto como `Hidroponia API`.

```javascript
const SHEET_NAME = 'leituras';

function doPost(e) {
  const sheet = SpreadsheetApp.getActive().getSheetByName(SHEET_NAME);
  if (!sheet) {
    return ContentService.createTextOutput(JSON.stringify({ error: 'Sheet não encontrado' })).setMimeType(ContentService.MimeType.JSON).setResponseCode(500);
  }

  const body = JSON.parse(e.postData.contents);
  sheet.appendRow([
    body.timestamp,
    body.airTemperature,
    body.tds,
    body.ph,
    body.waterTemperature,
    body.luminosity,
  ]);

  return ContentService.createTextOutput(JSON.stringify({ success: true })).setMimeType(ContentService.MimeType.JSON);
}

function doGet(e) {
  const sheet = SpreadsheetApp.getActive().getSheetByName(SHEET_NAME);
  if (!sheet) {
    return ContentService.createTextOutput(JSON.stringify({ error: 'Sheet não encontrado' })).setMimeType(ContentService.MimeType.JSON).setResponseCode(500);
  }

  const params = e.parameter;
  const range = sheet.getDataRange().getValues();
  const headers = range.shift();
  const start = params.start ? Date.parse(params.start) : null;
  const end = params.end ? Date.parse(params.end) : null;

  const rows = range.filter(row => {
    const ts = Date.parse(row[0]);
    if (isNaN(ts)) {
      return false;
    }
    if (params.mode === 'history') {
      if (start && ts < start) return false;
      if (end && ts > end) return false;
      return true;
    }
    return false;
  }).map(row => {
    const record = {};
    headers.forEach((key, index) => record[key] = row[index]);
    return record;
  });

  return ContentService.createTextOutput(JSON.stringify({ items: rows })).setMimeType(ContentService.MimeType.JSON);
}
```

3. Clique em `Implantar` > `Nova implantação`, escolha o tipo `Aplicativo da web`, defina `Qualquer pessoa com o link` como nível de acesso e copie a URL gerada.
4. Cole a URL no campo **Endpoint de armazenamento** do portal de configuração Wi-Fi do ESP32.

> ⚠️ A primeira chamada ao endpoint pode exigir autorização extra. Use a própria interface do Apps Script para conceder os acessos solicitados.

## 3. Endpoint de testes local (opcional)

Caso deseje testar sem publicar no Google, utilize o servidor local incluso no arquivo [`mock_cloud_endpoint.py`](mock_cloud_endpoint.py). Ele utiliza Flask para simular a API da nuvem e salva os dados em um arquivo `dados.json`.

```bash
python -m venv .venv
source .venv/bin/activate
pip install flask
python mock_cloud_endpoint.py
```

O servidor ficará disponível em `http://127.0.0.1:5000/hidroponia`. Informe essa URL no campo de endpoint do portal e conecte o ESP32 à mesma rede.

## 4. Formato das requisições

### POST (enviado pelo ESP32)
```json
{
  "timestamp": "2024-04-20T12:45:00Z",
  "airTemperature": 25.7,
  "tds": 713.0,
  "ph": 6.3,
  "waterTemperature": 23.8,
  "luminosity": 12750.0
}
```

### GET (solicitado pelo dashboard)
- `GET {endpoint}?mode=history&start=2024-04-20T00:00:00Z&end=2024-04-20T23:59:59Z`
- Resposta esperada: `{ "items": [ ... ] }`

Sinta-se livre para adaptar o backend para outros serviços gratuitos (Firebase, Supabase, Tinybird etc). O código do ESP32 utiliza um endpoint HTTP genérico com JSON, portanto basta respeitar o formato descrito acima.
