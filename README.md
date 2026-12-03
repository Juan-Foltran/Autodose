# 💊 AutoDose

Projeto de **Trabalho de Conclusão de Curso (TCC)** para automatizar o controle e a conferência de doses de medicamentos com ESP32.

![ESP32](https://img.shields.io/badge/ESP32-Microcontrolador-E7352C?style=for-the-badge&logo=espressif&logoColor=white)
![Arduino](https://img.shields.io/badge/Framework-Arduino-00979D?style=for-the-badge&logo=arduino&logoColor=white)
![PlatformIO](https://img.shields.io/badge/Build-PlatformIO-F5822A?style=for-the-badge&logo=platformio&logoColor=white)

## 📚 Sumário

- [Sobre o projeto](#-sobre-o-projeto)
- [Tecnologias e dependências](#-tecnologias-e-dependências)
- [Como executar](#-como-executar)
- [Conectar à rede Wi-Fi](#-conectar-à-rede-wi-fi)
- [Configurar os slots](#-configurar-os-slots)
- [Relógio e integrações](#-relógio-e-integrações)
- [Referências](#-referências)

## 📌 Sobre o projeto

O firmware lê três balanças com células de carga HX711, acompanha horários e quantidades programadas e usa LEDs e buzzer para indicar lembretes e situações que exigem atenção. O ESP32 oferece páginas web para conectar o equipamento à rede e configurar os slots. O relógio RTC é ajustado pela hora da internet quando a conexão Wi-Fi está disponível.

O projeto usa o framework Arduino para ESP32 e é compilado com PlatformIO. O site de monitoramento do AutoDose está em um repositório separado: [Site-AutoDose](https://github.com/Juan-Foltran/Site-AutoDose).

## 🛠️ Tecnologias e dependências

- **ESP32 Arduino** — Wi-Fi, servidor web, LittleFS, Preferences, HTTPS e FreeRTOS.
- **HX711** (`bogde/HX711@^0.7.5`) — leitura das células de carga.
- **RTClib** (`adafruit/RTClib@^2.1.4`) — comunicação com o módulo RTC.
- **Adafruit BusIO** — dependência da RTClib, instalada automaticamente pelo PlatformIO.

As dependências do firmware estão declaradas em `platformio.ini`.

## 🚀 Como executar

1. Instale o Visual Studio Code e a extensão **PlatformIO IDE**.
2. Abra a pasta deste repositório no VS Code e conecte o ESP32 por USB.
3. Antes do primeiro upload, configure em `src/main.cpp` o ponto de acesso de configuração: o nome fica em `ssidAutoDose` (padrão `AutoDose`) e a senha em `passwordAutoDose`. Troque `ALTERE_ESSA_SENHA` por uma senha própria com **no mínimo 8 caracteres**. Não é uma senha de 1 a 8 caracteres: oito é o mínimo.
4. No PlatformIO, execute **Build** e depois **Upload** para compilar e gravar o firmware.
5. Execute **Build Filesystem Image** e **Upload Filesystem Image** para gravar os arquivos de `data/` no LittleFS. Repita o upload da imagem do sistema de arquivos sempre que alterar as páginas ou o CSS.
6. Abra o monitor serial a `115200` baud para acompanhar a conexão e consultar o IP recebido pelo ESP32 na rede local.

## 📶 Conectar à rede Wi-Fi

Quando não há uma rede salva ou o ESP32 não consegue conectar, ele inicia um ponto de acesso de configuração chamado **AutoDose**.

1. No celular ou computador, conecte-se à rede temporária **AutoDose** (ou ao nome que você definiu em `ssidAutoDose`). Use a senha definida em `passwordAutoDose` antes de gravar o firmware. Essa senha é diferente da senha da sua rede Wi-Fi local.
2. Abra `http://192.168.4.1` no navegador para carregar a página de configuração.
3. Informe o **nome da sua rede Wi-Fi (SSID)** e a **senha dessa mesma rede** nos campos do formulário. Os dois dados são necessários para o ESP32 entrar na rede local; não use aqui a senha do ponto de acesso AutoDose. Preencha também o **Telegram Chat ID**, obrigatório no formulário, e selecione **Conectar**.
4. Aguarde a confirmação de conexão. A página informa o IP local do ESP32; o mesmo endereço também aparece no monitor serial. Depois que o ponto de acesso AutoDose for desligado, conecte o celular ou computador à mesma rede Wi-Fi do ESP32 e abra `http://<IP-do-ESP32>` para acessar a página de slots.

Se a conexão falhar, a página mostra o erro e o ponto de acesso de configuração permanece disponível para tentar novamente. Confira o nome da rede, a senha e a intensidade do sinal. A rede e o Chat ID ficam salvos no LittleFS e são recuperados após reiniciar o equipamento.

![Página de configuração da rede Wi-Fi](docs/images/configuracao.png)

*Página inicial para cadastrar a rede Wi-Fi e o Telegram Chat ID.*

## ⚖️ Configurar os slots

Na página **Controle dos Slots**, configure cada compartimento que será usado:

1. Marque **Configurar Slot** para habilitar os campos do compartimento.
2. Informe o nome do medicamento e a quantidade de comprimidos colocada no slot para a calibração da balança.
3. Defina pelo menos um horário e a dose correspondente. É possível cadastrar até seis horários por slot.
4. Com o compartimento vazio, use **Fazer tara** para zerar a leitura daquela balança.
5. Coloque a quantidade informada no slot e selecione **Salvar e calibrar**. Aguarde a confirmação para concluir.

Ao menos um slot precisa permanecer ativo. Na página, o status também indica o modo de funcionamento. Em modo de devolução/retirada, slots ativos podem ser desativados pela própria tela; esvazie o compartimento antes de confirmar a desativação.

![Página de configuração dos slots e balanças](docs/images/balancas.png)

*Prévia com os três slots selecionados para mostrar os campos de medicamento, horário, dose e calibração.*

## 🕒 Relógio e integrações

- **RTC e horário:** ao conectar à rede Wi-Fi, o firmware consulta o servidor NTP `pool.ntp.org` usando UTC−3 e ajusta o RTC se o módulo estiver disponível. Mantenha o ESP32 conectado à internet para a sincronização.
- **Telegram:** `BOT_TOKEN` em `src/main.cpp` deve receber o token do bot para habilitar o envio de mensagens. O **Telegram Chat ID** é preenchido no formulário inicial. Não publique o token nem o inclua em commits públicos.
- **API:** `AUTODOSE_API_URL` em `src/main.cpp` contém um endereço de exemplo; substitua pela URL base da API usada pela instalação. A URL não é uma senha. `TELEGRAM_API_URL` já aponta para a API oficial do Telegram e normalmente não precisa ser alterada.

### Valores que precisam ser configurados

| Valor | Onde configurar | O que informar |
| :--- | :--- | :--- |
| Nome do ponto de acesso AutoDose | `ssidAutoDose` em `src/main.cpp` | `AutoDose` por padrão; pode ser personalizado. Não é um segredo. |
| Senha do ponto de acesso AutoDose | `passwordAutoDose` em `src/main.cpp` | Troque `ALTERE_ESSA_SENHA` por uma senha própria com pelo menos 8 caracteres. |
| Nome (SSID) da rede local | Campo **Nome da rede** na página de configuração | O nome exato da rede Wi-Fi à qual o ESP32 deve se conectar. |
| Senha da rede local | Campo **Senha** na página de configuração | A senha dessa rede Wi-Fi. É diferente da senha do ponto de acesso AutoDose. |
| Telegram Bot Token | `BOT_TOKEN` em `src/main.cpp` | Token do bot; necessário para os envios pelo Telegram. Trate como segredo. |
| Telegram Chat ID | Campo **Telegram Chat ID** na página de configuração | Identificador do chat de destino; o formulário exige esse campo. |
| URL da API | `AUTODOSE_API_URL` em `src/main.cpp` | URL base real da API, caso essa integração seja usada; não é uma senha. |

Não altere `TELEGRAM_API_URL` para apontar à sua API: ela é o endereço fixo da API oficial do Telegram.

## 🔗 Referências

- [Documentação do PlatformIO](https://docs.platformio.org/)
- [Instalação do Arduino-ESP32](https://docs.espressif.com/projects/arduino-esp32/en/latest/installing.html)
- [Bibliotecas do PlatformIO](https://docs.platformio.org/en/stable/librarymanager/dependencies.html)

---

<p align="center">Desenvolvido para o <strong>TCC de Eletrônica</strong>.</p>
