// luban.mvm.tree: a flattened device tree (the Devicetree Specification 0.4, §5), by which an arm64 kernel is
// told about its machine.
export module luban.mvm.tree;

import std;

export namespace luban::mvm {

// The nodes are written in their order, the root first and with an empty name: a node's properties, then the
// nodes in it.
class Tree {
public:
    Tree& open(std::string_view name);
    Tree& close();

    Tree& flag(std::string_view property);    // one that says something by being there
    Tree& text(std::string_view property, std::initializer_list<std::string_view> strings);
    Tree& cells(std::string_view property, std::initializer_list<std::uint32_t> values);
    Tree& wide(std::string_view property, std::span<const std::uint64_t> values);    // two cells each
    Tree& wide(std::string_view property, std::initializer_list<std::uint64_t> values) {
        return wide(property, std::span(values.begin(), values.size()));
    }

    // The whole; every node has been closed. It lies at a multiple of 8 bytes in memory.
    std::vector<std::byte> bytes() const;

private:
    void property(std::string_view name, std::span<const std::byte> value);

    std::vector<std::byte>                        structure_;
    std::vector<std::byte>                        names_;
    std::map<std::string, std::size_t, std::less<>> places_;    // of the names
};

}  // namespace luban::mvm

module :private;

namespace luban::mvm {

namespace {

constexpr std::uint32_t kMagic = 0xd00dfeed, kVersion = 17, kReadableFrom = 16;
constexpr std::uint32_t kOpen = 1, kClose = 2, kProperty = 3, kEnd = 9;
constexpr std::size_t   kHeader = 40, kReservations = 16;    // none are made: one entry of zeros

void number(std::vector<std::byte>& out, std::uint64_t value, int bytes) {
    for (int i = bytes - 1; i >= 0; --i) out.push_back(static_cast<std::byte>(value >> (8 * i)));
}
void string(std::vector<std::byte>& out, std::string_view text) {
    out.append_range(std::as_bytes(std::span(text)));
    out.push_back(std::byte{0});
}
void pad(std::vector<std::byte>& out) { out.resize((out.size() + 3) / 4 * 4); }

}  // namespace

Tree& Tree::open(std::string_view name) {
    number(structure_, kOpen, 4);
    string(structure_, name);
    pad(structure_);
    return *this;
}

Tree& Tree::close() {
    number(structure_, kClose, 4);
    return *this;
}

void Tree::property(std::string_view name, std::span<const std::byte> value) {
    auto place = places_.find(name);
    if (place == places_.end()) {
        place = places_.emplace(name, names_.size()).first;
        string(names_, name);
    }
    number(structure_, kProperty, 4);
    number(structure_, value.size(), 4);
    number(structure_, place->second, 4);
    structure_.append_range(value);
    pad(structure_);
}

Tree& Tree::flag(std::string_view name) {
    property(name, {});
    return *this;
}

Tree& Tree::text(std::string_view name, std::initializer_list<std::string_view> strings) {
    std::vector<std::byte> value;
    for (const auto each : strings) string(value, each);
    property(name, value);
    return *this;
}

Tree& Tree::cells(std::string_view name, std::initializer_list<std::uint32_t> values) {
    std::vector<std::byte> value;
    for (const auto each : values) number(value, each, 4);
    property(name, value);
    return *this;
}

Tree& Tree::wide(std::string_view name, std::span<const std::uint64_t> values) {
    std::vector<std::byte> value;
    for (const auto each : values) number(value, each, 8);
    property(name, value);
    return *this;
}

std::vector<std::byte> Tree::bytes() const {
    const std::size_t structure = kHeader + kReservations, names = structure + structure_.size() + 4;
    std::vector<std::byte> out;
    for (const std::uint64_t word : {std::uint64_t{kMagic}, std::uint64_t{names + names_.size()}, std::uint64_t{structure},
                                     std::uint64_t{names}, std::uint64_t{kHeader}, std::uint64_t{kVersion}, std::uint64_t{kReadableFrom},
                                     std::uint64_t{0}, std::uint64_t{names_.size()}, std::uint64_t{structure_.size() + 4}})
        number(out, word, 4);
    out.resize(structure);
    out.append_range(structure_);
    number(out, kEnd, 4);
    out.append_range(names_);
    return out;
}

}  // namespace luban::mvm
