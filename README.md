# 💊 AutoDose

> Projeto de **Trabalho de Conclusão de Curso (TCC)** para automatizar o controle e a conferência de doses de medicamentos com ESP32.

![ESP32](https://img.shields.io/badge/ESP32-Microcontrolador-E7352C?style=for-the-badge&logo=espressif&logoColor=white)
![Arduino](https://img.shields.io/badge/Framework-Arduino-00979D?style=for-the-badge&logo=arduino&logoColor=white)
![PlatformIO](https://img.shields.io/badge/Build-PlatformIO-F5822A?style=for-the-badge&logo=platformio&logoColor=white)

## 📚 Sumário

- [Sobre o projeto](#-sobre-o-projeto)
- [Dependências](#-dependências)
- [Executar com PlatformIO](#-como-executar-com-platformio)
- [Executar com Arduino IDE](#-como-executar-com-arduino-ide)
- [Configuração e credenciais](#-configuração-e-credenciais)
- [Arquivos necessários](#-arquivos-necessários)
- [Referências](#-referências)

## 📌 Sobre o projeto

O firmware lê três balanças com células de carga HX711, acompanha horários e quantidades programadas e usa LEDs e buzzer para indicar lembretes e situações que exigem atenção. O ESP32 oferece uma interface web para configurar o dispositivo, e o RTC mantém o controle de horário. Há também integrações opcionais com Telegram e uma API.

O projeto usa o framework Arduino para ESP32 e pode ser compilado pelo **PlatformIO** ou pela **Arduino IDE**. Em qualquer uma das opções, instale as dependências antes de compilar.

O site de monitoramento do AutoDose está em um repositório separado: [Site-AutoDose](https://github.com/Juan-Foltran/Site-AutoDose).

## 🛠️ Dependências

### Bibliotecas externas

- **HX711**, de bogde — usada para ler as células de carga. No PlatformIO, a configuração solicita a versão `^0.7.5`.
- **RTClib**, da Adafruit — usada com o relógio de tempo real (RTC). No PlatformIO, a configuração solicita a versão `^2.1.4`.
- **Adafruit BusIO**, da Adafruit — dependência da RTClib. O PlatformIO a instala automaticamente como dependência da biblioteca; na Arduino IDE, instale-a pelo Library Manager caso seja solicitada.

### Suporte à placa ESP32

Instale também o pacote **esp32 da Espressif Systems**. Ele fornece o framework Arduino e as bibliotecas usadas pelo código, incluindo Wi-Fi, servidor web, LittleFS, Preferences, Wire, HTTPS, FreeRTOS e cJSON. Essas bibliotecas do framework não precisam ser instaladas separadamente pelo Library Manager.

As bibliotecas padrão de C/C++, como `deque`, também não precisam de instalação manual.

## 🚀 Como executar com PlatformIO

1. Instale o Visual Studio Code e a extensão **PlatformIO IDE**.
2. Abra a pasta do projeto no VS Code. O firmware deve estar em `src/main.cpp`.
3. Este repositório contém o firmware e o README; ele não inclui `platformio.ini`. Crie esse arquivo na pasta raiz com a configuração abaixo:

   ```ini
   [env:esp32doit-devkit-v1]
   platform = espressif32
   board = esp32doit-devkit-v1
   framework = arduino
   monitor_speed = 115200
   board_build.filesystem = littlefs
   lib_deps =
       bogde/HX711@^0.7.5
       adafruit/RTClib@^2.1.4
   ```

4. Conecte a placa ESP32 por USB. Ao compilar o projeto, o PlatformIO baixa automaticamente o suporte à plataforma, o framework e as bibliotecas declaradas em `lib_deps`.
5. Selecione **PlatformIO: Build** para compilar e **PlatformIO: Upload** para gravar o firmware.
6. Para usar a interface web, coloque os arquivos `setup.html`, `balance.html` e `style.css` em uma pasta `data` na raiz do projeto. Em seguida, execute **PlatformIO: Build Filesystem Image** e **PlatformIO: Upload Filesystem Image**. A imagem LittleFS é separada do firmware e precisa ser enviada novamente quando os arquivos web forem alterados.

## 🧰 Como executar com Arduino IDE

1. Instale a Arduino IDE e adicione o suporte da Espressif ao ESP32:
   - Abra **Arquivo > Preferências** e adicione `https://espressif.github.io/arduino-esp32/package_esp32_index.json` em **URLs adicionais para Gerenciadores de Placas**.
   - Abra o **Gerenciador de Placas**, procure por `esp32`, instale **esp32 by Espressif Systems** e reinicie a IDE.
2. No **Gerenciador de Bibliotecas**, instale **HX711** (bogde) e **RTClib** (Adafruit). Instale também **Adafruit BusIO** (Adafruit) se a IDE não a instalar como dependência automaticamente. Aguarde a instalação de todas antes de compilar.
3. A Arduino IDE exige um sketch principal `.ino`, mas também compila arquivos `.cpp` que estejam na pasta do sketch. Crie uma pasta `AutoDose`, coloque nela o arquivo `main.cpp` copiado de `src/main.cpp` e crie um arquivo `AutoDose.ino` vazio (o nome deve corresponder ao da pasta). Mantenha o firmware em `main.cpp`.
4. Em **Ferramentas > Placa**, selecione a placa ESP32 correspondente ao seu módulo (para a configuração usada no PlatformIO, **DOIT ESP32 DEVKIT V1**). Selecione também a porta serial correta.
5. Use **Verificar** para compilar e **Carregar** para gravar o firmware.
6. A interface web também depende dos arquivos LittleFS `setup.html`, `balance.html` e `style.css`. O botão **Carregar** grava apenas o firmware; envie os arquivos da pasta `data` separadamente usando uma ferramenta de upload LittleFS compatível com o pacote ESP32 instalado. Sem esses arquivos no LittleFS, as páginas web não estarão disponíveis.

## 🔐 Configuração e credenciais

Antes de usar integrações externas, configure a rede e os serviços conforme sua instalação. Substitua `ALTERE_ESSA_SENHA`, `SEU_TOKEN_TELEGRAM` e `https://sua-api.example.com` pelos valores apropriados. Não publique senhas, tokens ou outros dados de acesso.

## 📁 Arquivos necessários

O repositório contém `src/main.cpp` e este README. Para compilar com PlatformIO, crie o `platformio.ini` indicado acima. Para disponibilizar a interface web, também são necessários os arquivos `setup.html`, `balance.html` e `style.css` na pasta `data` e o envio deles ao LittleFS do ESP32.

## 🔗 Referências

- [Instalação do Arduino-ESP32 pela Arduino IDE](https://docs.espressif.com/projects/arduino-esp32/en/latest/installing.html)
- [Instalação de bibliotecas na Arduino IDE](https://support.arduino.cc/hc/en-us/articles/5145457742236-Install-libraries-in-the-Arduino-IDE)
- [Gerenciamento de dependências no PlatformIO](https://docs.platformio.org/en/stable/librarymanager/dependencies.html)

---

<p align="center">Desenvolvido para o <strong>TCC de Eletrônica</strong>.</p>
