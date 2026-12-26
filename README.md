# LightTouchEmu — настоящий iPhone 5 (iOS 10.3.4) в окне Windows

Нативная Windows‑оболочка для `qemu-ios` (`qemu-arm.dll`): запускает **настоящую прошивку iPhone 5** (n42ap / iPhone5,2, iOS 10.3.4 14G61) на QEMU ARM TCG, показывает живой экран в обычном Win32‑окне и пробрасывает в гостя тач и кнопки.

В комплекте: джейлбрейк в один клик, **Cydia**, установка IPA, заставка **KnightForge**, а также companion‑приложение **KnightForge Remote** для Android — можно смотреть экран и управлять телефоном с физического телефона по локальной сети.

> ⚠️ В репозитории **нет** прошивок и данных Apple: IPSW, образы NAND, расшифрованные кэши и `kboot` в поставку не входят. IPSW пользователь предоставляет сам.

---

## Возможности

| Возможность | Статус | Комментарий |
|---|---|---|
| Загрузка iOS 10.3.4 на iPhone 5 (n42ap) | ✅ | QEMU ARM TCG (`-accel tcg,thread=multi`), реальный NAND‑образ |
| Экран 640×1136 | ✅ | Прямой GDI‑блит кадра гостя, окно масштабируется |
| Тач и кнопки | ✅ | Мышь = палец, Home / Power / громкость |
| Заставка KnightForge при загрузке | ✅ | `run\assets\knightforge-splash.bmp`, снимается при появлении SpringBoard |
| Джейлбрейк (root, remount rw, suid) | ✅ | 5 патчей `kboot` (см. ниже) |
| Cydia | ✅ | Устанавливается из payload, иконка появляется после respring |
| Установка IPA | ⚠️ | Через `ipainstaller` (`run\ipa-tools\ipainstaller` уже в комплекте); нужны незашифрованные сборки под armv7 / iOS ≤ 10.3.4 |
| Companion «KnightForge Remote» (Android) | ✅ | APK в `run\assets\KnightForgeRemote.apk`, исходник в `android\KnightForgeRemote` |
| Интернет внутри гостя | ❌ | `-netdev user,...,lan=off` — внешней сети у телефона нет |
| iPhone 12 / A12 / iOS 18 | ❌ | Не поддерживается; см. «Ограничения» |

### Что делают 5 патчей `kboot`

Хост патчит вашу локальную копию `kboot.bin` (оригинал не изменяется) перед запуском:

| Смещение | Что патчится | Зачем |
|---|---|---|
| `0x1030e8` | Mount EPERM `bne` → `b.w` | Разрешить remount корня с `rw` |
| `0x102098`, `0x1020b4` | `orr #8` → `orr #0` (NOSUID) | Снять `nosuid` с remount |
| `0x7ea7e0` | AMFI mmap helper → `mov r0,#1; bx lr` | Разрешить ad‑hoc dylib'ы (AMFI mmap bypass) |
| `0xfc006c` | `sb_evaluate` → обнулить все 12 байт результата и `bx lr` | Разрешить все проверки Seatbelt (Cydia пишет вне контейнера) |

Пятый патч критичен для Cydia: без него `MetaFile_.Open(".../metadata.cb0")` упирается в отказ песочницы и вызывает `exit(-1)`.

### Cydia и launch watchdog

Холодный (первый) запуск Cydia на эмулируемом CPU дольше 20 секунд, поэтому SpringBoard убивает процесс по launch watchdog (`0x8badf00d`) и возвращает Home Screen. К этому моменту Cydia уже успевает создать `metadata.cb0` и кэши, поэтому **второй запуск открывается нормально и остаётся на экране**.

Задача «Джейлбрейк» в хосте делает это автоматически:

1. устанавливает payload и запускает `/usr/libexec/cydia/startup`;
2. делает respring;
3. выполняет «прогрев»: первый (холодный) запуск Cydia → ждёт ~24 с, пока watchdog успокоится → запускает Cydia снова → проверяет `frontmost` и пишет «Cydia установлена и открыта».

---

## Быстрый старт

1. Скачайте релиз и распакуйте папку (структура `run\`, `tools\`, …).
2. Подготовьте экземпляр устройства в `instances\n42ap-14G61` (NAND, `kboot.bin`, `sim` и т. д.) из **своего** IPSW iPhone 5, iOS 10.3.4 14G61 — скриптом `tools\run_create.ps1` или совместимым способом.
3. Запустите:

```powershell
run\LightTouchEmu.exe --autostart
```

или просто `run\LightTouchEmu.exe` и нажмите старт в окне.

### Подготовка устройства из своего IPSW

Прошивка в репозиторий не входит и не может входить: IPSW iPhone 5 весит ~1,9 ГБ, NAND — ~17 ГБ, а GitHub отклоняет файлы больше 100 МБ и не предназначен для перепубликации прошивок Apple. Каждый пользователь готовит телефон из **своего** IPSW:

1. Скачайте IPSW **iPhone5,2, iOS 10.3.4 (14G61)** с серверов Apple (или через ipsw.me) и положите его как `D:\KimiData\iphone5-10.3.4.ipsw`.
2. Возьмите полный пакет (Release): `run\firmwarekit.exe`, `run\LightTouchDevice.exe`, `run\qemu-arm.dll`, `run\guest-tools\`, `real\LightTouchMac\...\firmware-catalog.json`.
3. Запустите `tools\run_create.ps1` — скрипт вызывает `firmwarekit.exe create --ipsw ... --out D:\KimiData\device` и готовит расшифрованные NAND и `kboot.bin`. Пути в скрипте (`D:\KimiData`, `D:\Swift`, `D:\msys64`) при необходимости поправьте под свою машину.
4. Создайте экземпляр: скопируйте содержимое `D:\KimiData\device\` (папка `nand`, `kboot.bin`, `device.lock.json` и др.) в `D:\KimiData\instances\n42ap-14G61\`. Для разреженного NAND копируйте с сохранением sparse (см. `tools\compact_sparse.exe` / `tools\compact_live.ps1`), иначе образ займёт все 17 ГБ.
5. Запустите `run\LightTouchEmu.exe --autostart`. При первом запуске хост сам создаст патченую копию `kboot-patched.bin` (5 патчей, оригинальный `kboot.bin` не изменяется).

### Флаги командной строки

| Флаг | Назначение |
|---|---|
| `--autostart` | Сразу загрузить телефон, не дожидаясь нажатия кнопки |
| `--launcher` | Запустить во встроенном лаунчере (выбор модели/устройства) |
| `--no-console` | Не открывать консольное окно с логами |
| `--no-remote` | Отключить companion‑сервер (UDP 47610 / TCP 47611) |
| `--pair-code NNNNNN` | Передать 6‑значный код сопряжения (используется при перезапуске лаунчера) |
| `--auto-jailbreak` | Выполнить джейлбрейк автоматически после загрузки |
| `--shot-dir DIR`, `--shot-every N` | Автоснимки экрана (для отладки/скриншотов) |
| `--quit-after N` | Завершить эмулятор через N секунд (автотесты) |
| `--diag-crash` | Скрытый диагностический режим: лог CrashReporter и текстовый канал команд (`agent_cmd.txt` → `agent_out.txt`) |

Логи: `instances\n42ap-14G61\host.log`, `qemu.log`, `serial.log`.

---

## Companion «KnightForge Remote» (Android)

- APK: `run\assets\KnightForgeRemote.apk` (исходник — `android\KnightForgeRemote`, сборка `tools\build_apk.py`).
- ПК и телефон должны быть в одной локальной сети.
- Хост поднимает discovery по UDP `47610` и TCP‑сервер на `47611`.
- В приложении найдите ПК и введите 6‑значный код сопряжения из окна эмулятора — после пары телефон получает живой экран и может тапать/свайпать.

---

## Сборка из исходников

### Хост

Нужны MSVC (C++20) и Windows SDK. Путь к `vcvars64.bat` при необходимости поправьте в `tools\build_host.cmd`.

```bat
tools\build_host.cmd
:: или в другой файл:
tools\build_host.cmd D:\path\to\LightTouchEmu.exe
```

Скрипт компилирует `host\main.cpp` в `run\LightTouchEmu.exe`.

### QEMU

`run\qemu-arm.dll` — сборка [qemu-ios](https://github.com/penando/qemu-ios) (GPLv2) для Windows; исходники лежат в `real\qemu-ios`, скрипты/логи сборки — в `tools\`. Готовый `qemu-arm.dll` в репозиторий лучше не коммитить без соответствующего исходного кода и лицензии.

### Companion APK

```powershell
python tools\build_apk.py
```

---

## Структура репозитория

```
host\main.cpp          исходник Win32‑хоста (весь UI, джейлбрейк, IPA, companion)
run/                   НЕ коммитить бинарники движка (qemu-arm.dll, *.exe); в репозиторий идут только:
  assets/              knightforge-splash.bmp, иконка, KnightForgeRemote.apk (шрифты SF и afc2 — только в релизе, не в git)
  ipa-tools/           ipainstaller для установки IPA
tools\                 скрипты сборки (build_host.cmd, build_apk.py, run_create.ps1, …)
real\qemu-ios\         исходники движка qemu-ios
real\LightTouchMac\    оригинальный macOS‑проект Light Touch (референс/идея)
android\KnightForgeRemote\  исходник companion‑приложения
instances\n42ap-14G61\ образ конкретного телефона (NAND, kboot, sim) — НЕ коммитить
cache\                 расшифрованные кэши и payload джейлбрейка — НЕ коммитить
```

---

## Что не нужно коммитить

`instances\`, `cache\`, `temp\`, `*.ipsw`, `device\nand`, `kboot-patched.bin`, `*.log`, `*.obj`, `build\`, `__pycache__\`, локальные ключи (`android\knightforge.keystore`). В репозитории должен быть только код и небольшие ассеты; прошивки и образы телефонов — у пользователя.

```gitignore
instances/
cache/
temp/
build/
*.ipsw
*.log
*.obj
kboot-patched.bin
device/nand
android/knightforge.keystore
__pycache__/
```

---

## Ограничения

- Только **iPhone 5 (n42ap), iOS 10.3.4 (14G61)**; другие устройства и версии не заявлены.
- Гость 32‑битный (ARMv7), QEMU TCG — медленнее реального телефона, первый запуск Cydia упирается в 20‑секундный watchdog (см. выше).
- Внешнего интернета у гостя нет; Wi‑Fi/Cell в QEMU работают в изолированном режиме (`lan=off`).
- IPA ставятся только незашифрованные (сборки из Xcode / открытые релизы); IPA из App Store защищены FairPlay и не подойдут.
- iPhone 12 / A12 (T8020) и iOS 18 не поддерживаются: готового эмулятора для них не существует, `darwin-vm` даёт только консольный root‑shell без экрана/тача/сети. Не открывайте issue про A12/XR — это не входит в планы проекта.

---

## Лицензии и правовая информация

- Хост (`host\main.cpp`) — MIT, см. `LICENSE`.
- `qemu-ios` / `qemu-arm.dll` — GPLv2; при распространении бинарника приложите исходники и текст лицензии.
- ANGLE (`libGLESv2.dll`, `libEGL.dll`) и прочие сторонние библиотеки — под своими лицензиями (см. каталог `licenses\`, если он есть в релизе).
- Apple, iPhone, iOS — товарные знаки Apple Inc. Проект не связан с Apple и не распространяет её ПО.
- Проект не связан с `LightTouchMac`/`Light Touch`; `real\LightTouchMac` используется только как референс.

---

## Благодарности

- [qemu-ios](https://github.com/penando/qemu-ios) — движок эмуляции Apple ARM.
- [LightTouchMac](https://github.com/samhenrigold/LightTouchMac) — идея и референсный проект.
- Всем, кто тестировал сборки и присылал отчёты.
