# PicoGUS

![PicoGUS Logo](picogus-logo.svg)

[![Build Status](https://github.com/polpo/picogus/actions/workflows/build.yml/badge.svg)](https://github.com/polpo/picogus/actions/workflows/build.yml)

UltraGS для Sprinter: [руководство программиста](host/sprinter/ultrags/docs/ULTRAGS-PROGRAMMING.md),
[PDF для печати](host/sprinter/ultrags/docs/ULTRAGS-PROGRAMMING.pdf),
[утилиты и сборка](host/sprinter/ultrags/README.md).
S3M PCM через native API и GS: mono/stereo 8/16 bit, эффекты ST3, общий пул32 голосов.
[Проверка S3M на карте](host/sprinter/ultrags/docs/S3M-README.md); HOST_PASS / REAL_PENDING.

## UltraGS и Wi-Fi NE2000 на Pico W

Для PicoGUS 1.x с Raspberry Pi Pico W (RP2040) есть отдельный образ
с загрузчиком и каталогом одного режима UltraGS (ID 8).
UltraGS/GS и AdLib доступны одновременно с сетевой картой NE2000.
Сборка использует Pico SDK 2.1.1 с инициализированным `cyw43-driver` и те же
инструменты, что и `firmware`.

```sh
make -f Makefile.ultrags picow-firmware
```

Прошейте `build/CURRENT-PICOW.UF2` через BOOTSEL. Эквивалентная конфигурация
CMake — `PROJECT_TYPE=ULTRAGS_PICOW` с платой `picow_fast`. Команда
`make -f Makefile.ultrags picow-check` дополнительно проверяет на ПК
ранний IOCHRDY на CONFIG и обмен SDPCM во время приёма кадров.
В DSS команда `FCFG INFO /DIAG` проверяет каталог и запущенный режим.
Для настройки сети подходит `FNETCFG.EXE` из SpFusion. Выполните
`FNETCFG SCAN`, `FNETCFG USE <номер> "<пароль>"` и проверьте
`FNETCFG STATUS`. Для известной сети можно сразу вызвать
`FNETCFG JOIN "<SSID>" "<пароль>"` или `FNETCFG OPEN "<SSID>"`.
После подключения выполните `NETCFG -i` и `IFUP` из комплекта
`sprinter-rtl8019a`. Команда `FNETCFG BIND` задаёт слот и порт явно.
`FNETCFG SAVE` сохраняет настройки при остановленном воспроизведении.

`FNETCFG STATUS` показывает RSSI и счётчики пропусков с момента запуска.
Значения шестнадцатеричные, `FF` означает 255 и более.

| Счётчик | Что произошло |
|---|---|
| `R` | Переполнилась очередь принятых кадров |
| `Q` | Переполнилась очередь кадров на отправку |
| `T` | Драйвер CYW43 вернул ошибку при отправке |
| `L` | Кадр на отправку отброшен при отсутствии связи или после смены подключения либо сброса NIC |

С чистыми настройками NIC занимает `200h–21Fh`. При переходе с другой
прошивки сохраняется предыдущая допустимая база NE2000. Модель NE2000,
протокол настройки и очереди кадров взяты из SpFusion_Pico2350B (`c095b36`).
Воспроизведение MOD в Patefon подтверждено на Sprinter. Работа сети под
звуковой нагрузкой и устойчивость DHCP/PING ожидают повторной проверки.
После перехода с другой прошивки этот образ загружает UltraGS даже при
сохранённом выборе GUS. Сохранённые сетевые настройки доступны после обновления.

ISA sound card and CD-ROM drive emulation on the Raspberry Pi Pico's RP2040 microcontroller. PicoGUS can emulate:

* [Gravis Ultrasound (GUS)](https://en.wikipedia.org/wiki/Gravis_Ultrasound) - the primary focus of PicoGUS, hence the name
* [Sound Blaster 16](https://en.wikipedia.org/wiki/Sound_Blaster_16) (OPL3) / [Sound Blaster Pro 2](https://en.wikipedia.org/wiki/Sound_Blaster#Sound_Blaster_Pro_2,_CT1600) (OPL3) / [AdLib](https://en.wikipedia.org/wiki/Ad_Lib,_Inc.) (OPL2)
* [MPU-401 (with intelligent mode)](https://en.wikipedia.org/wiki/MPU-401) - outputs MIDI data on 3.5mm MIDI TRS connector
* [Tandy 3-voice](http://www.vgmpf.com/Wiki/index.php?title=Tandy_3_Voice)
* [CMS/Game Blaster](http://nerdlypleasures.blogspot.com/2012/10/all-you-ever-wanted-to-know-about.html)
* [Game port joystick](https://en.wikipedia.org/wiki/Game_port)
* [Panasonic/MKE CD-ROM](https://en.wikipedia.org/wiki/Panasonic_CD_interface)

Current status: perpetual beta! See the [main wiki page](https://github.com/polpo/picogus/wiki) for current status and the [compatibility list](https://github.com/polpo/picogus/wiki/Compatibility-list) for support status of various DOS programs and other system compatibility notes. This project has a heavy demoscene focus due to the GUS's history so that's what I've concentrated on, but GUS support in games is very good to excellent.

Want to buy a PicoGUS? Fully assembled PicoGUS 2.0 sound cards are available from these sources, all of whom ship worldwide:

* [Joe's Computer Museum Shop](https://jcm-1.com/product/picogus-v2/) - in US 🇺🇸
* [Serdashop](https://www.serdashop.com/PicoGUS) - in EU 🇪🇺
* [Flamelily IT](https://shop.flamelily.co.uk/picogus) - in UK 🇬🇧

Want to make your own PicoGUS? See the [build guide](https://github.com/polpo/picogus/wiki/Building-your-PicoGUS). Note that the more DIY friendly v1.1.1 hardware has some documented issues with reset – a forthcoming v1.2 revision will fix these issues. **Important caveat**: due to the specs of the Pico, assumptions made by programs written to use the GUS, the imprecise nature of emulation, and the varying specs of retro DOS PC hardware, some things will likely never be perfect. **This is still a work in progress.**

Have a PicoGUS and want to use it? See the [configuring and using your PicoGUS guide](https://github.com/polpo/picogus/wiki/Configuring-and-using-your-PicoGUS).

Want to support PicoGUS? I have a limited number of machines to test PicoGUS in and donating either money or motherboards would be greatly appreciated and help increase the compatibility of PicoGUS.

You can donate via [PayPal](https://paypal.me/ianpolpo) or Ko-Fi: [![ko-fi](https://ko-fi.com/img/githubbutton_sm.svg)](https://ko-fi.com/U7U6IZTCB)

![PicoGUS 2.0 PCB](https://github.com/polpo/picogus/assets/1544908/821f109e-6e85-4230-8ad6-4359dd04f539)

![PicoGUS v1.1 beta PCB](https://user-images.githubusercontent.com/1544908/215666529-fc694b8f-aec3-4679-87df-b53d0c406c99.jpg)

See/hear PicoGUS in action on YouTube:

Videos by others:

[<img src="https://i3.ytimg.com/vi/08IPnmvuatw/maxresdefault.jpg" width=400>](https://www.youtube.com/watch?v=08IPnmvuatw)
[<img src="https://i3.ytimg.com/vi/bBYUTwKRyNk/maxresdefault.jpg" width=400>](https://youtu.be/bBYUTwKRyNk)
[<img src="https://i3.ytimg.com/vi/oEHVB0FITqU/maxresdefault.jpg" width=400>](https://youtu.be/oEHVB0FITqU)
[<img src="https://i3.ytimg.com/vi/aeejxbaAQ4g/maxresdefault.jpg" width=400>](https://youtu.be/aeejxbaAQ4g)
[<img src="https://i3.ytimg.com/vi/okSBZJwqVb8/maxresdefault.jpg" width=400>](https://youtu.be/okSBZJwqVb8)

My videos:

[<img src="https://i3.ytimg.com/vi/h4iWSnTc9Ag/maxresdefault.jpg" alt="September 2022 update" width=400>](https://youtu.be/h4iWSnTc9Ag)
[<img src="https://i3.ytimg.com/vi/CkJvkJVRscQ/maxresdefault.jpg" alt="October 2022 update" width=400>](https://youtu.be/CkJvkJVRscQ)
[<img src="https://i3.ytimg.com/vi/F5Zk_hHHkTg/maxresdefault.jpg" alt="December 2022 update" width=400>](https://youtu.be/F5Zk_hHHkTg)
[<img src="https://i3.ytimg.com/vi/sOHTagrWcIE/maxresdefault.jpg" alt="January 2023 update" width=400>](https://youtu.be/sOHTagrWcIE)
[<img src="https://i3.ytimg.com/vi/2LBXzy4Fus0/maxresdefault.jpg" alt="March 2023 update" width=400>](https://youtu.be/2LBXzy4Fus0)

## Open Source Credits

* [Raspberry Pi Pico C/C++ SDK](https://github.com/raspberrypi/pico-sdk)
* `pico_audio_i2s` from [pico-extras](https://github.com/raspberrypi/pico-extras)
* `stdio_async_uart` from [PicoCart64](https://github.com/kbeckmann/PicoCart64)
* `gus-x.cpp` adapted from [DOSBox-X](https://github.com/joncampbell123/dosbox-x)
* OPL/AdLib emulation from [rp2040-doom](https://github.com/kilograham/rp2040-doom) (based on [emu8950](https://github.com/digital-sound-antiques/emu8950))
* MPU-401 emulation adapted from [HardMPU](https://github.com/ab0tj/HardMPU) and [DOSBox-X](https://github.com/joncampbell123/dosbox-x)
* Tandy 3-voice emulation based on code contributed by [Aaron Giles](https://aarongiles.com/), adapted from [DREAMM](https://aarongiles.com/dreamm/) 
* CMS emulation based on code contributed by [Aaron Giles](https://aarongiles.com/), adapted from [DREAMM](https://aarongiles.com/dreamm/)
* USB support uses [TinyUSB](https://github.com/hathach/tinyusb) and [tusb_xinput](https://github.com/Ryzee119/tusb_xinput) with USB mass storage improvements by rppicomidi and wbcbz7.
* FAT drive support by [FatFS](https://elm-chan.org/fsw/ff/)

## License

The hardware portions of this repository (hw/ directory) are licensed under the CERN OHL version 2, permissive.

The software portions of this repository (sw/, pgusinit/ directories) as a collection are licensed under the GNU GPL version 2. Some files are individually dual-licensed under BSD or MIT licenses – see the license in the file headers for details.
