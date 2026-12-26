# mvm

A small virtual machine: it gives a kernel the machine it runs on, a Linux or one of your own.

A part of [Luban OS](https://github.com/luban-os/luban), and of use without it. C++23 modules over
[openkal](https://github.com/openkal-org/openkal) and [openhal](https://github.com/openlifa/openhal): one image runs
everywhere, and only the provider of the processors differs.

> **Status: in development.** Every change starts a Linux on x86_64 with KVM and with the Windows Hypervisor Platform,
> and on arm64 with KVM in an emulated machine. None was started on a Mac yet ([what runs where](docs/build.md)).

```bash
mvm run --kernel vmlinuz --initrd initramfs.cpio --processors 2 --memory 1G --share work=$PWD \
        --disk root.img --net example.org:443      # inside: mount -t virtiofs work /mnt
mvm run --kernel vmlinuz --initrd desktop.cpio --display here --sound here --card here     # a screen, sound, a graphics card
```

| Form | What it is |
|---|---|
| `mvm` | the program: one machine, one process, run by hand or told over openbus |
| `luban.mvm` | the library: a machine in your own process, for tests and tools |

The processors come from a provider, `openhal-cpu` of [ohal](https://github.com/luban-os/ohal), a small program built for
its system, beside `mvm`, on `PATH`, or named by `--provider`.

## What it is not

- Not an emulator: a kernel runs on the processor that is there.
- Not an environment: it knows no versions of files and no agents. [subos](https://github.com/luban-os/subos) describes
  what a program finds; a machine supports an environment that wants a kernel.

## Documents

[Architecture](docs/architecture.md) | [the program](docs/program.md) | [the library](docs/library.md) |
[building, and tests with kernels](docs/build.md)

## Build and test

```bash
xlings install                                  # the tools of .xlings.json
mcpp test --workspace                           # natively
mcpp test --workspace --target x86_64-openkal   # the same tests as an ok image
```

## License

Apache-2.0.
