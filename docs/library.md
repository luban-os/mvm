# The library `luban.mvm`

`import luban.mvm;` gives a machine in the caller's process. It imports neither a provider nor a device
nor a file service: they are handed to it.

- `MachineSpec` says what is asked for: processors, memory, the kernel and how it is started, shared
  directories, devices by name. `refusals` says every reason it cannot be given.
- `recognize` reads from an image how its kernel is started: `linux-x86_64` or `multiboot`.
- `initial_archive` makes the files a kernel starts with from names and bytes: a cpio archive (newc), which a
  Linux takes as its first root.
- `load` places a kernel in a memory with what it is told about the machine: a Linux's boot parameters,
  memory map, command line, initial files and ACPI tables, or the multiboot information.
- `Machine::start(spec, images, parts)` makes and runs one: `parts` is a connection to a processors'
  provider (openhal §9.9), the devices (`openhal::device::Device`) and where the serial port's bytes go.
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
the two processes share. Devices are placed from `0xd0000000`, one page each, on interrupt lines 5 to 23,
which they share where there are more than 19 of them: at most 64.

A shared directory is a device too: the caller places one `virtio::Share` for each of `MachineSpec::shares`,
in their order, before the other devices. It hands its requests to whoever answers them and is told of each
completion from any context; `Contexts` are a few contexts of the machine's own for that, so that what takes
long does not run on the loop. The program's parts (`apps/mvm/src/parts.cppm`) join a `Share`, a directory
and xfs's service so. A machine that goes detaches its devices: a completion that comes later writes nothing.

A provider can be pretended in a test: a thread at the other end of a connection that says what a provider
says (`tests/unit/test_machine.cpp`).
