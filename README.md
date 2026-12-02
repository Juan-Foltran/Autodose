# AutoDose

Projeto de **Trabalho de Conclusão de Curso (TCC)** para automatizar o controle e a conferência de doses de medicamentos com ESP32.

## Como funciona

O firmware lê três balanças com células de carga HX711, acompanha horários e quantidades programadas e usa LEDs e buzzer para indicar lembretes e situações que exigem atenção. O ESP32 oferece uma interface web para configurar o dispositivo; o RTC mantém o controle de horário. Integrações opcionais enviam avisos pelo Telegram e dados a uma API.

## Gravar no ESP32

1. Instale o Visual Studio Code com a extensão PlatformIO e abra este projeto. A configuração de placa e dependências está em `platformio.ini`.
2. Para compilar e gravar o firmware, conecte o ESP32 por USB e use **PlatformIO: Upload**.
3. Prepare os arquivos da interface na pasta `data` e execute **PlatformIO: Build Filesystem Image** para montar a imagem LittleFS; em seguida, use **PlatformIO: Upload Filesystem Image** para enviá-la ao ESP32. Envie a imagem sempre que alterar os arquivos web.
4. Configure a rede e os serviços na interface/código conforme sua instalação. Substitua `SEU_TOKEN_TELEGRAM`, `https://sua-api.example.com` e `ALTERE_ESSA_SENHA` por valores próprios antes de habilitar esses recursos. Não publique credenciais reais.

O repositório contém somente `main.cpp` e este README. Para compilar, são necessários também o `platformio.ini` do projeto, as dependências listadas nele e, para a interface web, os arquivos correspondentes na pasta `data`.
