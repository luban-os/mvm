// luban.mvm on the processor that is there, with KVM or the Windows Hypervisor Platform: the processors'
// provider is a program of openhal's, given by MVM_E2E_PROVIDER, and the kernels are files given by MVM_E2E_KERNEL (a Linux for x86_64) and
// MVM_E2E_OPENARCH (openarch's sample `examples/switch`, built for x86_64-none-elf). A case whose words
// this machine lacks is skipped and says which. The Linux's first program is made here: it says a line
// to the kernel's log and powers the machine off.
import std;
import luban.mvm;
import mcpplibs.mtest;
import mcpplibs.os.channel;
import mcpplibs.os.process;
import openhal.cpu;
import openkal.conn;
import openkal.types;

using namespace mcpplibs::mtest;
using namespace luban::mvm;
namespace os = mcpplibs::os;

namespace {

// Set where this system has processors to give: KVM, or the Windows Hypervisor Platform.
const capability provider{"processors", {.env = {{"MVM_E2E_PROVIDER", "*"}}}};
const capability a_linux{"linux-kernel", {.env = {{"MVM_E2E_KERNEL", "*"}}}};
const capability a_sample{"openarch-kernel", {.env = {{"MVM_E2E_OPENARCH", "*"}}}};

std::vector<std::byte> file(const char* path) {
    std::ifstream in(path, std::ios::binary);
    std::vector<std::byte> bytes;
    for (char c; in.get(c);) bytes.push_back(static_cast<std::byte>(c));
    return bytes;
}

// ── the first program ───────────────────────────────────────────────

void put(std::vector<std::byte>& out, std::uint64_t value, std::size_t size) {
    for (std::size_t i = 0; i < size; ++i) out.push_back(static_cast<std::byte>(value >> (8 * i)));
}

// A static x86_64 program of Linux: write `line` to /dev/kmsg, then reboot(power off).
std::vector<std::byte> program(std::string_view line) {
    constexpr std::uint64_t kAt = 0x400000, kHeaders = 64 + 56;
    std::vector<std::byte> code;
    const auto bytes = [&](std::initializer_list<int> list) {
        for (const int b : list) code.push_back(static_cast<std::byte>(b));
    };
    const auto set = [&](int opcode, std::uint32_t value) {    // mov <register>, value
        bytes({opcode});
        put(code, value, 4);
    };
    constexpr int eax = 0xb8, edx = 0xba, esi = 0xbe, edi = 0xbf;
    const std::string_view log {"/dev/kmsg\0", 10};
    // lea <rdi or rsi>, [rip + ?]; the place of the distance, and where it counts from
    const auto lea = [&](int modrm) {
        bytes({0x48, 0x8d, modrm});
        put(code, 0, 4);
        return code.size();
    };
    const auto path = lea(0x3d);
    set(esi, 1); set(eax, 2); bytes({0x0f, 0x05});          // open(path, O_WRONLY)
    bytes({0x89, 0xc7});                                    // mov edi, eax
    set(eax, 1);
    const auto text = lea(0x35);
    set(edx, static_cast<std::uint32_t>(line.size())); bytes({0x0f, 0x05});
    set(eax, 169); set(edi, 0xfee1dead); set(esi, 0x28121969); set(edx, 0x4321fedc); bytes({0x45, 0x31, 0xd2, 0x0f, 0x05});
    bytes({0xeb, 0xfe});
    const auto points = [&](std::size_t from, std::string_view data) {
        const auto distance = static_cast<std::uint32_t>(code.size() - from);
        for (std::size_t i = 0; i < 4; ++i) code[from - 4 + i] = static_cast<std::byte>(distance >> (8 * i));
        for (const char c : data) code.push_back(static_cast<std::byte>(c));
    };
    points(path, log);
    points(text, line);

    std::vector<std::byte> elf;
    put(elf, 0x00010102464c457full, 8); put(elf, 0, 8);
    put(elf, 2, 2); put(elf, 62, 2); put(elf, 1, 4); put(elf, kAt + kHeaders, 8); put(elf, 64, 8); put(elf, 0, 8);
    put(elf, 0, 4); put(elf, 64, 2); put(elf, 56, 2); put(elf, 1, 2); put(elf, 0, 2); put(elf, 0, 2); put(elf, 0, 2);
    put(elf, 1, 4); put(elf, 5, 4); put(elf, 0, 8); put(elf, kAt, 8); put(elf, kAt, 8);
    put(elf, kHeaders + code.size(), 8); put(elf, kHeaders + code.size(), 8); put(elf, 0x1000, 8);
    elf.append_range(code);
    return elf;
}

// An initramfs (cpio, "newc") that holds `init` and the kernel's log as a device.
std::vector<std::byte> initramfs(std::span<const std::byte> init) {
    std::vector<std::byte> out;
    const auto entry = [&](std::string_view name, std::uint32_t mode, std::span<const std::byte> data, std::uint32_t major = 0,
                           std::uint32_t minor = 0) {
        const std::string header = std::format("070701{:08x}{:08x}{:08x}{:08x}{:08x}{:08x}{:08x}{:08x}{:08x}{:08x}{:08x}{:08x}{:08x}", 1,
                                               mode, 0, 0, 1, 0, data.size(), 0, 0, major, minor, name.size() + 1, 0);
        for (const char c : header + std::string(name) + '\0') out.push_back(static_cast<std::byte>(c));
        out.resize((out.size() + 3) / 4 * 4);
        out.append_range(data);
        out.resize((out.size() + 3) / 4 * 4);
    };
    entry("init", 0100755, init);
    entry("dev", 040755, {});
    entry("dev/kmsg", 020600, {}, 1, 11);
    entry("TRAILER!!!", 0, {});
    return out;
}

// ── a machine with its provider ─────────────────────────────────────

struct Ran {
    std::string              serial;
    std::vector<std::string> why;
    std::optional<Ended>     ended;
    Usage                    usage, at_marker;    // at the end, and when the marker was said
    double                   marker_ms { 0 }, ms { 0 };
};

// The machine runs until its kernel ends it; `marker` is what is timed.
Ran run(const MachineSpec& spec, const Images& images, std::string_view marker) {
    Ran ran;
    kal_conn mine{}, theirs{};
    expect(fatal(kal_conn_pair(kal::conn::messages_with_handles.bits, &mine, &theirs) == kal_ok));
    auto given = os::channel::endpoint::adopt(theirs.h);
    os::process::spawn_options options;
    options.program = std::getenv("MVM_E2E_PROVIDER");
    options.input_channel = &given;
    options.out = options.err = os::process::stdio::inherit;
    options.bound_lifetime = true;
    auto started = os::process::process::spawn(options);
    expect(fatal(started.has_value()));
    given.close();

    const auto since = std::chrono::steady_clock::now();
    const auto now = [&] { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - since).count(); };
    Machine* running = nullptr;
    auto machine = Machine::start(spec, images, {.processors = mine.h, .devices = {}, .serial = [&](std::span<const std::byte> said) {
        for (const auto b : said) ran.serial += static_cast<char>(b);
        if (ran.marker_ms == 0 && ran.serial.contains(marker)) {
            ran.marker_ms = now();
            ran.at_marker = running->usage();
        }
    }});
    if (!machine) {
        ran.why = machine.error();
        return ran;
    }
    running = &*machine;
    // A kernel that never ends is turned off, and the case fails on how it ended.
    std::binary_semaphore over{0};
    std::thread patience([&] {
        if (!over.try_acquire_for(std::chrono::seconds(30))) running->power_off();
    });
    ran.ended = machine->wait();
    ran.ms = now();
    ran.usage = machine->usage();
    over.release();
    patience.join();
    return ran;
}

std::string how(const Ran& ran) {
    if (!ran.ended) return ran.why.empty() ? "nothing" : "refused: " + ran.why.front();
    return std::string(openhal::cpu::name_of(ran.ended->how)) + ": " + ran.ended->reason;
}
std::string last_lines(const std::string& text) { return text.substr(text.size() - std::min<std::size_t>(text.size(), 2000)); }

}  // namespace

UTest Kvm__ALinuxStartsItsFirstProgramAndPowersOff{"Kvm.ALinuxStartsItsFirstProgramAndPowersOff", tag{"kvm"}, clause{"MVM-KVM-LINUX"},
                                                   provider, a_linux, [] {
    const auto kernel = file(std::getenv("MVM_E2E_KERNEL"));
    const auto files = initramfs(program("mvm: the first program runs\n"));
    MachineSpec spec{.processors = 2, .memory_bytes = 256ull << 20,
                     .kernel = {.command_line = "console=ttyS0 reboot=k panic=-1", .initial_files = true}};
    const auto ran = run(spec, {kernel, files}, "mvm: the first program runs");
    expect(eq(how(ran), std::string("powered off: the kernel powered the machine off"))) << last_lines(ran.serial);
    expect(ran.marker_ms > 0) << last_lines(ran.serial);
    expect(ran.serial.contains("2 CPUs")) << last_lines(ran.serial);
    expect(eq(ran.usage.device_accesses, 0u));
    std::println("first program after {:.0f} ms ({} port accesses), ended after {:.0f} ms", ran.marker_ms, ran.at_marker.port_accesses, ran.ms);
    // What the kernel says of its clocks: how it calibrates them differs between processors' providers.
    for (const auto line : std::views::split(std::string_view(ran.serial), '\n'))
        if (const std::string_view said{line.begin(), line.end()};
            said.contains("tsc") || said.contains("TSC") || said.contains("APIC timer") || said.contains("lpj="))
            std::println("    {}", said);
}};

UTest Kvm__OpenarchsSampleKernelRuns{"Kvm.OpenarchsSampleKernelRuns", tag{"kvm"}, clause{"MVM-KVM-MULTIBOOT"}, provider, a_sample, [] {
    const auto kernel = file(std::getenv("MVM_E2E_OPENARCH"));
    // It reads no ACPI: it writes the word of QEMU's machines to the port beside the register's (openhal §8.8).
    const auto ran = run({.memory_bytes = 128ull << 20, .kernel = {.boot = Boot::multiboot}}, {kernel, {}}, "switch ok\n");
    expect(eq(how(ran), std::string("powered off: the kernel powered the machine off"))) << last_lines(ran.serial);
    expect(ran.serial.contains("switch ok\n")) << last_lines(ran.serial);
    std::println("switch ok after {:.0f} ms", ran.marker_ms);
}};
