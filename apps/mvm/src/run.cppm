// luban.mvm.program.run: `mvm run` -- a machine started by hand, its console on this program's terminal.
export module luban.mvm.program.run;

import std;
import luban.mvm;
import luban.mvm.program.disks;
import luban.mvm.program.net;
import luban.mvm.program.options;
import luban.mvm.program.parts;
import mcpplibs.os.file;
import mcpplibs.os.terminal;
import openhal.cpu;
import openhal.device;
import openhal.net.user;
import openhal.virtio;
import openkal.stream;

export namespace luban::mvm::program {

// The status the program ends with.
int run(const Run& asked);

}  // namespace luban::mvm::program

module :private;

namespace luban::mvm::program {

namespace {

namespace os = mcpplibs::os;

constexpr std::byte kLeave {0x1d};    // Ctrl-]: the machine is turned off

void print(std::span<const std::byte> bytes) { kal_stream_write(kal_stdout(), bytes.data(), bytes.size()); }

}  // namespace

int run(const Run& asked) {
    const auto refused = [](std::span<const std::string> why) {
        for (const auto& reason : why) std::println(std::cerr, "mvm: {}", reason);
        return 1;
    };
    std::vector<std::string> why;
    auto kernel = contents(asked.kernel);
    if (!kernel) why.push_back(kernel.error());
    std::vector<std::byte> initial_files;
    if (!asked.initial_files.empty()) {
        if (auto read = contents(asked.initial_files)) initial_files = std::move(*read);
        else why.push_back(read.error());
    }
    // The contexts the shared directories are answered on, ended before the program ends.
    std::optional<Contexts> contexts;
    std::vector<std::unique_ptr<openhal::virtio::Share>> shares;
    if (!asked.shares.empty()) {
        if (auto started = Contexts::start()) contexts.emplace(std::move(*started));
        else why.push_back(started.error());
    }
    for (const auto& share : asked.shares) {
        const auto directory = open_directory(share.path);
        if (!directory) why.push_back(directory.error());
        else if (contexts) shares.push_back(shared_directory(share, asked.owner, *directory, contexts->runner()));
    }
    Disks disks;
    for (const auto& asked_disk : asked.disks) {
        const bool kept_apart = !asked_disk.changes.empty();
        auto file = os::file::open(asked_disk.path, {.write = asked_disk.write && !kept_apart});
        if (!file) {
            why.push_back(std::format("`{}`: {}", asked_disk.path, file.error().message()));
            continue;
        }
        std::optional<os::file> changes;
        if (kept_apart) {
            auto opened = os::file::open(asked_disk.changes, {.write = true, .create = true});
            if (!opened) {
                why.push_back(std::format("`{}`: {}", asked_disk.changes, opened.error().message()));
                continue;
            }
            changes = std::move(*opened);
        }
        if (const auto added = disks.add(asked_disk, std::move(*file), std::move(changes)); !added) why.push_back(added.error());
    }
    if (!why.empty()) return refused(why);

    MachineSpec spec {.processors = asked.processors, .memory_bytes = asked.memory_bytes, .devices = {"console", "random"}};
    spec.kernel.boot = recognize(*kernel).value_or(Boot::linux_x86_64);
    const bool linux_kernel = of_linux(spec.kernel.boot);
    spec.kernel.command_line = asked.command_line.value_or(linux_kernel ? "console=hvc0 reboot=k panic=-1" : "");
    const bool network = asked.net.network();
    if (network) spec.devices.emplace_back("network");
    if (network && linux_kernel) spec.kernel.command_line = with_address(spec.kernel.command_line);
    spec.devices.insert(spec.devices.end(), disks.size(), "block");
    spec.kernel.initial_files = !initial_files.empty();
    for (const auto& share : asked.shares) spec.shares.push_back({.tag = share.tag, .write = share.write, .steady = share.steady});

    auto processors = start_processors(asked.provider);
    if (!processors) return refused(std::array{processors.error()});

    openhal::virtio::Console console{print};
    Fed typed{console, [&](std::span<const std::byte> bytes) { return console.input(bytes); }};
    const auto random = random_source();
    std::optional<NetworkCard> card;    // before the machine: it goes after it
    if (network) {
        // The loopback is reached as the gateway, and `may` says by which ports.
        card.emplace(openhal::net::user::Options{
            .may = may_of(asked.net, address_is_own, [](const std::string& why) { std::println(std::cerr, "mvm: {}", why); }),
            .loopback = true});
    }
    std::vector<openhal::device::Device*> devices;    // the shared directories first, in their order
    for (const auto& share : shares) devices.push_back(share.get());
    devices.append_range(std::initializer_list<openhal::device::Device*>{&typed, random.get()});
    disks.put(devices);
    if (card) devices.push_back(&card->device());
    auto machine = Machine::start(spec, {*kernel, initial_files},
                                  {.processors = processors->connection, .devices = std::move(devices), .serial = print});
    if (!machine) return refused(machine.error());
    // They are in the machine's memory now.
    kernel = std::vector<std::byte>{};
    initial_files = std::vector<std::byte>{};

    // What is typed goes to the console; a kernel with no drivers reads the serial port.
    namespace terminal = mcpplibs::os::terminal;
    const bool by_hand = terminal::interactive(terminal::stream::in);
    std::optional<terminal::raw_mode> raw;
    if (by_hand) {
        if (auto entered = terminal::raw_mode::enter()) raw = std::move(*entered);
        std::println(std::cerr, "mvm: Ctrl-] turns the machine off");
    }
    machine->watch(kal_stdin().h, [&](std::span<const std::byte> bytes) {
        if (bytes.empty()) return false;
        if (by_hand && std::ranges::contains(bytes, kLeave)) {
            machine->power_off();
            return false;
        }
        if (linux_kernel) typed.give(bytes);
        else machine->serial_input(bytes);
        return true;
    });
    const Ended ended = machine->wait();
    if (contexts) contexts->leave();    // a request a file system still holds does not keep the program
    const auto lost = disks.close();
    raw.reset();
    if (ended.how != openhal::cpu::End::power_off)
        std::println(std::cerr, "mvm: the machine {}: {}", openhal::cpu::name_of(ended.how), ended.reason);
    for (const auto& disk : lost) std::println(std::cerr, "mvm: `{}` did not keep everything that was written", disk);
    return lost.empty() ? status_of(ended.how) : status_of(openhal::cpu::End::fault);
}

}  // namespace luban::mvm::program
