# xrprobe

[![GitHub Sponsors](https://img.shields.io/badge/GitHub%20Sponsors-%D0%BE%D1%82%20%245-EA4AAA?labelColor=24292f&logo=githubsponsors&logoColor=white)](https://github.com/sponsors/davnozdu) [![PayPal](https://img.shields.io/badge/PayPal-%D0%BF%D0%BE%D0%B4%D0%B4%D0%B5%D1%80%D0%B6%D0%B0%D1%82%D1%8C%20%D0%BF%D1%80%D0%BE%D0%B5%D0%BA%D1%82-00457C?labelColor=0070ba&logo=paypal&logoColor=white)](https://paypal.me/davnozdu) [![ЮMoney](https://davnozdu.github.io/support/badges/yoomoney.svg)](https://yoomoney.ru/to/41001241988579)

Диагностический пробник для XREAL One Pro (VID `0x3318` / PID `0x0436`) и камеры XREAL Eye.

Цель — выяснить, как активируется камера Eye, чтобы использовать очки как «умные очки»
без вывода изображения: звук, микрофон и камера.

## Что делает

Только чтение. Ничего в очки не пишется без явного флага.

- `--info` — информация о HID-устройствах (`HIDIOCGRAWINFO`, report descriptor) и USB-топология
- `--syms <path.so>` — `dlopen` библиотеки и проверка, какие символы `NRBSP*` резолвятся
- `--call <path.so>` — попытка вызвать `NRBSPGetCameraStatus` с несколькими вариантами ABI,
  каждый в отдельном дочернем процессе, чтобы падение не убило пробник

## Чего здесь нет

**Проприетарные библиотеки XREAL в репозиторий не входят.** `libnr_glasses_api.so`,
`libota-lib.so` и прочее остаются у владельца устройства и подкладываются на телефон
локально. Код использует `dlopen`, поэтому при сборке они не нужны.

## Сборка

GitHub Actions собирает статический ARM64-бинарник (Android NDK, API 29).
Готовый файл — в артефактах сборки.

## Запуск

    adb push xrprobe /data/local/tmp/ && adb shell su -c "chmod 755 /data/local/tmp/xrprobe && /data/local/tmp/xrprobe --info"

## Поддержать проект

Проект делается в свободное время и бесплатно. Если он сэкономил вам время — можно отблагодарить:

[![GitHub Sponsors](https://img.shields.io/badge/GitHub%20Sponsors-%D0%BE%D1%82%20%245-EA4AAA?labelColor=24292f&logo=githubsponsors&logoColor=white)](https://github.com/sponsors/davnozdu) [![PayPal](https://img.shields.io/badge/PayPal-%D0%BF%D0%BE%D0%B4%D0%B4%D0%B5%D1%80%D0%B6%D0%B0%D1%82%D1%8C%20%D0%BF%D1%80%D0%BE%D0%B5%D0%BA%D1%82-00457C?labelColor=0070ba&logo=paypal&logoColor=white)](https://paypal.me/davnozdu) [![ЮMoney](https://davnozdu.github.io/support/badges/yoomoney.svg)](https://yoomoney.ru/to/41001241988579)

Спонсорство по желанию: код и релизы остаются открытыми для всех.
