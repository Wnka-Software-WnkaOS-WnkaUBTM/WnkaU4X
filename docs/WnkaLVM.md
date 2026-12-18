# WnkaLVM

WnkaLVM = **Wnka Linux Virtual Machine**. Это не вторая Linux и не замена
`LDSSFWO`. Это сервис внутри WKernelU4X, который позволяет использовать
готовые вендорные драйверы Linux 6.x, сохраняя WnkaU4X самодостаточной ОС со
своим NT/ReactOS-подобным слоем.

## Роль двух подсистем

- `LDSSFWO` — бинарная совместимость **userspace**: статические ELF, glibc,
  системные вызовы Linux.
- `WnkaLVM` — совместимость **kernel-mode**: driver-бинарники Linux (`.ko`).

Linux guest работает как «драйверный мозг», а реальное железо остаётся у
WKernelU4X:

```text
Linux 6.x guest + vendor .ko
        ↓ paravirtual PCI/MMIO
   WnkaLVM messages
        ↓
WKernelU4X backend → own device/driver → hardware
        ↓
   WnShellUX / X11 / TinyWM
```

Такой подход не требует отдавать guest-у прямой DMA: реальное устройство и
IOMMU-домен остаются у хоста. Для изоляции самого guest-ядра нужен VT-x/EPT,
но **IOMMU для устройства не обязателен**.

## Протокол

Сообщения имеют общий заголовок:

```c
struct Header {
    u32 type;
    u32 length;   // header + payload
    u64 request_id;
};
```

Ответ:

```c
struct ReplyHeader {
    u32 type;
    u32 length;
    u64 request_id;
    int status;   // 0 = ok
};
```

Типы сообщений: `Hello`, `DeviceProbe`, `MmioRead`, `MmioWrite`, `DmaAlloc`,
`DmaMap`, `IrqEnable`, `IrqAck`, `FrameReady`, `Shutdown`.

Guest видит синтетический PCI-девайс `574e:4b41` с BAR размером 16 байт:

| Смещение | Регистр   | Назначение                         |
|----------|-----------|------------------------------------|
| `0x00`   | `CTRL`    | бит 0 — старт операции             |
| `0x04`   | `STATUS`  | бит 0 — IRQ, бит 1 — frame ready   |
| `0x08`   | `DATA`    | тестовые данные                    |
| `0x0c`   | `IRQ_ACK` | сброс IRQ                         |

## Текущий этап

Реализована **backend-половина** без VT-x guest:

- `kernel/include/lvm/wnkalvm.h` — протокол;
- `kernel/src/lvm/wnkalvm.cpp` — synthetic PCI-устройство и обработка сообщений;
- `lvm info` / `lvm selftest` в WnShellUX;
- `tools/test-wnkalvm.sh` — boot-тест протокола.

Это позволяет проверять конвейер «MMIO → сообщение → Wnka device/driver»
без реального железа и без IOMMU.

## Следующие шаги

1. VT-x/EPT VMM в WKernelU4X и загрузка минимального Linux 6.x guest.
2. Guest-шлюз: виртуальный PCI-девайс, MMIO-trap и hypercall-канал.
3. initramfs guest-а: ядро, встроенный `.ko`, прошивки, `/bin/sh` и `.sh`-инициализация.
4. Первый простой реальный драйвер (не Intel HD Graphics).
5. Только после этого — GPU backend и проброс кадра в X11/TinyWM.
