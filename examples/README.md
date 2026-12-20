# Examples / 示例

English | [简体中文](#简体中文)

| File | What it is |
|---|---|
| [`Kernel-Add-snippet.plist`](Kernel-Add-snippet.plist) | The one `Kernel → Add` entry Regression needs. Put it after `Lilu.kext` and `WhateverGreen.kext`. |

Regression has no other OpenCore requirements: no ACPI changes, no boot-args, no device properties. Its own settings
live in the kext's `Info.plist` (see the [README](../README.md#configuration)).

---

## 简体中文

| 文件 | 说明 |
|---|---|
| [`Kernel-Add-snippet.plist`](Kernel-Add-snippet.plist) | Regression 需要的唯一一条 `Kernel → Add` 条目，放在 `Lilu.kext` 和 `WhateverGreen.kext` 之后。 |

Regression 对 OpenCore 没有其它要求：不需要改 ACPI、不需要 boot-args、不需要设备属性。它自己的设置在 kext 的 `Info.plist` 里（见 [README](../README.zh-CN.md#配置)）。
