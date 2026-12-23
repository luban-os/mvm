# The program `mvm`

One process holds one machine. Its processors are a provider's, in a process of their own
(openhal §9); the machine's memory, devices and boot are `mvm`'s.

## By hand

```text
mvm run --kernel <file> [--initrd <file>] [--append <text>] [--processors <n>] [--memory <size>]
        [--share <directory>:<tag>[:ro]] [--provider <program>]
```

- The kernel is a Linux for x86_64 with a 64-bit entry, or an image with a multiboot header that says where
  it is loaded.
- One processor and 512M unless said; a size takes `K`, `M` or `G`.
- Without `--append`, a Linux is given `console=hvc0 reboot=k panic=-1`.
- The console is the program's input and output: a Linux's virtio console, and the serial port for what a
  kernel writes before it has drivers. A multiboot kernel reads the serial port. On a terminal the keys go
  to the kernel as they are and `Ctrl-]` turns the machine off.
- The kernel has a console and a random source. `--share` is refused: no file service yet.

| Status | The machine |
|---|---|
| 0 | powered off |
| 1 | was not made; every reason is said |
| 2 | (the command line was not understood) |
| 3 | reset itself |
| 4 | crashed |
| 5 | was turned off from outside |
| 6 | failed: the processors or their provider |

The provider is `--provider`, else the one `MVM_PROVIDER` names, else `openhal-cpu-kvm` beside `mvm` or on
`PATH`. It ends with `mvm`.

## Over a connection

`mvm serve [--provider <program>]` is a node of [openbus](https://github.com/luban-os/base) 0.2 on the
connection given as its standard input: a message connection that carries handles. The bytes of the
messages are openbus' frames; a long frame goes over several. The other end is the router: it welcomes the
node, which then offers:

| Path | Kind | |
|---|---|---|
| `machine/start` | call | makes and runs the machine; answered with a reply, or an error with every `reason` |
| `machine/pause`, `resume`, `power-off` | call | the reply to `pause` comes when no processor runs |
| `machine/console` | stream | what the kernel writes; kept (the last 1 MiB) until the stream is open |
| `machine/control` | stream | the bytes of the guest's port `/dev/virtio-ports/org.openhal.control`, both ways |
| `machine/ended` | event | `how` and `reason` in the envelope; the value is openhal's number of the ending |

The fields of `machine/start`, and the handles that come with its frame, in this order:

| Field | |
|---|---|
| `processors`, `memory` | numbers; 1 and 512M unless said; the memory in bytes |
| `command-line` | |
| `boot` | `linux-x86_64` or `multiboot`; read from the image unless said |
| `share` (repeated) | a tag; refused until there is a file service |
| `device` (repeated) | `console`, `random`, `control`; all three unless said |
| (handle) | the kernel, a file |
| `initial-files` = `1` | then a handle: the files the kernel starts with |
| `provider` = `1` | then a handle: a connection to a processors' provider, instead of one `mvm` starts |

The process ends when its machine has, after `machine/ended`, with the status above; a connection that
closes turns the machine off.
