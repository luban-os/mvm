// luban.mvm.spec: the machine a kernel is given, as data -- what is asked for, what can be given here, and
// how a kernel expects to be started. Everything here is a function of its arguments.
export module luban.mvm.spec;

import std;
import openhal.cpu;

export namespace luban::mvm {

// How a kernel expects to be started: where its image goes, what the first processor's registers hold,
// and where the kernel finds out about the machine.
enum class Boot : std::uint8_t {
    linux_x86_64,    // Linux's 64-bit entry; the boot parameters say the memory, the command line and the tables
    multiboot,       // the first multiboot header, with the addresses in it; entered in 32-bit mode
    linux_arm64      // Linux's image for arm64, entered at its first byte; a device tree says the rest
};
std::string_view name_of(Boot boot);
constexpr bool of_linux(Boot boot) { return boot != Boot::multiboot; }    // whether what is started so is a Linux

// A Linux's command line with `word`, a `key=value`, among what the kernel reads (before a `--`), unless a
// word there says that key: the caller's own wins.
std::string unless_said(std::string command_line, std::string_view word);

// How the kernel in an image expects to be started, by the image itself. The error says what is missing
// for the machine to start it.
std::expected<Boot, std::string> recognize(std::span<const std::byte> image);
// Where the multiboot header of an image is: the first one whose sum is right.
std::optional<std::size_t> multiboot_header(std::span<const std::byte> image);

struct Kernel {
    Boot        boot { Boot::linux_x86_64 };
    std::string command_line;
    bool        initial_files { false };    // whether it is given files to start with (Linux's initramfs)
};

// What a kernel is started from.
struct Images {
    std::span<const std::byte> kernel;
    std::span<const std::byte> initial_files;    // may be empty
};

// A directory the machine shares with its kernel. What is in it is answered by whoever asked for the
// machine; it has only a name here.
struct Share {
    std::string tag;                 // what the kernel mounts it by
    bool        write { false };
    bool        steady { false };    // it does not change while the machine runs: what was read once may be kept
};

struct MachineSpec {
    std::uint32_t            processors { 1 };
    std::uint64_t            memory_bytes { 256ull << 20 };
    Kernel                   kernel;
    std::vector<Share>       shares;
    std::vector<std::string> devices;    // openhal's names for the rest, one for each: `console`, `block`, `gpu`
};

// What can be given here: the processors' back end and the devices whoever puts the machine together has.
struct Abilities {
    std::string              backend;                      // openhal's name for it: `kvm`, `hvf`, `whp`
    std::uint32_t            processors { 0 };             // the most one machine can have
    std::uint64_t            memory_bytes { 0 };
    std::vector<Boot>        boots;
    std::uint32_t            shares { 0 };                 // how many directories, at most
    std::vector<std::string> devices;
};

// Why this machine cannot be given, every reason; empty when it can. A machine is refused here, before
// anything has started, and never midway (openhal 9.4).
std::vector<std::string> refusals(const MachineSpec& spec, const Abilities& here);

}  // namespace luban::mvm

module :private;

namespace luban::mvm {

namespace {

// A little-endian number in the image; nothing when the image ends before it.
template <class Number>
std::optional<Number> read(std::span<const std::byte> image, std::size_t at) {
    if (at > image.size() || image.size() - at < sizeof(Number)) return std::nullopt;
    Number value {0};
    for (std::size_t i = sizeof(Number); i > 0; --i)
        value = static_cast<Number>(value << 8 | std::to_integer<Number>(image[at + i - 1]));
    return value;
}

// Linux on x86_64 (its Documentation/arch/x86/boot.rst): the setup header at 0x1f1.
constexpr std::uint32_t kLinuxMagic    = 0x53726448;    // "HdrS"
constexpr std::uint16_t kEntry64       = 1;             // xloadflags' XLF_KERNEL_64
constexpr std::uint16_t kFirstEntry64  = 0x020c;        // the protocol that has xloadflags

// Linux on arm64 (its Documentation/arch/arm64/booting.rst): a header of 64 bytes. Since Linux 3.17 it says how
// much memory the kernel takes.
constexpr std::uint32_t kArm64Magic = 0x644d5241;    // "ARM\x64", at 56

// Multiboot 1: a header in the first 8 KiB, on a multiple of 4.
constexpr std::uint32_t kMultibootMagic     = 0x1badb002;
constexpr std::uint32_t kMultibootAddresses = 1u << 16;
constexpr std::size_t   kMultibootSearch    = 8192;

constexpr std::uint16_t kGzip = 0x8b1f;    // as an arm64 kernel is often given

std::optional<std::string> wrong_linux(std::span<const std::byte> image) {
    if (read<std::uint16_t>(image, 0x206).value_or(0) < kFirstEntry64
        || (read<std::uint16_t>(image, 0x236).value_or(0) & kEntry64) == 0)
        return "it is a Linux without a 64-bit entry";
    return std::nullopt;
}

std::optional<std::string> wrong_multiboot(std::span<const std::byte> image, std::size_t header) {
    if ((*read<std::uint32_t>(image, header + 4) & kMultibootAddresses) == 0)
        return "its multiboot header does not say where it is loaded";
    std::array<std::uint32_t, 5> address {};    // of the header, the load's start and end, the end of what is zero, the entry
    for (std::size_t i = 0; i < address.size(); ++i) {
        const auto a = read<std::uint32_t>(image, header + 12 + 4 * i);
        if (!a) return "its multiboot header is cut short";
        address[i] = *a;
    }
    const auto [own, load, load_end, zero_end, entry] = address;
    const auto from = std::uint64_t{header} + load - own;    // where in the image the load begins
    if (load > own || own - load > header || load_end < load || zero_end < load_end || entry < load || entry >= load_end
        || from + (load_end - load) > image.size())
        return "its multiboot header's addresses do not fit the image";
    return std::nullopt;
}

template <class Range, class Value>
bool has(const Range& range, const Value& value) { return std::ranges::contains(range, value); }

}  // namespace

std::string unless_said(std::string command_line, std::string_view word) {
    const auto key = word.substr(0, word.find('=') + 1);
    std::size_t end = command_line.size();
    for (const auto part : std::views::split(command_line, ' ')) {
        const std::string_view said(part);
        if (said == "--") {
            end = static_cast<std::size_t>(said.data() - command_line.data());
            break;
        }
        if (said.starts_with(key)) return command_line;
    }
    const bool spaced = end == 0 || command_line[end - 1] == ' ';
    const bool more = end < command_line.size();
    command_line.insert(end, std::format("{}{}{}", spaced ? "" : " ", word, more ? " " : ""));
    return command_line;
}

std::string_view name_of(Boot boot) {
    switch (boot) {
        case Boot::linux_x86_64: return "linux-x86_64";
        case Boot::multiboot:    return "multiboot";
        case Boot::linux_arm64:  return "linux-arm64";
    }
    return "unknown";
}

std::expected<Boot, std::string> recognize(std::span<const std::byte> image) {
    if (read<std::uint32_t>(image, 0x202) == kLinuxMagic) {
        if (auto wrong = wrong_linux(image)) return std::unexpected(*wrong);
        return Boot::linux_x86_64;
    }
    if (read<std::uint32_t>(image, 56) == kArm64Magic) {
        if (*read<std::uint64_t>(image, 16) == 0) return std::unexpected("it is a Linux for arm64 that does not say how much memory it takes");
        return Boot::linux_arm64;
    }
    if (const auto header = multiboot_header(image)) {
        if (auto wrong = wrong_multiboot(image, *header)) return std::unexpected(*wrong);
        return Boot::multiboot;
    }
    if (read<std::uint16_t>(image, 0) == kGzip) return std::unexpected("it is compressed: a kernel is given as what is in it");
    return std::unexpected("it is neither a Linux for x86_64 or arm64 nor an image with a multiboot header");
}

std::optional<std::size_t> multiboot_header(std::span<const std::byte> image) {
    for (std::size_t at = 0; at + 12 <= std::min(image.size(), kMultibootSearch); at += 4)
        if (*read<std::uint32_t>(image, at) == kMultibootMagic
            && kMultibootMagic + *read<std::uint32_t>(image, at + 4) + *read<std::uint32_t>(image, at + 8) == 0)
            return at;
    return std::nullopt;
}

std::vector<std::string> refusals(const MachineSpec& spec, const Abilities& here) {
    std::vector<std::string> why;
    const auto say = [&]<class... Parts>(std::format_string<Parts...> text, Parts&&... parts) {
        why.push_back(std::format(text, std::forward<Parts>(parts)...));
    };

    if (here.backend.empty()) say("nothing here can run a kernel's processors");
    if (spec.processors == 0) say("a machine has at least one processor");
    else if (spec.processors > here.processors) say("{} processors are asked for, and {} can be given", spec.processors, here.processors);
    if (spec.memory_bytes == 0) say("a machine has memory");
    else if (spec.memory_bytes % openhal::cpu::kMemoryUnit) say("a machine's memory is a multiple of {} bytes", openhal::cpu::kMemoryUnit);
    else if (spec.memory_bytes > here.memory_bytes) say("{} bytes of memory are asked for, and {} can be given", spec.memory_bytes, here.memory_bytes);
    if (!has(here.boots, spec.kernel.boot)) say("a kernel started the way of {} cannot be started here", name_of(spec.kernel.boot));
    if (!of_linux(spec.kernel.boot) && spec.kernel.initial_files) say("a kernel started the way of multiboot cannot be given files to start with here");

    if (spec.shares.size() > here.shares) say("{} directories are shared, and {} can be", spec.shares.size(), here.shares);
    std::set<std::string_view> tags;
    for (const auto& s : spec.shares) {
        if (s.tag.empty() || s.tag.size() > 36) say("a shared directory's name has 1 to 36 bytes: `{}`", s.tag);    // virtio-fs' field
        else if (!tags.insert(s.tag).second) say("two shared directories are called `{}`", s.tag);
        if (s.write && s.steady) say("`{}` can be written, so it cannot be said not to change", s.tag);
    }
    for (const auto& d : spec.devices)
        if (!has(here.devices, d)) say("there is no device `{}` here", d);
    for (const std::string& d : std::set<std::string>(spec.devices.begin(), spec.devices.end())) {
        const auto wanted = std::ranges::count(spec.devices, d), there = std::ranges::count(here.devices, d);
        if (there > 0 && wanted > there) say("{} `{}` devices are asked for, and {} can be given", wanted, d, there);
    }
    return why;
}

}  // namespace luban::mvm
