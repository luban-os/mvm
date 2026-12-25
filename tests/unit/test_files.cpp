// luban.mvm: the archive of the files a kernel starts with.
import std;
import luban.mvm;
import mcpplibs.mtest;

using namespace mcpplibs::mtest;
using namespace luban::mvm;

namespace {

struct Entry {
    std::string name, content;
    std::uint32_t mode, links;
    bool operator==(const Entry&) const = default;
};

// The entries of an archive as a kernel reads them, the trailer not among them; empty where it is not one.
std::vector<Entry> entries(std::span<const std::byte> archive) {
    const std::string_view bytes {reinterpret_cast<const char*>(archive.data()), archive.size()};
    const auto aligned = [](std::size_t at) { return (at + 3) / 4 * 4; };
    std::vector<Entry> read;
    for (std::size_t at = 0; at + 110 <= bytes.size();) {
        if (bytes.substr(at, 6) != "070701") return {};
        std::array<std::uint32_t, 13> word {};
        for (std::size_t i = 0; i < word.size(); ++i) {
            const auto digits = bytes.substr(at + 6 + 8 * i, 8);
            std::from_chars(digits.data(), digits.data() + digits.size(), word[i], 16);
        }
        const std::size_t length = word[6], named = word[11], content = aligned(at + 110 + named);
        if (named == 0 || content + length > bytes.size() || bytes[at + 110 + named - 1] != '\0') return {};
        const std::string name {bytes.substr(at + 110, named - 1)};
        at = aligned(content + length);
        if (name == "TRAILER!!!") return at == bytes.size() ? read : std::vector<Entry>{};
        read.push_back({name, std::string(bytes.substr(content, length)), word[1], word[4]});
    }
    return {};
}

std::span<const std::byte> of(std::string_view text) { return std::as_bytes(std::span(text)); }

std::string refused(std::initializer_list<InitialFile> files) {
    return initial_archive(std::vector<InitialFile>(files)).error_or("made");
}

}  // namespace

UTest Mvm__InitialFilesAreAnArchiveAKernelReads{"Mvm.InitialFilesAreAnArchiveAKernelReads", tag{"mvm"}, clause{"MVM-INITIAL-FILES"}, [] {
    const std::array<InitialFile, 3> files {InitialFile{"/init", of("the program"), true},
                                            InitialFile{"etc/a/one", of("1"), false}, InitialFile{"etc/two", {}, false}};
    const auto archive = initial_archive(files);
    expect(fatal(archive.has_value())) << archive.error_or("");
    expect(eq(archive->size() % 4, 0uz));
    const std::vector<Entry> expected {{"init", "the program", 0100755, 1}, {"etc", "", 040755, 2}, {"etc/a", "", 040755, 2},
                                       {"etc/a/one", "1", 0100644, 1}, {"etc/two", "", 0100644, 1}};
    const auto read = entries(*archive);
    expect(fatal(eq(read.size(), expected.size())));
    for (std::size_t i = 0; i < expected.size(); ++i) expect(read[i] == expected[i]) << expected[i].name;
    const auto none = initial_archive({});
    expect(fatal(none.has_value()));
    expect(eq(none->size(), 124uz)) << "the trailer alone";
}};

UTest Mvm__InitialFilesThatCannotBeAreRefused{"Mvm.InitialFilesThatCannotBeAreRefused", tag{"mvm"}, clause{"MVM-INITIAL-FILES"}, [] {
    for (const std::string_view name : {"", "/", "a//b", "../a", "a/..", "./a", "a/"})
        expect(eq(refused({{std::string(name), {}, false}}), std::format("`{}` is not the name of a file beneath the root", name)));
    expect(eq(refused({{"a", {}, false}, {"/a", {}, false}}), std::string("`/a` is given twice")));
    expect(eq(refused({{"a/b", {}, false}, {"a", {}, false}}), std::string("`a` is given twice")));
    expect(eq(refused({{"a", {}, false}, {"a/b", {}, false}}), std::string("`a/b` lies beneath a file")));
}};
