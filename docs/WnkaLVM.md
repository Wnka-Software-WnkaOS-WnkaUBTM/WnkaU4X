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

## Guest на Linux 6.x

В качестве основы выбран **Tiny Core CorePure64 17.1**: это редакция Core
(только ядро + `core.gz`, без X11), а её `vmlinuz64` содержит
`6.18.35-tinycore64`. Конфиг ядра собирается с generic x86-64 target
(`CONFIG_X86_NATIVE_CPU` выключен), а `busybox` и тестовая программа имеют
ELF note `x86-64-baseline` — без требования v2/v3/AVX. Старый CorePure64 6.4.1
не подходит: там ядро `3.16.6-tinycore64`.

Guest-сторона пока проверяется отдельно в QEMU:

- `lvm/guest/wnkalvm_proto.h` — общий C-протокол, байт-совместимый с хостовым;
- `lvm/guest/wnkalvm_guest.c` — модуль ядра Linux 6.x с `/dev/wnkalvm` и
  драйвером синтетического PCI-устройства `574e:4b41`;
- `lvm/guest/wnkalvm_guest_test.c` — userspace smoke-тест hello/probe/MMIO/DMA/IRQ;
- `tools/build-lvm-guest.sh` — сборка модуля и initrd-оверлея поверх CorePure64;
- `tools/test-lvm-guest.sh` — загрузка guest и проверка протокола.

Сборка скачивает ISO CorePure64 (~25 МБ) и исходник ядра (~152 МБ) в
`build/lvm-guest`. Если исходник уже распакован, укажите `KERNEL_SRC=/path/to/linux-6.18.35`,
чтобы не повторять загрузку. Повторные загрузки защищены проверкой архивов и
блокировкой `build/lvm-guest/.build.lock`, поэтому параллельные `make` не
портят распаковку.

Из корня проекта доступны цели Makefile:

```sh
make lvm-guest    # только собрать kernel + initrd-overlay guest
make run-lvm      # собрать и загрузить guest в интерактивную консоль
make run-guest    # псевдоним run-lvm
make test-lvm     # загрузить тот же guest и проверить протокол
```

В консоли guest после загрузки доступны `/dev/wnkalvm` и
`/lvm/wnkalvm_guest_test`; выход из QEMU — `Ctrl+A`, затем `X`.

Это **не загрузка Linux внутри WKernelU4X**: сейчас проверяется guest-половина
конвейера на настоящем Linux 6.18, чтобы не портить текущую систему.
Параллельно добавлен VT-x-каркас самого WKernelU4X (см. ниже).

## Текущий этап

Реализованы обе половины протокола, начальный VT-x VMM и реальный вендорный
драйвер пока не подключены:

- `kernel/include/lvm/wnkalvm.h` — протокол;
- `kernel/src/lvm/wnkalvm.cpp` — synthetic PCI-устройство и обработка сообщений;
- `lvm info` / `lvm selftest` в WnShellUX;
- `tools/test-wnkalvm.sh` — boot-тест хостового backend;
- guest-модуль и тесты из раздела выше;
- `kernel/src/vmm/vmx.cpp` + `kernel/src/vmm/vmx_entry.S` — VMXON/VMCS,
  64-битный guest, цикл vCPU (`VMLAUNCH`/`VMRESUME`), обработка `CPUID`,
  `VMCALL`-hypercall в `lvm::dispatch()` и selftest-выход;
- `vmm info` / `vmm selftest` и `make test-vmx` — регресс VT-x во вложенном KVM.

Это позволяет проверять конвейер «MMIO → сообщение → Wnka device/driver»
без реального железа и без IOMMU, а также отдельно проверять, что WKernelU4X
уже умеет входить в VMX non-root и возвращаться по `VMCALL`.

## Следующие шаги

1. Обработка `CPUID`/`HLT` и переиспользуемый цикл vCPU вместо одного `VMLAUNCH`.
2. Привязка VM-exit/MMIO-trap к `lvm::dispatch()` и замена loopback-устройства
   guest на реальный hypercall/shared-memory канал. Затем загрузка Linux 6.x
   внутри WKernelU4X.
3. initramfs guest-а: ядро, встроенный `.ko`, прошивки, `/bin/sh` и `.sh`-инициализация.
4. Первый простой реальный драйвер (не Intel HD Graphics).
5. Только после этого — GPU backend и проброс кадра в X11/TinyWM.
