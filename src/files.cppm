// luban.mvm.files: the files a kernel starts with, as the archive it unpacks them from.
export module luban.mvm.files;

import std;

export namespace luban::mvm {

// A file of the initial files: its name beneath the root (a leading `/' says the root), what it holds, and whether
// it is run. The bytes stay the caller's.
struct InitialFile {
    std::string                name;
    std::span<const std::byte> bytes;
    bool                       executable { false };
};

// The archive a Linux makes its first root of (cpio, "newc"): every file, after the directories above it, all of
// them user 0's. A file may be run or not (modes 755 and 644), a directory has mode 755. Refused: a name that is
// empty, is not beneath the root or is given twice, a file where another has a directory, and a file of 4 GiB or
// more, which the format has no word for.
std::expected<std::vector<std::byte>, std::string> initial_archive(std::span<const InitialFile> files);

}  // namespace luban::mvm

module :private;

namespace luban::mvm {

namespace {

constexpr std::uint32_t kDirectory = 040000, kRegular = 0100000;

void pad(std::vector<std::byte>& out) { out.resize((out.size() + 3) / 4 * 4); }

// One entry: a header of thirteen words of eight hexadecimal digits, the name ended by a zero byte, then the
// content; each part begins at a multiple of four bytes.
void entry(std::vector<std::byte>& out, std::uint32_t node, std::uint32_t mode, std::uint32_t links, std::string_view name,
           std::span<const std::byte> content) {
    std::string head = "070701";
    for (const std::uint64_t word : {std::uint64_t{node}, std::uint64_t{mode}, std::uint64_t{0}, std::uint64_t{0},
                                     std::uint64_t{links}, std::uint64_t{0}, std::uint64_t{content.size()}, std::uint64_t{0},
                                     std::uint64_t{0}, std::uint64_t{0}, std::uint64_t{0}, std::uint64_t{name.size() + 1},
                                     std::uint64_t{0}})
        head += std::format("{:08x}", word);
    head += name;
    head.push_back('\0');
    out.append_range(std::as_bytes(std::span(head)));
    pad(out);
    out.append_range(content);
    pad(out);
}

// Whether `name' is a way down from the root: parts that are not empty and go neither up nor nowhere.
bool beneath(std::string_view name) {
    if (name.empty() || name.contains('\0')) return false;
    for (const auto part : name | std::views::split('/')) {
        const std::string_view word{part};
        if (word.empty() || word == "." || word == "..") return false;
    }
    return true;
}

}  // namespace

std::expected<std::vector<std::byte>, std::string> initial_archive(std::span<const InitialFile> files) {
    std::vector<std::byte> out;
    std::set<std::string, std::less<>> directories, taken;
    std::uint32_t node = 0;
    for (const auto& file : files) {
        const std::string_view name = std::string_view(file.name).substr(file.name.starts_with('/') ? 1 : 0);
        const auto refused = [&](std::string_view why) { return std::unexpected(std::format("`{}` {}", file.name, why)); };
        if (!beneath(name)) return refused("is not the name of a file beneath the root");
        if (file.bytes.size() > 0xffffffffu) return refused("is larger than an initial file can be");
        for (auto slash = name.find('/'); slash != std::string_view::npos; slash = name.find('/', slash + 1)) {
            const auto above = name.substr(0, slash);
            if (taken.contains(above)) return refused("lies beneath a file");
            if (directories.emplace(above).second) entry(out, ++node, kDirectory | 0755, 2, above, {});
        }
        if (directories.contains(name) || !taken.emplace(name).second) return refused("is given twice");
        entry(out, ++node, kRegular | (file.executable ? 0755u : 0644u), 1, name, file.bytes);
    }
    entry(out, 0, 0, 1, "TRAILER!!!", {});
    return out;
}

}  // namespace luban::mvm
