// A machine's screen, keyboard, pointer and sound, from one end to the other: in the guest openhal's checks are run over the
// providers that drive the monitors, the input devices and the sound card of a Linux (MVM_E2E_GUEST, a directory with ohal's
// `openhal-display` and `openhal-audio` as static programs), and here their person is a program at displays and sound in memory.
// What passes both ends has gone through all there is between: DRM and evdev, ALSA, the virtio devices, and `Screen` and `Speaker`.
// A program with windows is one there as well, by osal's image upon the monitor (`osal.oke` and its `letter.oke`, in the same directory).
import std;
import luban.mvm;
import luban.mvm.program.options;
import luban.mvm.program.parts;
import luban.mvm.program.screen;
import luban.mvm.program.speaker;
import mcpplibs.mtest;
import mcpplibs.os.channel;
import mcpplibs.os.process;
import openhal.audio.headless;
import openhal.client.displays;
import openhal.client.sound;
import openhal.conformance;
import openhal.conformance.audio;
import openhal.conformance.display;
import openhal.cpu;
import openhal.display.headless;
import openhal.link;
import openhal.machine;
import openhal.virtio;
import openkal.conn;
import openkal.fs;
import openkal.types;

using namespace mcpplibs::mtest;
using namespace std::chrono_literals;
namespace mvm = luban::mvm;
namespace os = mcpplibs::os;
namespace audio = openhal::audio;
namespace client = openhal::client;
namespace conformance = openhal::conformance;
namespace display = openhal::display;
namespace input = openhal::input;
namespace link = openhal::link;
namespace provider = openhal::provider;

namespace {

const capability processors{"processors", {.env = {{"MVM_E2E_PROVIDER", "*"}}}};
const capability a_linux{"linux-kernel", {.env = {{"MVM_E2E_KERNEL", "*"}}}};
const capability a_loader{"okrun", {.env = {{"MVM_E2E_OKRUN", "*"}}}};
const capability an_image{"ok-image", {.env = {{"MVM_E2E_IMAGE", "*"}}}};
const capability a_guest{"providers-of-a-machine", {.env = {{"MVM_E2E_GUEST", "*"}}}};

constexpr std::uint32_t kWindow = display::kAskedFor + 1;    // the one display `Screen` asks for

// ── in the guest ────────────────────────────────────────────────────

// Its input and output are the control port: what a person is to do goes out as a line, and one line answers it.
std::string person(std::string_view does) {
    std::cout << does << '\n' << std::flush;
    std::string said;
    std::getline(std::cin, said);
    return said;
}
void says(const conformance::Report& report) {
    for (const auto& line : report.failed) std::cout << "failed " << line << '\n';
    std::cout << "held " << report.held << '\n' << std::flush;
}

struct Monitor {
    std::shared_ptr<client::Displays>          user;
    std::vector<std::shared_ptr<link::Shared>> made;
    bool                                       first { true };

    static std::expected<Monitor, std::string> open() {
        const std::array words{std::string{"--monitors"}};
        return link::reach("OPENHAL_DISPLAY", "openhal-display", words, "/.first/openhal-display")
            .and_then([](link::Provider p) { return client::Displays::at(std::move(p)); })
            .transform([](auto user) { return Monitor{std::move(user), {}, true}; });
    }
    std::span<std::byte> memory(std::uint64_t bytes) {
        auto shared = link::Shared::make(bytes);
        return shared ? made.emplace_back(*std::move(shared))->bytes() : std::span<std::byte>{};
    }
    void send(const display::Message& m) { user->say(m, provider::handles_of(m) ? std::span(&made.back()->file(), 1) : std::span<const link::Held>{}); }
    std::optional<display::Message> receive() {
        if (std::exchange(first, false)) return user->hello();
        return user->wait(10s);
    }
    std::optional<conformance::Sight> sees(std::uint32_t) {
        // The size, then runs of one colour.
        std::istringstream in{person("see")};
        conformance::Sight s;
        in >> s.width >> s.height;
        for (std::uint32_t colour = 0, count = 0; in >> std::hex >> colour >> std::dec >> count;) s.pixels.insert(s.pixels.end(), count, colour);
        s.pixels.resize(std::size_t{s.width} * s.height);
        return s;
    }
    bool types(std::uint32_t, std::vector<input::Event> events) {
        std::string line = "type";
        for (const auto& e : events) line += std::format(" {}", e.packed());
        return person(line) == "done";
    }
    bool points(std::uint32_t, std::uint32_t x, std::uint32_t y) { return person(std::format("point {} {}", x, y)) == "done"; }
    bool resizes(std::uint32_t, std::uint32_t w, std::uint32_t h) { return person(std::format("resize {} {}", w, h)) == "done"; }
    bool closes(std::uint32_t) { return false; }    // nobody closes a monitor
};
static_assert(conformance::DisplayHarness<Monitor>);

child monitor_guest{"monitor-guest", [](std::vector<std::string>) {
    if (auto monitor = Monitor::open()) says(conformance::check_display(*monitor));
    else std::cout << "failed " << monitor.error() << '\n';
    // A monitor whose person makes it larger has other modes, and says so.
    if (auto monitor = Monitor::open()) {
        const auto mode = [&](auto is) {
            while (const auto m = monitor->user->wait(10s))
                if (const auto* d = std::get_if<display::Display>(&*m); d && !d->modes.empty() && is(display::Mode::of(d->modes[0]))) return true;
            return false;
        };
        mode([](auto) { return true; });
        monitor->resizes(0, 1024, 700);
        std::cout << (mode([](const display::Mode& m) { return m.width == 1024 && m.height == 700; }) ? "larger\n" : "failed it is as large as it was\n");
    }
    std::cout << "end\n" << std::flush;
    return 0;
}};

// Starts `letter`, whose windows are had at a name, and gives whoever comes there an `osal` upon the monitor: what luban does for a
// program of a machine. What letter says is said here, until the person has seen enough.
std::string windows_shown() {
    const std::string_view at = "/surfaces";
    std::filesystem::create_directories(at);
    const auto root = kal::fs::locate(at.data(), at.size());
    kal_dir      directory{};
    kal_listener listener{};
    if (kal_fs_open_dir(root.base, at.data() + root.rest, at.size() - root.rest, &directory) != kal_ok) return "no directory";
    const auto place = kal::conn::at(directory, "s", 1);
    if (kal_conn_listen(kal::conn::messages_with_handles.bits, &place, &listener) != kal_ok) return "nobody can listen there";
    const auto starts = [](std::string_view image, std::vector<std::string> words, std::vector<std::pair<std::string, std::string>> with, os::channel::endpoint* input) {
        os::process::spawn_options options;
        options.program        = std::format("/.first/{}", image);
        options.args           = std::move(words);
        for (auto& [name, value] : with) options.env.emplace_back(std::move(name), std::move(value));
        options.input_channel  = input;
        options.out            = options.err = os::process::stdio::inherit;
        options.bound_lifetime = true;
        return os::process::process::spawn(options);
    };
    auto letter = starts("letter.oke", {}, {{"OPENSAL", "local:/surfaces/s"}}, nullptr);
    if (!letter) return "letter cannot be started: " + letter.error().message();
    kal_conn one{};
    if (kal_conn_accept(listener, &one) != kal_ok) return "letter asks for no windows";
    auto given = os::channel::endpoint::adopt(one.h);
    auto osal  = starts("osal.oke", {"--monitors"}, {{"OPENHAL_DISPLAY", "/.first/openhal-display"}}, &given);
    given.close();
    if (!osal) return "osal cannot be started: " + osal.error().message();
    std::string enough;
    std::getline(std::cin, enough);
    return {};
}
child windows_guest{"windows-guest", [](std::vector<std::string>) -> int {
    std::jthread{[] {
        std::this_thread::sleep_for(60s);
        std::cout << "failed nobody had seen enough after a minute\nend\n" << std::flush;
        std::_Exit(1);
    }}.detach();
    if (const auto wrong = windows_shown(); !wrong.empty()) std::cout << "failed " << wrong << '\n';
    std::cout << "end\n" << std::flush;
    std::_Exit(0);
}};

struct Card {
    link::Provider                             with;
    link::Inbox                                inbox;
    std::vector<std::shared_ptr<link::Shared>> made;

    explicit Card(link::Provider p) : with{std::move(p)}, inbox{with.end} {}
    std::span<std::byte> memory(std::uint64_t bytes) {
        auto shared = link::Shared::make(bytes);
        return shared ? made.emplace_back(*std::move(shared))->bytes() : std::span<std::byte>{};
    }
    void send(const audio::Message& m) { with.end->send(audio::encode(m), provider::handles_of(m) ? std::span(&made.back()->file(), 1) : std::span<const link::Held>{}); }
    std::optional<audio::Message> receive() {
        const auto received = inbox.wait(10s);
        if (!received) return std::nullopt;
        auto m = audio::decode(received->bytes);
        return m ? std::optional(*std::move(m)) : std::nullopt;
    }
};
static_assert(conformance::AudioHarness<Card>);

constexpr double kHeard = 440, kSaid = 1000;    // hertz: what the guest plays, and what is recorded here

std::vector<std::int16_t> tone(double hertz, std::uint64_t from, std::size_t frames, double loud) {
    std::vector<std::int16_t> out(frames * 2);
    for (std::size_t i = 0; i < frames; ++i) out[2 * i] = out[2 * i + 1] = static_cast<std::int16_t>(std::lround(loud * 32767 * std::sin(2 * std::numbers::pi * hertz * double(from + i) / 48000)));
    return out;
}
std::vector<std::byte> bytes_of(const std::vector<std::int16_t>& frames) {
    const auto b = std::as_bytes(std::span(frames));
    return {b.begin(), b.end()};
}
// How loud a tone is on the left of `sound`, in parts of the most there can be, over its loudest tenth of a second.
double heard(std::span<const std::byte> sound, double hertz) {
    constexpr std::size_t kPart = 4800;
    double most = 0;
    for (std::size_t at = 0; at + kPart * 4 <= sound.size(); at += kPart * 4) {
        double s = 0, c = 0;
        for (std::size_t i = 0; i < kPart; ++i) {
            std::int16_t v;
            std::memcpy(&v, &sound[at + i * 4], 2);
            const double a = 2 * std::numbers::pi * hertz * double(i) / 48000;
            s += v * std::sin(a), c += v * std::cos(a);
        }
        most = std::max(most, 2 * std::hypot(s, c) / double(kPart) / 32767);
    }
    return most;
}

child sound_guest{"sound-guest", [](std::vector<std::string>) {
    if (!std::filesystem::exists("/dev/snd/controlC0")) std::cout << "no driver\n";
    const auto reached = [] { return link::reach("OPENHAL_AUDIO", "openhal-audio", {}, "/.first/openhal-audio"); };
    if (auto with = reached()) {
        Card card{*std::move(with)};
        says(conformance::check_audio(card));
    } else std::cout << "failed " << with.error() << '\n';
    auto sound = reached().and_then([](link::Provider p) { return client::Sound::at(std::move(p)); });
    if (sound) {
        for (int i = 0; i < 100 && (*sound)->endpoints().size() < 2; ++i) std::this_thread::sleep_for(20ms);
        for (const auto& e : (*sound)->endpoints()) std::cout << (e.device.kind == openhal::Kind::AudioInput ? "in " : "out ") << e.is.rate << ' ' << e.is.channels << '\n';
        auto out = (*sound)->stream({.frames = 8192});
        auto in  = (*sound)->stream({.direction = audio::Direction::input, .frames = 8192});
        if (out && in) {
            (*in)->start(), (*out)->start();
            std::uint64_t at = 0;
            while (at < 48000 && (*out)->wait(960, 5s)) at += (*out)->put(bytes_of(tone(kHeard, at, 960, .3)));
            std::cout << (at == 48000 && (*out)->drained(5s) ? "played\n" : std::format("failed {} frames were taken: {}\n", at, (*out)->closed().value_or("and no more")));
            std::vector<std::byte> taken(4800 * 4);
            double loud = 0;
            for (int i = 0; i < 10 && (*in)->wait(4800, 5s); ++i) (*in)->take(taken), loud = std::max(loud, heard(taken, kSaid));
            if (const auto why = (*in)->closed()) std::cout << "failed " << *why << '\n';
            std::cout << std::format("recorded {:.2f}\n", loud);
        }
    } else std::cout << "failed " << sound.error() << '\n';
    std::cout << "end\n" << std::flush;
    return 0;
}};

// ── here ────────────────────────────────────────────────────────────

struct Directory {
    std::filesystem::path at = [] {
        std::random_device random;
        auto made = std::filesystem::temp_directory_path() / std::format("mvm-screen-{:08x}{:08x}", random(), random());
        std::filesystem::create_directories(made);
        return made;
    }();
    ~Directory() { std::error_code ignored; std::filesystem::remove_all(at, ignored); }
};

// A provider of this program's own, on a thread.
template <class Backend, class Serve>
link::Provider beside(Backend& backend, std::jthread& on, Serve serve) {
    auto ends = link::End::pair();
    expect(fatal(ends.has_value()));
    on = std::jthread{[&backend, serve, end = std::move(ends->second)] { serve(end, backend); }};
    return {std::move(ends->first), nullptr};
}

// A Linux whose first program is `child` of this test's image; it has a screen and sound where they are given, and `answers`
// each line it says, until it is off. All it said.
std::string ran(std::string_view child, mvm::program::Screen* screen, mvm::program::Speaker* speaker, std::function<std::string(std::string_view)> answers) {
    const Directory scratch;
    const auto first = scratch.at / "first";
    std::filesystem::create_directory(first);
    std::filesystem::copy_file(std::getenv("MVM_E2E_IMAGE"), first / "image.oke");
    for (const auto* one : {"openhal-display", "openhal-audio", "osal.oke", "letter.oke"}) std::filesystem::copy_file(std::filesystem::path{std::getenv("MVM_E2E_GUEST")} / one, first / one);
    std::ofstream(first / "first") << "run /.first/image.oke\nrun --mtest-child\nrun " << child << '\n';
    const auto loader = mvm::program::contents(std::getenv("MVM_E2E_OKRUN"));
    const auto kernel = mvm::program::contents(std::getenv("MVM_E2E_KERNEL"));
    expect(fatal(loader && kernel));
    const std::array<mvm::InitialFile, 1> files{mvm::InitialFile{"init", *loader, true}};
    const auto archive = mvm::initial_archive(files);
    const auto shared  = mvm::program::open_directory(first.string());
    auto contexts = mvm::Contexts::start();
    expect(fatal(archive && shared && contexts));

    std::string console, line, all;
    std::optional<mvm::Machine> machine;
    openhal::virtio::Console says{[&](std::span<const std::byte> b) { console.append(reinterpret_cast<const char*>(b.data()), b.size()); }};
    // What it says is answered on a thread of its own: a person takes their time, and the machine goes on.
    std::mutex mutex;
    std::condition_variable_any come;
    std::deque<std::string> lines;
    openhal::virtio::Control port{"org.openhal.control", [&](std::span<const std::byte> b) {
        const std::lock_guard held{mutex};
        for (const auto byte : b)
            if (byte == std::byte{'\n'}) lines.push_back(std::exchange(line, {}));
            else line += static_cast<char>(byte);
        come.notify_all();
    }};
    mvm::program::Fed answered{port, [&](std::span<const std::byte> b) { return port.input(b); }};
    std::jthread listens;
    const auto random = mvm::program::random_source();
    const auto share  = mvm::program::shared_directory({.tag = "first", .write = false}, {}, *shared, contexts->runner());

    mvm::MachineSpec spec{.processors = 2, .memory_bytes = 512ull << 20, .devices = {"console", "random", "control"}};
    std::vector<openhal::machine::Device*> devices{share.get(), &says, random.get(), &answered};
    if (screen) spec.devices.insert(spec.devices.end(), screen->kDevices.begin(), screen->kDevices.end()), screen->put(devices);
    if (speaker) spec.devices.emplace_back(speaker->kDevice), speaker->put(devices);
    spec.kernel.boot          = mvm::recognize(*kernel).value_or(mvm::Boot::linux_x86_64);
    spec.kernel.command_line  = "console=hvc0 reboot=k panic=-1 quiet";
    spec.kernel.initial_files = true;
    spec.shares               = {{.tag = "first"}};
    auto with = mvm::program::start_processors(std::getenv("MVM_E2E_PROVIDER"));
    expect(fatal(with.has_value())) << with.error_or("");
    auto started = mvm::Machine::start(spec, {*kernel, *archive}, {.processors = with->connection, .devices = std::move(devices), .serial = {}});
    expect(fatal(started.has_value())) << (started ? "" : started.error().front());
    machine.emplace(std::move(*started));
    listens = std::jthread{[&](std::stop_token over) {
        for (;;) {
            std::string said;
            {
                std::unique_lock held{mutex};
                if (!come.wait(held, over, [&] { return !lines.empty(); })) return;
                said = std::move(lines.front());
                lines.pop_front();
                all += said + '\n';
            }
            auto answer = answers(said);
            if (answer.empty()) continue;
            const auto b = std::as_bytes(std::span(answer));
            machine->post([&answered, typed = std::vector<std::byte>(b.begin(), b.end())] { answered.give(typed); });
        }
    }};
    const auto ended = machine->wait();
    listens.request_stop(), listens.join();
    expect(ended.how == openhal::cpu::End::power_off) << ended.reason << console;
    machine.reset();
    contexts->leave();
    const std::lock_guard held{mutex};
    for (const auto& rest : lines) all += rest + '\n';
    expect(all.contains("end\n")) << all << console;
    return all;
}

void none_failed(std::string_view said, int least) {
    int held = 0;
    for (const auto part : said | std::views::split('\n')) {
        const std::string_view line{part.begin(), part.end()};
        expect(!line.starts_with("failed")) << line;
        if (line.starts_with("held ")) held = std::atoi(line.data() + 5);
    }
    expect(held >= least) << held;
    std::println("      openhal's checks held {} times in the machine", held);
}

}  // namespace

UTest Screen__AMachinesMonitorIsADisplayOfOpenhals{"Screen.AMachinesMonitorIsADisplayOfOpenhals", tag{"screen"}, clause{"MVM-LINUX-SCREEN"}, processors, a_linux, a_loader, an_image, a_guest, [] {
    display::Headless sat{{.lends = true, .paced = false}};
    std::jthread      on;
    auto screen = mvm::program::Screen::on(beside(sat, on, [](auto end, auto& b) { display::serve(end, b); }), {.width = 800, .height = 600});
    expect(fatal(screen.has_value())) << screen.error_or("");
    const auto said = ran("monitor-guest", screen->get(), nullptr, [&](std::string_view line) -> std::string {
        std::istringstream in{std::string(line)};
        std::string does;
        in >> does;
        if (does == "see") {
            // What was drawn there is here a little later: when nothing has come for a while it has all come.
            auto seen = sat.sees(kWindow);
            for (std::uint64_t frames = 0; seen && frames != seen->frames; seen = sat.sees(kWindow)) frames = seen->frames, std::this_thread::sleep_for(60ms);
            if (!seen) return "0 0\n";
            std::string out = std::format("{} {}", seen->width, seen->height);
            for (std::size_t i = 0, run = 0; i < seen->pixels.size(); i += run) {
                for (run = 1; i + run < seen->pixels.size() && seen->pixels[i + run] == seen->pixels[i];) ++run;
                out += std::format(" {:x} {}", seen->pixels[i], run);
            }
            return out + '\n';
        }
        if (does == "type") {
            std::vector<input::Event> events;
            for (std::uint64_t packed = 0; in >> packed;) events.push_back(input::Event::of(packed));
            return sat.types(kWindow, std::move(events)), "done\n";
        }
        std::uint32_t x = 0, y = 0;
        in >> x >> y;
        if (does == "point") return sat.points(kWindow, x, y), "done\n";
        if (does == "resize") return sat.resizes(kWindow, x, y), "done\n";
        return {};
    });
    none_failed(said, 14);
    expect(said.contains("larger\n"));
    screen->reset();
}};

// The person here writes in a window there, opens a menu with the other button, and a second window from it.
UTest Screen__AProgramInAMachineHasWindows{"Screen.AProgramInAMachineHasWindows", tag{"screen"}, clause{"MVM-LINUX-SCREEN"}, processors, a_linux, a_loader, an_image, a_guest, [] {
    display::Headless sat{{.lends = true, .paced = false}};
    std::jthread      on;
    auto screen = mvm::program::Screen::on(beside(sat, on, [](auto end, auto& b) { display::serve(end, b); }), {.width = 800, .height = 600});
    expect(fatal(screen.has_value())) << screen.error_or("");
    constexpr std::uint32_t kPaper = 0xfdf6e3;
    const auto colour = [&](std::uint32_t x, std::uint32_t y) {
        const auto seen = sat.sees(kWindow);
        return seen && x < seen->width && y < seen->height ? seen->pixels[std::size_t{y} * seen->width + x] & 0xffffff : 0;
    };
    const auto strikes = [&](std::uint16_t code) { sat.types(kWindow, {{input::ev::key, code, 1}}), sat.types(kWindow, {{input::ev::key, code, 0}}); };
    const auto presses = [&](std::uint16_t which, std::uint32_t x, std::uint32_t y) {
        sat.points(kWindow, x * input::kAxisMost / 799, y * input::kAxisMost / 599);
        sat.presses(kWindow, {{input::ev::key, which, 1}}), sat.presses(kWindow, {{input::ev::key, which, 0}});
    };
    // It types once the window is there; after that each thing it does follows what the program says of the one before.
    std::jthread person{[&](std::stop_token over) {
        while (!over.stop_requested() && colour(400, 300) != kPaper) std::this_thread::sleep_for(20ms);
        if (!over.stop_requested()) std::this_thread::sleep_for(200ms), strikes(35);
    }};
    const auto said = ran("windows-guest", screen->get(), nullptr, [&](std::string_view line) -> std::string {
        if (line == "typed h") strikes(23);
        if (line == "typed i") presses(input::ev::right, 300, 200);
        if (line == "a menu") presses(input::ev::left, 320, 212);
        return line == "another window" ? "enough\n" : "";
    });
    person.request_stop(), person.join();
    none_failed(said, 0);
    expect(said.contains("typed h\ntyped i\na menu\nanother window\n")) << said;
    screen->reset();
}};

UTest Screen__AMachinesSoundIsHeardAndRecorded{"Screen.AMachinesSoundIsHeardAndRecorded", tag{"screen"}, clause{"MVM-LINUX-SOUND"}, processors, a_linux, a_loader, an_image, a_guest, [] {
    std::uint64_t given = 0;
    audio::Headless ears{{.records_what = [&](std::span<std::byte> into, const audio::Format& format) {
        const auto frames = into.size() / format.frame_bytes();
        std::ranges::copy(bytes_of(tone(kSaid, given, frames, .5)), into.begin());
        given += frames;
    }}};
    std::jthread on;
    auto speaker = mvm::program::Speaker::on(beside(ears, on, [](auto end, auto& b) { audio::serve(end, b); }));
    expect(fatal(speaker.has_value())) << speaker.error_or("");
    const auto said = ran("sound-guest", nullptr, speaker->get(), [](std::string_view) { return std::string(); });
    // A kernel that has no driver for it (linux-kernel-virt before 6.12.112-r4) leaves the provider nothing, and it says so.
    const auto* const driver = std::getenv("MVM_E2E_SOUND");
    expect(eq(said.contains("no driver\n"), !driver || std::string_view{driver} != "1")) << said;
    if (said.contains("no driver\n")) {
        expect(said.contains("failed this system has neither a sound server nor a sound device\n")) << said;
        return speaker->reset();
    }
    none_failed(said, 20);
    expect(said.contains("out 48000 2\n") && said.contains("in 48000 2\n") && said.contains("played\n")) << said;
    // What it played was heard, as loud as it was played; what was said here it recorded.
    expect(std::abs(heard(ears.played().first, kHeard) - .3) < .02) << heard(ears.played().first, kHeard);
    const auto at = said.find("recorded ");
    expect(fatal(at != said.npos)) << said;
    expect(std::abs(std::stod(said.substr(at + 9)) - .5) < .03) << said.substr(at, 20);
    speaker->reset();
}};
