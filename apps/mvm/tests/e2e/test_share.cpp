// Directories shared with a Linux by `mvm run`, with processors (MVM_E2E_PROVIDER, MVM_E2E_KERNEL): the guest's
// root is this system's `/`, read-only and steady, and its first program is a script of the case's own,
// run by this system's shell. What the guest must find or do is said by the same commands outside. With a provider of
// graphics cards (MVM_E2E_CARD) and this system's Vulkan for a machine, its programs find the card.
import std;
import mcpplibs.mtest;
import mcpplibs.os.env;
import mcpplibs.os.process;
import mcpplibs.os.random;

using namespace mcpplibs::mtest;
namespace os = mcpplibs::os;
namespace fs = std::filesystem;

namespace {

// Set where this system has processors to give: KVM, or the Windows Hypervisor Platform.
const capability provider{"processors", {.env = {{"MVM_E2E_PROVIDER", "*"}}}};
const capability a_linux{"linux-kernel", {.env = {{"MVM_E2E_KERNEL", "*"}}}};
const capability a_root{"linux-root", {.path = {"/bin/sh"}}};
const capability a_card{"graphics-card", {.env = {{"MVM_E2E_CARD", "*"}}, .path = {"/usr/bin/vulkaninfo"}}};
const capability a_compiler{"gcc", {.path = {"/usr/bin/gcc"}}};

// A directory of the case's own, removed with it.
struct Scratch {
    fs::path at = fs::temp_directory_path() / ("mvm-test-" + mcpplibs::os::random::hex(8).value_or("x"));
    Scratch() { fs::create_directories(at); }
    ~Scratch() {
        std::error_code ignored;
        fs::remove_all(at, ignored);
    }
    std::string dir(std::string_view name) const {
        fs::create_directories(at / name);
        return (at / name).string();
    }
};

void write(const fs::path& path, std::string_view text) {
    std::ofstream(path, std::ios::binary) << text;
}

std::string read(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

struct Said {
    int         status{-1};
    std::string out;
};

Said spawned(os::process::spawn_options options, std::chrono::seconds patience) {
    options.out = os::process::stdio::pipe;
    options.err = os::process::stdio::inherit;
    options.bound_lifetime = true;
    auto started = os::process::process::spawn(options);
    expect(fatal(started.has_value()));
    Said said;
    const auto until = std::chrono::steady_clock::now() + patience;
    while (std::chrono::steady_clock::now() < until) {
        const auto part = started->read_output_for(std::chrono::seconds(1));
        if (!part) break;
        if (!*part) continue;
        if ((*part)->empty()) break;
        said.out += **part;
    }
    const auto status = started->wait_for(std::chrono::seconds(5));
    if (status && *status) said.status = (*status)->code;
    return said;
}

// A script of this system's shell, run here.
Said here(const std::string& script) {
    os::process::spawn_options options;
    options.program = "/bin/sh";
    options.args = {"-c", "export LC_ALL=C\n" + script};
    return spawned(std::move(options), std::chrono::seconds(120));
}

struct Share {
    std::string name, directory, mode;    // mode: "", ":ro", ":steady"
};

// Runs `script` as the first program of a machine with this system as its root, the shares mounted in
// the guest at the paths they have here. The program is held to 1024 descriptors.
Said inside(const Scratch& scratch, const std::vector<Share>& shares, const std::string& script, const std::vector<std::string>& more = {},
            std::chrono::seconds most = std::chrono::minutes{4}) {
    const auto* given = std::getenv("MCPP_BIN_MVM");
    if (!given) skip("the program is given by `mcpp test`");
    std::string first = "#!/bin/sh\nexport PATH=/usr/sbin:/usr/bin:/sbin:/bin LC_ALL=C\nmount -t proc proc /proc\n"
                        "mount -t tmpfs tmp /tmp\n";
    for (const auto& share : shares)
        first += std::format("mkdir -p '{1}' && mount -t virtiofs {0} '{1}' || echo \"R no share {0}\"\n", share.name, share.directory);
    write(scratch.at / "init.sh", first + script + "\necho 'R done'\necho o > /proc/sysrq-trigger\nsleep 60\n");
    fs::permissions(scratch.at / "init.sh", fs::perms::owner_all | fs::perms::group_read | fs::perms::others_read);

    std::vector<std::string> arguments{"-c", "ulimit -n 1024 && exec \"$0\" \"$@\""};
    if (const auto loader = os::env::loader()) arguments.push_back(loader->string());
    arguments.insert(arguments.end(), {given, "run", "--kernel", std::getenv("MVM_E2E_KERNEL"), "--processors", "4",
                                       "--memory", "1G", "--provider", std::getenv("MVM_E2E_PROVIDER"), "--share", "root=/:steady"});
    for (const auto& share : shares) arguments.insert(arguments.end(), {"--share", share.name + "=" + share.directory + share.mode});
    arguments.append_range(more);
    arguments.insert(arguments.end(), {"--append", std::format("console=hvc0 reboot=k panic=-1 quiet root=root rootfstype=virtiofs ro init={}",
                                                               (scratch.at / "init.sh").string())});
    os::process::spawn_options options;
    options.program = "/bin/sh";
    options.args = std::move(arguments);
    return spawned(std::move(options), most);
}

std::string last(const std::string& text) { return text.substr(text.size() - std::min<std::size_t>(text.size(), 3000)); }

// The number after `label` in what was said; -1 when it was not.
long long number_after(const std::string& said, std::string_view label) {
    const auto at = said.find(label);
    if (at == std::string::npos) return -1;
    long long value = -1;
    std::from_chars(said.data() + at + label.size(), said.data() + said.size(), value);
    return value;
}

// A few thousand files: sizes from nothing to a megabyte, executables, links of each kind, names with
// spaces, of other alphabets and of 255 bytes.
void make_tree(const fs::path& root) {
    std::mt19937_64 random{20261223};
    std::string bytes;
    for (int d = 0; d < 60; ++d) {
        const auto directory = root / std::format("d{:02}", d) / (d % 5 == 0 ? "deeper/and/deeper" : "");
        fs::create_directories(directory);
        for (int f = 0; f < 50; ++f) {
            const std::size_t size = f == 7 && d % 6 == 0 ? (1u << 20) + d : random() % 6000;
            bytes.resize(size);
            for (auto& byte : bytes) byte = static_cast<char>(random());
            const auto path = directory / std::format("f{:02}", f);
            write(path, bytes);
            if (f % 7 == 0) fs::permissions(path, fs::perms::owner_all | fs::perms::group_read | fs::perms::group_exec
                                                      | fs::perms::others_read | fs::perms::others_exec);
        }
        fs::create_symlink("f01", directory / "to-a-file");
        fs::create_symlink("../d00", directory / "to-a-directory");
        fs::create_symlink("/etc/hostname", directory / "to-outside");
        fs::create_symlink("nowhere", directory / "to-nothing");
    }
    write(root / "with a space", "space\n");
    write(root / "\xe6\x96\x87\xe4\xbb\xb6", "another alphabet\n");
    write(root / std::string(255, 'n'), "the longest name\n");
    // openkal tells an executable file from another and no more (the file service says 755 or 644, and
    // 755 of a directory), so the tree has those modes, whatever this account makes files with.
    constexpr auto kPlain = fs::perms::owner_read | fs::perms::owner_write | fs::perms::group_read | fs::perms::others_read;
    constexpr auto kRun = kPlain | fs::perms::owner_exec | fs::perms::group_exec | fs::perms::others_exec;
    fs::permissions(root, kRun);
    for (const auto& entry : fs::recursive_directory_iterator(root)) {
        if (entry.is_symlink()) continue;
        const bool run = entry.is_directory() || (entry.status().permissions() & fs::perms::owner_exec) != fs::perms::none;
        fs::permissions(entry.path(), run ? kRun : kPlain);
    }
}

}  // namespace

UTest Share__ATreeIsFoundIdenticalAndChangesReachIt{"Share.ATreeIsFoundIdenticalAndChangesReachIt", tag{"share"}, clause{"MVM-SHARE-SAME"},
                                                    provider, a_linux, a_root, [] {
    const Scratch scratch;
    const auto tree = scratch.dir("tree"), out = scratch.dir("out"), work = scratch.dir("work");
    make_tree(tree);
    write(fs::path(work) / "made-outside", "outside\n");
    const auto listed = std::format("cd '{}' && {{ find . -printf '%y %m %T@ [%l] %p\\n' | sort; "
                                    "find . -type f -print0 | sort -z | xargs -0 sha256sum; }}", tree);
    const auto changes = std::format(
        "cd '{}' || exit\n"
        "mkdir -p a/b/c && echo one > a/b/c/f && echo two >> a/b/c/f && mv a/b/c/f a/g && rmdir a/b/c\n"
        "echo gone > gone && rm gone\n"
        "dd if=/dev/urandom of=big bs=1M count=8 status=none && sha256sum big > big.sum\n"
        "ln -s a/g link && ln a/g hard && truncate -s 3 a/g\n"
        "printf '#!/bin/sh\\necho it ran\\n' > run && chmod +x run && ./run\n"
        "cat made-outside && mv made-outside renamed\n"
        "echo \"R listed $(ls -A | sort | tr '\\n' ' ')\"\n", work);
    const auto ran = inside(scratch, {{"tree", tree, ":ro"}, {"out", out, ""}, {"work", work, ""}},
                            std::format("( {} ) > '{}/guest'\n{}", listed, out, changes));
    expect(fatal(eq(ran.status, 0))) << last(ran.out);
    expect(ran.out.contains("R done")) << last(ran.out);

    const auto outside = here(listed);
    const auto found = read(fs::path(out) / "guest");
    expect(eq(outside.status, 0));
    expect(gt(std::ranges::count(outside.out, '\n'), 6000));
    const auto differ = std::ranges::mismatch(found, outside.out);
    const auto from = static_cast<std::size_t>(differ.in1 - found.begin());
    expect(found == outside.out) << "first difference, inside:" << found.substr(from - std::min<std::size_t>(from, 100), 300)
                                 << "outside:" << outside.out.substr(from - std::min<std::size_t>(from, 100), 300);

    const fs::path w = work;
    expect(ran.out.contains("it ran") && ran.out.contains("outside")) << last(ran.out);
    expect(ran.out.contains("R listed a big big.sum hard link renamed run ")) << last(ran.out);
    expect(eq(read(w / "a" / "g"), std::string("one")));
    expect(eq(read(w / "hard"), std::string("one"))) << "a second name of the same file";
    expect(fs::is_symlink(w / "link") && fs::read_symlink(w / "link") == "a/g");
    expect(fs::exists(w / "a" / "b") && !fs::exists(w / "a" / "b" / "c") && !fs::exists(w / "gone"));
    expect(!fs::exists(w / "made-outside") && read(w / "renamed") == "outside\n");
    expect((fs::status(w / "run").permissions() & fs::perms::owner_exec) != fs::perms::none);
    expect(eq(here(std::format("cd '{}' && sha256sum -c --quiet big.sum", work)).status, 0));
}};

UTest Share__AReadOnlyShareRefusesWrites{"Share.AReadOnlyShareRefusesWrites", tag{"share"}, clause{"MVM-SHARE-READ-ONLY"}, provider,
                                         a_linux, a_root, [] {
    const Scratch scratch;
    const auto kept = scratch.dir("kept");
    write(fs::path(kept) / "file", "as it was\n");
    fs::create_directories(fs::path(kept) / "sub");
    const auto listed = std::format("cd '{}' && find . -printf '%y %m %s %T@ %p\\n' | sort && cat file", kept);
    const auto before = here(listed);
    // The guest mounts it to be written: what refuses is the service.
    const auto ran = inside(scratch, {{"kept", kept, ":ro"}}, std::format(
        "cd '{}' || exit\n"
        "try() {{ if said=$(eval \"$1\" 2>&1); then echo \"R allowed: $1\"; else case \"$said\" in\n"
        "  *'Read-only file system'*) echo R refused ;; *) echo \"R other: $1: $said\" ;; esac; fi; }}\n"
        "try 'echo x > new'; try 'echo x >> file'; try 'rm -f file'; try 'mv file moved'; try 'mkdir d'\n"
        "try 'chmod 755 file'; try 'truncate -s 0 file'; try 'ln -s file l'; try 'touch file'; try 'rmdir sub'\n"
        "try 'ln file second'\n", kept));
    expect(fatal(eq(ran.status, 0))) << last(ran.out);
    std::size_t refused = 0;
    for (auto at = ran.out.find("R refused"); at != std::string::npos; at = ran.out.find("R refused", at + 1)) ++refused;
    expect(eq(refused, 11u)) << last(ran.out);
    expect(!ran.out.contains("R allowed") && !ran.out.contains("R other")) << last(ran.out);
    expect(eq(here(listed).out, before.out)) << "nothing changed";
}};

UTest Share__ACompilerOfThisSystemCompilesInIt{"Share.ACompilerOfThisSystemCompilesInIt", tag{"share"}, clause{"MVM-SHARE-COMPILE"}, provider, a_linux, a_root, a_compiler, [] {
    const Scratch scratch;
    const auto app = scratch.dir("app");
    for (int i = 1; i <= 80; ++i)
        write(fs::path(app) / std::format("f{}.c", i),
              std::format("#include <stdio.h>\n#include <stdlib.h>\n#include <string.h>\n"
                          "int f{0}(const char* s) {{ return printf(\"%zu {0} %s\\n\", strlen(s), getenv(s)); }}\n", i));
    // The same commands inside and outside; the time each takes is said in milliseconds.
    const auto compile = std::format(
        "cd '{}' || exit\n"
        "rm -f f*.o; from=$(date +%s%N); ls f*.c | xargs -P 4 -n 5 /usr/bin/gcc -O0 -c; to=$(date +%s%N)\n"
        "echo \"R built $(ls f*.o | wc -l) ms $(( (to - from) / 1000000 ))\"\n", app);
    // Pairs of one run outside and one in a machine just started, so that both of a pair meet the same
    // load; what is judged is the median of the pairs' ratios.
    std::array<double, 5> ratios{};
    for (auto& ratio : ratios) {
        const auto native = here(compile);
        expect(fatal(native.out.contains("R built 80 "))) << native.out;
        const auto ran = inside(scratch, {{"app", app, ""}}, compile);
        expect(fatal(eq(ran.status, 0))) << last(ran.out);
        expect(fatal(ran.out.contains("R built 80 "))) << last(ran.out);
        const auto outside = number_after(native.out, "R built 80 ms "), within = number_after(ran.out, "R built 80 ms ");
        expect(fatal(gt(outside, 0) && gt(within, 0))) << last(ran.out);
        ratio = static_cast<double>(within) / static_cast<double>(outside);
        std::println("80 files: {} ms inside, {} ms outside, {:.2f} times", within, outside, ratio);
    }
    std::ranges::sort(ratios);
    // The bar is a processor's own. Where this system is a machine itself, every step out of the one started
    // here is taken by two: what is judged there is that it stays in proportion.
    const bool   nested = read("/proc/cpuinfo").contains(" hypervisor");
    const double most   = nested ? 6.0 : 2.0;
    expect(le(ratios[2], most)) << "of the time it takes outside, in the median of five pairs"
                                << (nested ? ", on a processor that is a machine's" : "");
}};

// A machine within a machine, as a hosted runner's is, takes minutes for it.
UTest Share__ManyFilesAreOpenedOneAfterAnother{"Share.ManyFilesAreOpenedOneAfterAnother", tag{"share"}, clause{"MVM-SHARE-MANY"}, timeout{std::chrono::minutes{10}}, provider, a_linux, a_root, [] {
    const Scratch scratch;
    const auto many = scratch.dir("many");
    for (int d = 0; d < 100; ++d) {
        const auto directory = fs::path(many) / std::format("d{:02}", d);
        fs::create_directories(directory);
        for (int f = 0; f < 1000; ++f) write(directory / std::format("f{:03}", f), "x");
    }
    const auto ran = inside(scratch, {{"many", many, ":ro"}}, std::format(
        "from=$(date +%s%N); echo \"R bytes $(find '{}' -type f -print0 | xargs -0 cat | wc -c)\"; to=$(date +%s%N)\n"
        "echo \"R took $(( (to - from) / 1000000 ))\"\n", many), {}, std::chrono::minutes{9});
    expect(fatal(eq(ran.status, 0))) << last(ran.out);
    expect(eq(number_after(ran.out, "R bytes "), 100000ll)) << last(ran.out);
    std::println("100000 files opened and read in {} ms", number_after(ran.out, "R took "));
}};

// Two programs at once, each with a provider of its own, and what they find is this system's card. The driver is the one
// this system has for a machine's virtio card, whatever other cards' it has.
UTest Card__ALinuxsProgramsHaveOne{"Card.ALinuxsProgramsHaveOne", tag{"card"}, clause{"MVM-LINUX-CARD"}, provider, a_linux, a_root, a_card, [] {
    const Scratch scratch;
    const auto said = inside(scratch, {},
                             "mount -t sysfs sys /sys; mount -t devtmpfs dev /dev 2>/dev/null\n"
                             "export VK_DRIVER_FILES=$(ls /usr/share/vulkan/icd.d/virtio_icd*.json) VK_LOADER_LAYERS_DISABLE='~implicit~' HOME=/tmp XDG_RUNTIME_DIR=/tmp\n"
                             "for i in 1 2; do vulkaninfo --summary > /tmp/$i 2>&1 & done; wait\n"
                             "for i in 1 2; do sed -n 's/^.*deviceName *= */R card /p' /tmp/$i; done\n"
                             "vulkaninfo > /tmp/all 2>&1; echo \"R whole $? $(grep -c memoryTypes /tmp/all)\"\n"
                             "echo \"R nodes $(ls /dev/dri | tr '\\n' ' ')\"; tail -n 3 /tmp/1",
                             {"--card", std::getenv("MVM_E2E_CARD")});
    expect(eq(said.status, 0));
    const auto count = [&](std::string_view what) {
        return std::ranges::distance(std::views::split(said.out, what)) - 1;
    };
    expect(eq(count("R card Virtio-GPU Venus ("), 2)) << last(said.out);
    expect(eq(count("R whole 0 "), 1) and eq(count("R nodes card0 renderD128"), 1)) << last(said.out);
}};
