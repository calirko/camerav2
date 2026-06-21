i have an esp32 board that i bought from mercado livre with this specs from the seller:
Especificações:
- Placa ESP32-WROVER-E: Xtensa® Dual-Core 32-bit LX6
- ROM: 448 KBytes
- RAM: 520 Kbytes
- Flash: 4 MB
- Clock: 80 a 240MHz (Ajustável)
- WiFi 802.11 b/g/n: 2.4 à 2.5 GHz
- Bluetooth BLE 4.2 BR/EDR e BLE (Bluetooth Low Energy)
- Conexão Wifi 2.4Ghz (máximo de 150 Mbps)
- Interface usb-serial: CP2102
- Antena embutida
- Conector micro-usb
- Wi-Fi Direct (P2P), P2P Discovery, P2P Group Owner mode e P2P Power Management
- Modos de operação: STA/AP/STA+AP
- Portas GPIO: 16
- GPIO com funções de PWM, I2C, SPI etc
- Tensão de Alimentação: 4,5 à 12,0 VDC (Pino Vin)
- Tensão de nível lógico: 3.3VDC (não tolera 5V)
- Corrente de consumo: 80mA (típica)
- Corrente de consumo: 500mA (máxima)
- Suporta Upgrade remoto de firmware
- Conversor analógico digital (ADC)
- RTC Integrado de 8Kb (Slown/Fast)
- Sensor integrado: Temperatura e Hall
- Interfaces: Cartão SD, UART(3 canais), SPI (3 canais), SDIO, I2C (2 canais), I2S (2 canais), IR, PWM LED (2 canais) e PWM motor (3 canais)
- Tipos GPIO: Digital IO (36), ADC 12-Bits (16 canais), DAC 8-Bits (2 canais), Sensor Capacitivo (10 canais); LNA pré-amplificador
- Temperatura de trabalho: -40° à +85° C
- Compatível com a IDE do Arduino
- Distância entre pinos: 2.54mm
- Dimensões: 51mm(L) x 22mm (P) x 7mm (A).
this folder were on is opened in arduino ide too, and i use it to download the necessary packages and use the serial/compile/flash. 
currently im trying to get this esp32 board to stream its camera feed ov2640 to my desktop so i can use it in other apps.
i want to prioritize smooth frame times and an at least visible comprehensible image. 
if necessary/practical, we can implement udp usage insteaad of tcp to transmit the video and also not use http as a server for the stream, needing a program in the computer to handle that receiving and generating a camera part for us.
gpio 2 pin is the integrated led, we can use it for some small debugging 