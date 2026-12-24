// luban.mvm: how a kernel's image says it is started, and the machines that are refused.
import std;
import luban.mvm;
import mcpplibs.mtest;

using namespace mcpplibs::mtest;
using namespace luban::mvm;

namespace {

using Image = std::vector<std::byte>;

template <class Number>
void put(Image& image, std::size_t at, Number value) {
    for (std::size_t i = 0; i < sizeof(Number); ++i) image[at + i] = static_cast<std::byte>(value >> (8 * i) & 0xff);
}

// The part of a bzImage that says how it is started.
Image linux_image(std::uint16_t protocol = 0x020f, std::uint16_t flags = 0x7f) {
    Image image(0x1000);
    put(image, 0x202, std::uint32_t{0x53726448});
    put(image, 0x206, protocol);
    put(image, 0x236, flags);
    return image;
}

// An image with a multiboot header at `at`, loaded at 1 MiB: 0x800 bytes from the file, 0x400 more of zeros.
struct Addresses { std::uint32_t own, load, load_end, zero_end, entry; };
Image multiboot_image(std::size_t at = 0x40, std::uint32_t flags = 0x10000, std::optional<Addresses> addresses = {}) {
    Image image(0x1000);
    const auto a = addresses.value_or(Addresses{0x100000 + static_cast<std::uint32_t>(at), 0x100000, 0x100800, 0x100c00, 0x100100});
    const std::array<std::uint32_t, 8> words {0x1badb002, flags, 0u - 0x1badb002u - flags, a.own, a.load, a.load_end, a.zero_end, a.entry};
    for (std::size_t i = 0; i < words.size(); ++i) put(image, at + 4 * i, words[i]);
    return image;
}

// The part of an arm64 `Image` that says how it is started, and how much memory it takes.
Image arm64_image(std::uint64_t takes = 0x20000) {
    Image image(0x1000);
    put(image, 16, takes);
    put(image, 56, std::uint32_t{0x644d5241});
    return image;
}

std::string refused(const Image& image) { return recognize(image).error_or("started"); }

MachineSpec asked() {
    return {.processors = 4, .memory_bytes = 1ull << 30, .kernel = {.command_line = "quiet", .initial_files = true},
            .shares = {{.tag = "app", .write = true}, {.tag = "tools", .steady = true}}, .devices = {"console", "random"}};
}
Abilities here() {
    return {.backend = "kvm", .processors = 8, .memory_bytes = 4ull << 30, .boots = {Boot::linux_x86_64, Boot::multiboot},
            .shares = 8, .devices = {"console", "random"}};
}

}  // namespace

UTest Mvm__AnImageSaysHowItIsStarted{"Mvm.AnImageSaysHowItIsStarted", tag{"mvm"}, clause{"MVM-BOOT-CONVENTIONS"}, [] {
    expect(recognize(linux_image()) == Boot::linux_x86_64);
    for (const std::size_t at : {0x0, 0x4, 0x40, 0xfe0}) expect(recognize(multiboot_image(at, 0x10003)) == Boot::multiboot) << at;
    expect(recognize(arm64_image()) == Boot::linux_arm64);
    expect(eq(name_of(Boot::linux_x86_64), "linux-x86_64") && eq(name_of(Boot::linux_arm64), "linux-arm64"));
    expect(of_linux(Boot::linux_x86_64) && of_linux(Boot::linux_arm64) && !of_linux(Boot::multiboot));
    expect(eq(name_of(Boot::multiboot), "multiboot"));
}};

UTest Mvm__AnImageThatCannotBeStartedSaysWhatIsMissing{"Mvm.AnImageThatCannotBeStartedSaysWhatIsMissing", tag{"mvm"}, clause{"MVM-BOOT-CONVENTIONS"}, [] {
    const std::string neither {"it is neither a Linux for x86_64 or arm64 nor an image with a multiboot header"};
    expect(eq(refused({}), neither));
    expect(eq(refused(Image(0x1000)), neither));
    expect(eq(refused(multiboot_image(0x42)), neither));                         // not on a multiple of 4
    auto damaged = multiboot_image();
    put(damaged, 0x48, std::uint32_t{0});                                        // the sum is not zero
    expect(eq(refused(damaged), neither));

    expect(eq(refused(linux_image(0x020b)), "it is a Linux without a 64-bit entry"));
    expect(eq(refused(linux_image(0x020f, 0x7e)), "it is a Linux without a 64-bit entry"));
    auto cut = linux_image();
    cut.resize(0x210);
    expect(eq(refused(cut), "it is a Linux without a 64-bit entry"));

    expect(eq(refused(arm64_image(0)), "it is a Linux for arm64 that does not say how much memory it takes"));
    auto packed = Image(0x1000);
    put(packed, 0, std::uint16_t{0x8b1f});
    expect(eq(refused(packed), "it is compressed: a kernel is given as what is in it"));

    expect(eq(refused(multiboot_image(0x40, 0x3)), "its multiboot header does not say where it is loaded"));
    auto short_header = multiboot_image(0x40);
    short_header.resize(0x5c);
    expect(eq(refused(short_header), "its multiboot header is cut short"));
    // Addresses that would read outside the image or start outside what is loaded.
    const std::uint32_t m = 0x100000;
    for (const auto& a : {Addresses{m, m + 4, m + 0x800, m + 0x800, m + 4}, Addresses{m + 0x41, m, m + 0x800, m + 0x800, m},
                          Addresses{m + 0x40, m, m - 1, m, m}, Addresses{m + 0x40, m, m + 0x800, m + 0x7ff, m},
                          Addresses{m + 0x40, m, m + 0x1001, m + 0x2000, m}, Addresses{m + 0x40, m, m + 0x800, m + 0x800, m + 0x800},
                          Addresses{m + 0x40, m, 0xffffffff, 0xffffffff, m}, Addresses{m + 0x40, m, m + 0x800, m + 0x800, m - 1}})
        expect(eq(refused(multiboot_image(0x40, 0x10000, a)), "its multiboot header's addresses do not fit the image"));
}};

// Whatever the bytes are, reading them ends with an answer: an image comes from outside.
UTest Mvm__AnyBytesGetAnAnswer{"Mvm.AnyBytesGetAnAnswer", tag{"mvm"}, clause{"MVM-BOOT-CONVENTIONS"}, [] {
    std::mt19937 random {20261223};
    int started = 0;
    for (int round = 0; round < 20'000; ++round) {
        auto image = round % 3 == 0 ? linux_image() : round % 3 == 1 ? arm64_image() : multiboot_image(4 * (random() % 0x3f0));
        for (auto n = random() % 6; n > 0; --n) image[random() % 0x400] = static_cast<std::byte>(random() & 0xff);
        image.resize(random() % (image.size() + 1));
        const auto boot = recognize(image);
        expect(boot.has_value() || !boot.error().empty());
        started += boot.has_value();
    }
    expect(gt(started, 1'000));
}};

UTest Mvm__AMachineThatCannotBeGivenIsRefusedWithEveryReason{"Mvm.AMachineThatCannotBeGivenIsRefusedWithEveryReason", tag{"mvm"}, clause{"MVM-REFUSED-BEFORE-START"}, [] {
    expect(refusals(asked(), here()).empty());
    expect(refusals({}, here()).empty());

    const auto why = [](const std::function<void(MachineSpec&, Abilities&)>& change) {
        auto spec = asked();
        auto able = here();
        change(spec, able);
        return refusals(spec, able);
    };
    using Said = std::vector<std::string>;
    expect(eq(why([](auto& s, auto&) { s.processors = 9; }), Said{"9 processors are asked for, and 8 can be given"}));
    expect(eq(why([](auto& s, auto&) { s.processors = 0; }), Said{"a machine has at least one processor"}));
    expect(eq(why([](auto& s, auto&) { s.memory_bytes = 5ull << 30; }), Said{"5368709120 bytes of memory are asked for, and 4294967296 can be given"}));
    expect(eq(why([](auto& s, auto&) { s.memory_bytes = 0; }), Said{"a machine has memory"}));
    expect(eq(why([](auto&, auto& a) { a.boots = {Boot::multiboot}; }), Said{"a kernel started the way of linux-x86_64 cannot be started here"}));
    expect(eq(why([](auto& s, auto&) { s.kernel.boot = Boot::multiboot; }), Said{"a kernel started the way of multiboot cannot be given files to start with here"}));
    expect(eq(why([](auto&, auto& a) { a.shares = 1; }), Said{"2 directories are shared, and 1 can be"}));
    expect(eq(why([](auto& s, auto&) { s.shares[1].tag = "app"; }), Said{"two shared directories are called `app`"}));
    expect(eq(why([](auto& s, auto&) { s.shares[1].tag = ""; }), Said{"a shared directory's name has 1 to 36 bytes: ``"}));
    expect(eq(why([](auto& s, auto&) { s.shares[1].tag = std::string(37, 'x'); }), Said{"a shared directory's name has 1 to 36 bytes: `" + std::string(37, 'x') + "`"}));
    expect(eq(why([](auto& s, auto&) { s.shares[1].write = true; }), Said{"`tools` can be written, so it cannot be said not to change"}));
    expect(eq(why([](auto& s, auto&) { s.devices.push_back("display"); }), Said{"there is no device `display` here"}));
    // A machine may have several of one, as disks: as many as were brought.
    expect(why([](auto& s, auto& a) { s.devices = {"block", "block"}; a.devices = {"block", "block"}; }).empty());
    expect(eq(why([](auto& s, auto& a) { s.devices = {"block", "block", "block"}; a.devices = {"block", "block"}; }),
              Said{"3 `block` devices are asked for, and 2 can be given"}));
    // Where there is no back end at all, everything that follows from it is said too.
    expect(eq(refusals(asked(), {}).size(), std::size_t{7}));
}};
