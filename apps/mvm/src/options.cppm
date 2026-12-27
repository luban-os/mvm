// luban.mvm.program.options: what `mvm` is asked on its command line.
export module luban.mvm.program.options;

import std;

export namespace luban::mvm::program {

struct SharedDirectory {
    std::string tag, path;
    bool        write { true };
    bool        steady { false };    // it does not change while the machine runs, and is only read
    bool        several { false };   // its top holds directories that are given and taken back while the machine runs
};

// Takes `:ro`, `:steady` or `:several` off the end of `text`, into `share`.
void take_mode(std::string_view& text, SharedDirectory& share);

// Whom the files of the shared directories are said to belong to inside the machine.
struct Owner {
    std::uint32_t user { 0 };
    std::uint32_t group { 0 };
};

// What a machine started by hand may reach over its network: by the name or address the guest went by, with
// its port where one was said. This computer's loopback only by the ports said for it.
struct Reach {
    struct Host {
        std::string   name;
        std::uint16_t port { 0 };    // 0: any
    };
    bool                       any { false };
    std::vector<Host>          hosts;
    std::vector<std::uint16_t> loopback;

    bool network() const { return any || !hosts.empty() || !loopback.empty(); }
};

// Adds what one `--net` says: `any`, `loopback:<port>` or `<host>[:<port>]`. False for what is none of them.
bool take_net(std::string_view text, Reach& reach);

// One disk of a machine: the file it lies in and the way it does (openhal.disk.formats), and where `changes` names one, that
// one keeps what is written while `path` is only read.
struct DiskAsked {
    std::string path;
    std::string changes;
    std::string format{"raw"};
    bool        write{true};
};
// `<file>[:qcow2][:ro|:keep=<file>]`; nothing for what is not that.
std::optional<DiskAsked> disk_of(std::string_view text);

struct Run {
    std::string                  kernel, initial_files;
    std::optional<std::string>   command_line;
    std::string                  provider;    // the processors' provider program; found when empty
    std::optional<std::string>   card;        // a graphics card, by this provider; by the one found when empty
    std::optional<std::string>   display;     // a screen, keyboard, pointer and touch screen; likewise
    std::optional<std::string>   sound;       // a sound card; likewise
    bool                         microphone { false };    // what is recorded here reaches it
    std::vector<SharedDirectory> shares;
    std::uint32_t                processors { 1 };
    std::uint64_t                memory_bytes { 512ull << 20 };
    Owner                        owner;
    Reach                        net;    // no network card where it names nothing
    std::vector<DiskAsked>       disks;    // in the guest's order
    std::chrono::seconds         ahead {};    // of this computer's time its clock is
};

struct Serve {
    std::string provider;    // the one started when a machine is given no connection to one
    std::string card;        // the graphics cards' provider of a machine that has one; found when empty
};

struct Help {};

using Command = std::variant<Help, Run, Serve>;

// The command line after the program's name. The error says what was not understood.
std::expected<Command, std::string> parse(std::span<const std::string> arguments);

// `<uid>:<gid>`.
std::optional<Owner> owner_of(std::string_view text);

// How far a clock is apart from this computer's: `+` or `-`, a number, and s, m, h or d; up to forty years, within which every clock
// a machine has can say the date.
inline constexpr std::chrono::seconds kFarthest = std::chrono::days{14'600};
std::optional<std::chrono::seconds> apart_of(std::string_view text);
// What such a clock says: seconds since 1970, UTC.
std::function<std::int64_t()> clock_ahead(std::chrono::seconds by);

// A size: a number of bytes, or one with K, M or G (of 1024).
std::optional<std::uint64_t> size_of(std::string_view text);

inline constexpr std::string_view kUsage =
    "mvm run --kernel <file> [--initrd <file>] [--append <text>] [--processors <n>] [--memory <size>]\n"
    "        [--share <name>=<directory>[:ro|:steady]] [--owner <uid>:<gid>] [--provider <program>]\n"
    "        [--net <host>[:<port>]|any|loopback:<port>] [--disk <file>[:qcow2][:ro|:keep=<file>]]\n"
    "        [--card <program>|here] [--display <program>|here] [--sound <program>|here] [--microphone]\n"
    "        [--clock <+|-><n><s|m|h|d>]\n"
    "mvm serve [--provider <program>] [--card <program>]    a machine told what to do over openbus on standard input\n";

}  // namespace luban::mvm::program

module :private;

namespace luban::mvm::program {

namespace {

template <class Number>
std::optional<Number> number(std::string_view text) {
    Number value {};
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (error != std::errc{} || end != text.data() + text.size()) return std::nullopt;
    return value;
}

// <name>=<directory>[:ro|:steady]; the directory may hold what it likes (a drive's colon, say).
std::optional<SharedDirectory> shared(std::string_view text) {
    SharedDirectory share;
    take_mode(text, share);
    const auto equals = text.find('=');
    if (equals == std::string_view::npos || equals == 0 || equals + 1 == text.size() || share.several) return std::nullopt;
    share.tag = text.substr(0, equals);
    share.path = text.substr(equals + 1);
    return share;
}

}  // namespace

void take_mode(std::string_view& text, SharedDirectory& share) {
    for (const std::string_view mode : {":ro", ":steady", ":several"}) {
        if (!text.ends_with(mode)) continue;
        text.remove_suffix(mode.size());
        share.write = mode == ":several";
        share.steady = mode == ":steady";
        share.several = mode == ":several";
        return;
    }
}

bool take_net(std::string_view text, Reach& reach) {
    if (text == "any") return reach.any = true;
    if (text.starts_with("any:")) return false;    // `any` is of every port
    std::uint16_t port = 0;
    if (const auto colon = text.find(':'); colon != std::string_view::npos) {
        const auto said = number<std::uint16_t>(text.substr(colon + 1));
        if (!said || *said == 0) return false;
        port = *said;
        text = text.substr(0, colon);
    }
    if (text == "loopback") {
        if (port) reach.loopback.push_back(port);
        return port != 0;
    }
    const auto allowed = [](char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_' || c == '.'; };
    if (text.empty() || !std::ranges::all_of(text, allowed)) return false;
    std::string name(text);
    for (char& c : name) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    reach.hosts.push_back({std::move(name), port});
    return true;
}

std::optional<DiskAsked> disk_of(std::string_view text) {
    DiskAsked disk;
    if (const auto at = text.rfind(":keep="); at != std::string_view::npos) {
        disk.changes = text.substr(at + 6);
        text = text.substr(0, at);
        if (disk.changes.empty()) return std::nullopt;
    } else if (text.ends_with(":ro")) {
        text.remove_suffix(3);
        disk.write = false;
    }
    if (constexpr std::string_view kQcow2 = ":qcow2"; text.ends_with(kQcow2)) {
        text.remove_suffix(kQcow2.size());
        disk.format = kQcow2.substr(1);
    }
    if (text.empty()) return std::nullopt;
    disk.path = text;
    return disk;
}

std::optional<Owner> owner_of(std::string_view text) {
    const auto colon = text.find(':');
    if (colon == std::string_view::npos) return std::nullopt;
    const auto user = number<std::uint32_t>(text.substr(0, colon));
    const auto group = number<std::uint32_t>(text.substr(colon + 1));
    if (!user || !group) return std::nullopt;
    return Owner{*user, *group};
}

std::optional<std::uint64_t> size_of(std::string_view text) {
    int shift = 0;
    if (!text.empty()) {
        if (text.back() == 'K') shift = 10;
        else if (text.back() == 'M') shift = 20;
        else if (text.back() == 'G') shift = 30;
    }
    if (shift) text.remove_suffix(1);
    const auto value = number<std::uint64_t>(text);
    if (!value || *value > (~0ull >> shift)) return std::nullopt;
    return *value << shift;
}

std::optional<std::chrono::seconds> apart_of(std::string_view text) {
    using namespace std::chrono;
    if (text.size() < 3 || (text.front() != '+' && text.front() != '-')) return std::nullopt;
    constexpr std::pair<char, seconds> kUnits[] = {{'s', seconds{1}}, {'m', minutes{1}}, {'h', hours{1}}, {'d', days{1}}};
    const auto unit = std::ranges::find(kUnits, text.back(), &std::pair<char, seconds>::first);
    const auto n    = number<std::uint32_t>(text.substr(1, text.size() - 2));
    if (unit == std::end(kUnits) || !n || *n > kFarthest / unit->second) return std::nullopt;
    return text.front() == '-' ? -unit->second * *n : unit->second * *n;
}

std::function<std::int64_t()> clock_ahead(std::chrono::seconds by) {
    return [by] { return std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now() + by).time_since_epoch().count(); };
}

std::expected<Command, std::string> parse(std::span<const std::string> arguments) {
    if (arguments.empty() || arguments[0] == "help" || arguments[0] == "--help") return Help{};
    const std::string& verb = arguments[0];
    if (verb != "run" && verb != "serve") return std::unexpected(std::format("`{}` is not something mvm does", verb));
    Run run;
    for (std::size_t i = 1; i < arguments.size(); ++i) {
        const std::string& option = arguments[i];
        const bool known = option == "--provider" || option == "--card"
                           || (verb == "run" && (option == "--kernel" || option == "--initrd" || option == "--append"
                                                 || option == "--share" || option == "--owner" || option == "--processors"
                                                 || option == "--memory" || option == "--net" || option == "--disk"
                                                 || option == "--display" || option == "--sound" || option == "--microphone"
                                                 || option == "--clock"));
        if (!known) return std::unexpected(std::format("`mvm {}` has no `{}`", verb, option));
        if (option == "--microphone") {
            run.microphone = true;
            continue;
        }
        if (++i == arguments.size()) return std::unexpected(std::format("`{}` needs a value", option));
        const std::string& value = arguments[i];
        const auto wrong = [&](std::string_view what) { return std::unexpected(std::format("`{}` is not {}", value, what)); };
        if (option == "--provider") run.provider = value;
        else if (option == "--card") run.card = value == "here" ? "" : value;
        else if (option == "--display") run.display = value == "here" ? "" : value;
        else if (option == "--sound") run.sound = value == "here" ? "" : value;
        else if (option == "--kernel") run.kernel = value;
        else if (option == "--initrd") run.initial_files = value;
        else if (option == "--append") run.command_line = value;
        else if (option == "--net") {
            if (!take_net(value, run.net)) return wrong("`any`, `loopback:<port>` or <host>[:<port>]");
        }
        else if (option == "--disk") {
            const auto disk = disk_of(value);
            if (!disk) return wrong("<file>[:qcow2][:ro|:keep=<file>]");
            run.disks.push_back(*disk);
        }
        else if (option == "--owner") {
            const auto owner = owner_of(value);
            if (!owner) return wrong("<uid>:<gid>");
            run.owner = *owner;
        }
        else if (option == "--processors") {
            const auto n = number<std::uint32_t>(value);
            if (!n) return wrong("a number of processors");
            run.processors = *n;
        } else if (option == "--memory") {
            const auto n = size_of(value);
            if (!n) return wrong("a size");
            run.memory_bytes = *n;
        } else if (option == "--clock") {
            const auto ahead = apart_of(value);
            if (!ahead) return wrong("how far a clock is apart: +40d, -90m");
            run.ahead = *ahead;
        } else {
            const auto share = shared(value);
            if (!share) return wrong("<name>=<directory>[:ro|:steady]");
            run.shares.push_back(*share);
        }
    }
    if (verb == "serve") return Serve{run.provider, run.card.value_or("")};
    if (run.kernel.empty()) return std::unexpected("`mvm run` needs `--kernel`");
    if (run.microphone && !run.sound) return std::unexpected("`--microphone` is of a machine's sound card: `--sound` gives it one");
    return run;
}

}  // namespace luban::mvm::program
