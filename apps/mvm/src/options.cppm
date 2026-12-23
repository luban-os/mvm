// luban.mvm.program.options: what `mvm` is asked on its command line.
export module luban.mvm.program.options;

import std;

export namespace luban::mvm::program {

struct SharedDirectory {
    std::string path, tag;
    bool        write { true };
};

struct Run {
    std::string                  kernel, initial_files;
    std::optional<std::string>   command_line;
    std::string                  provider;    // the processors' provider program; found when empty
    std::vector<SharedDirectory> shares;
    std::uint32_t                processors { 1 };
    std::uint64_t                memory_bytes { 512ull << 20 };
};

struct Serve {
    std::string provider;    // the one started when a machine is given no connection to one
};

struct Help {};

using Command = std::variant<Help, Run, Serve>;

// The command line after the program's name. The error says what was not understood.
std::expected<Command, std::string> parse(std::span<const std::string> arguments);

// A size: a number of bytes, or one with K, M or G (of 1024).
std::optional<std::uint64_t> size_of(std::string_view text);

inline constexpr std::string_view kUsage =
    "mvm run --kernel <file> [--initrd <file>] [--append <text>] [--processors <n>] [--memory <size>]\n"
    "        [--share <directory>:<tag>[:ro]] [--provider <program>]\n"
    "mvm serve [--provider <program>]    a machine told what to do over openbus on standard input\n";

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

// <directory>:<tag>[:ro]; the directory may hold colons of its own (a drive's, say).
std::optional<SharedDirectory> shared(std::string_view text) {
    SharedDirectory share;
    if (text.ends_with(":ro")) {
        share.write = false;
        text.remove_suffix(3);
    }
    const auto colon = text.rfind(':');
    if (colon == std::string_view::npos || colon == 0 || colon + 1 == text.size()) return std::nullopt;
    share.path = text.substr(0, colon);
    share.tag = text.substr(colon + 1);
    return share;
}

}  // namespace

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

std::expected<Command, std::string> parse(std::span<const std::string> arguments) {
    if (arguments.empty() || arguments[0] == "help" || arguments[0] == "--help") return Help{};
    const std::string& verb = arguments[0];
    if (verb != "run" && verb != "serve") return std::unexpected(std::format("`{}` is not something mvm does", verb));
    Run run;
    for (std::size_t i = 1; i < arguments.size(); ++i) {
        const std::string& option = arguments[i];
        const bool known = option == "--provider"
                           || (verb == "run" && (option == "--kernel" || option == "--initrd" || option == "--append"
                                                 || option == "--share" || option == "--processors" || option == "--memory"));
        if (!known) return std::unexpected(std::format("`mvm {}` has no `{}`", verb, option));
        if (++i == arguments.size()) return std::unexpected(std::format("`{}` needs a value", option));
        const std::string& value = arguments[i];
        const auto wrong = [&](std::string_view what) { return std::unexpected(std::format("`{}` is not {}", value, what)); };
        if (option == "--provider") run.provider = value;
        else if (option == "--kernel") run.kernel = value;
        else if (option == "--initrd") run.initial_files = value;
        else if (option == "--append") run.command_line = value;
        else if (option == "--processors") {
            const auto n = number<std::uint32_t>(value);
            if (!n) return wrong("a number of processors");
            run.processors = *n;
        } else if (option == "--memory") {
            const auto n = size_of(value);
            if (!n) return wrong("a size");
            run.memory_bytes = *n;
        } else {
            const auto share = shared(value);
            if (!share) return wrong("<directory>:<tag>[:ro]");
            run.shares.push_back(*share);
        }
    }
    if (verb == "serve") return Serve{run.provider};
    if (run.kernel.empty()) return std::unexpected("`mvm run` needs `--kernel`");
    return run;
}

}  // namespace luban::mvm::program
