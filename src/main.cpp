#include <esp_system.h>
#include <nvs.h>
#include <WiFi.h>
#include <WebServer.h>
#include <LittleFS.h>
#include <HX711.h>
#include <Preferences.h>
#include <Wire.h>
#include "RTClib.h"
#include "time.h"
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <limits.h>
#include <deque>
#include <cJSON.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/semphr.h>

const char* ssidAutoDose = "AutoDose";
const char* passwordAutoDose = "ALTERE_ESSA_SENHA";

// ---------------------------------------------------------------------------
// PINOS DAS 3 CELULAS DE CARGA
// ---------------------------------------------------------------------------
const int DOUT_PIN_1 = 25;
const int SCK_PIN_1  = 32;

const int DOUT_PIN_2 = 26;
const int SCK_PIN_2  = 33;

const int DOUT_PIN_3 = 27;
const int SCK_PIN_3  = 23;

const int BUZZER_PIN = 18;
const int BUZZER_CANAL = 0;
const int LED_PINS[3] = {13, 14, 19};
const unsigned long AVISO_MS = 10000;
const unsigned long INTERVALO_AVISOS_MS = 5000;
const unsigned long ERRO_MS = 10000;
const unsigned long ESPERA_RETIRADA_MS = 10000;
const unsigned long PRAZO_CORRECAO_MS = 5000;
const unsigned long ESTABILIZACAO_MS = 1000;
const unsigned long SENSOR_TIMEOUT_MS = 2000;
const double TOLERANCIA_ESTABILIDADE = 0.2; // em comprimidos
const int TOM_AVISO = 2000;
const int TOM_ERRO = 4000;
const int TOM_FALTA_DOSE = 1200;
const int TOM_EXCESSO_DOSE = 2800;
const int TOM_SUCESSO_1 = 2400;
const int TOM_SUCESSO_2 = 3200;
const unsigned long PASSO_SUCESSO_MS = 120;
const unsigned long SUCESSO_MS = 3 * PASSO_SUCESSO_MS;

struct MedicaoSlot {
    bool valida = false;
    bool estavel = false;
    bool iniciou = false;
    unsigned long ultimaAmostra = 0;
    unsigned long inicioEstavel = 0;
    double minimo = 0;
    double maximo = 0;
    double quantidade = 0;
    double bruta = 0;
};

struct ConferenciaSlot {
    bool ativa = false;
    bool falhaHistoricoRegistrada = false;
    bool houveDoseIncorreta = false;
    String nome;
    int dose = 0;
    int retirada = 0;
    double referencia = 0;
    unsigned long ultimaMovimentacao = 0;
    long instanteMin = -1;
};

struct OcorrenciaSlot {
    String nome;
    int dose;
    long instanteMin;
    bool retomada;
};

struct MarcasLembretes {
    uint32_t versao = 1;
    int32_t minutos[3] = {-1, -1, -1};
};

MarcasLembretes marcasLembretes;
const char* arquivoMarcasLembretes = "/dose-reminders.bin";

struct SlotFormulario {
    String nome;
    String horarios;
    String doses;
    int quantidade = 0;
    double fator = 0.0;
    bool desativar = false;
};

std::deque<OcorrenciaSlot> horariosPendentes[3];
bool modoManual = false;
bool finalizandoManual = false;
String motivoModo = "";
SlotFormulario slotsProvisorios[3];
String nomesAgendaManual[3];
bool agendaProvisoriaValida = false;
long ultimoMinutoAgenda = -1;
enum TipoErro {
    SEM_ERRO, EXCESSO_DOSE, FALTA_DOSE, RETIRADA_INDEVIDA,
    ACRESCIMO_INDEVIDO, FALHA_LEITURA
};
TipoErro tiposErro[3] = {SEM_ERRO, SEM_ERRO, SEM_ERRO};
double referenciaErro[3] = {0, 0, 0};
int ultimaDiferencaErro[3] = {0, 0, 0};
bool erroSinalizando[3] = {false, false, false};
bool erroPiscarTodos[3] = {false, false, false};
unsigned long inicioSinalErro[3] = {0, 0, 0};
bool retiradaIndevidaHistoricoRegistrada[3] = {false, false, false};

// Pendencia em RAM: nao expira nem perde a referencia se o sensor falhar.
struct AcrescimoPendente {
    bool ativo = false;
    double referencia = 0;
    bool leituraFalhou = false;
};
AcrescimoPendente acrescimosPendentes[3];

bool bloqueioPorAcrescimo() {
    for (int i = 0; i < 3; i++) {
        if (acrescimosPendentes[i].ativo) return true;
    }
    return false;
}

// Funcoes usadas pela agenda e pelo modo manual, definidas abaixo.
bool obterHoraAtual(DateTime& agora);
void verificarAgendaHorarios();

MedicaoSlot medicoes[3];
ConferenciaSlot conferencias[3];
double referenciaObservacao[3] = {0, 0, 0};
bool observarSlot[3] = {false, false, false};
unsigned long inicioCorrecaoErro[3] = {0, 0, 0};
bool erroLed[3] = {false, false, false};
bool sinalErro = false;
bool sinalAviso = false;
bool sinalSucesso = false;
unsigned long inicioSucesso = 0;
unsigned long inicioErro = 0;
unsigned long inicioAviso = 0;
bool aguardandoProximoAviso = false;
unsigned long inicioEsperaAviso = 0;
unsigned long duracaoEsperaAviso = 0;
int tomAtual = 0;
struct AvisoTelegram {
    String texto;
    int slotLembrete = 0;
    uint32_t id = 0;
};
AvisoTelegram avisosTelegram[24];
uint32_t ultimoIdAvisoTelegram = 0;
struct EventoHistorico {
    int slotId = 0;
    int quantidadeRetirada = 0;
    const char* status = nullptr;
    const char* eventId = nullptr;
};
int inicioFilaTelegram = 0;
int quantidadeAvisosTelegram = 0;

// Layout dos registros no arquivo de retentativas v1.
struct HistoricoAnterior {
    int32_t slotId = 0;
    int32_t quantidadeRetirada = 0;
    char status[32] = {};
};
struct HistoricoPendente : HistoricoAnterior {
    char eventId[37] = {};
};

void gerarIdHistorico(char (&eventId)[37]) {
    uint8_t bytes[16];
    esp_fill_random(bytes, sizeof(bytes));
    bytes[6] = (bytes[6] & 0x0f) | 0x40;
    bytes[8] = (bytes[8] & 0x3f) | 0x80;
    const char* hex = "0123456789abcdef";
    size_t pos = 0;
    for (size_t i = 0; i < sizeof(bytes); i++) {
        if (i == 4 || i == 6 || i == 8 || i == 10) eventId[pos++] = '-';
        eventId[pos++] = hex[bytes[i] >> 4];
        eventId[pos++] = hex[bytes[i] & 0x0f];
    }
    eventId[pos] = '\0';
}

bool idHistoricoValido(const char (&id)[37]) {
    if (id[36] != '\0' || id[14] != '4' || !strchr("89ab", id[19]) || !id[19]) return false;
    for (size_t i = 0; i < 36; i++) {
        bool separador = i == 8 || i == 13 || i == 18 || i == 23;
        if (separador ? id[i] != '-' : (!id[i] || !strchr("0123456789abcdef", id[i]))) return false;
    }
    return true;
}

struct FilaHistoricoPersistente {
    uint32_t versao = 1;
    uint32_t quantidade = 0;
    HistoricoPendente eventos[24];
};
FilaHistoricoPersistente filaHistorico;
Preferences prefsEnvios;
SemaphoreHandle_t mutexHttps = nullptr;
SemaphoreHandle_t mutexEnvios = nullptr;
bool armazenamentoEnviosOk = false;
bool historicoEntregue = false;
bool permitirEnvios = false;
TaskHandle_t tarefaEnvios = nullptr;

struct TentativaEnvio {
    uint32_t falhas = 0;
    unsigned long ultima = 0;
    unsigned long intervalo = 0;
};
TentativaEnvio tentativaApi, tentativaTelegram;

const int MAX_HORARIOS = 6;
struct AgendaApiAnterior {
    uint32_t versao = 1;
    uint32_t revisao = 0;
    bool pendente = false;
    int quantidades[3] = {};
    int minutos[3][MAX_HORARIOS] = {};
    int doses[3][MAX_HORARIOS] = {};
};
struct AgendaApiPendente : AgendaApiAnterior {
    uint8_t slotsPendentes = 0;
    uint8_t slotsSelecionados = 0;
    bool cadastroInvalido = false;
    int quantidadesSlots[3] = {};
    char nomesSlots[3][101] = {};
};
AgendaApiPendente agendaApi;
uint32_t revisaoEmEnvio = 0; // Exclusiva da tarefa da API.
bool agendaApiAtual(uint32_t revisao);
Preferences prefsAgendaApi;
bool armazenamentoAgendaApiOk = false;
bool agendaApiBloqueada = false;
String estadoAgendaApi = "Agenda: nenhuma sincronizacao solicitada.";
TentativaEnvio tentativaAgendaApi;
void processarAgendaApiPendente();
void processarDesativacoesApi();

// Quantas amostras tirar em cada leitura (media), para reduzir ruido
const uint8_t AMOSTRAS_LEITURA    = 10;
const uint8_t AMOSTRAS_CALIBRACAO = 15;

// ---- Limites de qualidade da medicao (ajuste se precisar) ----
// Leitura minima (em counts) para aceitar uma calibracao
const double LIMITE_LEITURA_MINIMA = 500.0;
// Oscilacao maxima aceita na calibracao, relativa a leitura (0.25 = 25%)
const double OSCILACAO_MAX_REL = 0.25;
// Oscilacao maxima aceita (em counts) logo apos a tara com o slot vazio
const double RUIDO_MAX_TARA = 20000.0;
// Acima disso a estimativa e considerada fora do esperado
const double COMPRIMIDOS_MAX = 500.0;
// Abaixo disso a estimativa vira 0
const double ZONA_MORTA = 0.3;

// Intervalo (ms) entre leituras/prints automaticos

HX711 celula1;
HX711 celula2;
HX711 celula3;

Preferences prefs;

// ---------------------------------------------------------------------------
// RTC + NTP
// ---------------------------------------------------------------------------
#define SDA_PIN 21
#define SCL_PIN 22

RTC_DS1307 rtc;
bool rtcOk = false;

const char* ntpServer = "pool.ntp.org";
const long  gmtOffset_sec = -3 * 3600;   // Brasil (UTC-3). Ajuste se precisar.
const int   daylightOffset_sec = 0;      // Sem horario de verao atualmente


// ---------------------------------------------------------------------------
// Estado de cada slot (fator de calibracao, se ja foi calibrado, nome salvo)
// fator = leitura_bruta / quantidade_de_comprimidos (pode ser negativo)
// ---------------------------------------------------------------------------
double fatorSlot1     = 0.0;
bool   calibradoSlot1 = false;
String nomeSlot1      = "";

double fatorSlot2     = 0.0;
bool   calibradoSlot2 = false;
String nomeSlot2      = "";

double fatorSlot3     = 0.0;
bool   calibradoSlot3 = false;
String nomeSlot3      = "";


WebServer server(80);

const unsigned long apShutdownDelayMs = 7000;
bool apShutdownPending = false;
unsigned long apShutdownAt = 0;
bool configModeActive = false;

int slot1HorariosMin[MAX_HORARIOS];
int slot2HorariosMin[MAX_HORARIOS];
int slot3HorariosMin[MAX_HORARIOS];
int slot1Doses[MAX_HORARIOS];
int slot2Doses[MAX_HORARIOS];
int slot3Doses[MAX_HORARIOS];
int qtdHorariosSlot1 = 0;
int qtdHorariosSlot2 = 0;
int qtdHorariosSlot3 = 0;

long ultimoDiaDisparoSlot1[MAX_HORARIOS];
long ultimoDiaDisparoSlot2[MAX_HORARIOS];
long ultimoDiaDisparoSlot3[MAX_HORARIOS];

struct SlotConfiguravel {
    HX711& celula;
    double& fator;
    bool& calibrado;
    String& nome;
    int* horarios;
    int* doses;
    int& quantidadeHorarios;
    long* dias;
    const char* chaveFator;
    const char* chaveNome;
    const char* chaveOffset;
};

const SlotConfiguravel slots[3] = {
    {celula1, fatorSlot1, calibradoSlot1, nomeSlot1, slot1HorariosMin, slot1Doses,
     qtdHorariosSlot1, ultimoDiaDisparoSlot1, "fatorSlot1", "nomeSlot1", "offSlot1"},
    {celula2, fatorSlot2, calibradoSlot2, nomeSlot2, slot2HorariosMin, slot2Doses,
     qtdHorariosSlot2, ultimoDiaDisparoSlot2, "fatorSlot2", "nomeSlot2", "offSlot2"},
    {celula3, fatorSlot3, calibradoSlot3, nomeSlot3, slot3HorariosMin, slot3Doses,
     qtdHorariosSlot3, ultimoDiaDisparoSlot3, "fatorSlot3", "nomeSlot3", "offSlot3"}
};

bool slotAtivo(int slot) {
    return slots[slot].quantidadeHorarios > 0;
}

// Os tres bits inferiores guardam a vigilancia e os tres seguintes o envio pendente.
const char* chaveDesativacoes = "desativacoes";
uint8_t slotsEmVigilancia = 0;
uint8_t desativacoesPendentes = 0;

bool slotEmVigilancia(int slot) {
    return (slotsEmVigilancia & (1 << slot)) != 0;
}

uint8_t consultarDesativacoesPendentes() {
    if (!mutexEnvios) return desativacoesPendentes;
    xSemaphoreTake(mutexEnvios, portMAX_DELAY);
    uint8_t pendentes = desativacoesPendentes;
    xSemaphoreGive(mutexEnvios);
    return pendentes;
}

// Chamado com mutexEnvios. Um unico valor mantem vigilancia e envio juntos no NVS.
bool salvarDesativacoes(uint8_t vigilancia, uint8_t pendentes) {
    uint8_t valor = vigilancia | (pendentes << 3);
    return prefs.putUChar(chaveDesativacoes, valor) == sizeof(valor);
}

// ---------------------------------------------------------------------------
// TELEGRAM
// ---------------------------------------------------------------------------
// Coloque aqui o token NOVO do seu bot (gere um novo no BotFather com /revoke)
const char* BOT_TOKEN = "SEU_TOKEN_TELEGRAM";
const char* TELEGRAM_API_URL = "https://api.telegram.org";
const char* AUTODOSE_API_URL = "https://sua-api.example.com";

// Vem do campo "chatid" do formulario inicial (rota /save), e fica guardado
// tambem em /telegram_chatid.txt pra sobreviver a um reinicio do ESP32.
String chatIdRemedio = "";

void liberarHttps() {
    vTaskDelay(1);
    xSemaphoreGive(mutexHttps);
}

unsigned long iniciarHttp(const char* origem) {
    Serial.printf("[%s] HTTPS inicio | heap=%u pilha livre=%u\n", origem,
                  (unsigned)ESP.getFreeHeap(), (unsigned)uxTaskGetStackHighWaterMark(nullptr));
    return millis();
}

void registrarCorpoHttp(const char* origem, unsigned long inicio) {
    Serial.printf("[%s] Corpo: %lu ms | heap=%u pilha livre=%u\n", origem, millis() - inicio,
                  (unsigned)ESP.getFreeHeap(), (unsigned)uxTaskGetStackHighWaterMark(nullptr));
}

bool enviarTelegram(const String& texto, const String& chatId) {
    if (chatId.length() == 0) {
        Serial.println("[TELEGRAM] Chat ID nao configurado, nao e possivel enviar.");
        return false;
    }

    WiFiClientSecure client;
    client.setInsecure();  // simples; dispensa certificado
    client.setHandshakeTimeout(5);

    HTTPClient http;
    http.setConnectTimeout(5000);
    http.setTimeout(7000);
    String url = String(TELEGRAM_API_URL) + "/bot" + String(BOT_TOKEN) + "/sendMessage";

    if (!http.begin(client, url)) {
        Serial.println("[TELEGRAM] Falha ao iniciar HTTPS. Mensagem mantida na fila.");
        return false;
    }
    http.addHeader("Content-Type", "application/json");

    String body = "{\"chat_id\":\"" + chatId + "\",\"text\":\"" + texto + "\"}";
    unsigned long inicioHttp = iniciarHttp("TELEGRAM");
    int code = http.POST(body);
    Serial.printf("[TELEGRAM] Tempo ate retorno HTTP: %lu ms\n", millis() - inicioHttp);
    Serial.printf("[TELEGRAM] HTTP: %d\n", code);
    if (code < 0) Serial.println("[TELEGRAM] Erro: " + HTTPClient::errorToString(code));

    unsigned long inicioCorpo = millis();
    if (code > 0) http.getString();
    registrarCorpoHttp("TELEGRAM", inicioCorpo);

    http.end();

    return code == 200;
}

// A API desconta quantidadeRetirada do estoque em qualquer status.
// A quantidade no historico representa o total que ficou fora do slot.
int enviarHistorico(const EventoHistorico& evento, String& resposta) {
    WiFiClientSecure client;
    client.setInsecure();
    client.setHandshakeTimeout(5);

    HTTPClient http;
    http.setConnectTimeout(5000);
    http.setTimeout(5000);
    if (!http.begin(client, String(AUTODOSE_API_URL) + "/history")) {
        Serial.println("[HISTORICO] Falha ao iniciar HTTPS. Evento mantido na fila.");
        return -1;
    }
    http.addHeader("Content-Type", "application/json");
    String body = "{\"event_id\":\"" + String(evento.eventId) + "\",\"slot_id\":" + String(evento.slotId) +
        ",\"quantity_removed\":" + String(evento.quantidadeRetirada) +
        ",\"status\":\"" + String(evento.status) + "\"}";
    unsigned long inicioHttp = iniciarHttp("HISTORICO");
    int code = http.POST(body);
    Serial.printf("[HISTORICO] Tempo ate retorno HTTP: %lu ms\n", millis() - inicioHttp);
    Serial.printf("[HISTORICO] Slot %d, status %s, HTTP: %d | event_id=%s\n",
                  evento.slotId, evento.status, code, evento.eventId);
    unsigned long inicioCorpo = millis();
    resposta = code > 0 ? http.getString() : "";
    registrarCorpoHttp("HISTORICO", inicioCorpo);
    if (code > 0) Serial.println("[HISTORICO] RESPOSTA: " + resposta);
    if (code < 0) Serial.println("[HISTORICO] Erro: " + HTTPClient::errorToString(code));
    http.end();
    return code;
}

void imprimirTamanhoChaveNvs(const char* endereco, esp_err_t abertura,
                             nvs_handle_t handle, const char* chave) {
    size_t tamanho = 0;
    esp_err_t erro = abertura == ESP_OK ? nvs_get_blob(handle, chave, nullptr, &tamanho) : abertura;
    if (erro == ESP_OK) Serial.printf("[NVS] %s: %u bytes\n", endereco, (unsigned)tamanho);
    else if (erro == ESP_ERR_NVS_NOT_FOUND) Serial.printf("[NVS] %s: ausente\n", endereco);
    else Serial.printf("[NVS] %s: %s\n", endereco, esp_err_to_name(erro));
}

void diagnosticarEspacoNvs() {
    nvs_stats_t stats = {};
    esp_err_t erro = nvs_get_stats(nullptr, &stats);
    if (erro == ESP_OK) {
        Serial.printf("[NVS] Entradas usadas=%u livres=%u total=%u\n",
                      (unsigned)stats.used_entries, (unsigned)stats.free_entries,
                      (unsigned)stats.total_entries);
    } else {
        Serial.printf("[NVS] Falha ao consultar espaco: %s\n", esp_err_to_name(erro));
    }

    nvs_handle_t envios = 0;
    erro = nvs_open("envios", NVS_READONLY, &envios);
    imprimirTamanhoChaveNvs("envios/fila", erro, envios, "fila");
    imprimirTamanhoChaveNvs("envios/fila_v2", erro, envios, "fila_v2");
    if (erro == ESP_OK) nvs_close(envios);

    nvs_handle_t agenda = 0;
    erro = nvs_open("agenda-api", NVS_READONLY, &agenda);
    imprimirTamanhoChaveNvs("agenda-api/agenda", erro, agenda, "agenda");
    if (erro == ESP_OK) nvs_close(agenda);
}

const char* arquivoRetentativas = "/api-retry.bin";
bool arquivoRetentativasDisponivel = false;
bool retentativasAlteradas = false;
uint32_t historicoEmRetentativa = 0;
bool agendaEmRetentativa = false;

struct CabecalhoRetentativas {
    uint32_t versao = 2;
    uint32_t quantidade = 0;
    uint32_t temAgenda = 0;
};

bool conferirArquivo(File& arquivo, const void* dados, size_t tamanho) {
    const uint8_t* bytes = static_cast<const uint8_t*>(dados);
    for (size_t i = 0; i < tamanho; i++) {
        if (arquivo.read() != bytes[i]) return false;
    }
    return true;
}

// Chamado com mutexEnvios durante a execucao.
bool salvarRetentativasApi() {
    if (!arquivoRetentativasDisponivel) return false;
    const char* temporario = "/api-retry.tmp";
    CabecalhoRetentativas cabecalho;
    cabecalho.quantidade = historicoEmRetentativa;
    cabecalho.temAgenda = agendaEmRetentativa && agendaApi.pendente;
    size_t bytes = cabecalho.quantidade * sizeof(HistoricoPendente);
    File arquivo = LittleFS.open(temporario, "w");
    if (!arquivo) return false;
    bool gravou = arquivo.write(reinterpret_cast<const uint8_t*>(&cabecalho), sizeof(cabecalho)) == sizeof(cabecalho) &&
        (!bytes || arquivo.write(reinterpret_cast<const uint8_t*>(filaHistorico.eventos), bytes) == bytes) &&
        (!cabecalho.temAgenda || arquivo.write(reinterpret_cast<const uint8_t*>(&agendaApi), sizeof(agendaApi)) == sizeof(agendaApi));
    arquivo.close();
    arquivo = LittleFS.open(temporario, "r");
    bool conferiu = gravou && arquivo && conferirArquivo(arquivo, &cabecalho, sizeof(cabecalho)) &&
        conferirArquivo(arquivo, filaHistorico.eventos, bytes) &&
        (!cabecalho.temAgenda || conferirArquivo(arquivo, &agendaApi, sizeof(agendaApi))) && arquivo.read() == -1;
    arquivo.close();
    if (!conferiu || !LittleFS.rename(temporario, arquivoRetentativas)) return false;
    retentativasAlteradas = false;
    return true;
}

void registrarRetentativasApi() {
    retentativasAlteradas = true;
    if (!salvarRetentativasApi()) {
        Serial.println("[API] Falha ao gravar retentativas no LittleFS. Pendencias mantidas em RAM.");
    }
}

void inicializarPendencias() {
    armazenamentoEnviosOk = prefsEnvios.begin("envios", false);
    if (!armazenamentoEnviosOk) {
        Serial.println("[HISTORICO] ERRO: armazenamento indisponivel. Pendencias somente em RAM.");
        return;
    }

}

// Os resultados finais entram no historico mesmo se a fila do Telegram lotar.
void avisarTelegram(const String& texto, int slotId = 0,
                    int quantidadeRetirada = 0, const char* status = nullptr, int slotLembrete = 0) {
    if (!mutexEnvios) {
        Serial.println("[ENVIOS] ERRO: evento nao enfileirado, transporte indisponivel.");
        return;
    }
    xSemaphoreTake(mutexEnvios, portMAX_DELAY);
    if (status) {
        if (filaHistorico.quantidade >= 24) {
            Serial.printf("[HISTORICO] ERRO: fila cheia. Novo evento NAO guardado: slot %d, quantidade %d, status %s\n",
                          slotId, quantidadeRetirada, status);
        } else {
            HistoricoPendente& e = filaHistorico.eventos[filaHistorico.quantidade++];
            e.slotId = slotId;
            e.quantidadeRetirada = quantidadeRetirada;
            strlcpy(e.status, status, sizeof(e.status));
            gerarIdHistorico(e.eventId);
        }
    }
    if (quantidadeAvisosTelegram >= 24) {
        Serial.println("[TELEGRAM] Fila cheia. Aviso nao enfileirado.");
        xSemaphoreGive(mutexEnvios);
        return;
    }
    int posicao = (inicioFilaTelegram + quantidadeAvisosTelegram) % 24;
    AvisoTelegram& aviso = avisosTelegram[posicao];
    aviso.texto = texto;
    aviso.slotLembrete = slotLembrete;
    aviso.id = ++ultimoIdAvisoTelegram;
    quantidadeAvisosTelegram++;
    xSemaphoreGive(mutexEnvios);
}

void limparLembretesPendentes(uint8_t slotsAlterados) {
    for (int i = 0; i < 3; i++) {
        if (slotsAlterados & (1 << i)) horariosPendentes[i].clear();
    }
    if (!mutexEnvios) return;
    xSemaphoreTake(mutexEnvios, portMAX_DELAY);
    int mantidos = 0;
    for (int i = 0; i < quantidadeAvisosTelegram; i++) {
        int origem = (inicioFilaTelegram + i) % 24;
        const AvisoTelegram& aviso = avisosTelegram[origem];
        if (aviso.slotLembrete && (slotsAlterados & (1 << (aviso.slotLembrete - 1)))) continue;
        int destino = (inicioFilaTelegram + mantidos++) % 24;
        if (destino != origem) avisosTelegram[destino] = aviso;
    }
    for (int i = mantidos; i < quantidadeAvisosTelegram; i++) {
        avisosTelegram[(inicioFilaTelegram + i) % 24] = AvisoTelegram();
    }
    quantidadeAvisosTelegram = mantidos;
    xSemaphoreGive(mutexEnvios);
}

void avisarFalhaConferencia(int slot, const String& texto, int quantidade = 0,
                           const char* status = "RETIRADA_NAO_CONFIRMADA") {
    ConferenciaSlot& c = conferencias[slot];
    if (!c.falhaHistoricoRegistrada) {
        avisarTelegram(texto, slot + 1, quantidade, status);
        c.falhaHistoricoRegistrada = true;
    } else {
        avisarTelegram(texto);
    }
}

void processarAvisoTelegram() {
    if (!mutexEnvios) return;
    xSemaphoreTake(mutexEnvios, portMAX_DELAY);
    // A tarefa nao acessa os estados da conferencia diretamente.
    permitirEnvios = !modoManual && !(sinalSucesso && !sinalErro) && !configModeActive;
    unsigned pendentesApi = filaHistorico.quantidade;
    int pendentesTelegram = quantidadeAvisosTelegram;
    xSemaphoreGive(mutexEnvios);
    static unsigned long ultimoDiagnostico = 0;
    if (millis() - ultimoDiagnostico >= 30000) {
        ultimoDiagnostico = millis();
        Serial.printf("[ENVIOS] WiFi=%d RSSI=%d dBm | API=%u/24 Telegram=%d/24 | modoManual=%s\n",
                      WiFi.status(), WiFi.RSSI(), pendentesApi, pendentesTelegram, modoManual ? "sim" : "nao");
    }
}

bool tentativaVenceu(const TentativaEnvio& t) {
    return millis() - t.ultima >= t.intervalo;
}

void reagendarTentativa(TentativaEnvio& t, bool sucesso) {
    if (sucesso) {
        t = TentativaEnvio();
        return;
    }
    if (t.falhas < UINT32_MAX) t.falhas++;
    const unsigned long intervalos[] = {5000, 15000, 30000, 60000};
    t.intervalo = intervalos[t.falhas > 4 ? 3 : t.falhas - 1];
    t.ultima = millis();
}

bool envioPermitido() {
    xSemaphoreTake(mutexEnvios, portMAX_DELAY);
    bool permitido = permitirEnvios;
    xSemaphoreGive(mutexEnvios);
    return permitido && WiFi.status() == WL_CONNECTED;
}

bool respostaHistoricoTemporaria(int codigo) {
    return codigo <= 0 || codigo == 408 || codigo == 429 || (codigo >= 500 && codigo < 600);
}

struct RejeicaoHistorico {
    HistoricoPendente evento;
    int32_t codigo = 0;
    uint32_t tamanhoResposta = 0;
};

bool rejeicaoHistoricoValida(const String& caminho, const HistoricoPendente& evento) {
    File arquivo = LittleFS.open(caminho.c_str(), "r");
    RejeicaoHistorico registro;
    return arquivo &&
        arquivo.read(reinterpret_cast<uint8_t*>(&registro), sizeof(registro)) == sizeof(registro) &&
        arquivo.size() - sizeof(registro) == registro.tamanhoResposta &&
        !respostaHistoricoTemporaria(registro.codigo) && registro.codigo != 200 && registro.codigo != 201 &&
        !memcmp(registro.evento.eventId, evento.eventId, sizeof(evento.eventId)) &&
        !memcmp(registro.evento.status, evento.status, sizeof(evento.status)) &&
        registro.evento.slotId == evento.slotId &&
        registro.evento.quantidadeRetirada == evento.quantidadeRetirada;
}

bool arquivarRejeicaoHistorico(const String& caminho, const HistoricoPendente& evento,
                              int codigo, const String& resposta) {
    const char* temporario = "/history-reject.tmp";
    RejeicaoHistorico registro;
    registro.evento = evento;
    registro.codigo = codigo;
    registro.tamanhoResposta = resposta.length();
    File arquivo = LittleFS.open(temporario, "w");
    if (!arquivo) return false;
    bool gravou = arquivo.write(reinterpret_cast<const uint8_t*>(&registro), sizeof(registro)) == sizeof(registro) &&
        (!resposta.length() || arquivo.write(reinterpret_cast<const uint8_t*>(resposta.c_str()),
                                             resposta.length()) == resposta.length());
    arquivo.close();
    if (!gravou) return false;

    arquivo = LittleFS.open(temporario, "r");
    bool conferiu = arquivo && conferirArquivo(arquivo, &registro, sizeof(registro)) &&
        conferirArquivo(arquivo, resposta.c_str(), resposta.length()) && arquivo.read() == -1;
    arquivo.close();
    return conferiu && LittleFS.rename(temporario, caminho.c_str());
}

void processarHistoricoPendente() {
    if (!tentativaVenceu(tentativaApi) || !envioPermitido()) return;
    xSemaphoreTake(mutexEnvios, portMAX_DELAY);
    if (filaHistorico.quantidade == 0) {
        xSemaphoreGive(mutexEnvios);
        return;
    }
    HistoricoPendente pendente = filaHistorico.eventos[0];
    bool jaEntregue = historicoEntregue;
    unsigned quantidade = filaHistorico.quantidade;
    xSemaphoreGive(mutexEnvios);

    static int rejeicaoPendente = 0;
    static String respostaRejeitada;
    String caminhoRejeicao = "/history-reject-" + String(pendente.eventId) + ".bin";
    bool rejeitado = LittleFS.exists(caminhoRejeicao.c_str());
    bool sucesso = jaEntregue;

    if (rejeitado) {
        sucesso = rejeicaoHistoricoValida(caminhoRejeicao, pendente);
        if (!sucesso) Serial.println("[HISTORICO] Arquivo de rejeicao invalido; evento preservado.");
    } else if (!jaEntregue && !rejeicaoPendente) {
        Serial.printf("[HISTORICO] Tentativa %lu | WiFi=%d RSSI=%d dBm | pendentes=%u/24\n",
                      (unsigned long)tentativaApi.falhas + 1, WiFi.status(), WiFi.RSSI(), quantidade);
        unsigned long inicio = millis();
        EventoHistorico evento;
        evento.slotId = pendente.slotId;
        evento.quantidadeRetirada = pendente.quantidadeRetirada;
        evento.status = pendente.status;
        evento.eventId = pendente.eventId;
        String resposta;
        xSemaphoreTake(mutexHttps, portMAX_DELAY);
        int codigo = envioPermitido() ? enviarHistorico(evento, resposta) : -1;
        liberarHttps();
        Serial.printf("[HISTORICO] Duracao: %lu ms\n", millis() - inicio);
        sucesso = codigo == 200 || codigo == 201;
        if (respostaHistoricoTemporaria(codigo)) {
            Serial.println("[HISTORICO] Falha temporaria. Evento mantido para reenvio.");
        } else if (!sucesso) {
            rejeicaoPendente = codigo;
            respostaRejeitada = resposta;
        }
    }
    if (rejeicaoPendente && !rejeitado) {
        sucesso = arquivarRejeicaoHistorico(caminhoRejeicao, pendente, rejeicaoPendente, respostaRejeitada);
        rejeitado = sucesso;
        if (sucesso) {
            Serial.printf("[HISTORICO] HTTP %d arquivado em %s.\n", rejeicaoPendente, caminhoRejeicao.c_str());
            rejeicaoPendente = 0;
            respostaRejeitada = "";
        } else {
            Serial.println("[HISTORICO] Arquivamento falhou; nova tentativa apenas local.");
        }
    }
    xSemaphoreTake(mutexEnvios, portMAX_DELAY);
    if (sucesso) {
        historicoEntregue = true;
        if (historicoEmRetentativa) {
            historicoEmRetentativa--;
            memmove(filaHistorico.eventos, filaHistorico.eventos + 1,
                    (filaHistorico.quantidade - 1) * sizeof(pendente));
            if (!salvarRetentativasApi()) {
                memmove(filaHistorico.eventos + 1, filaHistorico.eventos,
                        (filaHistorico.quantidade - 1) * sizeof(pendente));
                filaHistorico.eventos[0] = pendente;
                historicoEmRetentativa++;
                sucesso = false;
                Serial.println("[HISTORICO] Falha ao registrar a baixa no LittleFS; sem novo POST nesta sessao.");
            }
        } else {
            memmove(filaHistorico.eventos, filaHistorico.eventos + 1,
                    (filaHistorico.quantidade - 1) * sizeof(pendente));
        }
        if (sucesso) {
            filaHistorico.quantidade--;
            historicoEntregue = false;
            Serial.printf("[HISTORICO] %s. Pendentes: %u/24\n",
                          rejeitado ? "Rejeicao removida da fila" : "Entrega confirmada",
                          (unsigned)filaHistorico.quantidade);
        }
    } else if (!historicoEmRetentativa) {
        historicoEmRetentativa = 1;
        registrarRetentativasApi();
    }
    xSemaphoreGive(mutexEnvios);
    reagendarTentativa(tentativaApi, sucesso);
}

void processarTelegramPendente() {
    if (!tentativaVenceu(tentativaTelegram) || !envioPermitido()) return;
    xSemaphoreTake(mutexEnvios, portMAX_DELAY);
    if (!quantidadeAvisosTelegram) {
        xSemaphoreGive(mutexEnvios);
        return;
    }
    AvisoTelegram aviso = avisosTelegram[inicioFilaTelegram];
    String chatId = chatIdRemedio;
    int quantidade = quantidadeAvisosTelegram;
    xSemaphoreGive(mutexEnvios);
    if (xSemaphoreTake(mutexHttps, 0) != pdTRUE) return;
    xSemaphoreTake(mutexEnvios, portMAX_DELAY);
    bool aindaPendente = quantidadeAvisosTelegram && avisosTelegram[inicioFilaTelegram].id == aviso.id;
    xSemaphoreGive(mutexEnvios);
    if (!aindaPendente || !envioPermitido()) {
        liberarHttps();
        return;
    }
    Serial.printf("[TELEGRAM] Tentativa %lu | WiFi=%d RSSI=%d dBm | pendentes=%d/24\n",
                  (unsigned long)tentativaTelegram.falhas + 1, WiFi.status(), WiFi.RSSI(), quantidade);
    unsigned long inicio = millis();
    bool sucesso = enviarTelegram(aviso.texto, chatId);
    liberarHttps();
    Serial.printf("[TELEGRAM] Duracao: %lu ms\n", millis() - inicio);
    xSemaphoreTake(mutexEnvios, portMAX_DELAY);
    aindaPendente = quantidadeAvisosTelegram && avisosTelegram[inicioFilaTelegram].id == aviso.id;
    if (sucesso && aindaPendente) {
        avisosTelegram[inicioFilaTelegram] = AvisoTelegram();
        inicioFilaTelegram = (inicioFilaTelegram + 1) % 24;
        quantidadeAvisosTelegram--;
    }
    xSemaphoreGive(mutexEnvios);
    reagendarTentativa(tentativaTelegram, sucesso || !aindaPendente);
}

void persistirRetentativasOffline() {
    static TentativaEnvio tentativaArquivo;
    xSemaphoreTake(mutexEnvios, portMAX_DELAY);
    if (WiFi.status() != WL_CONNECTED) {
        if (historicoEmRetentativa < filaHistorico.quantidade) {
            historicoEmRetentativa = filaHistorico.quantidade;
            retentativasAlteradas = true;
        }
        if (agendaApi.pendente && !agendaEmRetentativa) {
            agendaEmRetentativa = true;
            retentativasAlteradas = true;
        }
    }
    if (retentativasAlteradas && tentativaVenceu(tentativaArquivo)) {
        bool salvo = salvarRetentativasApi();
        if (!salvo) Serial.println("[API] Retentativas ainda em RAM; falha no LittleFS.");
        reagendarTentativa(tentativaArquivo, salvo);
    }
    xSemaphoreGive(mutexEnvios);
}

void executarEnvios(void*) {
    for (;;) {
        if (arquivoRetentativasDisponivel) {
            persistirRetentativasOffline();
            processarHistoricoPendente();
            processarDesativacoesApi();
            processarAgendaApiPendente();
        }
        vTaskDelay(pdMS_TO_TICKS(100));
    }
}

void executarEnviosTelegram(void*) {
    for (;;) {
        processarTelegramPendente();
        vTaskDelay(pdMS_TO_TICKS(100));
    }
}


bool conferenciaAtiva() {
    for (int i = 0; i < 3; i++) {
        if (conferencias[i].ativa) return true;
    }
    return false;
}

bool rejeitarDuranteConferencia() {
    if (modoManual) return false;
    bool pendente = conferenciaAtiva();
    for (int i = 0; i < 3; i++) {
        if (tiposErro[i]) pendente = true;
    }
    if (pendente) server.send(409, "text/plain", "Ative o modo de devolucao/retirada na pagina para corrigir e recalibrar.");
    return pendente;
}

bool medicaoDisponivel(int slot) {
    return medicoes[slot].valida && millis() - medicoes[slot].ultimaAmostra < SENSOR_TIMEOUT_MS;
}

bool slotVazio(int slot) {
    return medicaoDisponivel(slot) && medicoes[slot].estavel && round(medicoes[slot].quantidade) == 0;
}

void atualizarSinalizacao() {
    unsigned long agora = millis();
    bool bloqueado = bloqueioPorAcrescimo();
    sinalErro = false;
    int slotSomErro = -1;
    int prioridadeSomErro = 0;
    for (int i = 0; i < 3; i++) erroLed[i] = false;
    for (int i = 0; i < 3; i++) {
        if (tiposErro[i] == SEM_ERRO || agora - inicioSinalErro[i] >= ERRO_MS) erroSinalizando[i] = false;
        if (!erroSinalizando[i]) continue;
        sinalErro = true;
        int prioridade = tiposErro[i] == FALTA_DOSE ? 1 : (tiposErro[i] == EXCESSO_DOSE ? 2 : 3);
        if (prioridade > prioridadeSomErro) {
            prioridadeSomErro = prioridade;
            slotSomErro = i;
        }
        for (int led = 0; led < 3; led++) {
            if (erroPiscarTodos[i] || led == i) erroLed[led] = true;
        }
    }
    if (sinalAviso && agora - inicioAviso >= AVISO_MS) sinalAviso = false;
    if (sinalSucesso && agora - inicioSucesso >= SUCESSO_MS) sinalSucesso = false;
    int tom = 0;
    if (!modoManual) {
        if (bloqueado) {
            sinalErro = true;
            tom = TOM_ERRO;
        } else if (slotSomErro >= 0) {
            unsigned long decorrido = agora - inicioSinalErro[slotSomErro];
            if (tiposErro[slotSomErro] == FALTA_DOSE) {
                // Grave e pausado: 200 ms ligado, 300 ms em silencio.
                tom = decorrido % 500 < 200 ? TOM_FALTA_DOSE : 0;
            } else if (tiposErro[slotSomErro] == EXCESSO_DOSE) {
                // Mais agudo e rapido: 150 ms ligado, 150 ms em silencio.
                tom = decorrido % 300 < 150 ? TOM_EXCESSO_DOSE : 0;
            } else {
                tom = TOM_ERRO; // erros criticos mantem o som continuo atual
            }
        } else if (sinalSucesso) {
            unsigned long decorrido = agora - inicioSucesso;
            if (decorrido < PASSO_SUCESSO_MS) tom = TOM_SUCESSO_1;
            else if (decorrido >= 2 * PASSO_SUCESSO_MS) tom = TOM_SUCESSO_2;
        } else if (sinalAviso) {
            tom = TOM_AVISO;
        }
    }
    if (tom != tomAtual) {
        ledcWriteTone(BUZZER_CANAL, tom);
        tomAtual = tom;
    }

    for (int i = 0; i < 3; i++) {
        bool aceso = conferencias[i].ativa;
        if (sinalErro && erroLed[i]) aceso = ((agora - inicioErro) / 250) % 2 == 0;
        if (bloqueado) {
            aceso = acrescimosPendentes[i].ativo && ((agora - inicioSinalErro[i]) / 250) % 2 == 0;
        }
        if (modoManual) aceso = false;
        digitalWrite(LED_PINS[i], aceso ? HIGH : LOW);
    }
}

void sinalizarSucesso() {
    sinalAviso = false;
    sinalSucesso = true;
    inicioSucesso = millis();
    atualizarSinalizacao();
}

void sinalizarErro(int slot, bool todos = false) {
    erroSinalizando[slot] = true;
    erroPiscarTodos[slot] = todos;
    inicioSinalErro[slot] = millis();
    inicioErro = inicioSinalErro[slot];
    sinalAviso = false; // nao retomar um aviso normal antigo ao corrigir o erro
    atualizarSinalizacao();
}

void iniciarConferencia(int slot, const String& nome, int dose) {
    if (conferencias[slot].ativa) {
        avisarTelegram("Novo horario de " + nome + ": a retirada anterior ainda esta pendente. Nao foi iniciada outra conferencia.");
        return;
    }
    if (dose <= 0 || dose > COMPRIMIDOS_MAX || !medicaoDisponivel(slot) || !medicoes[slot].estavel) {
        avisarTelegram("Nao foi possivel conferir a retirada de " + nome +
                       ". Verifique a dose cadastrada, a calibracao e a estabilidade da balanca.");
        return;
    }

    // Para detectar o slot errado, precisamos de referencia em todos os slots ativos.
    for (int i = 0; i < 3; i++) {
        if (!slotAtivo(i)) continue;
        if (!medicaoDisponivel(i) || !medicoes[i].estavel) {
            avisarTelegram("Nao foi possivel iniciar a conferencia: balanca do slot " + String(i + 1) + " sem leitura estavel/calibracao. Retirada nao confirmada.");
            return;
        }
    }

    // Uma correcao pendente precisa ser resolvida antes de outra conferencia.
    if (tiposErro[slot]) {
        avisarTelegram("Corrija primeiro o slot " + String(slot + 1) + ". Nao foi possivel iniciar esta conferencia.");
        return;
    }
    ConferenciaSlot& c = conferencias[slot];
    c.nome = nome;
    c.dose = dose;
    c.referencia = medicoes[slot].quantidade;
    c.retirada = 0;
    c.houveDoseIncorreta = false;
    c.falhaHistoricoRegistrada = false;
    c.ultimaMovimentacao = millis();
    c.ativa = true;
    observarSlot[slot] = true;
    atualizarSinalizacao();
}

void ativarModoManual() {
    if (modoManual || bloqueioPorAcrescimo()) return;
    modoManual = true;
    if (mutexEnvios) {
        xSemaphoreTake(mutexEnvios, portMAX_DELAY);
        permitirEnvios = false; // Pausa novos envios; uma requisicao ja iniciada pode terminar.
        xSemaphoreGive(mutexEnvios);
    }
    finalizandoManual = false;
    agendaProvisoriaValida = false;
    motivoModo = "Modo manual ativo — salve e calibre para voltar ao normal.";
    nomesAgendaManual[0] = nomeSlot1;
    nomesAgendaManual[1] = nomeSlot2;
    nomesAgendaManual[2] = nomeSlot3;
    for (int i = 0; i < 3; i++) {
        ConferenciaSlot& c = conferencias[i];
        if (c.ativa) horariosPendentes[i].push_front({c.nome, c.dose, c.instanteMin, true});
        c = ConferenciaSlot();
        retiradaIndevidaHistoricoRegistrada[i] = false;
        tiposErro[i] = SEM_ERRO;
        erroSinalizando[i] = false;
        inicioCorrecaoErro[i] = 0;
        erroLed[i] = false;
    }
    sinalErro = false;
    sinalAviso = false;
    sinalSucesso = false;
    aguardandoProximoAviso = false;
    verificarAgendaHorarios();
    atualizarSinalizacao();
}

int horaStringParaMinutos(const String& valor) {
    if (valor.length() != 5 || valor.indexOf(':') != 2) {
        return -1;
    }

    for (int i = 0; i < 5; i++) {
        if (i != 2 && (valor[i] < '0' || valor[i] > '9')) return -1;
    }

    int hora = valor.substring(0, 2).toInt();
    int minuto = valor.substring(3, 5).toInt();

    if (hora < 0 || hora > 23 || minuto < 0 || minuto > 59) {
        return -1;
    }

    return (hora * 60) + minuto;
}

// Recebe horarios separados por virgula. Nao aceita vazios ou repetidos.
bool converterHorarios(const String& texto, int horarios[], int& quantidade) {
    quantidade = 0;
    if (texto.length() == 0 || texto.length() > MAX_HORARIOS * 6 - 1) return false;

    int inicio = 0;
    while (inicio <= (int)texto.length()) {
        if (quantidade >= MAX_HORARIOS) return false;

        int fim = texto.indexOf(',', inicio);
        if (fim < 0) fim = texto.length();
        int minutos = horaStringParaMinutos(texto.substring(inicio, fim));
        if (minutos < 0) return false;

        for (int i = 0; i < quantidade; i++) {
            if (horarios[i] == minutos) return false;
        }

        horarios[quantidade++] = minutos;
        inicio = fim + 1;
    }
    return true;
}

// Uma dose inteira positiva para cada horario, na mesma ordem da lista.
bool converterDoses(const String& texto, int doses[], int qtdHorarios) {
    if (texto.length() == 0 || texto.length() > MAX_HORARIOS * 11 - 1) return false;

    int inicio = 0;
    int quantidade = 0;
    while (inicio <= (int)texto.length()) {
        if (quantidade >= qtdHorarios) return false;
        int fim = texto.indexOf(',', inicio);
        if (fim < 0) fim = texto.length();
        String valor = texto.substring(inicio, fim);
        if (valor.length() == 0 || valor.length() > 10) return false;

        int dose = 0;
        for (unsigned int i = 0; i < valor.length(); i++) {
            if (valor[i] < '0' || valor[i] > '9') return false;
            int digito = valor[i] - '0';
            if (dose > (INT_MAX - digito) / 10) return false;
            dose = dose * 10 + digito;
        }
        if (dose == 0) return false;

        doses[quantidade++] = dose;
        inicio = fim + 1;
    }
    return quantidade == qtdHorarios;
}

void carregarDoses(const char* chave, int doses[], int qtdHorarios) {
    int salvas[MAX_HORARIOS];
    bool validas = converterDoses(prefs.getString(chave, ""), salvas, qtdHorarios);
    // Zero indica uma configuracao antiga, ainda sem dose cadastrada.
    for (int i = 0; i < MAX_HORARIOS; i++) {
        doses[i] = validas && i < qtdHorarios ? salvas[i] : 0;
    }
}

// Preserva o dia de disparo dos horarios que continuaram na lista.
void atualizarHorarios(const int novos[], const int novasDoses[], int quantidade,
                       int horarios[], int doses[], int& qtdAtual, long dias[]) {
    long diasMantidos[MAX_HORARIOS];
    for (int i = 0; i < quantidade; i++) {
        diasMantidos[i] = -1;
        for (int j = 0; j < qtdAtual; j++) {
            if (novos[i] == horarios[j]) diasMantidos[i] = dias[j];
        }
    }

    for (int i = 0; i < quantidade; i++) {
        horarios[i] = novos[i];
        doses[i] = novasDoses[i];
        dias[i] = diasMantidos[i];
    }
    qtdAtual = quantidade;
}

void carregarHorarios(const char* chaveLista, const char* chaveAntiga,
                      int horarios[], int& quantidade, long dias[]) {
    quantidade = 0;
    if (prefs.isKey(chaveLista)) {
        if (!converterHorarios(prefs.getString(chaveLista, ""), horarios, quantidade)) {
            quantidade = 0;
        }
    } else {
        int antigo = prefs.getInt(chaveAntiga, -1);
        if (antigo >= 0 && antigo < 1440) {
            horarios[0] = antigo;
            quantidade = 1;
        }
    }

    for (int i = 0; i < MAX_HORARIOS; i++) dias[i] = -1;
}

// Confere a transacao e os campos: rtc.now() nao informa falha de leitura.
bool lerRTCValidado(DateTime& agora) {
    Wire.beginTransmission(0x68);
    Wire.write((uint8_t)0);
    if (Wire.endTransmission(false) != 0 || Wire.requestFrom((uint8_t)0x68, (uint8_t)7) != 7) return false;
    uint8_t dados[7];
    for (int i = 0; i < 7; i++) dados[i] = Wire.read();
    if (dados[0] & 0x80) return false; // oscilador parado
    int valores[7];
    for (int i = 0; i < 7; i++) {
        if ((dados[i] & 0x0f) > 9 || (dados[i] >> 4) > 9) return false;
        valores[i] = (dados[i] >> 4) * 10 + (dados[i] & 0x0f);
    }
    // O RTC e configurado em formato de 24 horas por rtc.adjust().
    if (valores[0] > 59 || valores[1] > 59 || valores[2] > 23 ||
        valores[3] > 7 || valores[4] < 1 || valores[4] > 31 ||
        valores[5] < 1 || valores[5] > 12) return false;
    agora = DateTime(2000 + valores[6], valores[5], valores[4], valores[2], valores[1], valores[0]);
    return agora.isValid();
}

bool obterHoraAtual(DateTime& agora) {
    if (rtcOk) {
        if (lerRTCValidado(agora)) return true;
        rtcOk = false;
    }
    struct tm timeinfo;
    if (!getLocalTime(&timeinfo, 10)) return false;
    agora = DateTime(timeinfo.tm_year + 1900, timeinfo.tm_mon + 1, timeinfo.tm_mday,
                     timeinfo.tm_hour, timeinfo.tm_min, timeinfo.tm_sec);
    return agora.isValid();
}

String lerConfiguracaoFormulario(SlotFormulario formulario[]) {
    bool alterouSlot = false;
    bool mantemSlotAtivo = false;
    uint8_t desativacoes = consultarDesativacoesPendentes();
    for (int i = 0; i < 3; i++) {
        String numero = String(i + 1);
        SlotFormulario& slot = formulario[i];
        bool configurar = server.arg("configurarSlot" + numero) == "1";
        slot.desativar = server.arg("desativarSlot" + numero) == "1";
        if (slot.desativar && (!modoManual || !slotAtivo(i) || configurar)) {
            return "Slot " + numero + ": desative apenas slots ativos no modo de reposicao, sem marcar a calibracao do mesmo slot.";
        }
        if (configurar && (desativacoes & (1 << i))) {
            return "Slot " + numero + ": aguarde a API confirmar a desativacao antes de reativar.";
        }
        alterouSlot |= configurar || slot.desativar;
        mantemSlotAtivo |= configurar || (slotAtivo(i) && !slot.desativar);
        if (!configurar) continue;

        slot.nome = server.arg("nomeComprimido" + numero);
        slot.nome.trim();
        slot.horarios = server.arg("slotHorario" + numero);
        slot.doses = server.arg("slotDose" + numero);

        int quantidade[1], minutos[MAX_HORARIOS], doses[MAX_HORARIOS], total;
        if (slot.nome.length() == 0 || slot.nome.length() > 100 ||
            !converterDoses(server.arg("balanca" + numero), quantidade, 1) ||
            !converterHorarios(slot.horarios, minutos, total) ||
            !converterDoses(slot.doses, doses, total)) {
            return "Slot " + numero + ": informe nome, quantidade para calibracao e de 1 a 6 horarios com doses validas.";
        }
        slot.quantidade = quantidade[0];
    }

    if (!alterouSlot) return "Selecione pelo menos um slot para configurar ou desativar.";
    return mantemSlotAtivo ? "" : "Mantenha pelo menos um slot ativo.";
}

void limparSlotDesativado(int i) {
    const SlotConfiguravel& slot = slots[i];
    slot.nome = "";
    slot.quantidadeHorarios = 0;
    for (int j = 0; j < MAX_HORARIOS; j++) {
        slot.horarios[j] = 0;
        slot.doses[j] = 0;
        slot.dias[j] = -1;
    }
    conferencias[i] = ConferenciaSlot();
    observarSlot[i] = false;

    String prefixo = "slot" + String(i + 1);
    String horarios = prefixo + "_horarios";
    String doses = prefixo + "_doses";
    String horarioAntigo = prefixo + "_hora_min";
    if (prefs.isKey(slot.chaveNome)) prefs.remove(slot.chaveNome);
    if (prefs.isKey(horarios.c_str())) prefs.remove(horarios.c_str());
    if (prefs.isKey(doses.c_str())) prefs.remove(doses.c_str());
    if (prefs.isKey(horarioAntigo.c_str())) prefs.remove(horarioAntigo.c_str());
}

bool confirmarConfiguracaoLocal() {
    uint8_t desativar = 0;
    uint8_t reconfigurados = 0;
    for (int i = 0; i < 3; i++) {
        const SlotFormulario& formulario = slotsProvisorios[i];
        if (formulario.desativar) desativar |= 1 << i;
        if (formulario.quantidade == 0) continue;

        const SlotConfiguravel& slot = slots[i];
        int minutos[MAX_HORARIOS], doses[MAX_HORARIOS], total;
        if (!converterHorarios(formulario.horarios, minutos, total) ||
            !converterDoses(formulario.doses, doses, total)) return false;

        String prefixo = "slot" + String(i + 1);
        if (prefs.putString(slot.chaveNome, formulario.nome) == 0 ||
            prefs.putDouble(slot.chaveFator, formulario.fator) != sizeof(double) ||
            prefs.putLong(slot.chaveOffset, slot.celula.get_offset()) != sizeof(long) ||
            prefs.putString((prefixo + "_doses").c_str(), formulario.doses) == 0 ||
            prefs.putString((prefixo + "_horarios").c_str(), formulario.horarios) == 0) {
            return false;
        }

        if (slotEmVigilancia(i)) {
            if (!mutexEnvios) return false;
            xSemaphoreTake(mutexEnvios, portMAX_DELAY);
            uint8_t vigilancia = slotsEmVigilancia & ~(1 << i);
            bool salvo = salvarDesativacoes(vigilancia, desativacoesPendentes);
            if (salvo) slotsEmVigilancia = vigilancia;
            xSemaphoreGive(mutexEnvios);
            if (!salvo) return false;
        }

        reconfigurados |= 1 << i;
        slot.nome = formulario.nome;
        slot.fator = formulario.fator;
        slot.calibrado = true;
        atualizarHorarios(minutos, doses, total, slot.horarios, slot.doses, slot.quantidadeHorarios, slot.dias);
    }
    if (desativar != 0) {
        if (!mutexEnvios) return false;
        xSemaphoreTake(mutexEnvios, portMAX_DELAY);
        uint8_t vigilancia = slotsEmVigilancia | desativar;
        uint8_t pendentes = desativacoesPendentes | desativar;
        bool salvo = salvarDesativacoes(vigilancia, pendentes);
        if (salvo) {
            slotsEmVigilancia = vigilancia;
            desativacoesPendentes = pendentes;
        }
        xSemaphoreGive(mutexEnvios);
        if (!salvo) return false;
        for (int i = 0; i < 3; i++) {
            if (desativar & (1 << i)) limparSlotDesativado(i);
        }
    }
    limparLembretesPendentes(reconfigurados | desativar);
    return true;
}

// cJSON ja faz parte do framework ESP32; nao requer uma biblioteca adicional.
int enviarConfiguracaoHttps(const char* metodo, const String& rota,
                            const cJSON* dados, String& resposta) {
    String corpo;
    if (dados) {
        char* json = cJSON_PrintUnformatted(dados);
        if (!json) {
            Serial.println("[CONFIG API] Sem memoria para preparar o JSON.");
            return 0;
        }
        corpo = json;
        cJSON_free(json);
        if (corpo.length() == 0) return 0;
    }
    WiFiClientSecure client;
    client.setInsecure();
    client.setHandshakeTimeout(5);
    HTTPClient http;
    http.setConnectTimeout(5000);
    http.setTimeout(5000);
    if (!http.begin(client, String(AUTODOSE_API_URL) + rota)) {
        Serial.println("[CONFIG API] Falha ao iniciar HTTPS: " + rota);
        return 0;
    }
    http.addHeader("Content-Type", "application/json");
    Serial.printf("[CONFIG API] %s %s\n", metodo, rota.c_str());
    if (dados) Serial.println("[CONFIG API] BODY: " + corpo);
    unsigned long inicioHttp = iniciarHttp("CONFIG API");
    int codigo = http.sendRequest(metodo, corpo);
    Serial.printf("[CONFIG API] Tempo ate retorno HTTP: %lu ms\n", millis() - inicioHttp);
    unsigned long inicioCorpo = millis();
    resposta = codigo > 0 ? http.getString() : HTTPClient::errorToString(codigo);
    registrarCorpoHttp("CONFIG API", inicioCorpo);
    Serial.printf("[CONFIG API] HTTP: %d\n", codigo);
    Serial.println("[CONFIG API] RESPOSTA: " + resposta);
    http.end();
    if (codigo != 200 && codigo != 201 && codigo != 204) Serial.println("[CONFIG API] Requisicao sem sucesso. Configuracao local mantida.");
    return codigo;
}

int requisicaoConfiguracaoApi(const char* metodo, const String& rota,
                             const cJSON* dados, String& resposta) {
    resposta = "";
    processarHistoricoPendente();
    xSemaphoreTake(mutexHttps, portMAX_DELAY);
    int codigo = 0;
    if (revisaoEmEnvio && !agendaApiAtual(revisaoEmEnvio)) codigo = -1001;
    else if (envioPermitido()) codigo = enviarConfiguracaoHttps(metodo, rota, dados, resposta);
    liberarHttps();
    return codigo;
}

bool consultarSlotsExistentesApi(bool existentes[]) {
    String resposta;
    if (requisicaoConfiguracaoApi("GET", "/slots", nullptr, resposta) != 200) return false;
    cJSON* lista = cJSON_Parse(resposta.c_str());
    bool valida = cJSON_IsArray(lista);
    const cJSON* item = nullptr;
    cJSON_ArrayForEach(item, lista) {
        const cJSON* id = cJSON_GetObjectItemCaseSensitive(item, "id");
        if (!cJSON_IsNumber(id) || id->valueint < 1 || id->valueint > 3 || id->valueint != id->valuedouble) {
            valida = false;
            break;
        }
        existentes[id->valueint - 1] = true;
    }
    cJSON_Delete(lista);
    return valida;
}

// Atualiza um slot usando o mesmo contrato de cadastro e atualizacao.
bool sincronizarSlotApi(const AgendaApiPendente& alvo, int i, int& codigo) {
    bool selecionado = alvo.slotsSelecionados & (1 << i);
    if (!selecionado) {
        bool existem[3] = {};
        if (!consultarSlotsExistentesApi(existem)) { codigo = 0; return false; }
        if (existem[i]) return true;
    }

    cJSON* dados = cJSON_CreateObject();
    bool preparado = dados &&
        (selecionado ? cJSON_AddStringToObject(dados, "name", alvo.nomesSlots[i]) : cJSON_AddNullToObject(dados, "name")) &&
        cJSON_AddNumberToObject(dados, "quantity", alvo.quantidadesSlots[i]) &&
        cJSON_AddStringToObject(dados, "slot_status", selecionado ? "ATIVO" : "INATIVO");
    if (!preparado) {
        cJSON_Delete(dados);
        codigo = 0;
        return false;
    }

    String resposta;
    codigo = selecionado ? requisicaoConfiguracaoApi("PUT", "/slots/" + String(i + 1), dados, resposta) : 404;
    if (codigo == 404) {
        codigo = requisicaoConfiguracaoApi("POST", "/slots", dados, resposta);
        if (codigo == 201) {
            cJSON* cadastrado = cJSON_Parse(resposta.c_str());
            const cJSON* id = cJSON_GetObjectItemCaseSensitive(cadastrado, "id");
            if (!cJSON_IsNumber(id) || id->valuedouble != i + 1) codigo = -1002;
            cJSON_Delete(cadastrado);
        } else {
            cJSON_Delete(dados);
            return false;
        }
    }
    cJSON_Delete(dados);
    return codigo == 200 || codigo == 201 || codigo == 204;
}

// Acesso a agendaApi/prefsAgendaApi protegido pelo mutexEnvios.
void inicializarAgendaApi() {
    if (!mutexEnvios) return;
    armazenamentoAgendaApiOk = prefsAgendaApi.begin("agenda-api", false);
    if (!armazenamentoAgendaApiOk) {
        estadoAgendaApi = "Agenda: armazenamento indisponivel; pendencias somente em RAM.";
        return;
    }
    size_t tamanho = prefsAgendaApi.getBytesLength("agenda");
    if (!tamanho) return;
    AgendaApiPendente salva;
    bool valida = false;
    if (tamanho == sizeof(AgendaApiAnterior)) {
        AgendaApiAnterior anterior;
        valida = prefsAgendaApi.getBytes("agenda", &anterior, sizeof(anterior)) == sizeof(anterior) && anterior.versao == 1;
        if (valida) static_cast<AgendaApiAnterior&>(salva) = anterior;
    } else if (tamanho == sizeof(salva)) {
        valida = prefsAgendaApi.getBytes("agenda", &salva, sizeof(salva)) == sizeof(salva) && salva.versao == 2;
        valida = valida && salva.slotsPendentes <= 7 && salva.slotsSelecionados <= 7;
        for (int i = 0; valida && i < 3; i++) {
            valida = memchr(salva.nomesSlots[i], '\0', sizeof(salva.nomesSlots[i])) != nullptr;
        }
    }
    salva.versao = 2;
    for (int i = 0; valida && i < 3 && salva.pendente; i++) {
        valida = salva.quantidades[i] >= 0 && salva.quantidades[i] <= MAX_HORARIOS;
        for (int j = 0; valida && j < salva.quantidades[i]; j++) {
            valida = salva.minutos[i][j] >= 0 && salva.minutos[i][j] < 1440 && salva.doses[i][j] > 0;
            for (int k = 0; k < j; k++) if (salva.minutos[i][k] == salva.minutos[i][j]) valida = false;
        }
    }
    if (!valida) {
        estadoAgendaApi = "Agenda: pendencia salva invalida. Salve e calibre novamente.";
        return;
    }
    for (int i = 0; i < 3; i++) {
        if (slotEmVigilancia(i)) {
            salva.quantidades[i] = 0;
            salva.slotsPendentes &= ~(1 << i);
        }
    }
    agendaApi = salva;
    agendaApiBloqueada = salva.cadastroInvalido;
    if (agendaApiBloqueada) {
        estadoAgendaApi = "Slots: API retornou outro ID no cadastro. Confira os IDs antes de salvar novamente.";
        return;
    }
    estadoAgendaApi = agendaApi.pendente ? "Agenda: sincronizacao pendente restaurada." : "Agenda: sincronizada com a API.";
}

bool guardarBackupNvs(Preferences& origem, const char* chave, const char* caminho) {
    if (!origem.isKey(chave)) return true;
    size_t tamanho = origem.getBytesLength(chave);
    if (!tamanho) return false;
    uint8_t* dados = static_cast<uint8_t*>(malloc(tamanho));
    if (!dados) return false;
    bool leu = origem.getBytes(chave, dados, tamanho) == tamanho;
    File arquivo;
    if (leu) arquivo = LittleFS.open(caminho, "w");
    bool gravou = arquivo && arquivo.write(dados, tamanho) == tamanho;
    arquivo.close();
    if (gravou) arquivo = LittleFS.open(caminho, "r");
    bool conferiu = arquivo && arquivo.size() == tamanho && conferirArquivo(arquivo, dados, tamanho);
    arquivo.close();
    free(dados);
    return conferiu;
}

bool arquivarRetentativasAnteriores(File& origem) {
    const char* caminho = "/api-retry-v1.bak";
    if (!origem.seek(0)) return false;
    size_t tamanho = origem.size();
    const char* temporario = "/api-retry-v1.tmp";
    bool jaExiste = LittleFS.exists(caminho);
    if (!jaExiste) {
        File copia = LittleFS.open(temporario, "w");
        if (!copia) return false;
        for (size_t i = 0; i < tamanho; i++) {
            int byte = origem.read();
            if (byte < 0 || copia.write(static_cast<uint8_t>(byte)) != 1) return false;
        }
        copia.close();
    }
    File backup = LittleFS.open(jaExiste ? caminho : temporario, "r");
    if (!backup || backup.size() != tamanho || !origem.seek(0)) return false;
    for (size_t i = 0; i < tamanho; i++) {
        int byte = origem.read();
        if (byte < 0 || backup.read() != byte) return false;
    }
    backup.close();
    return jaExiste || LittleFS.rename(temporario, caminho);
}

bool restaurarRetentativasApi() {
    File arquivo = LittleFS.open(arquivoRetentativas, "r");
    CabecalhoRetentativas cabecalho;
    if (!arquivo || arquivo.read(reinterpret_cast<uint8_t*>(&cabecalho), sizeof(cabecalho)) != sizeof(cabecalho) ||
        (cabecalho.versao != 1 && cabecalho.versao != 2) || cabecalho.quantidade > 24 || cabecalho.temAgenda > 1) return false;
    bool legado = cabecalho.versao == 1;
    size_t bytes = cabecalho.quantidade * (legado ? sizeof(HistoricoAnterior) : sizeof(HistoricoPendente));
    FilaHistoricoPersistente historico;
    AgendaApiPendente agenda;
    if (arquivo.size() != sizeof(cabecalho) + bytes + (cabecalho.temAgenda ? sizeof(agenda) : 0)) return false;
    if (legado) {
        if (!arquivarRetentativasAnteriores(arquivo) || !arquivo.seek(sizeof(cabecalho) + bytes)) return false;
    } else if (bytes && arquivo.read(reinterpret_cast<uint8_t*>(historico.eventos), bytes) != bytes) {
        return false;
    }
    if (cabecalho.temAgenda && arquivo.read(reinterpret_cast<uint8_t*>(&agenda), sizeof(agenda)) != sizeof(agenda)) return false;
    arquivo.close();
    if (legado) {
        Serial.printf("[HISTORICO] %u pendencia(s) sem event_id arquivada(s) para conferencia.\n", (unsigned)cabecalho.quantidade);
        cabecalho.quantidade = 0;
    }
    for (uint32_t i = 0; i < cabecalho.quantidade; i++) {
        const auto& evento = historico.eventos[i];
        if (evento.slotId < 1 || evento.slotId > 3 || evento.quantidadeRetirada < 0 ||
            !memchr(evento.status, '\0', sizeof(evento.status)) || !idHistoricoValido(evento.eventId)) return false;
    }
    if (cabecalho.temAgenda) {
        if (agenda.versao != 2 || !agenda.pendente || agenda.slotsPendentes > 7 || agenda.slotsSelecionados > 7) return false;
        for (int i = 0; i < 3; i++) {
            if (agenda.quantidades[i] < 0 || agenda.quantidades[i] > MAX_HORARIOS ||
                !memchr(agenda.nomesSlots[i], '\0', sizeof(agenda.nomesSlots[i]))) return false;
            for (int j = 0; j < agenda.quantidades[i]; j++) {
                if (agenda.minutos[i][j] < 0 || agenda.minutos[i][j] >= 1440 || agenda.doses[i][j] <= 0) return false;
            }
            if (slotEmVigilancia(i)) {
                agenda.quantidades[i] = 0;
                agenda.slotsPendentes &= ~(1 << i);
            }
        }
    }
    historico.quantidade = cabecalho.quantidade;
    filaHistorico = historico;
    historicoEmRetentativa = historico.quantidade;
    agendaApi = agenda;
    agendaEmRetentativa = cabecalho.temAgenda;
    agendaApiBloqueada = agenda.cadastroInvalido;
    if (agendaEmRetentativa) estadoAgendaApi = agendaApiBloqueada ?
        "Slots: cadastro rejeitado. Confira os IDs antes de salvar." : "Agenda: retentativa restaurada.";
    Serial.printf("[HISTORICO] Pendencias restauradas: %u/24\n", (unsigned)historico.quantidade);
    if (legado) {
        arquivoRetentativasDisponivel = true;
        if (!salvarRetentativasApi()) return false;
    }
    return true;
}

void inicializarRetentativasApi() {
    mutexEnvios = xSemaphoreCreateMutex();
    if (!mutexEnvios) {
        Serial.println("[ENVIOS] ERRO: sem memoria para criar mutex.");
        return;
    }
    if (LittleFS.exists(arquivoRetentativas)) {
        arquivoRetentativasDisponivel = restaurarRetentativasApi();
        if (!arquivoRetentativasDisponivel) {
            Serial.println("[API] Arquivo de retentativas invalido; envios da API pausados e dados preservados.");
            return;
        }
        armazenamentoEnviosOk = prefsEnvios.begin("envios", false);
        armazenamentoAgendaApiOk = prefsAgendaApi.begin("agenda-api", false);
    } else {
        inicializarPendencias();
        inicializarAgendaApi();
        // A abertura e separada da validade do conteudo legado.
        if (!armazenamentoEnviosOk) {
            prefsEnvios.end();
            armazenamentoEnviosOk = prefsEnvios.begin("envios", false);
        }
        bool backup = armazenamentoEnviosOk && armazenamentoAgendaApiOk &&
            guardarBackupNvs(prefsEnvios, "fila", "/nvs-fila.bak") &&
            guardarBackupNvs(prefsEnvios, "fila_v2", "/nvs-fila-v2.bak") &&
            guardarBackupNvs(prefsAgendaApi, "agenda", "/nvs-agenda.bak");
        historicoEmRetentativa = filaHistorico.quantidade;
        agendaEmRetentativa = agendaApi.pendente;
        arquivoRetentativasDisponivel = backup;
        if (!backup || !salvarRetentativasApi() || !restaurarRetentativasApi()) {
            arquivoRetentativasDisponivel = false;
            Serial.println("[API] Migracao incompleta; envios da API pausados e chaves do NVS preservadas.");
            return;
        }
    }
    if (armazenamentoEnviosOk) {
        for (const char* chave : {"fila", "fila_v2"}) {
            if (prefsEnvios.isKey(chave) && !prefsEnvios.remove(chave)) {
                Serial.printf("[NVS] Falha ao liberar envios/%s.\n", chave);
            }
        }
        prefsEnvios.end();
    }
    if (armazenamentoAgendaApiOk) {
        if (prefsAgendaApi.isKey("agenda") && !prefsAgendaApi.remove("agenda")) {
            Serial.println("[NVS] Falha ao liberar agenda-api/agenda.");
        }
        prefsAgendaApi.end();
    }
}

void enfileirarAgendaApi() {
    if (!mutexEnvios) return;
    AgendaApiPendente nova;
    nova.versao = 2;
    for (int i = 0; i < 3; i++) {
        const SlotFormulario& formulario = slotsProvisorios[i];
        uint8_t bit = 1 << i;
        if (formulario.quantidade > 0) {
            nova.slotsPendentes |= bit;
            nova.slotsSelecionados |= bit;
            nova.quantidadesSlots[i] = formulario.quantidade;
            strlcpy(nova.nomesSlots[i], formulario.nome.c_str(), sizeof(nova.nomesSlots[i]));
        } else if (!slotAtivo(i) && !slotEmVigilancia(i)) {
            nova.slotsPendentes |= bit;
        }
        if (!slotAtivo(i)) continue;
        const SlotConfiguravel& slot = slots[i];
        // Agendas antigas sem dose continuam locais ate serem configuradas novamente.
        bool dosesValidas = true;
        for (int j = 0; j < slot.quantidadeHorarios; j++) {
            if (slot.doses[j] <= 0) dosesValidas = false;
            nova.minutos[i][j] = slot.horarios[j];
            nova.doses[i][j] = slot.doses[j];
        }
        if (dosesValidas) {
            nova.quantidades[i] = slot.quantidadeHorarios;
        }
    }
    xSemaphoreTake(mutexEnvios, portMAX_DELAY);
    for (int i = 0; i < 3; i++) {
        uint8_t bit = 1 << i;
        if (!(nova.slotsPendentes & bit) && !slotEmVigilancia(i) &&
            (agendaApi.slotsPendentes & agendaApi.slotsSelecionados & bit)) {
            nova.slotsPendentes |= bit;
            nova.slotsSelecionados |= bit;
            nova.quantidadesSlots[i] = agendaApi.quantidadesSlots[i];
            memcpy(nova.nomesSlots[i], agendaApi.nomesSlots[i], sizeof(nova.nomesSlots[i]));
        }
    }
    nova.revisao = agendaApi.revisao + 1;
    if (!nova.revisao) nova.revisao = 1;
    nova.pendente = true;
    agendaApi = nova;
    agendaApiBloqueada = false;
    if (agendaEmRetentativa) {
        agendaEmRetentativa = false;
        registrarRetentativasApi();
    }
    estadoAgendaApi = "Agenda: aguardando primeira tentativa de sincronizacao.";
    // O contador pertence somente a tarefa de transporte, que percebe a nova revisao.
    Serial.println("[AGENDA API] " + estadoAgendaApi);
    xSemaphoreGive(mutexEnvios);
}

String consultarEstadoAgendaApi() {
    if (!mutexEnvios) return "Agenda: transporte indisponivel.";
    xSemaphoreTake(mutexEnvios, portMAX_DELAY);
    String estado = estadoAgendaApi;
    xSemaphoreGive(mutexEnvios);
    return estado;
}

struct AgendamentoRemoto {
    int id;
    int slot;
    int minuto;
    int dose;
    bool usado = false;
};

bool inteiroApi(const cJSON* valor) {
    return cJSON_IsNumber(valor) && isfinite(valor->valuedouble) &&
        valor->valuedouble >= 1 && valor->valuedouble <= INT_MAX && floor(valor->valuedouble) == valor->valuedouble;
}

bool agendaApiAtual(uint32_t revisao) {
    xSemaphoreTake(mutexEnvios, portMAX_DELAY);
    bool atual = agendaApi.pendente && agendaApi.revisao == revisao;
    xSemaphoreGive(mutexEnvios);
    return atual && envioPermitido();
}

bool consultarAgendamentosApi(std::deque<AgendamentoRemoto>& registros, int& codigo, bool lerHorarioEDose = true) {
    String resposta;
    codigo = requisicaoConfiguracaoApi("GET", "/schedules", nullptr, resposta);
    if (codigo != 200) return false;
    cJSON* lista = cJSON_Parse(resposta.c_str());
    bool valida = cJSON_IsArray(lista);
    const cJSON* item = nullptr;
    cJSON_ArrayForEach(item, lista) {
        if (!valida) break;
        const cJSON* id = cJSON_GetObjectItemCaseSensitive(item, "id");
        const cJSON* slot = cJSON_GetObjectItemCaseSensitive(item, "slot_id");
        if (!inteiroApi(id) || !inteiroApi(slot)) {
            valida = false;
            break;
        }
        AgendamentoRemoto registro{};
        registro.id = id->valueint;
        registro.slot = slot->valueint;
        if (lerHorarioEDose) {
            const cJSON* hora = cJSON_GetObjectItemCaseSensitive(item, "scheduled_time");
            const cJSON* dose = cJSON_GetObjectItemCaseSensitive(item, "dose_quantity");
            if (!inteiroApi(dose) || !cJSON_IsString(hora) || !hora->valuestring) {
                valida = false;
                break;
            }
            String texto(hora->valuestring);
            registro.minuto = horaStringParaMinutos(texto.substring(0, 5));
            if (registro.minuto < 0 || (texto.length() != 5 && !(texto.length() == 8 && texto.substring(5) == ":00"))) {
                valida = false;
                break;
            }
            registro.dose = dose->valueint;
        }
        for (const auto& r : registros) if (r.id == registro.id) valida = false;
        if (!valida) break;
        // Registros de outros slots nunca sao alterados ou excluidos.
        if (registro.slot <= 3) registros.push_back(registro);
    }
    cJSON_Delete(lista);
    if (!valida) codigo = -1000; // Contrato/dados invalidos: exige correcao, sem mutacoes.
    return valida;
}

bool excluirAgendamentoApi(int id, int& codigo) {
    String resposta;
    codigo = requisicaoConfiguracaoApi("DELETE", "/schedules/" + String(id), nullptr, resposta);
    return codigo == 200 || codigo == 204 || codigo == 404;
}

bool sincronizarDesativacaoApi(int numeroSlot) {
    std::deque<AgendamentoRemoto> registros;
    int codigo = 0;
    // Para excluir, bastam o ID do agendamento e o ID do slot.
    if (!consultarAgendamentosApi(registros, codigo, false)) return false;
    for (const auto& registro : registros) {
        if (registro.slot != numeroSlot) continue;
        if (!envioPermitido() || !excluirAgendamentoApi(registro.id, codigo)) return false;
    }
    if (!envioPermitido()) return false;

    cJSON* dados = cJSON_CreateObject();
    bool preparado = dados && cJSON_AddNullToObject(dados, "name") &&
        cJSON_AddNumberToObject(dados, "quantity", 0) &&
        cJSON_AddStringToObject(dados, "slot_status", "INATIVO");
    String resposta;
    codigo = preparado ? requisicaoConfiguracaoApi("PUT", "/slots/" + String(numeroSlot), dados, resposta) : 0;
    cJSON_Delete(dados);
    if (codigo != 200 && codigo != 204) return false;

    registros.clear();
    if (!envioPermitido() || !consultarAgendamentosApi(registros, codigo, false)) return false;
    for (const auto& registro : registros) {
        if (registro.slot == numeroSlot) return false;
    }
    return true;
}

void processarDesativacoesApi() {
    if (!envioPermitido()) return;
    static TentativaEnvio tentativas[3];
    for (int i = 0; i < 3; i++) {
        if (!tentativaVenceu(tentativas[i])) continue;
        uint8_t bit = 1 << i;
        xSemaphoreTake(mutexEnvios, portMAX_DELAY);
        bool enviar = (desativacoesPendentes & bit) != 0;
        // Entrega o historico anterior enquanto a API ainda aceita retiradas desse slot.
        for (uint32_t j = 0; enviar && j < filaHistorico.quantidade; j++) {
            if (filaHistorico.eventos[j].slotId == i + 1) enviar = false;
        }
        xSemaphoreGive(mutexEnvios);
        if (!enviar || !envioPermitido()) continue;

        bool sucesso = sincronizarDesativacaoApi(i + 1);
        if (sucesso) {
            xSemaphoreTake(mutexEnvios, portMAX_DELAY);
            uint8_t pendentes = desativacoesPendentes & ~bit;
            sucesso = salvarDesativacoes(slotsEmVigilancia, pendentes);
            if (sucesso) desativacoesPendentes = pendentes;
            xSemaphoreGive(mutexEnvios);
        }
        reagendarTentativa(tentativas[i], sucesso);
    }
}

bool enviarAgendamentoApi(const AgendaApiPendente& alvo, int slot, int horario, int id, int& codigo) {
    if (!agendaApiAtual(alvo.revisao)) { codigo = -1001; return false; }
    cJSON* dados = cJSON_CreateObject();
    char hora[6];
    snprintf(hora, sizeof(hora), "%02d:%02d", alvo.minutos[slot][horario] / 60, alvo.minutos[slot][horario] % 60);
    bool preparado = dados && cJSON_AddStringToObject(dados, "scheduled_time", hora) &&
        cJSON_AddNumberToObject(dados, "dose_quantity", alvo.doses[slot][horario]) &&
        (id || cJSON_AddNumberToObject(dados, "slot_id", slot + 1));
    if (!preparado) { cJSON_Delete(dados); codigo = 0; return false; }
    String resposta;
    codigo = requisicaoConfiguracaoApi(id ? "PUT" : "POST", id ? "/schedules/" + String(id) : String("/schedules"), dados, resposta);
    cJSON_Delete(dados);
    return id ? (codigo == 200 || codigo == 204) : codigo == 201;
}

bool reconciliarAgendaApi(const AgendaApiPendente& alvo, int& codigo) {
    std::deque<AgendamentoRemoto> registros;
    if (!consultarAgendamentosApi(registros, codigo)) return false;
    bool alterouAgenda = false;
    // Primeiro reserva todos os horarios iguais, antes de reaproveitar qualquer ID.
    int ids[3][MAX_HORARIOS] = {};
    for (int i = 0; i < 3; i++) {
        for (int j = 0; j < alvo.quantidades[i]; j++) {
            for (auto& r : registros) {
                if (!r.usado && r.slot == i + 1 && r.minuto == alvo.minutos[i][j]) {
                    r.usado = true; ids[i][j] = r.id;
                    break;
                }
            }
        }
    }
    for (int i = 0; i < 3; i++) {
        for (int j = 0; j < alvo.quantidades[i]; j++) {
            AgendamentoRemoto* escolhido = nullptr;
            for (auto& r : registros) {
                if (ids[i][j] && r.id == ids[i][j]) escolhido = &r;
                if (!ids[i][j] && !r.usado && r.slot == i + 1 && (!escolhido || r.id < escolhido->id)) escolhido = &r;
            }
            if (escolhido) {
                escolhido->usado = true;
                if (escolhido->minuto == alvo.minutos[i][j] && escolhido->dose == alvo.doses[i][j]) continue;
            }
            if (!enviarAgendamentoApi(alvo, i, j, escolhido ? escolhido->id : 0, codigo)) return false;
            alterouAgenda = true;
        }
    }
    // Exclusoes so com todas as inclusoes e atualizacoes confirmadas.
    for (const auto& r : registros) {
        if (r.usado || alvo.quantidades[r.slot - 1] == 0) continue;
        if (!agendaApiAtual(alvo.revisao)) { codigo = -1001; return false; }
        if (!excluirAgendamentoApi(r.id, codigo)) return false;
        alterouAgenda = true;
    }
    if (!agendaApiAtual(alvo.revisao)) { codigo = -1001; return false; }
    if (alterouAgenda) {
        registros.clear();
        if (!consultarAgendamentosApi(registros, codigo)) return false;
    }
    int totais[3] = {};
    for (const auto& r : registros) {
        if (alvo.quantidades[r.slot - 1] == 0) continue;
        totais[r.slot - 1]++;
        bool igual = false;
        for (int j = 0; j < alvo.quantidades[r.slot - 1]; j++) {
            if (r.minuto == alvo.minutos[r.slot - 1][j] && r.dose == alvo.doses[r.slot - 1][j]) igual = true;
        }
        if (!igual) { codigo = 0; return false; }
    }
    // Contagem + correspondencia individual evita confirmar horarios ausentes ou duplicados.
    for (int i = 0; i < 3; i++) {
        if (totais[i] != alvo.quantidades[i]) { codigo = 0; return false; }
        for (int j = 0; j < alvo.quantidades[i]; j++) {
            int encontrados = 0;
            for (const auto& r : registros) if (r.slot == i + 1 && r.minuto == alvo.minutos[i][j]) encontrados++;
            if (encontrados != 1) { codigo = 0; return false; }
        }
    }
    return true;
}

void processarAgendaApiPendente() {
    if (!envioPermitido()) return;
    xSemaphoreTake(mutexEnvios, portMAX_DELAY);
    static uint32_t revisaoTentativa = 0;
    if (revisaoTentativa != agendaApi.revisao) {
        revisaoTentativa = agendaApi.revisao;
        tentativaAgendaApi = TentativaEnvio();
    }
    if (!agendaApi.pendente || agendaApiBloqueada || !tentativaVenceu(tentativaAgendaApi)) {
        xSemaphoreGive(mutexEnvios);
        return;
    }
    AgendaApiPendente alvo = agendaApi;
    if (alvo.cadastroInvalido) {
        agendaApiBloqueada = true;
        estadoAgendaApi = "Slots: API retornou outro ID no cadastro. Confira os IDs antes de salvar novamente.";
        xSemaphoreGive(mutexEnvios);
        return;
    }
    estadoAgendaApi = alvo.slotsPendentes ? "Slots: sincronizando com a API." : "Agenda: sincronizando com a API.";
    xSemaphoreGive(mutexEnvios);
    int codigo = 0;
    revisaoEmEnvio = alvo.revisao;
    bool sucesso = true;
    for (int i = 0; sucesso && i < 3; i++) {
        uint8_t bit = 1 << i;
        if (!(alvo.slotsPendentes & bit)) continue;
        sucesso = sincronizarSlotApi(alvo, i, codigo);
        if (!sucesso) break;
        xSemaphoreTake(mutexEnvios, portMAX_DELAY);
        if (agendaApi.revisao == alvo.revisao) {
            agendaApi.slotsPendentes &= ~bit;
            if (agendaEmRetentativa) registrarRetentativasApi();
        } else {
            sucesso = false;
            codigo = -1001;
        }
        xSemaphoreGive(mutexEnvios);
    }
    if (sucesso && (alvo.quantidades[0] || alvo.quantidades[1] || alvo.quantidades[2])) {
        sucesso = reconciliarAgendaApi(alvo, codigo);
    }
    revisaoEmEnvio = 0;
    xSemaphoreTake(mutexEnvios, portMAX_DELAY);
    if (agendaApi.revisao != alvo.revisao || codigo == -1001) {
        xSemaphoreGive(mutexEnvios);
        return;
    }
    if (sucesso) {
        agendaApi.pendente = false;
        if (agendaEmRetentativa) {
            agendaEmRetentativa = false;
            registrarRetentativasApi();
        }
        estadoAgendaApi = "Agenda: salva no ESP e sincronizada com a API.";
    } else {
        agendaApi.cadastroInvalido = codigo == -1002;
        agendaApiBloqueada = codigo == -1002 || codigo == -1000 ||
            (codigo >= 400 && codigo < 500 && codigo != 404 && codigo != 408 && codigo != 429);
        if (!agendaEmRetentativa || agendaApi.cadastroInvalido) {
            agendaEmRetentativa = true;
            registrarRetentativasApi();
        }
        estadoAgendaApi = agendaApiBloqueada ? "Agenda: erro na sincronizacao. Codigo " :
            "Agenda: aguardando nova tentativa. Codigo ";
        estadoAgendaApi += String(codigo);
    }
    Serial.println("[AGENDA API] " + estadoAgendaApi);
    xSemaphoreGive(mutexEnvios);
    reagendarTentativa(tentativaAgendaApi, sucesso);
}

void restaurarMarcasLembretes() {
    if (!LittleFS.exists(arquivoMarcasLembretes)) return;
    File arquivo = LittleFS.open(arquivoMarcasLembretes, "r");
    MarcasLembretes salvas;
    if (!arquivo || arquivo.size() != sizeof(salvas) ||
        arquivo.read(reinterpret_cast<uint8_t*>(&salvas), sizeof(salvas)) != sizeof(salvas) ||
        salvas.versao != 1 || salvas.minutos[0] < -1 || salvas.minutos[1] < -1 || salvas.minutos[2] < -1) {
        Serial.println("[LEMBRETES] Marcas indisponiveis; um aviso pode repetir apos reiniciar.");
        return;
    }
    marcasLembretes = salvas;
}

bool salvarMarcasLembretes() {
    const char* temporario = "/dose-reminders.tmp";
    File arquivo = LittleFS.open(temporario, "w");
    if (!arquivo) return false;
    bool gravou = arquivo.write(reinterpret_cast<const uint8_t*>(&marcasLembretes),
                                sizeof(marcasLembretes)) == sizeof(marcasLembretes);
    arquivo.close();
    if (!gravou) return false;
    arquivo = LittleFS.open(temporario, "r");
    bool conferiu = arquivo && arquivo.size() == sizeof(marcasLembretes) &&
        conferirArquivo(arquivo, &marcasLembretes, sizeof(marcasLembretes));
    arquivo.close();
    return conferiu && LittleFS.rename(temporario, arquivoMarcasLembretes);
}

void executarAcaoSlot(int slotNumero, const String& nomeRemedio, int dose) {

    String nomeExibicao = nomeRemedio.length() > 0 ? nomeRemedio : ("Slot " + String(slotNumero));
    String msg = "Chegou a hora de tomar: " + nomeExibicao;
    if (dose > 0) {
        msg += " — " + String(dose) + (dose == 1 ? " comprimido" : " comprimidos");
    }
    msg += " 💊";
    avisarTelegram(msg, 0, 0, nullptr, slotNumero);
    sinalAviso = true;
    inicioAviso = millis();
    aguardandoProximoAviso = true;
    inicioEsperaAviso = inicioAviso;
    duracaoEsperaAviso = AVISO_MS + INTERVALO_AVISOS_MS;
    // O envio fica na fila; a referencia e capturada antes de avisar a pessoa.
    iniciarConferencia(slotNumero - 1, nomeExibicao, dose);
    atualizarSinalizacao();
    // TODO: substituir por acao real do mecanismo de liberacao do slot.
}

void verificarHorariosSlot(int numeroSlot, const String& nome, const int horarios[], const int doses[],
                          int quantidade, long dias[], int agoraMinutos, long diaAtual) {
    long instanteMin = diaAtual * 1440L + agoraMinutos;
    if (instanteMin <= marcasLembretes.minutos[numeroSlot - 1]) return;
    for (int i = 0; i < quantidade; i++) {
        if (agoraMinutos == horarios[i] && dias[i] != diaAtual) {
            horariosPendentes[numeroSlot - 1].push_back({nome, doses[i], instanteMin, false});
            dias[i] = diaAtual;
            Serial.printf("[AGENDA] %02d:%02d slot %d entrou na fila\n",
                          agoraMinutos / 60, agoraMinutos % 60, numeroSlot);
        }
    }
}

void verificarAgendaHorarios() {
    DateTime agora;
    if (!obterHoraAtual(agora)) return;
    long minutoAtual = agora.unixtime() / 60L;
    if (ultimoMinutoAgenda < 0 || minutoAtual < ultimoMinutoAgenda) ultimoMinutoAgenda = minutoAtual - 1;
    // Repassa os minutos atravessados durante uma calibracao/envio bloqueante.
    for (long minuto = ultimoMinutoAgenda + 1; minuto <= minutoAtual; minuto++) {
        int horario = minuto % 1440L;
        long dia = minuto / 1440L;
        verificarHorariosSlot(1, modoManual ? nomesAgendaManual[0] : nomeSlot1, slot1HorariosMin, slot1Doses, qtdHorariosSlot1, ultimoDiaDisparoSlot1, horario, dia);
        verificarHorariosSlot(2, modoManual ? nomesAgendaManual[1] : nomeSlot2, slot2HorariosMin, slot2Doses, qtdHorariosSlot2, ultimoDiaDisparoSlot2, horario, dia);
        verificarHorariosSlot(3, modoManual ? nomesAgendaManual[2] : nomeSlot3, slot3HorariosMin, slot3Doses, qtdHorariosSlot3, ultimoDiaDisparoSlot3, horario, dia);
    }
    ultimoMinutoAgenda = minutoAtual;
}

void processarHorariosPendentes() {
    int proximoSlot = -1;
    for (int i = 0; i < 3; i++) {
        if (horariosPendentes[i].empty()) continue;
        // Em empate, a ordem do laco preserva slot 1, depois 2, depois 3.
        if (proximoSlot < 0 || horariosPendentes[i].front().instanteMin < horariosPendentes[proximoSlot].front().instanteMin) {
            proximoSlot = i;
        }
    }
    static long ultimoHorarioEmEspera = -1;
    static int ultimoSlotEmEspera = -1;
    static int ultimoSlotBloqueando = -1;
    static const char* ultimoMotivoEspera = nullptr;
    static unsigned long ultimaEsperaLogada = 0;
    auto registrarEspera = [&](const char* motivo, int slotBloqueando) {
        if (proximoSlot < 0) return;
        long horario = horariosPendentes[proximoSlot].front().instanteMin;
        unsigned long agora = millis();
        if (horario == ultimoHorarioEmEspera && proximoSlot == ultimoSlotEmEspera &&
            slotBloqueando == ultimoSlotBloqueando && ultimoMotivoEspera == motivo &&
            agora - ultimaEsperaLogada < 30000UL) return;
        ultimoHorarioEmEspera = horario;
        ultimoSlotEmEspera = proximoSlot;
        ultimoSlotBloqueando = slotBloqueando;
        ultimoMotivoEspera = motivo;
        ultimaEsperaLogada = agora;
        int minuto = horario % 1440;
        if (slotBloqueando >= 0) {
            Serial.printf("[AGENDA] %02d:%02d slot %d aguardando: %s (slot %d)\n",
                          minuto / 60, minuto % 60, proximoSlot + 1, motivo, slotBloqueando + 1);
        } else {
            Serial.printf("[AGENDA] %02d:%02d slot %d aguardando: %s\n",
                          minuto / 60, minuto % 60, proximoSlot + 1, motivo);
        }
    };
    const char* bloqueio = nullptr;
    if (bloqueioPorAcrescimo()) bloqueio = "bloqueio por acrescimo";
    else if (modoManual) bloqueio = "modo manual";
    else if (conferenciaAtiva()) bloqueio = "conferencia em andamento";
    else if (sinalAviso || sinalErro || sinalSucesso) bloqueio = "sinalizacao em andamento";
    if (bloqueio) {
        registrarEspera(bloqueio, -1);
        return;
    }
    if (aguardandoProximoAviso) {
        if (millis() - inicioEsperaAviso < duracaoEsperaAviso) {
            registrarEspera("intervalo entre avisos", -1);
            return;
        }
        aguardandoProximoAviso = false;
    }
    for (int i = 0; i < 3; i++) {
        if (!slotAtivo(i)) continue;
        const char* motivo = nullptr;
        if (!medicaoDisponivel(i)) motivo = "leitura indisponivel";
        else if (!medicoes[i].estavel) motivo = "leitura instavel";
        else if (!observarSlot[i]) motivo = "referencia da balanca indisponivel";
        else if (tiposErro[i]) motivo = "correcao pendente";
        if (motivo) {
            registrarEspera(motivo, i);
            return;
        }
    }
    if (proximoSlot < 0) return;
    OcorrenciaSlot ocorrencia = horariosPendentes[proximoSlot].front();
    horariosPendentes[proximoSlot].pop_front();
    if (!ocorrencia.retomada) {
        int32_t& marca = marcasLembretes.minutos[proximoSlot];
        if (ocorrencia.instanteMin <= marca) return;
        marca = ocorrencia.instanteMin;
        if (!salvarMarcasLembretes()) {
            Serial.printf("[LEMBRETES] Falha ao gravar marca do slot %d; o aviso pode repetir apos reiniciar.\n",
                          proximoSlot + 1);
        }
    }
    int minuto = ocorrencia.instanteMin % 1440;
    Serial.printf("[AGENDA] %02d:%02d slot %d disparado\n", minuto / 60, minuto % 60, proximoSlot + 1);
    executarAcaoSlot(proximoSlot + 1, ocorrencia.nome, ocorrencia.dose);
    if (conferencias[proximoSlot].ativa) conferencias[proximoSlot].instanteMin = ocorrencia.instanteMin;
}

//caso esteja em modo config libera as rotas de config (/save, /, etc)
bool isConfigRequestAllowed() {
    if (!configModeActive) {
        return false;
    }

    WiFiMode_t mode = WiFi.getMode();
    if (mode != WIFI_AP && mode != WIFI_AP_STA) {
        return false;
    }

    return server.client().localIP() == WiFi.softAPIP();
}

//caso já esteja conectado via STA (fora do modo config) libera as rotas do app
bool isAppRequestAllowed() {
    if (configModeActive) return false;
    if (WiFi.status() != WL_CONNECTED) return false;
    return server.client().localIP() == WiFi.localIP();
}

//rejeita a request caso não esteja em modo de config
bool rejectIfConfigDisabled() {
    if (isConfigRequestAllowed()) {
        return false;
    }

    server.send(404, "text/plain", "404");
    return true;
}

// ===================== RTC + NTP =====================

// Inicializa o RTC via I2C. So preenche rtcOk, sem travar o resto do sistema
// caso o modulo nao esteja conectado.
void iniciarRTC() {
    Wire.begin(SDA_PIN, SCL_PIN);
    Wire.setTimeOut(50);

    if (!rtc.begin(&Wire)) {
        rtcOk = false;
        return;
    }

    rtcOk = true;
    DateTime agora;
    if (!lerRTCValidado(agora)) {
        rtcOk = false;
    }
}

// Pega a hora da internet (NTP) e alimenta o RTC. So funciona se ja estiver
// conectado numa rede WiFi (STA).
bool sincronizarRTCcomNTP() {
    if (WiFi.status() != WL_CONNECTED) {
        return false;
    }

    configTime(gmtOffset_sec, daylightOffset_sec, ntpServer);

    struct tm timeinfo;
    if (!getLocalTime(&timeinfo)) {
        return false;
    }

    if (rtcOk) {
        rtc.adjust(DateTime(timeinfo.tm_year + 1900, timeinfo.tm_mon + 1, timeinfo.tm_mday,
                             timeinfo.tm_hour, timeinfo.tm_min, timeinfo.tm_sec));
    }

    return true;
}

bool connectToSavedWifi() {
    if (!LittleFS.exists("/wifiConn.txt")) {
        Serial.println("Nenhuma rede salva");
        return false;
    }

    File file = LittleFS.open("/wifiConn.txt", "r");

    if (!file) {
        Serial.println("Erro ao abrir wifiConn.txt");
        return false;
    }

    String savedSSID = file.readStringUntil('\n'); //guarda o nome da rede
    String savedPassword = file.readStringUntil('\n'); //guarda a senha da rede

    savedSSID.trim(); //remove os espaços da string
    savedPassword.trim(); //remove os espaços da string

    file.close(); //fecha o arquivo

    if (savedSSID.length() == 0) {
        Serial.println("SSID salvo vazio");
        return false;
    }


    // libera a reconexão com a rede salva
    WiFi.setAutoReconnect(true);

    Serial.println("[WiFi] Conectando a rede salva...");
    WiFi.begin(savedSSID.c_str(), savedPassword.c_str());

    int tentativas = 0;
    int maxTentativas = 20;

    while (WiFi.status() != WL_CONNECTED && tentativas < maxTentativas) {
        delay(500);
        tentativas++;
    }

    if (WiFi.status() == WL_CONNECTED) {
        return true;
    }

    // Diagnóstico detalhado de falha
    Serial.println("\n[WiFi] Falha ao conectar");
    Serial.print("[WiFi] Status: ");
    Serial.println(WiFi.status());
    Serial.print("[WiFi] Tentativas: ");
    Serial.println(tentativas);

    // Interpretar código de erro
    uint8_t status = WiFi.status();
    switch (status) {
        case WL_NO_SSID_AVAIL:
            Serial.println("[WiFi] ERRO: SSID não encontrado. Verifique o nome da rede!");
            break;
        case WL_CONNECT_FAILED:
            Serial.println("[WiFi] ERRO: Falha na autenticação. Verifique a senha!");
            break;
        case WL_DISCONNECTED:
            Serial.println("[WiFi] ERRO: Desconectado. Sinal fraco?");
            break;
        default:
            Serial.println("[WiFi] ERRO: Código desconhecido");
            break;
    }

    return false;
}

// ===================== CELULAS DE CARGA / SLOTS 1, 2 E 3 =====================

// Espera o HX711 ficar pronto (ate timeoutMs). O is_ready() sozinho e uma
// checagem instantanea e falha de forma aleatoria, porque o pino DOUT fica
// em nivel alto entre uma conversao e outra.
bool celulaPronta(HX711& celula, unsigned long timeoutMs = 1000) {
    return celula.wait_ready_timeout(timeoutMs);
}

// Resultado de uma medicao com varias amostras individuais
struct LeituraStats {
    double media;    // media das amostras (ja descontando a tara)
    double oscilacao; // maior - menor (mostra o quanto a leitura esta instavel)
    bool   ok;       // false se o HX711 nao respondeu
};

// Tira n leituras individuais e calcula media e oscilacao.
LeituraStats medirEstavel(HX711& celula, int n) {
    LeituraStats s = {0.0, 0.0, false};

    if (!celulaPronta(celula)) {
        return s;
    }

    double soma = 0.0;
    double minV = 1e12;
    double maxV = -1e12;

    for (int i = 0; i < n; i++) {
        double v = celula.get_value(1);
        soma += v;
        if (v < minV) minV = v;
        if (v > maxV) maxV = v;
    }

    s.media = soma / n;
    s.oscilacao = maxV - minV;
    s.ok = true;
    return s;
}

// Faz a tara de um slot e SALVA o offset na memoria (NVS), assim a tara
// sobrevive a reinicios do ESP32. Depois confere se a leitura ficou estavel.
bool tararSlot(HX711& celula, const char* chaveOffset, int numeroSlot, String& motivoErro) {
    if (!celulaPronta(celula)) {
        motivoErro = "HX711 (slot " + String(numeroSlot) + ") nao respondeu - verifique fiacao/pinos";
        return false;
    }

    celula.tare(AMOSTRAS_CALIBRACAO);
    prefs.putLong(chaveOffset, celula.get_offset());

    // Confere: depois da tara a leitura deveria ficar perto de zero e estavel
    LeituraStats chk = medirEstavel(celula, 8);

    if (!chk.ok || chk.oscilacao > RUIDO_MAX_TARA) {
        motivoErro = "Tara feita, mas a leitura do slot " + String(numeroSlot) +
                     " esta oscilando muito (" + String((long)chk.oscilacao) +
                     "). Verifique fixacao da celula, fios e alimentacao do HX711.";
        return false;
    }

    return true;
}

// Apaga um fator ruim (RAM + NVS) para o slot nao mostrar numeros absurdos
void invalidarCalibracao(double& fatorSlot, bool& calibradoSlot, const char* chaveFator) {
    fatorSlot = 0.0;
    calibradoSlot = false;
    prefs.putDouble(chaveFator, 0.0);
}

// Calcula o fator; a gravacao ocorre depois que a configuracao for confirmada.
bool calibrarSlot(HX711& celula, double& fator, int qtd, String& motivoErro) {
    if (qtd <= 0) {
        motivoErro = "quantidade invalida";
        return false;
    }

    LeituraStats st = medirEstavel(celula, 10);

    if (!st.ok) {
        motivoErro = "HX711 nao respondeu (verifique fiacao/pinos)";
        return false;
    }

    // 1) Leitura muito pequena: sem peso, sem tara ou comprimidos leves demais
    if (fabs(st.media) < LIMITE_LEITURA_MINIMA) {
        motivoErro = "leitura muito baixa (" + String((long)st.media) +
                     "). Faca a tara VAZIO, coloque os comprimidos e use uma quantidade maior (10 a 20).";
        return false;
    }

    // 2) Leitura oscilando demais: calibrar agora geraria um fator ruim
    if (st.oscilacao > fabs(st.media) * OSCILACAO_MAX_REL) {
        motivoErro = "leitura instavel (oscilacao " + String((long)st.oscilacao) +
                     " para media " + String((long)st.media) +
                     "). Espere estabilizar e confira a fixacao da celula.";
        return false;
    }

    fator = st.media / (double)qtd;

    return true;
}

// ===================== LEITURA / ESTIMATIVA DE COMPRIMIDOS =====================
// comprimidos_restantes = leitura_atual / fator_salvo
//
// Retorno:
//   >= 0  -> quantidade estimada de comprimidos
//   -1    -> slot ainda nao calibrado
//   -2    -> sensor (HX711) nao respondeu
//   -3    -> leitura fora do esperado (estimativa absurda)
// leituraOut recebe a leitura bruta (ja com tara) quando disponivel.

double lerComprimidos(HX711& celula, double fatorSlot, bool calibradoSlot, double& leituraOut) {
    leituraOut = 0.0;

    if (!calibradoSlot) return -1;
    if (!celulaPronta(celula, 500)) return -2;

    double leituraAtual = celula.get_value(AMOSTRAS_LEITURA);
    leituraOut = leituraAtual;

    double estimativa = leituraAtual / fatorSlot;

    if (estimativa > COMPRIMIDOS_MAX) return -3;
    if (estimativa < ZONA_MORTA) estimativa = 0;
    return estimativa;
}

// Uma amostra por passagem, sem esperar novas conversoes do HX711.
void atualizarMedicao(int slot, HX711& celula, double fator, bool calibrado) {
    MedicaoSlot& m = medicoes[slot];
    unsigned long agora = millis();
    if (!calibrado || !isfinite(fator) || fator == 0) {
        m.valida = false;
        m.estavel = false;
        m.iniciou = false;
        observarSlot[slot] = false;
    }
    bool intervaloLongo = agora - m.ultimaAmostra >= SENSOR_TIMEOUT_MS;
    if (!celula.is_ready()) {
        if (!intervaloLongo) return;
        // A pausa pode ter sido o envio HTTPS, nao uma falha do HX711.
        if (!celula.wait_ready_timeout(200)) {
            m.valida = false;
            m.estavel = false;
            m.iniciou = false;
            observarSlot[slot] = false;
            return;
        }
    }
    if (intervaloLongo) {
        m.iniciou = false;
        m.estavel = false;
    }
    agora = millis();

    double bruta = (double)celula.read() - celula.get_offset();
    m.bruta = bruta;
    m.ultimaAmostra = agora;
    if (!calibrado || !isfinite(fator) || fator == 0) return;
    double quantidade = bruta / fator;
    if (!isfinite(quantidade) || quantidade < -0.5 || quantidade > COMPRIMIDOS_MAX) {
        m.valida = false;
        m.estavel = false;
        m.iniciou = false;
        observarSlot[slot] = false;
        return;
    }
    m.valida = true;
    if (!m.iniciou || quantidade < m.maximo - TOLERANCIA_ESTABILIDADE ||
        quantidade > m.minimo + TOLERANCIA_ESTABILIDADE) {
        m.minimo = quantidade;
        m.maximo = quantidade;
        m.inicioEstavel = agora;
        m.estavel = false;
        m.iniciou = true;
    } else {
        if (quantidade < m.minimo) m.minimo = quantidade;
        if (quantidade > m.maximo) m.maximo = quantidade;
    }
    if (agora - m.inicioEstavel >= ESTABILIZACAO_MS) {
        m.quantidade = (m.minimo + m.maximo) / 2.0;
        m.estavel = true;
    }
}

void encerrarConferencia(int slot) {
    conferencias[slot].ativa = false;
    sinalAviso = false;
    // Encerra o aviso agora e conta apenas os 5 segundos de intervalo.
    inicioEsperaAviso = millis();
    duracaoEsperaAviso = INTERVALO_AVISOS_MS;
    aguardandoProximoAviso = true;
    // A dose ja retirada passa a ser a nova referencia de observacao.
    referenciaObservacao[slot] = medicoes[slot].quantidade;
    observarSlot[slot] = medicaoDisponivel(slot) && medicoes[slot].estavel;
    atualizarSinalizacao();
}

// Guarda o tipo e a referencia para aceitar apenas a correcao correspondente.
void registrarErroRetirada(int slot, TipoErro tipo, const String& mensagem,
                          double referencia, bool todos) {
    if (tipo == ACRESCIMO_INDEVIDO && !acrescimosPendentes[slot].ativo) {
        acrescimosPendentes[slot].ativo = true;
        acrescimosPendentes[slot].referencia = referencia;
    }
    // Mudancas do tipo de erro e correcoes parciais preservam o prazo inicial.
    if (tiposErro[slot] == SEM_ERRO) inicioCorrecaoErro[slot] = millis();
    tiposErro[slot] = tipo;
    if (conferencias[slot].ativa && (tipo == EXCESSO_DOSE || tipo == FALTA_DOSE)) {
        conferencias[slot].houveDoseIncorreta = true;
    }
    referenciaErro[slot] = referencia;
    ultimaDiferencaErro[slot] = (int)round(referencia - medicoes[slot].quantidade);
    String orientacao = acrescimosPendentes[slot].ativo ?
        " Agendamentos bloqueados sem prazo. Restabeleca a quantidade anterior com leitura estavel. Retire o acrescimo antes de ativar o modo de reposicao." : tipo == FALHA_LEITURA ?
        " Recupere a leitura. A ocorrencia sera encerrada sem confirmacao apos 5 segundos." :
        " Corrija a quantidade no mesmo slot em ate 5 segundos; depois a ocorrencia sera encerrada sem confirmacao.";
    avisarTelegram(mensagem + orientacao);
    sinalizarErro(slot, tipo == ACRESCIMO_INDEVIDO ? false : todos);
}

// A pausa nao consome o prazo de uma conferencia ou de sua correcao.
void pausarConferenciasPorAcrescimo() {
    unsigned long agora = millis();
    for (int i = 0; i < 3; i++) {
        if (!conferencias[i].ativa) continue;
        conferencias[i].ultimaMovimentacao = agora;
        if (tiposErro[i] != SEM_ERRO) inicioCorrecaoErro[i] = agora;
    }
}

void limparCorrecao(int slot) {
    retiradaIndevidaHistoricoRegistrada[slot] = false;
    tiposErro[slot] = SEM_ERRO;
    inicioCorrecaoErro[slot] = 0;
    erroSinalizando[slot] = false;
    sinalAviso = false;
    if (!conferencias[slot].ativa) {
        referenciaObservacao[slot] = medicoes[slot].quantidade;
        observarSlot[slot] = true;
    }
    unsigned long agora = millis();
    for (int i = 0; i < 3; i++) {
        if (conferencias[i].ativa) conferencias[i].ultimaMovimentacao = agora;
    }
    if (!conferenciaAtiva()) {
        aguardandoProximoAviso = true;
        inicioEsperaAviso = agora;
        duracaoEsperaAviso = INTERVALO_AVISOS_MS;
    }
    sinalizarSucesso();
}

void verificarMovimentacoesLivres() {
    for (int i = 0; i < 3; i++) {
        if (conferencias[i].ativa || tiposErro[i] != SEM_ERRO) continue;
        if (slotEmVigilancia(i)) {
            if (medicaoDisponivel(i) && medicoes[i].estavel && round(medicoes[i].quantidade) > 0) {
                registrarErroRetirada(i, ACRESCIMO_INDEVIDO,
                    "Comprimidos colocados no slot " + String(i + 1) + " desativado. Esvazie o compartimento.",
                    0, false);
            }
            continue;
        }
        if (!slotAtivo(i)) continue;
        if (!medicaoDisponivel(i)) observarSlot[i] = false;
        if (!medicaoDisponivel(i) || !medicoes[i].estavel) continue;
        if (!observarSlot[i]) {
            referenciaObservacao[i] = medicoes[i].quantidade;
            observarSlot[i] = true;
            continue;
        }
        int retirada = (int)round(referenciaObservacao[i] - medicoes[i].quantidade);
        if (retirada < 0) {
            registrarErroRetirada(i, ACRESCIMO_INDEVIDO,
                "Acrescimo nao autorizado no slot " + String(i + 1) + ": retire os " + String(-retirada) +
                " comprimido(s) acrescentados. O modo de reposicao deve ser ativado antes de adicionar comprimidos.",
                referenciaObservacao[i], true);
        } else if (retirada > 0) {
            String motivo = conferenciaAtiva() ? "Retirada do slot errado: " : "Retirada fora do horario: slot ";
            registrarErroRetirada(i, RETIRADA_INDEVIDA, motivo + String(i + 1) + ". Devolva " +
                String(retirada) + " comprimido(s).", referenciaObservacao[i], true);
        }
    }
}

void verificarCorrecoes() {
    for (int i = 0; i < 3; i++) {
        AcrescimoPendente& pendente = acrescimosPendentes[i];
        if (pendente.ativo) {
            // observarSlot pode ter sido invalidado pelo sensor. A referencia
            // original continua valida para conferir a recuperacao da leitura.
            if (!medicaoDisponivel(i)) {
                if (!pendente.leituraFalhou) {
                    avisarTelegram("Bloqueio por acrescimo no slot " + String(i + 1) + ": recupere a leitura da balanca. O bloqueio continua ativo.");
                    pendente.leituraFalhou = true;
                }
                continue;
            }
            if (pendente.leituraFalhou) {
                avisarTelegram("Leitura recuperada no slot " + String(i + 1) + ". Restabeleca a quantidade anterior para liberar o bloqueio.");
                pendente.leituraFalhou = false;
            }
            if (!medicoes[i].estavel) continue;
            int diferenca = (int)round(pendente.referencia - medicoes[i].quantidade);
            if (diferenca == 0) {
                pendente = AcrescimoPendente();
                observarSlot[i] = true;
                if (conferencias[i].ativa) conferencias[i].retirada = 0;
                avisarTelegram("Acrescimo desfeito no slot " + String(i + 1) + ". Quantidade anterior restabelecida.");
                limparCorrecao(i);
                pausarConferenciasPorAcrescimo();
            } else if (diferenca != ultimaDiferencaErro[i]) {
                String acao = diferenca < 0 ? "retire " : "devolva ";
                avisarTelegram("Bloqueio no slot " + String(i + 1) + ": " + acao + String(diferenca < 0 ? -diferenca : diferenca) + " comprimido(s) para restabelecer a quantidade anterior.");
                ultimaDiferencaErro[i] = diferenca;
            }
            continue;
        }
        if (!slotAtivo(i) || bloqueioPorAcrescimo()) continue;
        TipoErro tipo = tiposErro[i];
        if (tipo == SEM_ERRO || tipo == FALHA_LEITURA) continue;
        ConferenciaSlot& c = conferencias[i];
        bool leituraFalhou = !medicaoDisponivel(i) || !observarSlot[i];
        if (c.ativa) {
            for (int j = 0; j < 3; j++) {
                if (slotAtivo(j) && (!medicaoDisponivel(j) || !observarSlot[j])) leituraFalhou = true;
            }
        }
        if (leituraFalhou) {
            registrarErroRetirada(i, FALHA_LEITURA,
                "Correcao do slot " + String(i + 1) + " interrompida: leitura de balanca indisponivel. Correcao nao confirmada.",
                referenciaErro[i], false);
            continue;
        }
        if (!medicoes[i].estavel) continue;
        int diferenca = (int)round(referenciaErro[i] - medicoes[i].quantidade);
        int anterior = ultimaDiferencaErro[i];

        if (tipo == EXCESSO_DOSE || tipo == FALTA_DOSE) {
            if (diferenca == c.dose) {
                c.retirada = diferenca;
                avisarTelegram("Correcao confirmada no slot " + String(i + 1) + ": quantidade retirada de " + c.nome + " agora corresponde a dose.");
                limparCorrecao(i);
                continue;
            }
            if (diferenca == 0) {
                c.retirada = 0;
                avisarTelegram("Devolucao completa confirmada no slot " + String(i + 1) + ". Aguarde retirar a dose correta de " + c.nome + ".");
                limparCorrecao(i);
                continue;
            }
            if (diferenca < 0) {
                avisarTelegram("Devolucao concluida no slot " + String(i + 1) + ", mas houve acrescimo alem da quantidade anterior.");
                registrarErroRetirada(i, ACRESCIMO_INDEVIDO,
                    "Acrescimo nao autorizado: retire " + String(-diferenca) + " comprimido(s) do slot " + String(i + 1) + ".",
                    referenciaErro[i], true);
                continue;
            }
            if (diferenca == anterior) continue;
            TipoErro novoTipo = diferenca > c.dose ? EXCESSO_DOSE : FALTA_DOSE;
            c.retirada = diferenca;
            String orientacao = diferenca > c.dose ?
                "falta devolver " + String(diferenca - c.dose) : "falta retirar " + String(c.dose - diferenca);
            String mensagem = "Correcao parcial no slot " + String(i + 1) + ": " + orientacao + " comprimido(s).";
            if (novoTipo != tipo) {
                registrarErroRetirada(i, novoTipo, mensagem, referenciaErro[i], false);
                continue;
            }
            avisarTelegram(mensagem);
        } else if (tipo == RETIRADA_INDEVIDA) {
            if (diferenca == 0) {
                if (c.ativa) c.retirada = 0;
                avisarTelegram("Devolucao completa confirmada no slot " + String(i + 1) + ". Quantidade anterior restabelecida.");
                limparCorrecao(i);
                continue;
            }
            if (diferenca < 0) {
                avisarTelegram("Devolucao concluida no slot " + String(i + 1) + ", mas houve acrescimo alem da quantidade anterior.");
                registrarErroRetirada(i, ACRESCIMO_INDEVIDO,
                    "Acrescimo nao autorizado: retire " + String(-diferenca) + " comprimido(s) do slot " + String(i + 1) + ".",
                    referenciaErro[i], true);
                continue;
            }
            if (diferenca == anterior) continue;
            avisarTelegram("Devolucao pendente no slot " + String(i + 1) + ": falta devolver " + String(diferenca) + " comprimido(s).");
        }
        ultimaDiferencaErro[i] = diferenca;
    }
}

void verificarPrazoCorrecoes() {
    if (bloqueioPorAcrescimo()) return;
    unsigned long agora = millis();
    for (int i = 0; i < 3; i++) {
        if (tiposErro[i] == SEM_ERRO || agora - inicioCorrecaoErro[i] < PRAZO_CORRECAO_MS) continue;

        String mensagem = "Prazo de correcao encerrado no slot " + String(i + 1) +
            ": ocorrencia encerrada sem confirmacao. Proximos avisos aguardam balancas estaveis.";
        const ConferenciaSlot& conferencia = conferencias[i];
        if (conferencia.ativa) {
            int retirada = 0;
            const char* status = "RETIRADA_NAO_CONFIRMADA";
            if (conferencia.houveDoseIncorreta) {
                retirada = conferencia.retirada;
                if (medicaoDisponivel(i) && medicoes[i].estavel) {
                    retirada = (int)round(conferencia.referencia - medicoes[i].quantidade);
                }
                retirada = max(0, retirada);
                if (retirada > conferencia.dose) {
                    status = "DOSE_ACIMA_DO_PREVISTO";
                    mensagem += " Dose acima do previsto.";
                } else if (retirada > 0 && retirada < conferencia.dose) {
                    status = "DOSE_ABAIXO_DO_PREVISTO";
                    mensagem += " Dose abaixo do previsto.";
                }
                mensagem += " Quantidade retirada: " + String(retirada) + " de " +
                    String(conferencia.dose) + " comprimido(s) previstos.";
            }
            avisarFalhaConferencia(i, mensagem, retirada, status);
            sinalAviso = false;
        } else if (tiposErro[i] == RETIRADA_INDEVIDA &&
                   !retiradaIndevidaHistoricoRegistrada[i]) {
            int quantidadeRetirada = ultimaDiferencaErro[i];
            if (medicaoDisponivel(i) && medicoes[i].estavel) {
                quantidadeRetirada = (int)round(referenciaErro[i] - medicoes[i].quantidade);
            }
            avisarTelegram(mensagem, i + 1, max(0, quantidadeRetirada), "RETIRADA_FORA_DO_HORARIO");
        } else {
            avisarTelegram(mensagem);
        }

        conferencias[i] = ConferenciaSlot();
        tiposErro[i] = SEM_ERRO;
        inicioCorrecaoErro[i] = 0;
        erroSinalizando[i] = false;
        erroLed[i] = false;
        retiradaIndevidaHistoricoRegistrada[i] = false;
        // Nunca reutilizar uma leitura antiga como referencia apos uma falha.
        observarSlot[i] = medicaoDisponivel(i) && medicoes[i].estavel;
        if (observarSlot[i]) referenciaObservacao[i] = medicoes[i].quantidade;
        // Os 5 segundos de correcao ja substituem o intervalo entre avisos.
        if (!conferenciaAtiva() && !sinalAviso) aguardandoProximoAviso = false;
    }
    atualizarSinalizacao();
}

void verificarRetiradas() {
    if (modoManual) return;
    // Expirar antes de aceitar uma correcao ou confirmar uma dose tardia.
    verificarPrazoCorrecoes();
    verificarMovimentacoesLivres();
    verificarCorrecoes();
    if (bloqueioPorAcrescimo()) {
        // Continua detectando acrescimos em um slot que ja estava em conferencia.
        for (int i = 0; i < 3; i++) {
            if (!conferencias[i].ativa || acrescimosPendentes[i].ativo ||
                !medicaoDisponivel(i) || !medicoes[i].estavel) continue;
            if ((int)round(conferencias[i].referencia - medicoes[i].quantidade) < 0) {
                registrarErroRetirada(i, ACRESCIMO_INDEVIDO,
                    "Acrescimo durante a conferencia do slot " + String(i + 1) + ". Retire os comprimidos acrescentados.",
                    conferencias[i].referencia, false);
            }
        }
        pausarConferenciasPorAcrescimo();
        return;
    }
    bool leituraInterrompida = false;
    if (conferenciaAtiva()) {
        for (int i = 0; i < 3; i++) {
            if (slotAtivo(i) && (!medicaoDisponivel(i) || !observarSlot[i])) leituraInterrompida = true;
        }
    }
    unsigned long agora = millis();
    bool algumErro = false;
    bool todasEstaveis = true;
    for (int i = 0; i < 3; i++) {
        if (!slotAtivo(i)) continue;
        if (tiposErro[i]) algumErro = true;
        if (!observarSlot[i] || !medicaoDisponivel(i) || !medicoes[i].estavel) todasEstaveis = false;
    }
    for (int i = 0; i < 3; i++) {
        ConferenciaSlot& c = conferencias[i];
        if (!c.ativa || tiposErro[i]) continue;
        if (leituraInterrompida) {
            registrarErroRetirada(i, FALHA_LEITURA, "Conferencia de " + c.nome + " interrompida: uma balanca nao respondeu. Retirada nao confirmada.", c.referencia, false);
            algumErro = true;
            continue;
        }
        if (medicoes[i].estavel) {
            int retirada = (int)round(c.referencia - medicoes[i].quantidade);
            if (retirada != c.retirada) {
                c.retirada = retirada;
                c.ultimaMovimentacao = agora;
                if (retirada != c.dose) {
                    String motivo;
                    if (retirada < 0) motivo = "Acrescimo durante a conferencia de " + c.nome + ". Dose nao confirmada.";
                    else if (retirada > c.dose) motivo = "Dose incorreta de " + c.nome + ": " + String(retirada - c.dose) + " comprimido(s) a mais.";
                    else motivo = "Dose incompleta de " + c.nome + ": faltam " + String(c.dose - retirada) + " comprimido(s).";
                    TipoErro tipo = retirada < 0 ? ACRESCIMO_INDEVIDO : (retirada > c.dose ? EXCESSO_DOSE : FALTA_DOSE);
                    if (tipo == ACRESCIMO_INDEVIDO) motivo += " Retire o acrescimo antes de ativar o modo de reposicao.";
                    registrarErroRetirada(i, tipo, motivo, c.referencia, tipo == ACRESCIMO_INDEVIDO);
                    if (bloqueioPorAcrescimo()) {
                        pausarConferenciasPorAcrescimo();
                        return;
                    }
                    algumErro = true;
                    continue;
                }
            }
            if (c.retirada == c.dose && !algumErro && todasEstaveis) {
                avisarTelegram("Tudo certo: retirada de " + String(c.dose) + " comprimido(s) de " + c.nome + " confirmada, slot " + String(i + 1) + ".",
                               i + 1, c.dose, "RETIRADA_CONFIRMADA");
                encerrarConferencia(i);
                sinalizarSucesso();
                continue;
            }
        }
        if (agora - c.ultimaMovimentacao >= ESPERA_RETIRADA_MS && !algumErro) {
            avisarFalhaConferencia(i, "Prazo encerrado para " + c.nome + ": retirada nao confirmada.");
            encerrarConferencia(i);
        }
    }
}

void cancelarFinalizacaoManual() {
    if (!finalizandoManual) return;
    finalizandoManual = false;
    agendaProvisoriaValida = false;
    for (int i = 0; i < 3; i++) {
        if (slotsProvisorios[i].quantidade == 0) continue;
        medicoes[i] = MedicaoSlot();
        observarSlot[i] = false;
    }
}

void finalizarModoManual() {
    if (!modoManual || !finalizandoManual) return;
    for (int i = 0; i < 3; i++) {
        if (slotsProvisorios[i].desativar) {
            if (!slotVazio(i)) {
                motivoModo = "Para desativar o slot " + String(i + 1) + ", esvazie o compartimento e aguarde uma leitura estavel.";
                return;
            }
            continue;
        }
        if (!slotAtivo(i) && slotsProvisorios[i].quantidade == 0) continue;
        if (!medicaoDisponivel(i) || !medicoes[i].estavel) {
            motivoModo = "Aguardando leitura estavel da balanca do slot " + String(i + 1) + ". Confira a montagem ou calibre novamente.";
            return;
        }
    }
    // Captura os horarios que venceram enquanto a calibracao estava processando.
    verificarAgendaHorarios();
    if (!agendaProvisoriaValida || !confirmarConfiguracaoLocal()) {
        cancelarFinalizacaoManual();
        motivoModo = "Nao foi possivel salvar a configuracao. Salve e calibre novamente.";
        return;
    }
    for (int i = 0; i < 3; i++) {
        if (!slotAtivo(i)) continue;
        referenciaObservacao[i] = medicoes[i].quantidade;
        observarSlot[i] = true;
        tiposErro[i] = SEM_ERRO;
        erroSinalizando[i] = false;
        inicioCorrecaoErro[i] = 0;
        erroLed[i] = false;
    }
    enfileirarAgendaApi();
    modoManual = false;
    finalizandoManual = false;
    agendaProvisoriaValida = false;
    motivoModo = "Funcionamento normal. Horarios pendentes serao avisados em ordem, um slot por vez.";
    verificarMovimentacoesLivres();
    avisarTelegram("Modo manual concluido: ajustes salvos. Funcionamento normal retomado. Isso nao confirma a retirada de uma dose.");
    sinalizarSucesso();
}

// ===================== ROTAS =====================
// Registradas UMA ÚNICA VEZ, sempre, independente do modo.
// Cada handler decide internamente se responde ou dá 404.

void setupRoutes() {

    server.on("/modoManual", HTTP_POST, []() {
        if (!isAppRequestAllowed()) {
            server.send(404, "text/plain", "404");
            return;
        }
        if (bloqueioPorAcrescimo()) {
            server.send(409, "text/plain; charset=utf-8", "Retire o acrescimo e aguarde a leitura estavel antes de ativar o modo de reposicao.");
            return;
        }
        ativarModoManual();
        server.send(200, "text/plain; charset=utf-8", "manual\n" + motivoModo);
    });

    server.on("/estadoModo", HTTP_GET, []() {
        if (!isAppRequestAllowed()) {
            server.send(404, "text/plain", "404");
            return;
        }
        String estado = !modoManual ? "normal" : (finalizandoManual ? "estabilizando" : "manual");
        server.sendHeader("Cache-Control", "no-store");
        int ativos = 0;
        uint8_t pendentes = consultarDesativacoesPendentes();
        String estadoDesativacoes;
        for (int i = 0; i < 3; i++) {
            if (slotAtivo(i)) ativos |= 1 << i;
            if (pendentes & (1 << i)) {
                estadoDesativacoes += "Slot " + String(i + 1) + ": desativado no ESP32; aguardando sincronizacao com a API.\n";
            }
        }
        server.sendHeader("X-Slots-Ativos", String(ativos));
        server.sendHeader("X-Desativacoes-Pendentes", String(pendentes));
        String motivo = bloqueioPorAcrescimo() ?
            "Agendamentos bloqueados por acrescimo sem modo de reposicao. Restabeleca a quantidade anterior nos slots com LED piscando." : motivoModo;
        server.send(200, "text/plain; charset=utf-8", estado + "\n" + motivo + "\n" + estadoDesativacoes + consultarEstadoAgendaApi());
    });

    server.on("/", HTTP_GET, []() {
        if (configModeActive) {
            // Modo configuração: só libera se vier pela interface do AP
            if (rejectIfConfigDisabled()) {
                return;
            }

            File file = LittleFS.open("/setup.html", "r");
            server.streamFile(file, "text/html");
            file.close();

        } else {
            // Modo aplicação: só libera se já conectado via STA
            if (!isAppRequestAllowed()) {
                server.send(404, "text/plain", "404");
                return;
            }

            File file = LittleFS.open("/balance.html", "r");
            server.streamFile(file, "text/html");
            file.close();
        }
    });

    server.on("/style.css", HTTP_GET, []() {
        if (configModeActive) {
            if (rejectIfConfigDisabled()) {
                return;
            }

            File file = LittleFS.open("/style.css", "r");
            server.streamFile(file, "text/css");
            file.close();

        } else {
            if (!isAppRequestAllowed()) {
                server.send(404, "text/plain", "404");
                return;
            }

            File file = LittleFS.open("/style.css", "r");
            server.streamFile(file, "text/css");
            file.close();
        }
    });

    server.on("/save", HTTP_POST, []() {
        if (rejectIfConfigDisabled()) {
            return;
        }

        String ssid = server.arg("ssid");
        String password = server.arg("password");
        String chatid = server.arg("chatid");

        File file = LittleFS.open("/wifiConn.txt", "w");

        if (file) {
            file.println(ssid);
            file.println(password);
            file.close();

            // Salva Chat ID do Telegram
            if (chatid.length() > 0) {
                File contactFile = LittleFS.open("/telegram_chatid.txt", "w");
                if (contactFile) {
                    contactFile.println(chatid);
                    contactFile.close();

                    // Atualiza tambem em memoria, pra ja valer sem precisar reiniciar
                    if (mutexEnvios) xSemaphoreTake(mutexEnvios, portMAX_DELAY);
                    chatIdRemedio = chatid;
                    if (mutexEnvios) xSemaphoreGive(mutexEnvios);
                } else {
                    Serial.println("[TELEGRAM] Erro ao abrir /telegram_chatid.txt para escrita");
                }
            }

            File readFile = LittleFS.open("/wifiConn.txt", "r");

            String savedSSID = readFile.readStringUntil('\n');
            String savedPassword = readFile.readStringUntil('\n');

            savedSSID.trim();
            savedPassword.trim();

            readFile.close();


            // Mantem o AP ativo para o navegador receber a resposta do /save.
            apShutdownPending = false;
            configModeActive = true;
            WiFi.mode(WIFI_AP_STA);
            WiFi.softAP(ssidAutoDose, passwordAutoDose);
            WiFi.disconnect(false);
            delay(500);

            WiFi.setAutoReconnect(false);
            Serial.println("[WiFi] Conectando a rede configurada...");
            WiFi.begin(savedSSID.c_str(), savedPassword.c_str());

            int tentativas = 0;
            int maxTentativas = 20;  // 20 segundos

            while (WiFi.status() != WL_CONNECTED && tentativas < maxTentativas) {
                delay(500);
                tentativas++;
            }

            if (WiFi.status() == WL_CONNECTED) {
                WiFi.setAutoReconnect(true);
                String ip = WiFi.localIP().toString();
                server.send(200, "text/plain", "ok\n" + ip);

                // Aproveita que acabou de conectar para sincronizar o RTC com a hora da internet
                sincronizarRTCcomNTP();

                apShutdownPending = true;
                apShutdownAt = millis() + apShutdownDelayMs;
            } else {
                Serial.println("\n[WiFi] Falha ao conectar");

                uint8_t status = WiFi.status();
                String errorMsg = "Erro: ";

                switch (status) {
                    case WL_NO_SSID_AVAIL:
                        errorMsg += "SSID nao encontrado";
                        break;
                    case WL_CONNECT_FAILED:
                        errorMsg += "Falha na autenticacao (senha errada?)";
                        break;
                    case WL_DISCONNECTED:
                        errorMsg += "Desconectado (sinal fraco?)";
                        break;
                    default:
                        errorMsg += "Desconhecido (" + String(status) + ")";
                        break;
                }

                Serial.println("[WiFi] " + errorMsg);

                // Se falhar, voltar ao modo AP+STA para permitir reconfiguração
                configModeActive = true;
                WiFi.mode(WIFI_AP_STA);
                WiFi.softAP(ssidAutoDose, passwordAutoDose);
                delay(1000);

                server.send(500, "text/plain", errorMsg);
            }

        } else {
            server.send(500, "text/plain", "Erro ao salvar a rede");
        }
    });

    server.on("/balance", HTTP_POST, []() {
        if (!isAppRequestAllowed()) {
            server.send(404, "text/plain", "404");
            return;
        }
        if (rejeitarDuranteConferencia()) return;

        SlotFormulario formulario[3];
        String erroFormulario = lerConfiguracaoFormulario(formulario);
        if (erroFormulario.length() > 0) {
            server.send(400, "text/plain", erroFormulario);
            return;
        }
        if (!agendaProvisoriaValida || finalizandoManual) {
            server.send(409, "text/plain", "Salve os horarios e doses antes de calibrar.");
            return;
        }
        for (int i = 0; i < 3; i++) {
            const SlotFormulario& salvo = slotsProvisorios[i];
            const SlotFormulario& enviado = formulario[i];
            if (salvo.quantidade != enviado.quantidade || salvo.nome != enviado.nome ||
                salvo.horarios != enviado.horarios || salvo.doses != enviado.doses ||
                salvo.desativar != enviado.desativar) {
                server.send(409, "text/plain", "A configuracao mudou. Salve e calibre novamente.");
                return;
            }
            if (enviado.desativar && !slotVazio(i)) {
                server.send(409, "text/plain", "Para desativar o slot " + String(i + 1) +
                            ", esvazie o compartimento e aguarde uma leitura estavel.");
                return;
            }
        }
        agendaProvisoriaValida = false; // Impede repetir a calibracao com o mesmo envio.

        bool erro = false;
        String resposta;
        for (int i = 0; i < 3; i++) {
            SlotFormulario& selecionado = slotsProvisorios[i];
            if (selecionado.quantidade == 0) continue;

            const SlotConfiguravel& slot = slots[i];
            medicoes[i] = MedicaoSlot();
            observarSlot[i] = false;
            String motivo;
            resposta += "Slot " + String(i + 1) + " (" + selecionado.nome + "): ";
            if (calibrarSlot(slot.celula, selecionado.fator, selecionado.quantidade, motivo)) {
                resposta += "calibrado\n";
            } else {
                if (slotAtivo(i)) invalidarCalibracao(slot.fator, slot.calibrado, slot.chaveFator);
                resposta += "ERRO - " + motivo + "\n";
                erro = true;
            }
        }

        verificarAgendaHorarios();
        if (erro) {
            if (modoManual) motivoModo = "Calibracao com erro. Corrija e salve novamente. " + resposta;
            server.send(500, "text/plain", resposta);
            return;
        }
        if (modoManual) {
            agendaProvisoriaValida = true;
            finalizandoManual = true;
            motivoModo = "Aguardando estabilizacao das balancas dos slots ativos.";
        } else {
            if (!confirmarConfiguracaoLocal()) {
                server.send(500, "text/plain", "Nao foi possivel salvar a configuracao. Salve e calibre novamente.");
                return;
            }
            enfileirarAgendaApi();
        }
        server.send(200, "text/plain", resposta);
    });

    server.on("/saveHorarios", HTTP_POST, []() {
        if (!isAppRequestAllowed()) {
            server.send(404, "text/plain", "404");
            return;
        }
        if (rejeitarDuranteConferencia()) return;

        SlotFormulario formulario[3];
        String erroFormulario = lerConfiguracaoFormulario(formulario);
        if (erroFormulario.length() > 0) {
            server.send(400, "text/plain", erroFormulario);
            return;
        }

        cancelarFinalizacaoManual();
        for (int i = 0; i < 3; i++) slotsProvisorios[i] = formulario[i];
        agendaProvisoriaValida = true;
        if (modoManual) motivoModo = "Horarios e doses preparados. Aguardando calibracao dos slots selecionados.";
        server.send(200, "text/plain", "ok");
    });

    // Tara de cada sensor - deve ser chamada com o respectivo compartimento
    // VAZIO antes de enviar o formulario do /balance para calibrar.
    server.on("/tare1", HTTP_POST, []() {
        if (!isAppRequestAllowed()) {
            server.send(404, "text/plain", "404");
            return;
        }

        if (rejeitarDuranteConferencia()) return;
        if (modoManual) {
            cancelarFinalizacaoManual();
            agendaProvisoriaValida = false;
            motivoModo = "Tara em andamento. Salve e calibre os slots que ajustou para concluir.";
        }
        medicoes[0] = MedicaoSlot();
        String motivo;
        if (!tararSlot(celula1, "offSlot1", 1, motivo)) {
            server.send(500, "text/plain", motivo);
            return;
        }
        server.send(200, "text/plain", "ok");
    });

    server.on("/tare2", HTTP_POST, []() {
        if (!isAppRequestAllowed()) {
            server.send(404, "text/plain", "404");
            return;
        }

        if (rejeitarDuranteConferencia()) return;
        if (modoManual) {
            cancelarFinalizacaoManual();
            agendaProvisoriaValida = false;
            motivoModo = "Tara em andamento. Salve e calibre os slots que ajustou para concluir.";
        }
        medicoes[1] = MedicaoSlot();
        String motivo;
        if (!tararSlot(celula2, "offSlot2", 2, motivo)) {
            server.send(500, "text/plain", motivo);
            return;
        }
        server.send(200, "text/plain", "ok");
    });

    server.on("/tare3", HTTP_POST, []() {
        if (!isAppRequestAllowed()) {
            server.send(404, "text/plain", "404");
            return;
        }

        if (rejeitarDuranteConferencia()) return;
        if (modoManual) {
            cancelarFinalizacaoManual();
            agendaProvisoriaValida = false;
            motivoModo = "Tara em andamento. Salve e calibre os slots que ajustou para concluir.";
        }
        medicoes[2] = MedicaoSlot();
        String motivo;
        if (!tararSlot(celula3, "offSlot3", 3, motivo)) {
            server.send(500, "text/plain", motivo);
            return;
        }
        server.send(200, "text/plain", "ok");
    });

    server.onNotFound([]() {
        Serial.print("Nao encontrada: ");
        Serial.print(server.uri());
        Serial.print(" (metodo ");
        Serial.print(server.method() == HTTP_POST ? "POST" : (server.method() == HTTP_GET ? "GET" : "outro"));
        Serial.println(")");
        server.send(404, "text/plain", "404");
    });
}

// ===================== SETUP =====================

void setup() {
    Serial.begin(115200);
    WiFi.onEvent([](arduino_event_id_t evento, arduino_event_info_t info) {
        if (evento == ARDUINO_EVENT_WIFI_STA_GOT_IP) {
            String ip = IPAddress(info.got_ip.ip_info.ip.addr).toString();
            Serial.printf("[WiFi] Conectado | IP=%s | RSSI=%d dBm\n", ip.c_str(), WiFi.RSSI());
        } else if (evento == ARDUINO_EVENT_WIFI_STA_DISCONNECTED) {
            Serial.printf("[WiFi] Desconectado | motivo=%u\n",
                          (unsigned)info.wifi_sta_disconnected.reason);
        }
    });
    pinMode(BUZZER_PIN, OUTPUT);
    digitalWrite(BUZZER_PIN, LOW);
    ledcSetup(BUZZER_CANAL, TOM_AVISO, 8);
    ledcAttachPin(BUZZER_PIN, BUZZER_CANAL);
    ledcWriteTone(BUZZER_CANAL, 0);
    for (int i = 0; i < 3; i++) {
        pinMode(LED_PINS[i], OUTPUT);
        digitalWrite(LED_PINS[i], LOW);
    }
    prefs.begin("dispenser", false); // namespace "dispenser" na memoria NVS
    uint8_t desativacoes = prefs.getUChar(chaveDesativacoes, 0);
    slotsEmVigilancia = desativacoes & 7;
    desativacoesPendentes = (desativacoes >> 3) & slotsEmVigilancia;

    celula1.begin(DOUT_PIN_1, SCK_PIN_1);
    celula2.begin(DOUT_PIN_2, SCK_PIN_2);
    celula3.begin(DOUT_PIN_3, SCK_PIN_3);

    // Inicializa o RTC (nao trava o boot caso o modulo nao esteja conectado)
    iniciarRTC();

    if (!LittleFS.begin(false)) {
        Serial.println("Erro ao montar LittleFS");
        return;
    }

    restaurarMarcasLembretes();
    inicializarRetentativasApi();
    diagnosticarEspacoNvs();

    // Carrega o fator, o nome e o OFFSET DA TARA salvos de cada slot (se existirem)
    fatorSlot1 = prefs.getDouble("fatorSlot1", 0.0);
    nomeSlot1 = prefs.getString("nomeSlot1", "");
    calibradoSlot1 = (fatorSlot1 != 0.0);
    celula1.set_offset(prefs.getLong("offSlot1", 0));

    fatorSlot2 = prefs.getDouble("fatorSlot2", 0.0);
    nomeSlot2 = prefs.getString("nomeSlot2", "");
    calibradoSlot2 = (fatorSlot2 != 0.0);
    celula2.set_offset(prefs.getLong("offSlot2", 0));

    fatorSlot3 = prefs.getDouble("fatorSlot3", 0.0);
    nomeSlot3 = prefs.getString("nomeSlot3", "");
    calibradoSlot3 = (fatorSlot3 != 0.0);
    celula3.set_offset(prefs.getLong("offSlot3", 0));

    carregarHorarios("slot1_horarios", "slot1_hora_min", slot1HorariosMin, qtdHorariosSlot1, ultimoDiaDisparoSlot1);
    carregarHorarios("slot2_horarios", "slot2_hora_min", slot2HorariosMin, qtdHorariosSlot2, ultimoDiaDisparoSlot2);
    carregarHorarios("slot3_horarios", "slot3_hora_min", slot3HorariosMin, qtdHorariosSlot3, ultimoDiaDisparoSlot3);
    carregarDoses("slot1_doses", slot1Doses, qtdHorariosSlot1);
    carregarDoses("slot2_doses", slot2Doses, qtdHorariosSlot2);
    carregarDoses("slot3_doses", slot3Doses, qtdHorariosSlot3);
    for (int i = 0; i < 3; i++) {
        if (slotEmVigilancia(i)) limparSlotDesativado(i);
    }

    // Carrega o chat_id do Telegram salvo anteriormente (se o usuario ja
    // tiver preenchido isso no formulario inicial de /save)
    if (LittleFS.exists("/telegram_chatid.txt")) {
        File f = LittleFS.open("/telegram_chatid.txt", "r");
        if (f) {
            chatIdRemedio = f.readStringUntil('\n');
            chatIdRemedio.trim();
            f.close();
        }
    } else {
        Serial.println("[TELEGRAM] Nenhum chat_id salvo ainda.");
    }

    // Inicializar WiFi em modo STA
    WiFi.mode(WIFI_STA);
    delay(500);

    // Tentar conectar na rede salva
    bool wifiConectado = connectToSavedWifi();

    if (!wifiConectado) {
        // Desarma completamente as tentativas de STA antes de subir o AP
        WiFi.setAutoReconnect(false);
        WiFi.disconnect(true);   // true = apaga config STA salva na memória do driver
        delay(200);

        configModeActive = true;
        WiFi.mode(WIFI_AP_STA);
        bool apOk = WiFi.softAP(ssidAutoDose, passwordAutoDose);
        if (!apOk) Serial.println("[AP] Falha ao iniciar rede de configuracao.");
        delay(1000);
    } else {
        configModeActive = false;

        // Ja conectado na rede salva: aproveita e sincroniza o RTC com a hora da internet
        sincronizarRTCcomNTP();
    }

    // Rotas registradas SEMPRE, independente do modo
    setupRoutes();

    // Servidor iniciado SEMPRE
    server.begin();

    mutexHttps = xSemaphoreCreateMutex();
    if (!mutexHttps) Serial.println("[ENVIOS] ERRO: mutex HTTPS indisponivel.");
    if (mutexEnvios && mutexHttps && xTaskCreatePinnedToCore(executarEnvios, "envios", 12288, nullptr,
                                             1, &tarefaEnvios, 0) != pdPASS) {
        Serial.println("[ENVIOS] ERRO: tarefa nao iniciada. Pendencias mantidas; transporte indisponivel.");
    }

    if (mutexEnvios && mutexHttps && xTaskCreatePinnedToCore(executarEnviosTelegram, "telegram", 8192, nullptr,
                                             1, nullptr, 0) != pdPASS) {
        Serial.println("[TELEGRAM] ERRO: tarefa nao iniciada.");
    }

}

// ===================== LOOP =====================

void registrarEstadoBalanca(int slot, bool monitorado, bool calibrado) {
    enum class EstadoBalanca { Inicial, Inativo, NaoCalibrado, SemLeitura, Instavel, Estavel };
    static EstadoBalanca estadosAnteriores[3] = {};
    static unsigned long ultimoLogQuantidade[3] = {};
    EstadoBalanca estado = EstadoBalanca::Inativo;
    const char* mensagem = "inativo";
    if (monitorado) {
        if (!calibrado) {
            estado = EstadoBalanca::NaoCalibrado;
            mensagem = "sem calibracao";
        } else if (!medicaoDisponivel(slot)) {
            estado = EstadoBalanca::SemLeitura;
            mensagem = "leitura indisponivel";
        } else if (!medicoes[slot].estavel) {
            estado = EstadoBalanca::Instavel;
            mensagem = "leitura instavel";
        } else {
            estado = EstadoBalanca::Estavel;
            mensagem = "leitura estavel";
        }
    }
    bool mudouEstado = estado != estadosAnteriores[slot];
    estadosAnteriores[slot] = estado;
    unsigned long agora = millis();
    if (estado == EstadoBalanca::Estavel &&
        (mudouEstado || agora - ultimoLogQuantidade[slot] >= 5000UL)) {
        ultimoLogQuantidade[slot] = agora;
        Serial.printf("[SLOT %d] leitura estavel | quantidade estimada: %.1f comprimido(s)\n",
                      slot + 1, medicoes[slot].quantidade);
    } else if (mudouEstado) {
        Serial.printf("[SLOT %d] %s\n", slot + 1, mensagem);
    }
}

void loop() {
    atualizarSinalizacao();
    for (int i = 0; i < 3; i++) {
        const SlotConfiguravel& slot = slots[i];
        bool calibracaoProvisoria = finalizandoManual && slotsProvisorios[i].quantidade > 0;
        if (calibracaoProvisoria) {
            atualizarMedicao(i, slot.celula, slotsProvisorios[i].fator, true);
        } else if (slotAtivo(i) || (slotEmVigilancia(i) && slot.celula.is_ready())) {
            atualizarMedicao(i, slot.celula, slot.fator, slot.calibrado);
        }
        registrarEstadoBalanca(i, calibracaoProvisoria || slotAtivo(i) || slotEmVigilancia(i),
                               calibracaoProvisoria || slot.calibrado);
    }
    // handleClient roda SEMPRE, independente do modo
    server.handleClient();

    if (apShutdownPending && WiFi.status() == WL_CONNECTED && (long)(millis() - apShutdownAt) >= 0) {
        apShutdownPending = false;
        configModeActive = false;
        // SEM server.stop() aqui -- o servidor continua de pé
        WiFi.mode(WIFI_STA);  // Apenas STA, sem AP
    }

    // Reconhece primeiro as movimentacoes anteriores ao novo agendamento.
    verificarRetiradas();

    static unsigned long ultimaVerificacaoAgendaMs = 0;
    if (millis() - ultimaVerificacaoAgendaMs >= 1000) {
        ultimaVerificacaoAgendaMs = millis();
        verificarAgendaHorarios();
    }

    finalizarModoManual();
    processarHorariosPendentes();
    atualizarSinalizacao();

    processarAvisoTelegram();
    atualizarSinalizacao();
}
