# The library `luban.mvm`

`import luban.mvm;` gives a machine in the caller's process. It imports neither a provider nor a device
nor a file service: they are handed to it.

- `MachineSpec` says what is asked for: processors, memory, the kernel and how it is started, shared
  directories, devices by name. `refusals` says every reason it cannot be given.
- `recognize` reads from an image how its kernel is started: `linux-x86_64`, `linux-arm64` or `multiboot`.
- `initial_archive` makes the files a kernel starts with from names and bytes: a cpio archive (newc), which a
  Linux takes as its first root.
- `load` places a kernel in a memory with what it is told about the machine: a Linux's command line, initial
  files and memory with boot parameters and ACPI tables on x86_64 or a device tree on arm64, or the multiboot
  information. Told how often a second the time stamp counter counts, it adds `tsc_early_khz=` to an x86_64
  Linux's command line that has none; `Machine::start` tells it what the provider said.
- `Machine::start(spec, images, parts)` makes and runs one: `parts` is a connection to a processors'
  provider (openhal §9.9), the devices (`openhal::machine::Device`) and where the serial port's bytes go.
  It gives a running machine or every reason there is none.
- `wait()` runs the machine's loop until it ends, and says how: powered off, reset, crashed, stopped or a
  fault. `pause`, `resume`, `power_off` and `post` may be called from any thread; `watch` reads a stream on
  the loop; `serial_input` is what a kernel reads from the serial port.
- `usage()` counts what has crossed between the two processes.

The loop waits with `openkal.event` for the provider, for the guest's notifications and for what is
watched; a source the system does not complete there has a thread of its own. A machine that does nothing
uses no processor time.

A device's registers are answered across the connection; a write to its notify register becomes an event,
its interrupt is an event, and its two interrupt registers are answered by the provider from the memory
the two processes share. Devices are placed from `0xd0000000`, one page each, on interrupt lines 9 to 23,
which they share where there are more than 15 of them: at most 64.

A machine has a few registers of its own (`Board`; openhal §8.5, §8.8): a serial port for early output, a clock
that says the date in UTC (`Parts::now`; this system's date without it) and cannot be set, and the places at which a kernel says that it panicked, powers off
and resets. An x86_64 kernel finds them at a PC's ports and in the ACPI tables, an arm64 kernel in memory from
`0xd0100000` and in the device tree; there it powers off and resets by PSCI, which the provider answers.

A shared directory is a device too: the caller places one `virtio::Share` for each of `MachineSpec::shares`,
in their order, before the other devices. It hands its requests to whoever answers them and is told of each
completion from any context; `Contexts` are a few contexts of the machine's own for that, so that what takes
long does not run on the loop. The program's parts (`apps/mvm/src/parts.cppm`) join a `Share`, a directory
and xfs's service so. A machine that goes detaches its devices: a completion that comes later writes nothing.

Every other device is one too: the caller makes it, puts it in `Parts::devices` and names it in
`MachineSpec::devices`, once for each. Those of one name are placed in the order they are given, which is the
order a Linux numbers them: the first `block` is `vda`, the first `input` its first event device. `refusals`
says which are asked for and not brought. The devices, from openhal's implementations in ohal:

| Name | Device (`openhal::virtio::`) | The caller gives it | A Linux sees |
|---|---|---|---|
| `console` | `Console` | where the output goes; what is typed, by `input` | `/dev/hvc0` |
| `random` | `Random` | a source of bytes | `/dev/hwrng` |
| `control` | `Control` | the port's name, and where its bytes go | `/dev/virtio-ports/<name>` |
| `share` | `Share`, one for each of `MachineSpec::shares` | a file service | virtio-fs, by its tag |
| `block` | `Block` | a disk: one of `openhal.disk.formats`, or one's own | `/dev/vda`, `vdb`, ... |
| `network` | `Net` | what takes a frame: `openhal::net::user::Network` behind it | `eth0` |
| `render` | `Render` | a provider of graphics cards for every program that uses it: `mvm`'s `cards.cppm` | `/dev/dri/renderD128` |
| `gpu` | `Gpu` | a size, and what takes the picture and the pointer | `/dev/dri/card0` |
| `input` | `Input`, a keyboard, a pointer or a touch screen | reports, by `give` | `/dev/input/event<n>` |
| `sound` | `Sound` | what plays and records, by `play` and `record` | a sound card |

A screen is `openhal::virtio::Gpu`, made with its size and a function that is given the picture:

```cpp
openhal::virtio::Gpu screen(1280, 800, [&](const openhal::machine::Picture& picture, const openhal::machine::Area& changed) {
    keep(picture.width, picture.height, picture.stride, picture.pixels, changed);    // copy: valid until this returns
});
openhal::virtio::Input keyboard(openhal::virtio::Input::Kind::keyboard);

spec.devices = {"console", "random", "gpu", "input"};
auto machine = luban::mvm::Machine::start(spec, images, {.processors = provider, .devices = {&console, &random, &screen, &keyboard}});
machine->post([&] { keyboard.give(press_of_a_key); });    // input is given on the machine's loop
```

The function is called on the loop while the device is held: it copies what it needs and returns. Our
`linux-kernel-virt` has the drivers of the display and of input built in, and none for sound: `openhal::virtio::Sound`
is found by such a Linux and used by a kernel that has one.

A provider can be pretended in a test: a thread at the other end of a connection that says what a provider
says (`tests/unit/test_machine.cpp`).
