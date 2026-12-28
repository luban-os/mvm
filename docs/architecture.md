# Architecture

`mvm` answers one question: given a specification, a machine that starts a kernel. It serves whoever needs a kernel
of their own, by hand, over a connection or in their own process. The one idea is that a machine is put together from
parts it is handed: the processors come from another program, the devices are objects the caller makes, and the rest
is one portable program over [openkal](https://github.com/openkal-org/openkal).

## The problem

- Each system's hypervisor interface is its own and needs that system's headers and a right to the hardware.
- A kernel must be placed in memory and told about its machine, as its boot convention expects, before it runs.
- Nothing the guest writes is trusted, and a slow file system or disk must not hold the machine back.
- A machine that cannot be given must be refused before it exists.

## The model

| Term | Definition |
|---|---|
| machine | one running guest: processors, memory, devices and registers of its own, held by one process |
| processors' provider | a program that holds the hypervisor and gives one machine its processors (openhal §9.9) |
| specification | `MachineSpec`, what is asked for; `refusals` says every reason it cannot be given |
| device | an `openhal::machine::Device` the caller makes: it answers registers, is notified and raises a line |
| memory | one file with no name that both processes map: the guest's memory, then 64 KiB it does not see |
| loop | `Machine::wait`, which answers the provider, the guest's notifications and what the caller watches |
| board | the machine's own registers: serial port, clock, and where a kernel powers off, resets or panics |
| boot convention | how a kernel is recognized and started: `linux-x86_64`, `multiboot` or `linux-arm64` |

## Parts

```text
  apps/mvm: mvm run, mvm serve (with ohal's devices, xfs's file service, openbus)      your program
       └──────────────────────────────>  luban.mvm  <──────────────────────────────────────┘
                                             │
        openhal's contracts (cpu, device)  ·  openkal (connection, event, file, map, stream)
                                             :  one message connection, shared memory, events
        openhal-cpu, over KVM, Hypervisor.framework or WHP    (ohal; a process of its own)
```

| Part | What it answers | Uses |
|---|---|---|
| `luban.mvm.spec` | what is asked for, what can be given, how a kernel is started | `openhal.cpu` |
| `luban.mvm.board` | the machine's own registers and the devices' places | `openhal.cpu` |
| `luban.mvm.boot`, `.tree` | where the kernel and its machine's description lie | `spec`, `board` |
| `luban.mvm.machine` | the provider, memory, devices and the loop | `spec`, `board`, `boot`, openkal |
| `luban.mvm.contexts`, `.files` | threads for slow work; initial files as cpio | standard library |
| `apps/mvm`: `options`, `run`, `control` | `mvm run` and `mvm serve` | `luban.mvm`, `parts`, openbus |
| `apps/mvm`: `parts`, `disks`, `net` | the provider, shares, disks, the network | ohal, `luban.xfs.serve` |
| `apps/mvm`: `cards`, `screen`, `speaker` | a card, a screen with input, and sound by openhal's providers | ohal's `link`, `client`, `virtio` |

## How it goes

From `mvm run` to the kernel's first instruction:

1. `run` (`apps/mvm/src/run.cppm`) reads the kernel and initial files and opens the directories and disks.
2. `start_processors` (`parts.cppm`) starts the provider with one end of a message connection as its input. The
   provider opens the hypervisor and says `hello`, or `refused` with its reason.
3. `Machine::start` (`src/machine.cppm`) makes `Abilities` from `hello` and the devices brought, and returns every
   reason against the machine. Nothing of it has been made yet.
4. It makes and maps the memory file. `load` (`src/boot.cppm`) writes into it the kernel, its initial files and ACPI
   tables or a device tree, and gives the first processor's initial state.
5. `create` sends the file and that state; the provider makes the processors.
6. For each device the machine asks for an event for its notifications and one for its interrupt line, has its two
   interrupt registers answered from shared memory, and calls `Device::attach`. Then `run` lets the processors go.

While it runs and as it ends:

1. An access the provider does not answer arrives as `access`; `provider_said` gives it to the device at that address
   or to the `Board`, and sends the answer. The processor waits.
2. A write to a notify address is an event, so the processor goes on. `Device::notify` serves the queues and raises
   the line by writing the interrupt's event. A shared directory or a disk answers on `Contexts`.
3. A kernel that powers off, resets or panics writes to the `Board`, and the machine sends `stop`. The provider also
   ends a machine, with `ended` (PSCI, a triple fault), and a provider that is gone is a fault.
4. `wait` returns how it ended. `run` leaves the shares' contexts, closes the disks, which keeps what was written,
   and ends with `status_of`. `~Machine` detaches every device before the memory goes.

[`mvm serve`](program.md) and [a program of your own](library.md) call the same `Machine::start`. An arm64 machine
differs in what `load` writes (a device tree) and where the board is (in memory); `hello`'s modes say what boots.

## Decisions

| Decision | Because | Instead of |
|---|---|---|
| Processors are another program's | only it differs between hosts, and it drops rights | a hypervisor in `mvm` |
| Notifications and interrupts are events | neither side waits for the other (openhal §9.9) | a message each time |
| Devices are virtio | every kernel has the drivers (openhal §8.9) | a protocol of its own |
| The caller hands in the devices | the library knows no file service and no device's work | built-in devices |
| Every refusal precedes the machine | it is never refused midway (openhal §9.4) | failing while it runs |
| Slow work runs on the machine's contexts | the loop stays free for devices and `pause` | answering on the loop |
| `mvm serve` ends with `_Exit` | a receive still waits, which may not be endable | joining the reader |
| Interrupt lines start at 9 and are shared | Linux without PNP keeps line 8 for a clock (openhal §8.4) | 15 devices |

## What holds it

| Guarantee | What fails |
|---|---|
| every reason is said and nothing is created | `Machine.WhatCannotBeGivenIsRefusedWithEveryReason` |
| any bytes given as a kernel get an answer | `Mvm.AnyBytesGetAnAnswer` |
| interrupt registers do not cross; devices are detached | `Machine.ADeviceAnswersAcrossTheConnection` |
| the loop works where `openkal.event` completes nothing | `tests/unit/test_machine.cpp`, run both ways |
| real kernels start | CI jobs `kvm`, `whp`, `arm64`, which fail on an unexpected skip |
| each requirement of `tests/ledgers/` has a passing case | `mtest gate` |
| no header; the library depends on neither ohal nor xfs | `tools/lint.py` |

## Limits

- No processor is emulated. There is no firmware and no boot from a disk, and a compressed kernel is refused.
- One machine to a process and to a provider, processors and memory bounded by `hello` and devices by 64.
- A machine cannot be saved and restored. Nobody connects into the guest but whom the one that started it brings.
- Linux, macOS and Windows differ in the provider. No machine has been started on a Mac (`tools/try-on-a-mac.sh`);
  on Windows the cases that give a machine the host's `/` as its root do not run.
