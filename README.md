# mvm

A small virtual machine for every system: it gives a kernel the machine it runs on. The kernel can be
Linux, or one of your own.

A part of [Luban OS](https://github.com/luban-os/luban), and of use without it. C++23, on
[openkal](https://github.com/openkal-org/openkal) and [openhal](https://github.com/openlifa/openhal).

> **Status: being designed.** There is no code yet. A prototype starts Linux in a third of a second and
> runs a small kernel of our own, without qemu.

## What it does

| | |
|---|---|
| a machine | processors, memory, and the tables and registers a kernel expects to find |
| start | Linux, or a kernel with a header that says how it is loaded |
| devices | a console, random numbers, connections, shared directories; later a display, a network, a GPU |
| control | start, pause, resume, power off; a machine that cannot be given is refused before it starts |

## What it does not

- It does not imitate other processors: a kernel runs on the processor that is there.
- It does not know environments, versions of files or agents.
- It is not an environment. [subos](https://github.com/luban-os/subos) describes one, and asks for a
  machine when another kernel is wanted.

## Its forms

| Form | For |
|---|---|
| `mvm` | the program: one machine, one process, told what to do over a connection. What Luban uses, and what you use in a terminal |
| `luban.mvm` | the library: a machine in your own process, for tests and tools |

## Where it stands

```
        luban ──> mvm (program)
                   ├──> luban.mvm ──> openkal, openhal
                   ├──> ohal       processors and virtual devices
                   └──> xfs        what is in a shared directory
```

Only [ohal](https://github.com/luban-os/ohal)'s back end for the processors differs between Linux, macOS
and Windows.

## License

Apache-2.0.
