# AGENTS.md

`luban-os/mvm` gives a kernel the machine it runs on, and nothing else ([README.md](README.md)).

- **It answers one question**: given a specification, a machine that starts a kernel. It does not know
  environments, versions of files, runs or agents. Never import `subos` or `luban`; the library `luban.mvm`
  imports neither `ohal` nor `xfs`, the program `mvm` puts them together.
- **It is above openkal.** Memory, contexts, files, connections and events come from openkal; the processors come
  from a provider over openhal's interface. Nothing here differs between Linux, macOS and Windows.
- **What the kernel inside sends is not trusted**: every address and length is checked against the machine's
  memory before use, and random input neither crashes nor reaches outside it.
- **Refused before anything starts.** A machine that cannot be given is refused with every reason.

## Code

- C++23 modules, `import std;`. **A module is one `.cppm`**: the exported interface first, then
  `module :private;` with every implementation, the declarations nothing else needs and the imports only they
  need. No implementation unit. Before the fragment: no preprocessor directive, unnamed namespace,
  namespace-scope `static` or using directive.
- **No platform code**: no header, no preprocessor branch, no question about which system this is. The code
  asks what can be done here (`kal_props`, `kal_fs_props`) and takes the other way where it cannot.
- What can fail returns `std::expected`; a refusal states what is missing and what helps. "Could not read" is
  never "empty", and doing less is never silent.
- Types are `PascalCase`, functions and variables `snake_case`, constants `kName`, members end in `_`. Loops
  nest at most two levels. A comment states why, not what the next line does.
- Dependencies are the standards and general libraries `tools/allowed.txt` lists.

## Tests, documents, changes

- Tests are mcpplibs.mtest programs (`tests/unit`, `tests/e2e`); a case names the requirement of
  `tests/ledgers/` it meets with `clause{"ID"}`, works in a temporary directory of its own, and waits for
  events, not for time.
- One image for each processor is built once and runs on Linux, macOS and Windows (`.github/workflows/ci.yml`).
- Each package has a `README.md` of at most 50 lines. `docs/` states what is implemented, in declarative sentences; what is
  planned is not in it.
- Every change is a pull request; commits are `<type>: <description>`, English, without attribution lines.
  `python3 -I tools/lint.py` checks what can be checked; the file is the same in `xfs`, `subos` and `mvm`.
