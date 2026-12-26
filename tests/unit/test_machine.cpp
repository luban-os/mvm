// luban.mvm: a machine whose processors are pretended. The other end of the connection is a thread of the
// test that says what a provider says (openhal §9) and does what a guest would: every case runs where
// openkal does, and each twice -- with openkal.event, and with a thread of its own for each source.
import std;
import luban.mvm;
import mcpplibs.mtest;
import openhal.cpu;
import openhal.machine;
import openkal.conn;
import openkal.fs;
import openkal.map;
import openkal.process;
import openkal.stream;
import openkal.types;

using namespace mcpplibs::mtest;
using namespace luban::mvm;
namespace cpu = openhal::cpu;

namespace {

constexpr std::uint64_t kRam = 32u << 20, kDevice = 0xd0000000;

// ── the pretended provider ──────────────────────────────────────────

class Provider;
using Script = std::function<void(Provider&)>;

class Provider {
public:
    cpu::Hello                  hello {.backend = "pretended", .processors = 2, .memory_bytes = 1ull << 30,
                                       .modes = {cpu::Mode::x86_64_long, cpu::Mode::x86_32_protected}};
    std::vector<std::string>    refuse;    // why it does not create, when it does not

    // What it saw.
    std::optional<cpu::Create>  created;
    std::vector<std::uint64_t>  notified_at;
    std::vector<std::uint32_t>  lines;
    std::vector<cpu::Register>  registers;
    std::vector<std::pair<std::uint64_t, std::uint64_t>> placed;    // where, and what the file holds first
    bool                        places { true };
    int                         asked { 0 };    // that memory be placed or withdrawn
    int                         runs { 0 }, pauses { 0 };
    bool                        stopped { false };
    std::vector<std::byte>      entry;    // the first bytes at the start's instruction

    Provider() {
        kal_conn mine{}, theirs{};
        if (kal_conn_pair(kal::conn::messages_with_handles.bits, &mine, &theirs) != kal_ok) return;
        connection_ = mine;
        machine_ = theirs.h;
    }
    ~Provider() {
        join();
        if (connection_.h) kal_close(kal_handle{kal::kind::conn, connection_.h});
        for (const auto h : ours_) kal_close(kal_handle{kal::kind::stream_owned, h});
        if (!memory_.empty()) kal_map_release(memory_.data(), memory_.size());
    }
    std::uintptr_t machine() const { return machine_; }    // the machine's end
    void start(Script script) {
        thread_ = std::thread([this, script = std::move(script)] { serve(script); });
    }
    void join() {
        if (thread_.joinable()) thread_.join();
    }

    // ── as the guest ──

    // The string whose address the four bytes at `pointer` hold.
    std::string text_at(std::uint64_t pointer) const {
        std::uint32_t address = 0;
        std::memcpy(&address, memory_.data() + pointer, sizeof address);
        return reinterpret_cast<const char*>(memory_.data() + address);
    }

    std::uint64_t read(std::uint64_t address, std::uint32_t size = 4) {
        for (const auto& r : registers)
            if (r.address == address && r.kind == cpu::RegisterKind::read) return word(r.offset).load();
        return ask({0, cpu::Space::memory, address, size, false, 0});
    }
    void write(std::uint64_t address, std::uint64_t value, std::uint32_t size = 4) {
        for (const auto& r : registers)
            if (r.address == address && r.kind == cpu::RegisterKind::write_clears) {
                word(r.offset).fetch_and(~static_cast<std::uint32_t>(value));
                return;
            }
        ask({0, cpu::Space::memory, address, size, true, value});
    }
    std::uint64_t in(std::uint16_t port) { return ask({0, cpu::Space::port, port, 1, false, 0}); }
    void out(std::uint16_t port, std::uint8_t value) { ask({0, cpu::Space::port, port, 1, true, value}); }
    void outw(std::uint16_t port, std::uint16_t value) { ask({0, cpu::Space::port, port, 2, true, value}); }
    void notify(std::size_t device) {
        const std::uint64_t one = 1;
        kal_stream_write(kal_stream{notify_[device]}, &one, sizeof one);
    }
    void await_interrupt(std::size_t device) {
        std::uint64_t count = 0;
        kal_stream_read(kal_stream{interrupt_[device]}, &count, sizeof count);
    }
    // Hears the machine until it has asked so many times that memory be placed or withdrawn.
    void until_asked(int times) {
        while (!gone_ && asked < times) hear();
    }
    void end(cpu::End how, std::string why) { say(cpu::Ended{how, std::move(why)}); }
    // Ends as a provider that is gone does: with its connection, whole.
    void hang_up() {
        kal_close(kal_handle{kal::kind::conn, std::exchange(connection_.h, 0)});
        gone_ = true;
    }
    // Does what it is told until it is told to stop or the machine is gone.
    void idle() {
        while (!stopped && !gone_) hear();
    }

private:
    std::atomic<std::uint32_t>& word(std::uint32_t offset) {
        return *reinterpret_cast<std::atomic<std::uint32_t>*>(memory_.data() + created->memory_bytes + offset);
    }
    void say(const cpu::Message& message, const kal_handle* handle = nullptr) {
        auto bytes = cpu::encode(message);
        kal_handle carried = handle ? *handle : kal_handle{};
        const kal_message out{sizeof(kal_message), bytes.data(), bytes.size(), &carried, handle ? 1u : 0u};
        kal_uintptr sent = 0;
        kal_conn_send(connection_, &out, &sent);
    }
    // Gives the machine one end of a new pipe and keeps the other: `mine` reads, `theirs` writes.
    void event(std::vector<std::uintptr_t>& kept, bool machine_reads) {
        kal_stream reads{}, writes{};
        if (kal_process_pipe(&reads, &writes) != kal_ok) return say(cpu::Refused{{"no pipe"}});
        const kal_handle given{kal::kind::stream, machine_reads ? reads.h : writes.h};
        say(cpu::Event{}, &given);
        kal_close(kal_handle{kal::kind::stream_owned, given.h});
        kept.push_back(machine_reads ? writes.h : reads.h);
        ours_.push_back(kept.back());
    }
    // One message of the machine's; the value when it is an answer.
    std::optional<std::uint64_t> hear() {
        std::array<std::byte, cpu::kMaxMessage> bytes;
        std::array<kal_handle, 4> handles;
        kal_message in{sizeof(kal_message), bytes.data(), bytes.size(), handles.data(), handles.size()};
        if (kal_conn_recv(connection_, &in) != kal_ok) {
            gone_ = true;
            return std::nullopt;
        }
        const auto message = cpu::decode(std::span(bytes).first(in.len));
        if (!message) {
            gone_ = true;
            return std::nullopt;
        }
        if (const auto* m = std::get_if<cpu::Answer>(&*message)) return m->value;
        if (const auto* m = std::get_if<cpu::Create>(&*message)) create(*m, handles[0]);
        else if (const auto* m = std::get_if<cpu::Notify>(&*message)) {
            notified_at.push_back(m->address);
            event(notify_, true);
        } else if (const auto* m = std::get_if<cpu::Interrupt>(&*message)) {
            lines.push_back(m->line);
            event(interrupt_, false);
        } else if (const auto* m = std::get_if<cpu::Register>(&*message)) {
            registers.push_back(*m);
            say(cpu::Done{});
        } else if (const auto* m = std::get_if<cpu::Place>(&*message)) {
            ++asked;
            std::uint64_t first = 0;
            if (kal_fs_read_at(kal_file{handles[0].h}, &first, sizeof first, 0) != sizeof first) first = ~0ull;
            kal_close(handles[0]);
            if (places) placed.emplace_back(m->address, first);
            say(places ? cpu::Message{cpu::Done{}} : cpu::Message{cpu::Refused{{"not there"}}});
        } else if (const auto* m = std::get_if<cpu::Withdraw>(&*message)) {
            ++asked;
            const auto gone = std::erase_if(placed, [&](const auto& p) { return p.first == m->address; });
            say(gone ? cpu::Message{cpu::Done{}} : cpu::Message{cpu::Refused{{"nothing is there"}}});
        } else if (std::holds_alternative<cpu::Run>(*message)) ++runs;
        else if (std::holds_alternative<cpu::Pause>(*message)) {
            ++pauses;
            say(cpu::Paused{});
        } else if (std::holds_alternative<cpu::Stop>(*message) && !stopped) {
            stopped = true;
            say(cpu::Ended{cpu::End::stopped, "asked to stop"});
        }
        return std::nullopt;
    }
    void create(const cpu::Create& asked, kal_handle file) {
        created = asked;
        const auto bytes = asked.memory_bytes + cpu::kRegisterBytes;
        void* region = nullptr;
        const bool mapped = kal_map_file(kal_file{file.h}, 0, bytes, (kal::map::write | kal::map::shared).bits, &region) == kal_ok;
        kal_close(file);
        if (!mapped) return say(cpu::Refused{{"the memory cannot be mapped"}});
        memory_ = {static_cast<std::byte*>(region), static_cast<std::size_t>(bytes)};
        const auto first = memory_.subspan(asked.start.instruction, 16);
        entry.assign(first.begin(), first.end());
        if (!refuse.empty()) say(cpu::Refused{refuse});
        else say(cpu::Created{});
    }
    std::uint64_t ask(cpu::Access access) {
        if (gone_ || stopped) return ~0ull;
        say(access);
        while (!gone_) {
            if (const auto value = hear()) return *value;
        }
        return ~0ull;
    }
    void serve(const Script& script) {
        say(hello);
        while (!gone_ && runs == 0) hear();
        if (runs && script) script(*this);
        while (!gone_) hear();
    }

    kal_conn                    connection_ {};
    std::uintptr_t              machine_ { 0 };
    std::thread                 thread_;
    std::span<std::byte>        memory_;
    std::vector<std::uintptr_t> notify_, interrupt_, ours_;
    bool                        gone_ { false };
};

// ── a device that answers what was written ──────────────────────────

class Echo : public openhal::machine::Device {
public:
    explicit Echo(std::string name = "echo") : name_(std::move(name)) {}
    openhal::machine::Description describe() const override {
        return {.name = name_, .hardware_id = "LNRO0005", .window = 0x1000, .notify = 0x50, .interrupt_status = 0x60, .interrupt_ack = 0x64};
    }
    void attach(openhal::machine::Memory memory, openhal::machine::Line line) override {
        memory_ = memory;
        line_ = std::move(line);
    }
    void read(std::uint64_t offset, std::span<std::byte> into) override {
        const std::uint32_t value = offset == 0 ? 0x74726976 : offset == 0x100 ? kept : 0;
        for (std::size_t i = 0; i < into.size(); ++i) into[i] = static_cast<std::byte>(value >> (8 * i));
    }
    void write(std::uint64_t offset, std::span<const std::byte> from) override {
        std::uint32_t value = 0;
        for (std::size_t i = from.size(); i > 0; --i) value = value << 8 | std::to_integer<std::uint32_t>(from[i - 1]);
        if (offset == 0x50) notify();
        else if (offset == 0x100) kept = value;
    }
    void notify() override {
        ++notified;
        if (const auto there = memory_.at(0x2000, 1)) seen = std::to_integer<int>((*there)[0]);
        const auto say = [this] {
            line_.status->fetch_or(1);
            line_.raise();
        };
        if (elsewhere) elsewhere(say);
        else say();
    }
    void detach() override { detached = true; }

    Contexts::Runner elsewhere;    // where the line is raised from, when not where it was notified
    bool             detached { false };
    std::uint32_t    kept { 0 };
    int           notified { 0 }, seen { 0 };

private:
    std::string             name_;
    openhal::machine::Memory memory_;
    openhal::machine::Line   line_;
};

// A device that places memory when it is notified, from a thread of its own, and says by its line that that was answered.
class Placing final : public Echo {
public:
    static constexpr std::uint64_t kBytes = 1u << 20;
    explicit Placing(std::string name) : Echo(std::move(name)) {}
    ~Placing() override {
        if (thread_.joinable()) thread_.join();
    }
    openhal::machine::Description describe() const override {
        auto is = Echo::describe();
        is.shared = kBytes;
        return is;
    }
    void window(openhal::machine::Window window) override { given = std::move(window); }
    void notify() override {
        if (thread_.joinable()) thread_.join();
        thread_ = std::thread([this, round = ++rounds] {
            kal_file file{};
            const std::uint64_t mark = given.address + static_cast<std::uint64_t>(round);
            if (kal_fs_open(kal_dir{}, nullptr, 0, (kal::fs::open::anonymous | kal::fs::open::read | kal::fs::open::write).bits, &file) != kal_ok) return;
            kal_fs_truncate(file, 4096);
            kal_fs_write_at(file, &mark, sizeof mark, 0);
            // Asked at once, one after another: the answers come in that order.
            const auto done = [this](bool d) { answers.push_back(d); };
            given.place(given.address, file.h, 4096, done);
            if (round > 1) given.withdraw(given.address + 8192, done);
            given.withdraw(given.address, [this, done](bool d) {
                done(d);
                Echo::notify();
            });
            kal::fs::close(file);
        });
    }
    openhal::machine::Window given;
    std::vector<bool>       answers;    // on the machine's loop
    int                     rounds { 0 };

private:
    std::thread thread_;
};

// ── putting one together ────────────────────────────────────────────

std::vector<std::byte> kernel() {    // a multiboot image of 512 bytes at 1 MiB
    std::vector<std::byte> image(512, std::byte{0xf4});
    const std::array<std::uint32_t, 8> header {0x1badb002, 0x10000, 0u - 0x1badb002u - 0x10000u,
                                               0x100000, 0x100000, 0x100200, 0x100200, 0x100020};
    for (std::size_t i = 0; i < header.size(); ++i)
        for (std::size_t b = 0; b < 4; ++b) image[4 * i + b] = static_cast<std::byte>(header[i] >> (8 * b));
    return image;
}
MachineSpec spec(std::vector<std::string> devices = {}) {
    return {.memory_bytes = kRam, .kernel = {.boot = Boot::multiboot}, .devices = std::move(devices)};
}

struct Ran {
    std::vector<std::string> why;      // when no machine was given
    std::optional<Ended>     ended;
    std::string              serial;
    Usage                    usage;
};
struct Case {
    MachineSpec                              asked = spec();
    std::vector<openhal::machine::Device*>    devices;
    Script                                   guest;
    std::function<void(Machine&)>            before;    // with the machine running, before it is waited for
};

Ran run(Provider& provider, const Case& c, bool by_threads, const std::vector<std::byte>& image = kernel()) {
    Ran ran;
    provider.start(c.guest);
    {
        auto machine = Machine::start(c.asked, {image, {}},
                                      {.processors = provider.machine(), .devices = c.devices,
                                       .serial = [&](std::span<const std::byte> said) {
                                           for (const auto b : said) ran.serial += static_cast<char>(b);
                                       },
                                       .wait_by_threads = by_threads});
        if (!machine) ran.why = machine.error();
        else {
            if (c.before) c.before(*machine);
            ran.ended = machine->wait();
            ran.usage = machine->usage();
        }
    }    // the machine is gone, and the provider sees it
    provider.join();
    return ran;
}

std::string how(const Ran& ran) {
    if (!ran.ended) return ran.why.empty() ? "nothing" : "refused: " + ran.why.front();
    return std::string(cpu::name_of(ran.ended->how)) + ": " + ran.ended->reason;
}
std::string said(cpu::End end, std::string_view why) { return std::string(cpu::name_of(end)) + ": " + std::string(why); }

}  // namespace

UTest Machine__ItIsMadeAsAskedAndRuns{"Machine.ItIsMadeAsAskedAndRuns", tag{"machine"}, clause{"MVM-DEVICES"}, [] {
    for (const bool by_threads : {false, true}) {
        Provider provider;
        Echo echo, share{"share"};
        MachineSpec asked = spec({"echo"});
        asked.processors = 2;
        asked.shares = {{.tag = "app"}};
        const auto ran = run(provider, {.asked = asked, .devices = {&echo, &share},
                                        .guest = [](Provider& g) { g.end(cpu::End::crashed, "enough"); }, .before = {}}, by_threads);
        expect(eq(how(ran), said(cpu::End::crashed, "enough"))) << by_threads;
        expect(fatal(provider.created.has_value()));
        expect(eq(provider.created->processors, 2u));
        expect(eq(provider.created->memory_bytes, kRam));
        expect(eq(provider.created->start.instruction, 0x100020u));
        expect(provider.entry.size() == 16u && provider.entry[0] == std::byte{0xf4}) << "the memory the provider maps holds the kernel";
        expect(provider.notified_at == std::vector<std::uint64_t>{kDevice + 0x50, kDevice + 0x1050});
        expect(provider.lines == std::vector<std::uint32_t>{9, 10});
        expect(eq(provider.registers.size(), 4u));
        expect(eq(provider.runs, 1));
    }
}};

// A machine may have more devices than the interrupt controller has lines for them: they share.
// What the provider knows of its counter reaches the Linux that is started (openhal §9.9).
UTest Machine__ALinuxIsToldWhatTheProviderKnows{"Machine.ALinuxIsToldWhatTheProviderKnows", tag{"machine"}, clause{"MVM-BOOT-LINUX"}, [] {
    std::vector<std::byte> linux(1024 + 4096, std::byte{0});    // a bzImage with a 64-bit entry, at 16 MiB
    for (const auto [at, value, size] : {std::array<std::uint64_t, 3>{0x1f1, 1, 1}, {0x201, 0x6a, 1}, {0x202, 0x53726448, 4},
                                         {0x206, 0x020f, 2}, {0x236, 1, 2}, {0x258, 16u << 20, 8}, {0x260, 0x10000, 4}})
        for (std::uint64_t i = 0; i < size; ++i) linux[at + i] = static_cast<std::byte>(value >> (8 * i));
    Provider provider;
    provider.hello.counter_hz = 3'000'000'000;
    std::string line;
    Case c {.asked = {.memory_bytes = kRam, .kernel = {.command_line = "quiet"}}, .devices = {},
            .guest = [&](Provider& g) {
                line = g.text_at(0x7000 + 0x228);
                g.end(cpu::End::stopped, "read");
            },
            .before = {}};
    expect(eq(how(run(provider, c, false, linux)), said(cpu::End::stopped, "read")));
    expect(eq(line, std::string("quiet tsc_early_khz=3000000")));
}};

UTest Machine__DevicesShareLinesBeyondTheirNumber{"Machine.DevicesShareLinesBeyondTheirNumber", tag{"machine"}, clause{"MVM-DEVICES"}, [] {
    for (const auto count : {24uz, 65uz}) {
        Provider provider;
        std::deque<Echo> echoes;
        Case c {.asked = spec(std::vector<std::string>(count, "echo")), .devices = {}, .guest = [](Provider& g) { g.end(cpu::End::stopped, "seen"); }, .before = {}};
        for (std::size_t i = 0; i < count; ++i) c.devices.push_back(&echoes.emplace_back());
        const auto ran = run(provider, c, false);
        if (count > 64) {
            expect(how(ran).contains("65 devices are asked for, and at most 64 can be had")) << how(ran);
            continue;
        }
        expect(eq(how(ran), said(cpu::End::stopped, "seen")));
        std::vector<std::uint32_t> lines;
        for (std::size_t i = 0; i < count; ++i) lines.push_back(9 + i % 15);
        expect(provider.lines == lines);
    }
}};

UTest Machine__ADeviceAnswersAcrossTheConnection{"Machine.ADeviceAnswersAcrossTheConnection", tag{"machine"}, clause{"MVM-DEVICES"}, [] {
    auto contexts = Contexts::start(2);
    expect(fatal(contexts.has_value()));
    for (const auto& [by_threads, away] : std::initializer_list<std::pair<bool, bool>>{{false, false}, {true, false}, {false, true}}) {
        Provider provider;
        Echo echo;
        if (away) echo.elsewhere = contexts->runner();
        std::vector<std::uint64_t> seen;
        const auto ran = run(provider, {.asked = spec({"echo"}), .devices = {&echo}, .guest = [&](Provider& g) {
            seen.push_back(g.read(kDevice));                     // 0: the device's first register
            g.write(kDevice + 0x100, 0x12345678);
            seen.push_back(g.read(kDevice + 0x100));             // 1: what was written
            seen.push_back(g.read(kDevice + 0x100, 2));          // 2: a part of it
            seen.push_back(g.read(kDevice + 0x9000, 2));         // 3: nothing is there
            g.write(kDevice + 0x9000, 1);
            for (int i = 0; i < 3; ++i) {
                g.notify(0);
                g.await_interrupt(0);
                seen.push_back(g.read(kDevice + 0x60));          // 4, 6, 8: the status, answered from memory
                g.write(kDevice + 0x64, 1);
                seen.push_back(g.read(kDevice + 0x60));          // 5, 7, 9: cleared
            }
            g.end(cpu::End::power_off, "done");
        }, .before = {}}, by_threads);
        expect(eq(how(ran), said(cpu::End::power_off, "done"))) << by_threads;
        expect(seen == std::vector<std::uint64_t>{0x74726976, 0x12345678, 0x5678, 0xffff, 1, 0, 1, 0, 1, 0}) << by_threads;
        expect(eq(echo.notified, 3));
        expect(eq(ran.usage.notifications, 3u));
        expect(eq(ran.usage.interrupts, 3u));
        expect(eq(ran.usage.device_accesses, 6u)) << "the interrupt's registers do not cross";
        expect(eq(ran.usage.port_accesses, 0u));
        expect(echo.detached) << "before the guest's memory goes";
    }
}};

UTest Machine__ADevicePlacesMemoryWhileTheMachineRuns{"Machine.ADevicePlacesMemoryWhileTheMachineRuns", tag{"machine"}, clause{"MVM-DEVICES"}, [] {
    for (const bool by_threads : {false, true}) {
        Provider provider;
        Echo     echo;
        Placing  one{"one"}, two{"two"};
        const auto ran = run(provider, {.asked = spec({"one", "echo", "two"}), .devices = {&echo, &one, &two}, .guest = [&](Provider& g) {
            g.notify(0);
            g.until_asked(2);
            g.await_interrupt(0);
            g.notify(2);
            g.until_asked(4);
            g.await_interrupt(2);
            g.places = false;    // the machine goes on without
            g.notify(0);
            g.until_asked(7);
            g.await_interrupt(0);
            g.end(cpu::End::power_off, "done");
        }, .before = {}}, by_threads);
        expect(eq(how(ran), said(cpu::End::power_off, "done"))) << by_threads;
        // Each its own addresses, above the memory a machine can have beneath them.
        expect(eq(one.given.address, shared_at(kRam, 0)) and eq(two.given.address, one.given.address + Placing::kBytes) and eq(one.given.bytes, Placing::kBytes));
        expect(one.answers == std::vector{true, true, false, false, false} and two.answers == std::vector{true, true}) << by_threads;
        expect(provider.placed.empty() and one.detached);
    }
}};

UTest Machine__WhatTheKernelWritesIsGivenToTheCaller{"Machine.WhatTheKernelWritesIsGivenToTheCaller", tag{"machine"},
                                                     clause{"MVM-SERIAL"}, [] {
    for (const bool by_threads : {false, true}) {
        Provider provider;
        std::vector<std::uint64_t> seen;
        const auto ran = run(provider, {.devices = {}, .guest = [&](Provider& g) {
            seen = {g.in(0x3fd), g.in(0x3f8), g.in(0x3f8), g.in(0x3fd), g.in(0x3fa), g.in(0x3fe), g.in(0x3fc)};
            g.out(0x3fb, 0x80);    // the divisor, which is not what is said
            g.out(0x3f8, 1);
            g.out(0x3fb, 0x03);
            for (const char c : std::string_view("hello\n")) g.out(0x3f8, static_cast<std::uint8_t>(c));
            g.end(cpu::End::power_off, "done");
        }, .before = [](Machine& m) { m.serial_input(std::as_bytes(std::span(std::string_view("ok")))); }}, by_threads);
        expect(seen == std::vector<std::uint64_t>{0x61, 'o', 'k', 0x60, 0x01, 0xb0, 0}) << by_threads;
        expect(eq(ran.serial, std::string("hello\n")));
        expect(eq(ran.usage.port_accesses, 16u));
    }
}};

UTest Machine__TheKernelEndsTheMachine{"Machine.TheKernelEndsTheMachine", tag{"machine"}, clause{"MVM-ENDINGS"}, [] {
    struct Port { std::uint16_t port; std::uint16_t value; bool word; cpu::End how; std::string_view why; };
    const std::array<Port, 5> ways {{
        {0x605, 0x20, false, cpu::End::power_off, "the kernel powered the machine off"},
        {0x604, 0x2000, true, cpu::End::power_off, "the kernel powered the machine off"},    // one that reads no tables
        {0x64, 0xfe, false, cpu::End::reboot, "the kernel reset the machine at the keyboard controller"},
        {0x601, 0x52, false, cpu::End::reboot, "the kernel reset the machine"},
        {0x505, 0x01, false, cpu::End::crashed, "the kernel panicked"},
    }};
    for (const bool by_threads : {false, true})
        for (const auto& way : ways) {
            Provider provider;
            std::vector<std::uint64_t> seen;
            const auto ran = run(provider, {.devices = {}, .guest = [&](Provider& g) {
                seen = {g.in(0x64), g.in(0x505), g.in(0x605), g.in(0x1234)};
                g.out(0x605, 0x14);    // not yet: the sleep is not asked for
                g.out(0x604, 0x80);    // the status is cleared
                g.out(0x64, 0xd1);
                g.out(0x601, 0x0e);
                if (way.word) g.outw(way.port, way.value);
                else g.out(way.port, static_cast<std::uint8_t>(way.value));
                g.idle();
            }, .before = {}}, by_threads);
            expect(eq(how(ran), said(way.how, way.why))) << by_threads;
            expect(seen == std::vector<std::uint64_t>{0, 1, 0, 0xff});
            expect(provider.stopped) << "the provider is told to stop";
        }
}};

// On arm64 there are no ports: the machine's own registers are in memory, and there only.
UTest Machine__AnArm64MachineHasItsRegistersInMemory{"Machine.AnArm64MachineHasItsRegistersInMemory", tag{"machine"}, clause{"MVM-ENDINGS"}, [] {
    std::vector<std::byte> arm64(4096, std::byte{0});    // Linux's header: how much memory it takes, and its mark
    arm64[17] = std::byte{0x10};
    for (std::size_t i = 0; i < 4; ++i) arm64[56 + i] = static_cast<std::byte>("ARMd"[i]);
    for (const bool is_arm64 : {true, false}) {
        Provider provider;
        if (is_arm64) provider.hello.modes = {cpu::Mode::arm64_el1};
        std::vector<std::uint64_t> seen;
        Case c {.asked = spec(), .devices = {}, .guest = [&](Provider& g) {
            seen = {g.read(kSerialPage + 5, 1), g.read(kPanicPage, 1), g.read(kClockPage + 0xfe0)};
            g.write(kSerialPage, 'x', 1);
            g.write(kPanicPage, 1, 1);
            if (is_arm64) g.idle();
            else g.end(cpu::End::power_off, "nothing was there");
        }, .before = {}};
        if (is_arm64) c.asked.kernel.boot = Boot::linux_arm64;
        const auto ran = run(provider, c, false, is_arm64 ? arm64 : kernel());
        expect(eq(how(ran), is_arm64 ? said(cpu::End::crashed, "the kernel panicked") : said(cpu::End::power_off, "nothing was there")));
        expect(seen == (is_arm64 ? std::vector<std::uint64_t>{0x60, 1, 0x31} : std::vector<std::uint64_t>{0xff, 0xff, 0xffffffff}));
        expect(eq(ran.serial, std::string(is_arm64 ? "x" : "")));
        expect(provider.created && provider.created->start.mode == (is_arm64 ? cpu::Mode::arm64_el1 : cpu::Mode::x86_32_protected));
    }
}};

UTest Machine__WhatTheProviderSaysEndsItToo{"Machine.WhatTheProviderSaysEndsItToo", tag{"machine"}, clause{"MVM-ENDINGS"}, [] {
    for (const bool by_threads : {false, true}) {
        Provider faulted, left;
        expect(eq(how(run(faulted, {.devices = {}, .guest = [](Provider& g) { g.end(cpu::End::fault, "the processor gave up"); }, .before = {}},
                          by_threads)), said(cpu::End::fault, "the processor gave up")));
        expect(eq(how(run(left, {.devices = {}, .guest = [](Provider& g) { g.hang_up(); }, .before = {}}, by_threads)),
                  said(cpu::End::fault, "the processors' provider is gone"))) << by_threads;
    }
}};

UTest Machine__ItIsPausedResumedAndTurnedOff{"Machine.ItIsPausedResumedAndTurnedOff", tag{"machine"}, clause{"MVM-CONTROL"}, [] {
    for (const bool by_threads : {false, true}) {
        Provider provider;
        int paused = 0;
        bool on_the_loop = false;
        std::thread other;
        const auto ran = run(provider, {.devices = {}, .guest = [](Provider& g) { g.idle(); }, .before = [&](Machine& m) {
            m.pause([&] {
                ++paused;
                m.resume();
                other = std::thread([&] {    // from a thread that is not the machine's, to its loop
                    m.post([&, loop = std::this_thread::get_id()] {
                        on_the_loop = loop != std::this_thread::get_id();
                        m.power_off();
                    });
                });
            });
        }}, by_threads);
        other.join();
        expect(eq(how(ran), said(cpu::End::stopped, "asked to stop"))) << by_threads;
        expect(eq(paused, 1));
        expect(on_the_loop);
        expect(eq(provider.pauses, 1));
        expect(eq(provider.runs, 2));
    }
}};

UTest Machine__WhatTheCallerWatchesIsHeardOnItsLoop{"Machine.WhatTheCallerWatchesIsHeardOnItsLoop", tag{"machine"},
                                                    clause{"MVM-CONTROL"}, [] {
    for (const bool by_threads : {false, true}) {
        Provider provider;
        kal_stream reads{}, writes{};
        expect(fatal(kal_process_pipe(&reads, &writes) == kal_ok));
        kal_stream_write(writes, "typed", 5);
        kal_close(kal_handle{kal::kind::stream_owned, writes.h});
        std::string heard;
        const auto ran = run(provider, {.devices = {}, .guest = [](Provider& g) { g.idle(); }, .before = [&](Machine& m) {
            m.watch(reads.h, [&](std::span<const std::byte> bytes) {
                for (const auto b : bytes) heard += static_cast<char>(b);
                if (bytes.empty()) m.power_off();
                return true;
            });
        }}, by_threads);
        expect(eq(heard, std::string("typed"))) << by_threads;
        expect(eq(how(ran), said(cpu::End::stopped, "asked to stop")));
        kal_close(kal_handle{kal::kind::stream_owned, reads.h});
    }
}};

UTest Machine__WhatCannotBeGivenIsRefusedWithEveryReason{"Machine.WhatCannotBeGivenIsRefusedWithEveryReason", tag{"machine"},
                                                         clause{"MVM-REFUSED-BEFORE-START"}, [] {
    for (const bool by_threads : {false, true}) {
        Provider provider;
        Echo echo;
        MachineSpec asked = spec({"echo", "echo", "display"});
        asked.processors = 8;
        asked.kernel.boot = Boot::linux_x86_64;
        const auto ran = run(provider, {.asked = asked, .devices = {&echo}, .guest = {}, .before = {}}, by_threads);
        const std::vector<std::string> why {"8 processors are asked for, and 2 can be given",
                                            "there is no device `display` here",
                                            "2 `echo` devices are asked for, and 1 can be given",
                                            "the kernel is started the way of multiboot, not of linux-x86_64"};
        expect(ran.why == why) << std::ranges::to<std::string>(std::views::join_with(ran.why, std::string_view("; ")));
        expect(!provider.created) << "nothing was asked for";

        Provider refusing;
        refusing.refuse = {"not today", "nor tomorrow"};
        expect(run(refusing, {.devices = {}, .guest = {}, .before = {}}, by_threads).why == refusing.refuse);
        expect(refusing.notified_at.empty() && refusing.runs == 0);

        Provider old;
        old.hello.protocol = 9;
        expect(eq(how(run(old, {.devices = {}, .guest = {}, .before = {}}, by_threads)),
                  std::string("refused: the processors' provider does not speak this protocol")));
    }
}};
