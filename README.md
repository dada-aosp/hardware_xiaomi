# hardware/xiaomi

## Soong options

| Namespace | Variable | Description | Default |
| --------- | -------- | ----------- | ------- |
| XIAOMI_BIOMETRICS_FINGERPRINT | RUN_32BIT | Opt to run service in 32-bit mode only | false |
| XIAOMI_BIOMETRICS_FINGERPRINT | IMPL_VER | Fingerprint implementation version | V1 |
| XIAOMI_TOUCH | HIGH_TOUCH_POLLING_PATH | HighTouchPollingRate feature control path | |
| XIAOMI_TOUCH | KEY_DISABLER_CONTROL_PATH | KeyDisabler feature control path | |
| XIAOMI_TOUCH | KEY_SWAPPER_CONTROL_PATH | KeySwapper feature control path | |

## Upstream and credits

This repository is derived from the following upstream projects:

- [LineageOS/android_hardware_xiaomi](https://github.com/LineageOS/android_hardware_xiaomi) for the upstream Xiaomi hardware HALs and interfaces.
- [xiaomi-dada/android_hardware_xiaomi](https://github.com/xiaomi-dada/android_hardware_xiaomi) for Xiaomi 15 hardware adaptations.
- The [Android Open Source Project](https://source.android.com) and [Qualcomm CodeLinaro](https://git.codelinaro.org/clo/la) for base HAL interfaces and platform support.

## License

This repository is licensed under the Apache License, Version 2.0. See [LICENSE](LICENSE) for the full license text and [NOTICE](NOTICE) for upstream attribution, modification notices, and third-party BSD-licensed file details.
