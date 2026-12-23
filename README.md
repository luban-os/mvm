# mvm

A small virtual machine for every system: it gives a kernel the machine it runs on. The kernel can be Linux,
or one of your own.

A part of [Luban OS](https://github.com/luban-os/luban), and of use without it. C++23 modules over
[openkal](https://github.com/openkal-org/openkal) and [openhal](https://github.com/openlifa/openhal): one
image runs on Linux, macOS and Windows, and only the provider of the processors differs.

> **Status: in development.** What is implemented: the specification of a machine, the reasons one cannot be
> given, and how the kernel in an image expects to be started (`import luban.mvm;`).

| Form | For |
|---|---|
| `mvm` | the program: one machine, one process, told what to do over a connection |
| `luban.mvm` | the library: a machine in your own process, for tests and tools |

## What it is not

- It does not imitate other processors: a kernel runs on the processor that is there.
- It does not know environments, versions of files or agents.
- It is not an environment. [subos](https://github.com/luban-os/subos) describes one, and a machine is what
  supports it when another kernel is wanted.

## Build and test

```bash
xlings install                          # the tools of .xlings.json
mcpp test                               # natively
mcpp test --target x86_64-openkal       # the same tests as an ok image
```

## License

Apache-2.0.
