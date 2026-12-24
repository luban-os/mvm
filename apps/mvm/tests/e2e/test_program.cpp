// mvm the program: told what to do over openbus, the test being the router; and run by hand. A pretended
// provider shows the conversation on every system. With processors (MVM_E2E_PROVIDER, MVM_E2E_KERNEL as for the
// library's cases) a Linux is run by hand, its console typed at; and one whose initial files are the loader
// alone (MVM_E2E_OKRUN, a static okrun of this system) runs this test image (MVM_E2E_IMAGE, built for
// x86_64-openkal) as its first program.
import std;
import mcpplibs.mtest;
import mcpplibs.os.channel;
import mcpplibs.os.env;
import mcpplibs.os.file;
import mcpplibs.os.fs;
import mcpplibs.os.net;
import mcpplibs.os.process;
import mcpplibs.os.random;
import openbus;
import openhal.cpu;
import openkal.conn;
import openkal.fs;
import openkal.map;
import openkal.process;
import openkal.stream;
import openkal.types;
import luban.mvm;

using namespace mcpplibs::mtest;
namespace os = mcpplibs::os;
namespace cpu = openhal::cpu;
using openbus::Fields;
using openbus::Frame;
using openbus::Kind;

namespace {

// Starts `mvm` with `arguments`: itself, or, in an ok image, the loader and the image of it.
void set_program(os::process::spawn_options& options, std::vector<std::string> arguments) {
    const auto* given = std::getenv("MCPP_BIN_MVM");
    if (!given) skip("the program is given by `mcpp test`");
    if (const auto loader = os::env::loader()) {
        options.program = *loader;
        arguments.insert(arguments.begin(), given);
    } else {
        options.program = given;
    }
    options.args = std::move(arguments);
}

// ── a processors' provider that only says what one says ──────────────

// Makes what is asked for, and once running writes `line` to the serial port.
void pretend(kal_conn connection, std::string line) {
    const auto say = [&](const cpu::Message& message, const kal_handle* handle = nullptr) {
        auto bytes = cpu::encode(message);
        kal_handle carried = handle ? *handle : kal_handle{};
        const kal_message out{sizeof(kal_message), bytes.data(), bytes.size(), &carried, handle ? 1u : 0u};
        kal_uintptr sent = 0;
        kal_conn_send(connection, &out, &sent);
    };
    std::vector<kal_stream> kept;
    const auto event = [&](bool machine_reads) {
        kal_stream reads{}, writes{};
        kal_process_pipe(&reads, &writes);
        const kal_handle given{kal::kind::stream, machine_reads ? reads.h : writes.h};
        say(cpu::Event{}, &given);
        kal_close(kal_handle{kal::kind::stream_owned, given.h});
        kept.push_back(machine_reads ? writes : reads);
    };
    say(cpu::Hello{.backend = "pretended", .processors = 4, .memory_bytes = 1ull << 30, .modes = {cpu::Mode::x86_32_protected}});
    std::size_t written = 0;
    bool running = false;
    for (;;) {
        std::array<std::byte, cpu::kMaxMessage> bytes;
        std::array<kal_handle, 4> handles;
        kal_message in{sizeof(kal_message), bytes.data(), bytes.size(), handles.data(), handles.size()};
        if (kal_conn_recv(connection, &in) != kal_ok) break;
        const auto message = cpu::decode(std::span(bytes).first(in.len));
        if (!message) break;
        for (std::size_t i = 0; i < in.count; ++i) kal_close(handles[i]);
        if (std::holds_alternative<cpu::Create>(*message)) say(cpu::Created{});
        else if (std::holds_alternative<cpu::Notify>(*message)) event(true);
        else if (std::holds_alternative<cpu::Interrupt>(*message)) event(false);
        else if (std::holds_alternative<cpu::Register>(*message)) say(cpu::Done{});
        else if (std::holds_alternative<cpu::Pause>(*message)) say(cpu::Paused{});
        else if (std::holds_alternative<cpu::Stop>(*message)) say(cpu::Ended{cpu::End::stopped, "asked to stop"});
        if (std::holds_alternative<cpu::Run>(*message)) running = true;
        // One byte of the line for each message from here on: the run, then each answer.
        if (running && (std::holds_alternative<cpu::Run>(*message) || std::holds_alternative<cpu::Answer>(*message)) && written < line.size())
            say(cpu::Access{0, cpu::Space::port, 0x3f8, 1, true, static_cast<std::uint8_t>(line[written++])});
    }
    for (const auto s : kept) kal_close(kal_handle{kal::kind::stream_owned, s.h});
    kal_close(kal_handle{kal::kind::conn, connection.h});
}

// ── the router's side of the control connection ──────────────────────

struct Router {
    os::process::process program;
    kal_conn             connection{};
    openbus::Decoder     decoder;
    std::string          console, control;    // what has come on the streams opened as 7 and 8
    std::vector<std::string> offered;

    explicit Router(std::vector<std::string> arguments) {
        kal_conn mine{}, theirs{};
        expect(fatal(kal_conn_pair(kal::conn::messages_with_handles.bits, &mine, &theirs) == kal_ok));
        connection = mine;
        auto given = os::channel::endpoint::adopt(theirs.h);
        os::process::spawn_options options;
        set_program(options, std::move(arguments));
        options.input_channel = &given;
        options.out = options.err = os::process::stdio::inherit;
        options.bound_lifetime = true;
        auto started = os::process::process::spawn(options);
        expect(fatal(started.has_value()));
        program = std::move(*started);
    }
    ~Router() {
        if (connection.h) kal_close(kal_handle{kal::kind::conn, connection.h});
    }
    void send(Kind kind, std::uint32_t channel, std::string payload, std::span<kal_handle> handles = {}, std::uint16_t codec = 2) {
        Frame f;
        f.kind = static_cast<std::uint8_t>(kind);
        f.channel = channel;
        f.codec = codec;
        f.flags = handles.empty() ? 0 : openbus::flag::descriptors;
        f.payload = std::move(payload);
        std::string bytes = openbus::encode(f);
        const kal_message out{sizeof(kal_message), bytes.data(), bytes.size(), handles.data(), handles.size()};
        kal_uintptr sent = 0;
        expect(kal_conn_send(connection, &out, &sent) == kal_ok);
    }
    void call(std::uint32_t channel, std::string_view path, const Fields& body = {}, std::span<kal_handle> handles = {}) {
        send(Kind::call, channel, openbus::address(Fields{{"path", std::string("host/h/") + std::string(path)}}, body.encode()), handles);
    }
    void open(std::uint32_t channel, std::string_view path) {
        send(Kind::stream_open, channel, openbus::address(Fields{{"path", std::string(path)}, {"credit", "65536"}}, {}));
    }
    std::optional<Frame> next() {
        for (;;) {
            auto decoded = decoder.next();
            if (!decoded) return std::nullopt;
            if (*decoded) return std::move(**decoded);
            std::array<char, 65536> bytes;
            std::array<kal_handle, 4> handles;
            kal_message in{sizeof(kal_message), bytes.data(), bytes.size(), handles.data(), handles.size()};
            if (kal_conn_recv(connection, &in) != kal_ok) return std::nullopt;
            decoder.feed({bytes.data(), in.len});
        }
    }
    // The next frame of `kind` on `channel`; what the streams say meanwhile is kept.
    std::optional<Frame> await(Kind kind, std::uint32_t channel) {
        while (auto f = next()) {
            if (f->is(Kind::stream_data) && f->channel == 7) console += f->payload;
            if (f->is(Kind::stream_data) && f->channel == 8) control += f->payload;
            if (f->is(Kind::offer)) offered.push_back(Fields::decode(f->payload)->value("path"));
            if (f->is(kind) && f->channel == channel) return f;
            if (f->is(Kind::error)) return f;
        }
        return std::nullopt;
    }
    void welcome() {
        const auto hello = next();
        expect(fatal(hello && hello->is(Kind::hello)));
        expect(eq(Fields::decode(hello->payload)->value("openbus"), std::string("0.2")));
        send(Kind::welcome, hello->channel, Fields{{"router", "test"}}.encode());
    }
};

// A file that holds `bytes`, to be sent.
os::file kept(const std::filesystem::path& at, std::span<const std::byte> bytes) {
    {
        std::ofstream out(at, std::ios::binary);
        out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    }
    auto file = os::file::open(at);
    expect(fatal(file.has_value()));
    return std::move(*file);
}

std::vector<std::byte> multiboot_kernel() {
    std::vector<std::byte> image(512, std::byte{0xf4});
    const std::array<std::uint32_t, 8> header {0x1badb002, 0x10000, 0u - 0x1badb002u - 0x10000u,
                                               0x100000, 0x100000, 0x100200, 0x100200, 0x100020};
    for (std::size_t i = 0; i < header.size(); ++i)
        for (std::size_t b = 0; b < 4; ++b) image[4 * i + b] = static_cast<std::byte>(header[i] >> (8 * b));
    return image;
}

std::string reason_of(const std::optional<Frame>& f) {
    if (!f) return "no answer";
    if (!f->is(Kind::error)) return std::string(openbus::name_of(f->known()));
    const auto fields = Fields::decode(f->payload);
    return fields->value("code") + ": " + fields->value("message");
}

// ── a Linux's first program, which reads a line of the console ───────

void put(std::vector<std::byte>& out, std::uint64_t value, std::size_t size) {
    for (std::size_t i = 0; i < size; ++i) out.push_back(static_cast<std::byte>(value >> (8 * i)));
}

// A static x86_64 program of Linux made of `code`, which its data follows.
std::vector<std::byte> linux_program(std::span<const std::byte> code) {
    constexpr std::uint64_t kAt = 0x400000, kHeaders = 64 + 56;
    std::vector<std::byte> elf;
    put(elf, 0x00010102464c457full, 8); put(elf, 0, 8);
    put(elf, 2, 2); put(elf, 62, 2); put(elf, 1, 4); put(elf, kAt + kHeaders, 8); put(elf, 64, 8); put(elf, 0, 8);
    put(elf, 0, 4); put(elf, 64, 2); put(elf, 56, 2); put(elf, 1, 2); put(elf, 0, 2); put(elf, 0, 2); put(elf, 0, 2);
    put(elf, 1, 4); put(elf, 5, 4); put(elf, 0, 8); put(elf, kAt, 8); put(elf, kAt, 8);
    put(elf, kHeaders + code.size(), 8); put(elf, kHeaders + code.size(), 8); put(elf, 0x1000, 8);
    elf.append_range(code);
    return elf;
}

// Says `tick` every 10 ms, for as long as it runs.
std::vector<std::byte> ticking_program() {
    std::vector<std::byte> code;
    const auto bytes = [&](std::initializer_list<int> list) {
        for (const int b : list) code.push_back(static_cast<std::byte>(b));
    };
    const auto set = [&](int opcode, std::uint32_t value) {
        bytes({opcode});
        put(code, value, 4);
    };
    constexpr int eax = 0xb8, edx = 0xba, esi = 0xbe, edi = 0xbf;
    bytes({0x48, 0x81, 0xec, 0x80, 0, 0, 0});                                   // sub rsp, 128
    bytes({0x48, 0xc7, 0x04, 0x24, 0, 0, 0, 0});                                // mov qword [rsp], 0 (seconds)
    bytes({0x48, 0xc7, 0x44, 0x24, 0x08});                                      // mov qword [rsp + 8], 10'000'000 (ns)
    put(code, 10'000'000, 4);
    const auto loop = code.size();
    set(eax, 1); set(edi, 1);
    bytes({0x48, 0x8d, 0x35});                                                  // lea rsi, [rip + text]
    put(code, 0, 4);
    const auto from = code.size();
    set(edx, 5); bytes({0x0f, 0x05});                                           // write(1, "tick\n", 5)
    set(eax, 35); bytes({0x48, 0x89, 0xe7}); set(esi, 0); bytes({0x0f, 0x05});   // nanosleep(rsp, 0)
    bytes({0xe9});                                                              // jmp loop
    put(code, static_cast<std::uint32_t>(loop - (code.size() + 4)), 4);
    const auto distance = static_cast<std::uint32_t>(code.size() - from);
    for (std::size_t i = 0; i < 4; ++i) code[from - 4 + i] = static_cast<std::byte>(distance >> (8 * i));
    for (const char c : std::string_view("tick\n")) code.push_back(static_cast<std::byte>(c));
    return linux_program(code);
}

// A static x86_64 program of Linux: says it is ready, reads a line, says it back, powers off.
std::vector<std::byte> first_program() {
    std::vector<std::byte> code;
    const auto bytes = [&](std::initializer_list<int> list) {
        for (const int b : list) code.push_back(static_cast<std::byte>(b));
    };
    const auto set = [&](int opcode, std::uint32_t value) {
        bytes({opcode});
        put(code, value, 4);
    };
    constexpr int eax = 0xb8, edx = 0xba, esi = 0xbe, edi = 0xbf;
    std::vector<std::pair<std::size_t, std::string_view>> texts;
    const auto say = [&](std::string_view text) {    // write(1, text)
        set(eax, 1); set(edi, 1);
        bytes({0x48, 0x8d, 0x35});
        put(code, 0, 4);
        texts.emplace_back(code.size(), text);
        set(edx, static_cast<std::uint32_t>(text.size()));
        bytes({0x0f, 0x05});
    };
    bytes({0x48, 0x81, 0xec, 0x80, 0, 0, 0});                                            // sub rsp, 128
    say("first: ready\n");
    set(eax, 0); set(edi, 0); bytes({0x48, 0x89, 0xe6}); set(edx, 64); bytes({0x0f, 0x05});    // read(0, rsp, 64)
    bytes({0x49, 0x89, 0xc4});                                                           // mov r12, rax
    say("first: got ");
    set(eax, 1); set(edi, 1); bytes({0x48, 0x89, 0xe6, 0x4c, 0x89, 0xe2, 0x0f, 0x05});   // write(1, rsp, r12)
    set(eax, 16); set(edi, 1); set(esi, 0x5409); set(edx, 1); bytes({0x0f, 0x05});       // ioctl TCSBRK: drain
    set(eax, 169); set(edi, 0xfee1dead); set(esi, 0x28121969); set(edx, 0x4321fedc); bytes({0x45, 0x31, 0xd2, 0x0f, 0x05});
    bytes({0xeb, 0xfe});
    for (const auto& [from, text] : texts) {
        // The distance is the four bytes before `from`'s instruction ended: `from` counts from there.
        const auto distance = static_cast<std::uint32_t>(code.size() - from);
        for (std::size_t i = 0; i < 4; ++i) code[from - 4 + i] = static_cast<std::byte>(distance >> (8 * i));
        for (const char c : text) code.push_back(static_cast<std::byte>(c));
    }
    return linux_program(code);
}

// An initramfs (cpio, "newc") that holds `init`.
std::vector<std::byte> initramfs(std::span<const std::byte> init) {
    std::vector<std::byte> out;
    const auto entry = [&](std::string_view name, std::uint32_t mode, std::span<const std::byte> data) {
        const std::string header = std::format("070701{:08x}{:08x}{:08x}{:08x}{:08x}{:08x}{:08x}{:08x}{:08x}{:08x}{:08x}{:08x}{:08x}", 1,
                                               mode, 0, 0, 1, 0, data.size(), 0, 0, 0, 0, name.size() + 1, 0);
        for (const char c : header + std::string(name) + '\0') out.push_back(static_cast<std::byte>(c));
        out.resize((out.size() + 3) / 4 * 4);
        out.append_range(data);
        out.resize((out.size() + 3) / 4 * 4);
    };
    entry("init", 0100755, init);
    entry("TRAILER!!!", 0, {});
    return out;
}

// A directory of the case's own, removed with it.
struct Scratch {
    std::filesystem::path at = std::filesystem::temp_directory_path() / ("mvm-test-" + mcpplibs::os::random::hex(8).value_or("x"));
    Scratch() { std::filesystem::create_directories(at); }
    ~Scratch() {
        std::error_code ignored;
        std::filesystem::remove_all(at, ignored);
    }
};

// ── a machine's first program, run by the loader ─────────────────────

// Whether a file of the name can be made, with something in it.
bool writes(const char* name) {
    std::ofstream out(name);
    out << "from inside\n";
    out.close();
    return !out.fail();
}

// What a program on the other end of the loopback sends back.
std::string over_loopback(std::string_view sent) {
    auto listener = os::net::loopback_listener::listen();
    if (!listener) return "no listener: " + listener.error().message();
    std::thread echo([&] {
        if (auto taken = listener->accept())
            if (const auto read = taken->read()) std::ignore = taken->write(*read);
    });
    std::string back;
    if (auto there = os::net::connect_loopback(listener->port())) {
        std::ignore = there->write(sent);
        back = there->read().value_or("");
    }
    echo.join();
    return back;
}

constexpr int kFiles = 1000;
constexpr std::size_t kLarge = 64u << 20;

// How long `what` takes, in milliseconds.
long long timed(const std::function<void()>& what) {
    const auto from = std::chrono::steady_clock::now();
    what();
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - from).count();
}

// Reads what was put into the directory given, and writes as much into the one it works in.
std::string speed() {
    std::string block(1u << 20, 'x');
    std::size_t read_small = 0, read_large = 0;
    const auto small_in = timed([&] {
        for (int i = 0; i < kFiles; ++i) read_small += static_cast<std::size_t>(std::ifstream(std::format("/data/many/{}", i)).read(block.data(), 4096).gcount());
    });
    const auto large_in = timed([&] {
        std::ifstream in("/data/large", std::ios::binary);
        while (in.read(block.data(), static_cast<std::streamsize>(block.size())) || in.gcount()) read_large += static_cast<std::size_t>(in.gcount());
    });
    std::error_code ignored;
    std::filesystem::create_directory("/work/many", ignored);
    const auto small_out = timed([&] {
        for (int i = 0; i < kFiles; ++i) std::ofstream(std::format("/work/many/{}", i)) << std::string_view(block).substr(0, 4096);
    });
    const auto large_out = timed([&] {
        std::ofstream out("/work/large", std::ios::binary);
        for (std::size_t written = 0; written < kLarge; written += block.size()) out << block;
    });
    return std::format("speed: {} files of 4 KiB read in {} ms and written in {} ms, {} MiB read in {} ms and written in {} ms; {}",
                       kFiles, small_in, small_out, kLarge >> 20, large_in, large_out,
                       read_small == 4096u * kFiles && read_large == kLarge ? "whole" : "short");
}

// This test image as the first program of a machine: it says what it finds over its standard output, which is the
// control port there, reads a line of it and ends with status 7.
child first_guest{"first-guest", [](std::vector<std::string>) {
    const auto say = [](const std::string& line) { std::cout << line << '\n' << std::flush; };
    std::cerr << "first-guest: begins\n";
    say("ready");
    std::string typed;
    std::getline(std::cin, typed);
    say("typed " + typed);
    say("cwd " + std::filesystem::current_path().string());
    for (const auto& variable : os::env::variables()) say("variable " + variable);
    std::ifstream status("/proc/self/status");
    for (std::string line; std::getline(status, line);)
        if (line.starts_with("Uid:") || line.starts_with("Gid:")) say(line.substr(0, line.find('\t', 5)));
    std::string note, group;
    std::getline(std::ifstream("/data/note"), note);
    std::getline(std::ifstream("/proc/self/cgroup"), group);
    say("note " + note);
    say("group " + group);
    // A shared tree written by a user that is not 0: its files are said to be that user's (`owner`).
    say(std::format("writes {} {} {} {}", writes("/data/new"), writes("/work/made"), writes("/scratch/new"), writes("/.first/new")));
    say("loopback " + over_loopback("there and back"));
    // Where units are kept: a group of this user's, beside its own, with controllers handed down.
    const std::filesystem::path unit {"/sys/fs/cgroup/first/probe"};
    std::error_code ignored;
    std::string controllers;
    if (std::filesystem::create_directory(unit, ignored)) std::getline(std::ifstream(unit / "cgroup.controllers"), controllers);
    std::filesystem::remove(unit, ignored);
    say(std::format("unit {}", controllers.contains("pids")));
    // The root is a mount that can be moved from under a program, as confining one does.
    std::ifstream mounts("/proc/self/mounts");
    for (std::string line; std::getline(mounts, line);)
        if (line.contains(" / ")) say("root " + line.substr(0, line.find(' ', line.find(" / ") + 3)));
    say(speed());
    say("done");
    return 7;
}};

// Set where this system has processors to give: KVM, or the Windows Hypervisor Platform.
const capability provider{"processors", {.env = {{"MVM_E2E_PROVIDER", "*"}}}};
const capability a_linux{"linux-kernel", {.env = {{"MVM_E2E_KERNEL", "*"}}}};
const capability a_loader{"okrun", {.env = {{"MVM_E2E_OKRUN", "*"}}}};
const capability an_image{"ok-image", {.env = {{"MVM_E2E_IMAGE", "*"}}}};

// A directory of this system, to be given to a machine.
kal_dir directory(const std::filesystem::path& at) {
    const auto there = os::fs::locate(at);
    expect(fatal(there.has_value()));
    kal_dir opened{};
    expect(fatal(kal_fs_open_dir(kal_dir{static_cast<kal_uintptr>(there->directory)}, there->relative.data(), there->relative.size(),
                                 &opened) == kal_ok));
    return opened;
}

std::vector<std::byte> whole(const char* path) {
    std::ifstream in(path, std::ios::binary);
    const std::string bytes{std::istreambuf_iterator<char>(in), {}};
    const auto view = std::as_bytes(std::span(bytes));
    return {view.begin(), view.end()};
}

}  // namespace

UTest Program__ItIsToldWhatToDoOverOpenbus{"Program.ItIsToldWhatToDoOverOpenbus", tag{"program"}, clause{"MVM-PROGRAM-CONTROL"}, [] {
    const Scratch scratch;
    auto kernel = kept(scratch.at / "kernel", multiboot_kernel());
    Router router{{"serve"}};
    router.welcome();
    router.open(7, "machine/console");
    router.call(1, "machine/pause");
    expect(eq(reason_of(router.await(Kind::reply, 1)), std::string("not-found: no machine is started")));
    router.call(2, "machine/nothing");
    expect(reason_of(router.await(Kind::reply, 2)).starts_with("not-found"));

    const auto start = [&](std::uint32_t channel, Fields fields) {
        kal_conn mine{}, theirs{};
        expect(fatal(kal_conn_pair(kal::conn::messages_with_handles.bits, &mine, &theirs) == kal_ok));
        std::thread other(pretend, theirs, std::string("hello from inside\n"));
        fields.add("provider", "1");
        std::array<kal_handle, 2> handles {kal_handle{kal::kind::file, kernel.handle()}, kal_handle{kal::kind::conn, mine.h}};
        router.call(channel, "machine/start", fields, handles);
        kal_close(handles[1]);
        return other;
    };
    auto refused = start(3, Fields{{"processors", "9"}});
    expect(eq(reason_of(router.await(Kind::reply, 3)), std::string("denied: 9 processors are asked for, and 4 can be given")));
    refused.join();

    // A shared directory comes as a handle: what is not one is refused.
    kal_conn mine{}, theirs{};
    expect(fatal(kal_conn_pair(kal::conn::messages_with_handles.bits, &mine, &theirs) == kal_ok));
    std::thread other(pretend, theirs, std::string());
    std::array<kal_handle, 3> handles {kal_handle{kal::kind::file, kernel.handle()}, kal_handle{kal::kind::file, kernel.handle()},
                                             kal_handle{kal::kind::conn, mine.h}};
    router.call(9, "machine/start", Fields{{"share", "app:ro"}, {"provider", "1"}}, handles);
    kal_close(handles[2]);
    expect(eq(reason_of(router.await(Kind::reply, 9)), std::string("denied: what was given to share as `app` is not a directory")));
    other.join();

    // Fewer handles than the call says it brings: refused, and what did come is closed, so the next call's
    // handles are its own.
    kal_conn kept{}, dropped{};
    expect(fatal(kal_conn_pair(kal::conn::messages_with_handles.bits, &kept, &dropped) == kal_ok));
    std::array<kal_handle, 2> too_few {kal_handle{kal::kind::file, kernel.handle()}, kal_handle{kal::kind::conn, dropped.h}};
    router.call(10, "machine/start", Fields{{"share", "app"}, {"provider", "1"}}, too_few);
    kal_close(too_few[1]);
    expect(reason_of(router.await(Kind::reply, 10)).starts_with("malformed: the call did not bring its handles"));
    std::array<std::byte, 64> nothing;
    std::array<kal_handle, 1> none;
    kal_message ending{sizeof(kal_message), nothing.data(), nothing.size(), none.data(), none.size()};
    expect(kal_conn_recv(kept, &ending) != kal_ok || ending.len == 0) << "the connection that came with it was closed";
    kal_close(kal_handle{kal::kind::conn, kept.h});

    auto running = start(4, Fields{{"memory", "33554432"}});
    expect(eq(reason_of(router.await(Kind::reply, 4)), std::string("reply")));
    while (router.console.size() < 18) {
        const auto f = router.await(Kind::stream_data, 7);
        if (!f || !f->is(Kind::stream_data)) break;
    }
    expect(eq(router.console, std::string("hello from inside\n")));
    router.call(5, "machine/pause");
    expect(eq(reason_of(router.await(Kind::reply, 5)), std::string("reply")));
    router.call(6, "machine/resume");
    expect(eq(reason_of(router.await(Kind::reply, 6)), std::string("reply")));
    router.call(8, "machine/power-off");
    expect(eq(reason_of(router.await(Kind::reply, 8)), std::string("reply")));
    const auto ended = router.await(Kind::event, 0);
    expect(fatal(ended.has_value()));
    const auto envelope = openbus::open_envelope(ended->payload);
    expect(eq(envelope->fields.value("path"), std::string("machine/ended")));
    expect(eq(envelope->fields.value("how"), std::string("stopped")));
    running.join();
    const auto status = router.program.wait();
    expect(fatal(status.has_value()));
    expect(eq(status->code, 5));
    for (const std::string_view path : {"machine/start", "machine/control", "machine/ended"})
        expect(std::ranges::contains(router.offered, path)) << path;
}};

UTest Program__WhatCannotBeRunIsSaid{"Program.WhatCannotBeRunIsSaid", tag{"program"}, clause{"MVM-PROGRAM-RUN"}, [] {
    const auto ran = [](std::vector<std::string> arguments) {
        os::process::spawn_options options;
        set_program(options, std::move(arguments));
        options.out = options.err = os::process::stdio::pipe;
        auto started = os::process::process::spawn(options);
        expect(fatal(started.has_value()));
        std::string said;
        while (const auto part = started->read_error()) {
            if (part->empty()) break;
            said += *part;
        }
        const auto status = started->wait();
        return std::pair{status ? status->code : -1, said};
    };
    const auto [usage, how] = ran({"run"});
    expect(eq(usage, 2)) << how;
    expect(how.contains("`mvm run` needs `--kernel`"));
    const auto [missing, why] = ran({"run", "--kernel", "no-such-kernel"});
    expect(eq(missing, 1)) << why;
    expect(why.contains("`no-such-kernel`"));
}};

UTest Program__ALinuxIsRunByHand{"Program.ALinuxIsRunByHand", tag{"program"}, clause{"MVM-PROGRAM-LINUX"}, provider, a_linux, [] {
    const Scratch scratch;
    kept(scratch.at / "initrd", initramfs(first_program()));
    os::process::spawn_options options;
    set_program(options, {"run", "--kernel", std::getenv("MVM_E2E_KERNEL"), "--initrd", (scratch.at / "initrd").string(), "--memory",
                          "256M", "--provider", std::getenv("MVM_E2E_PROVIDER")});
    options.in = options.out = os::process::stdio::pipe;
    options.err = os::process::stdio::inherit;
    options.bound_lifetime = true;
    const auto since = std::chrono::steady_clock::now();
    auto started = os::process::process::spawn(options);
    expect(fatal(started.has_value()));
    std::string said;
    bool typed = false;
    double ready = 0;
    const auto until = since + std::chrono::seconds(30);
    while (std::chrono::steady_clock::now() < until) {
        const auto part = started->read_output_for(std::chrono::seconds(1));
        if (!part) break;
        if (!*part) continue;
        if ((*part)->empty()) break;
        said += **part;
        if (!typed && said.contains("first: ready")) {
            ready = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - since).count();
            expect(started->write("typed at it\n").has_value());
            typed = true;
        }
    }
    const auto status = started->wait_for(std::chrono::seconds(5));
    const auto last = said.substr(said.size() - std::min<std::size_t>(said.size(), 2000));
    expect(fatal(status && *status)) << last;
    expect(eq((*status)->code, 0)) << last;
    expect(said.contains("first: got typed at it")) << last;
    std::println("first program ready after {:.0f} ms", ready);
}};

UTest Program__ALinuxsFirstProgramIsTheLoader{"Program.ALinuxsFirstProgramIsTheLoader", tag{"program"}, clause{"MVM-FIRST-PROGRAM"},
                                               provider, a_linux, a_loader, an_image, [] {
    const Scratch scratch;
    for (const std::string_view name : {"first", "given", "work"}) std::filesystem::create_directory(scratch.at / name);
    std::filesystem::copy_file(std::getenv("MVM_E2E_IMAGE"), scratch.at / "first" / "image.oke");
    std::ofstream(scratch.at / "given" / "note") << "given to the machine\n";
    std::filesystem::create_directory(scratch.at / "given" / "many");
    for (int i = 0; i < kFiles; ++i) std::ofstream(scratch.at / "given" / "many" / std::to_string(i)) << std::string(4096, 'x');
    std::ofstream(scratch.at / "given" / "large", std::ios::binary) << std::string(kLarge, 'x');
    std::ofstream(scratch.at / "first" / "first") << "place given ro /data\n"
                                                    "place work rw /work\n"
                                                    "memory 16777216 /scratch\n"
                                                    "as 1000 1000\n"
                                                    "in /work\n"
                                                    "with GREETING=hello there\n"
                                                    "run /.first/image.oke\n"
                                                    "run --mtest-child\n"
                                                    "run first-guest\n";
    const auto loader = whole(std::getenv("MVM_E2E_OKRUN"));
    const std::array<luban::mvm::InitialFile, 1> files {luban::mvm::InitialFile{"init", loader, true}};
    const auto archive = luban::mvm::initial_archive(files);
    expect(fatal(archive.has_value()));
    auto initrd = kept(scratch.at / "initrd", *archive);
    auto kernel = os::file::open(std::getenv("MVM_E2E_KERNEL"));
    expect(fatal(kernel.has_value()));

    Router router{{"serve", "--provider", std::getenv("MVM_E2E_PROVIDER")}};
    router.welcome();
    router.open(7, "machine/console");
    router.open(8, "machine/control");
    std::array<kal_handle, 5> handles {kal_handle{kal::kind::file, kernel->handle()}, kal_handle{kal::kind::file, initrd.handle()},
                                       kal_handle{kal::kind::dir, directory(scratch.at / "first").h},
                                       kal_handle{kal::kind::dir, directory(scratch.at / "given").h},
                                       kal_handle{kal::kind::dir, directory(scratch.at / "work").h}};
    Fields asked {{"memory", "536870912"}, {"command-line", "console=hvc0 reboot=k panic=-1 quiet"}, {"initial-files", "1"},
                  {"owner", "1000:1000"}};
    asked.add("share", "first:ro").add("share", "given:ro").add("share", "work");
    const auto since = std::chrono::steady_clock::now();
    router.call(1, "machine/start", asked, handles);
    for (std::size_t i = 2; i < handles.size(); ++i) kal_close(handles[i]);
    const auto reply = router.await(Kind::reply, 1);
    expect(fatal(eq(reason_of(reply), std::string("reply"))));
    const auto until = [&](const std::string& said, std::string_view word) {
        while (!said.contains(word))
            if (const auto f = router.next(); !f) return false;
            else if (f->is(Kind::stream_data)) (f->channel == 7 ? router.console : router.control) += f->payload;
            else if (f->is(Kind::event)) return false;
        return true;
    };
    expect(fatal(until(router.control, "ready\n"))) << router.console;
    std::println("the first program's first line {} ms after the machine was asked for",
                 std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - since).count());
    router.send(Kind::stream_data, 8, "typed at it\n", {}, 1);
    const auto ended = router.await(Kind::event, 0);
    expect(fatal(ended.has_value())) << router.console;
    expect(eq(openbus::open_envelope(ended->payload)->fields.value("how"), std::string("powered off")));
    const auto status = router.program.wait();
    expect(fatal(status.has_value()));
    expect(eq(status->code, 0));

    const auto said = router.control;
    if (const auto at = said.find("speed: "); at != std::string::npos) std::println("{}", said.substr(at, said.find('\n', at) - at));
    expect(said.contains("; whole\n")) << said;
    for (const std::string_view line : {"typed typed at it", "cwd /work", "variable GREETING=hello there", "Uid:\t1000", "Gid:\t1000",
                                        "note given to the machine", "group 0::/first/openkal.program",
                                        "writes false true true false", "loopback there and back", "unit true",
                                        "root root / tmpfs", "done"})
        expect(said.contains(std::format("{}\n", line))) << line << "\nof:\n" << said << router.console;
    expect(eq(std::ranges::distance(std::views::split(std::string_view(said), std::string_view("\nvariable "))), 2z)) << said;
    expect(router.console.contains("first: exit 7")) << router.console;
    std::string made;
    std::getline(std::ifstream(scratch.at / "work" / "made"), made);
    expect(eq(made, std::string("from inside")));
}};

UTest Program__ALinuxIsPausedResumedAndTurnedOff{"Program.ALinuxIsPausedResumedAndTurnedOff", tag{"program"}, clause{"MVM-LINUX-PAUSE"},
                                                  provider, a_linux, [] {
    const Scratch scratch;
    auto initrd = kept(scratch.at / "initrd", initramfs(ticking_program()));
    auto kernel = os::file::open(std::getenv("MVM_E2E_KERNEL"));
    expect(fatal(kernel.has_value()));
    Router router{{"serve", "--provider", std::getenv("MVM_E2E_PROVIDER")}};
    router.welcome();
    router.open(7, "machine/console");
    std::array<kal_handle, 2> handles {kal_handle{kal::kind::file, kernel->handle()}, kal_handle{kal::kind::file, initrd.handle()}};
    router.call(1, "machine/start", Fields{{"memory", "268435456"}, {"command-line", "console=hvc0 reboot=k panic=-1 quiet"},
                                           {"initial-files", "1"}}, handles);
    expect(fatal(eq(reason_of(router.await(Kind::reply, 1)), std::string("reply"))));
    const auto ticks = [&] {
        std::size_t n = 0;
        for (auto at = router.console.find("tick"); at != std::string::npos; at = router.console.find("tick", at + 1)) ++n;
        return n;
    };
    // Reads until the console has said `tick` so often; false when the machine ended first.
    const auto ticked = [&](std::size_t n) {
        while (ticks() < n)
            if (const auto f = router.next(); !f || f->is(Kind::event)) return false;
            else if (f->is(Kind::stream_data)) router.console += f->payload;
        return true;
    };
    expect(fatal(ticked(3))) << router.console;
    router.call(2, "machine/pause");
    expect(eq(reason_of(router.await(Kind::reply, 2)), std::string("reply")));
    const auto at_pause = ticks();
    // A second in which a running machine says about a hundred; then a call that is answered at once, so that
    // whatever was said before the answer has arrived.
    std::this_thread::sleep_for(std::chrono::seconds(1));
    router.call(3, "machine/nothing");
    expect(reason_of(router.await(Kind::reply, 3)).starts_with("not-found"));
    expect(le(ticks() - at_pause, 2u)) << "said while paused";
    router.call(4, "machine/resume");
    expect(eq(reason_of(router.await(Kind::reply, 4)), std::string("reply")));
    expect(ticked(at_pause + 10)) << router.console;
    router.call(5, "machine/power-off");
    expect(eq(reason_of(router.await(Kind::reply, 5)), std::string("reply")));
    const auto ended = router.await(Kind::event, 0);
    expect(fatal(ended.has_value()));
    expect(eq(openbus::open_envelope(ended->payload)->fields.value("how"), std::string("stopped")));
    const auto status = router.program.wait();
    expect(fatal(status.has_value()));
    expect(eq(status->code, 5));
}};
