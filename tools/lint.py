"""The rules of AGENTS.md, checked before the builds (python3 -I tools/lint.py).

The file is the same in luban-os/xfs, subos, mvm and agentsys; what differs is tools/allowed.txt.

  layers     a module imports what allowed.txt lists and this repository's own modules, nothing else
  manifests  a package depends on what allowed.txt lists and on this repository's own packages
             (`in <directory>` in allowed.txt: the lines after it hold in that directory only)
  system     no header, no preprocessor branch, no question about which system this is: the code asks
             what can be done here, never what the system is called
  layout     a module is one .cppm: its interface, then `module :private;` and the rest. No implementation
             unit; before the fragment no unnamed namespace, no namespace-scope static, no using directive.
             A package has a README beside its mcpp.toml, tests excepted; a README has at most 50 lines
  privacy    nothing identifies a person; `privacy-ok: <why>` on a line that must

--self-test breaks each rule once in a copy and expects to be told.
"""
import fnmatch, pathlib, re, shutil, subprocess, sys, tempfile, tomllib

IMPORT = re.compile(r"^\s*(?:export\s+)?import\s+([A-Za-z0-9_.:]+)\s*;")
MODULE = re.compile(r"^\s*export\s+module\s+([A-Za-z0-9_.]+)")
HEADER = re.compile(r"^\s*#\s*(?:include|if|ifdef|ifndef|elif|define)\b|^\s*import\s*[<\"]")
SYSTEM = re.compile(r"\b(?:is_linux|is_macos|is_windows|is_emscripten|is_openkal|PLATFORM)\b")
FRAGMENT = re.compile(r"^module\s*:\s*private\s*;")
HIDDEN = re.compile(r"^\s*(?:namespace\s*\{|using\s+namespace\b)|^static\b")
BODY = re.compile(r"^module\s+[A-Za-z0-9_.:]+\s*;")
HOMES = r"(?:[a-z]|user|runner|xlings|you|me|demo|dev|example|root|test|admin|<[^>]*>|\$[A-Za-z_{(]+)"
PERSON = re.compile(
    rf"(?<![A-Za-z0-9_./-])/home/(?!{HOMES}/)[a-z][a-z0-9_-]*/"
    rf"|(?<![A-Za-z0-9_.-])/Users/(?!{HOMES}/|Shared/)[A-Za-z][A-Za-z0-9_-]*/"
    r"|[A-Za-z0-9._%+-]+@(?:gmail|qq|163|126|outlook|hotmail|yahoo|foxmail|icloud)\.com"
)
# What a dependency says of itself; a table with none of these is a namespace.
SAYS = {"version", "git", "path", "rev", "branch", "tag", "features", "default-features", "workspace"}


def files(root):
    out = subprocess.run(["git", "-C", root, "ls-files", "-z", "--cached", "--others", "--exclude-standard"],
                         check=True, capture_output=True).stdout.decode()
    return [root / name for name in out.split("\0") if name and (root / name).is_file()]


def allowances(root):
    rules, where = {"import": [], "depend": []}, root
    for line in (root / "tools/allowed.txt").read_text().splitlines():
        line = line.split("#")[0].split()
        if line and line[0] == "in":
            where = root / line[1]
        elif line:
            rules[line[0]].append((where, line[1]))
    return rules


def dependencies(table, prefix=""):
    for key, value in table.items():
        if isinstance(value, dict) and not SAYS & value.keys():
            yield from dependencies(value, f"{prefix}{key}.")
        else:
            yield prefix + key, value


def dependency_tables(manifest):
    for name in ("dependencies", "dev-dependencies", "build-dependencies"):
        yield manifest.get(name, {})
    yield manifest.get("workspace", {}).get("dependencies", {})
    for target in manifest.get("target", {}).values():
        yield from dependency_tables(target)
    yield from manifest.get("feature-deps", {}).values()


def check(root):
    rules, found, tracked = allowances(root), [], files(root)
    say = lambda rule, path, line, what: found.append(f"{rule}: {path.relative_to(root)}:{line}: {what}")
    listed = lambda f, name, kind: any(f.is_relative_to(where) and fnmatch.fnmatchcase(name, pattern)
                                       for where, pattern in rules[kind])

    sources = [f for f in tracked if f.suffix in (".cppm", ".cpp", ".h", ".hpp", ".c")]
    text = {f: f.read_text(encoding="utf-8").splitlines() for f in sources}
    own = {m[1] for lines in text.values() for m in map(MODULE.match, lines) if m}
    for f, lines in text.items():
        for n, line in enumerate(lines, 1):
            if (m := IMPORT.match(line)) and not (m[1].startswith(":") or m[1].split(":")[0] in own or listed(f, m[1], "import")):
                say("layers", f, n, f"imports {m[1]}, which tools/allowed.txt does not list")
            if HEADER.match(line):
                say("system", f, n, "a header or a preprocessor branch")
            if SYSTEM.search(line.split("//")[0]):
                say("system", f, n, "asks which system this is")

    for f, lines in text.items():
        if f.suffix == ".cpp" and any(BODY.match(line) for line in lines):
            say("layout", f, 1, "an implementation unit: fold it into the module's .cppm, after `module :private;`")
        if f.suffix != ".cppm":
            continue
        for n, line in enumerate(lines, 1):
            if FRAGMENT.match(line):
                break
            if HIDDEN.match(line):
                say("layout", f, n, "belongs after `module :private;`")
    for f in tracked:
        if f.name == "README.md" and (n := len(f.read_text(encoding="utf-8").splitlines())) > 50:
            say("layout", f, n, "a README has at most 50 lines; the details go to docs/")

    manifests = {f: tomllib.loads(f.read_text(encoding="utf-8")) for f in tracked if f.name == "mcpp.toml"}
    packages = {".".join(filter(None, (p.get("namespace"), p.get("name"))))
                for p in (m.get("package", {}) for m in manifests.values())}
    for f, manifest in manifests.items():
        if "package" in manifest and "tests" not in f.relative_to(root).parts and f.parent / "README.md" not in tracked:
            say("layout", f, 1, "a package without a README.md that says what it is")
        for table in dependency_tables(manifest):
            for name, value in dependencies(table):
                path = value.get("path") if isinstance(value, dict) else None
                inside = path is not None and (f.parent / path).resolve().is_relative_to(root.resolve())
                if path is not None and not inside:
                    say("manifests", f, 1, f"{name} is taken from outside this repository")
                elif not (inside and name in packages) and not listed(f, name, "depend"):
                    say("manifests", f, 1, f"depends on {name}, which tools/allowed.txt does not list")

    for f in tracked:
        if f.relative_to(root).as_posix() == "tools/lint.py":
            continue
        try:
            lines = f.read_text(encoding="utf-8").splitlines()
        except UnicodeDecodeError:
            continue
        for n, line in enumerate(lines, 1):
            if PERSON.search(line) and "privacy-ok:" not in line:
                say("privacy", f, n, "identifies a person")
    return found


def self_test(root):
    broken = {
        "layers": lambda r: (r / "src/broken.cpp").write_text("import luban.service;\n"),
        "manifests": lambda r: (r / "broken/mcpp.toml").write_text('[dependencies]\nluban.platform = "0.1.0"\n'),
        "manifests ": lambda r: (r / "broken/mcpp.toml").write_text(
            '[target.linux.dependencies]\nsomething = { path = "../../elsewhere" }\n'),
        "system": lambda r: (r / "src/broken.cpp").write_text("  #  include <unistd.h>\n"),
        "system ": lambda r: (r / "src/broken.cpp").write_text("bool a = os::is_linux;\n"),
        "layout": lambda r: (r / "src/broken.cpp").write_text("module luban.broken;\n"),
        "layout ": lambda r: (r / "src/broken.cppm").write_text("export module luban.broken;\nnamespace {\n}\n"),
        "layout  ": lambda r: (r / "broken/README.md").write_text("line\n" * 51),
        "layout   ": lambda r: (r / "broken/mcpp.toml").write_text('[package]\nname = "broken"\n'),
        "privacy": lambda r: (r / "broken/notes.md").write_text("see /home/" + "somebody/notes\n"),
    }
    missed = []
    for rule, damage in broken.items():
        with tempfile.TemporaryDirectory() as d:
            copy = pathlib.Path(d)
            for f in files(root):
                to = copy / f.relative_to(root)
                to.parent.mkdir(parents=True, exist_ok=True)
                shutil.copy(f, to)
            subprocess.run(["git", "init", "-q", d], check=True)
            (copy / "broken").mkdir()
            (copy / "src").mkdir(exist_ok=True)
            damage(copy)
            told = [line for line in check(copy) if line.startswith(rule.strip() + ": ") and "broken" in line]
            if len(told) != 1:
                missed.append(rule.strip())
    return missed


if __name__ == "__main__":
    root = pathlib.Path(__file__).resolve().parent.parent
    problems = check(root)
    if "--self-test" in sys.argv:
        problems += [f"self-test: nothing said that this rule was broken: {rule}" for rule in self_test(root)]
    print("\n".join(problems) or "lint: PASS (layers, manifests, system, layout, privacy)")
    sys.exit(bool(problems))
