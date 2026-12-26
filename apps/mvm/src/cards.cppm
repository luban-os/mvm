// luban.mvm.program.cards: the providers of graphics cards (openhal §11) a machine's card is served by, one for each program of
// the guest that uses it.
export module luban.mvm.program.cards;

import std;
import openhal.link;
import openhal.virtio.render;

export namespace luban::mvm::program {

using Reasons = std::vector<std::string>;

// `named`, or what OPENHAL_GPU says, or `openhal-gpu` beside this program or on PATH: a provider's program, started once for
// each program of the guest, or `local:` and the path of a name one is connected to at. The error says why there is no card here.
std::expected<openhal::virtio::Cards, Reasons> cards_of(const std::string& named);

// The same over connections that somebody else makes, each to a provider nobody has spoken to: `first`, and `another` for every
// program of the guest after the first. `another` is called from a thread of the card's.
std::expected<openhal::virtio::Cards, Reasons> cards_over(openhal::link::Provider first, std::function<std::expected<openhal::link::Provider, std::string>()> another);

// How much a guest can have mapped of a card's memory at a time: as much again as its own, and at least 16 GiB. They are addresses, which cost nothing.
std::uint64_t mapped_at_most(std::uint64_t memory_bytes);

}  // namespace luban::mvm::program

module :private;

import openhal.gpu;
import openkal.fs;
import openkal.types;

namespace luban::mvm::program {

namespace gpu = openhal::gpu;
namespace link = openhal::link;
namespace provider = openhal::provider;
using openhal::virtio::File;

namespace {

File file_of(kal_handle handle) {
    return File{new std::uintptr_t(handle.h), [](const std::uintptr_t* f) { kal::fs::close(kal_file{*f}); delete f; }};
}

struct Said { gpu::Message message; File file; };
std::optional<Said> received(link::End& end) {
    auto got = end.receive();
    if (!got) return std::nullopt;
    auto message = gpu::decode(got->bytes);
    if (!message || provider::handles_of(*message) != got->handles.size()) return std::nullopt;    // it is not understood any more
    if (got->handles.empty()) return Said{*std::move(message), {}};
    if (!got->handles[0].file()) return std::nullopt;
    return Said{*std::move(message), file_of(got->handles[0].release())};
}

// What the provider says is given on as it comes, by a thread that ends with the conversation.
class Talk final : public openhal::virtio::Conversation {
public:
    Talk(link::Provider with, openhal::virtio::Cards::Heard heard)
        : with_{std::move(with)}, listener_{[end = with_.end, heard = std::move(heard)] {
              while (auto said = received(*end)) {
                  // The guest is told that its card has gone, and not why.
                  if (const auto* ended = std::get_if<provider::Ended>(&said->message)) std::println(std::cerr, "mvm: a program of the guest lost its graphics card: {}", ended->reason);
                  if (const auto* refused = std::get_if<provider::Refused>(&said->message); refused && !refused->reasons.empty())
                      std::println(std::cerr, "mvm: a program of the guest has no graphics card: {}", refused->reasons.front());
                  heard(std::move(said->message), std::move(said->file));
              }
              heard(std::nullopt, nullptr);
          }} {}
    // What the listener waits for is over: by the connection's end, or, where one of messages ends only whole, by the provider's.
    ~Talk() override { with_.end->shut(), with_.program.reset(); }
    void say(const gpu::Message& message, std::uintptr_t file) override {
        const auto bytes = gpu::encode(message);
        // Borrowed: it is the caller's again when this has gone.
        std::array<link::Held, 1> with{link::Held{kal_handle{kal::kind::file, file}}};
        with_.end->send(bytes, std::span(with).first(provider::handles_of(message)));    // a provider that has gone is heard of by the listener
        with[0].release();
    }

private:
    link::Provider with_;
    std::jthread   listener_;
};

File new_file(std::uint64_t bytes) {
    kal_file file {};
    if (kal_fs_open(kal_dir{}, nullptr, 0, (kal::fs::open::anonymous | kal::fs::open::read | kal::fs::open::write).bits, &file) != kal_ok) return {};
    auto made = file_of(kal_handle{kal::kind::file, file.h});
    return kal_fs_truncate(file, bytes) == kal_ok ? made : File{};
}

}  // namespace

// One is met before the machine is made, which has no card where none can be; the guest's first program has that one.
std::expected<openhal::virtio::Cards, Reasons> cards_over(link::Provider first, std::function<std::expected<link::Provider, std::string>()> another) {
    const auto no = [](std::string why) { return std::unexpected(Reasons{std::move(why)}); };
    const auto greeting = received(*first.end);
    if (!greeting) return no("the graphics cards' provider says nothing");
    if (const auto* refused = std::get_if<provider::Refused>(&greeting->message)) return std::unexpected(refused->reasons);
    const auto* hello = std::get_if<provider::Hello>(&greeting->message);
    if (!hello || hello->protocol != provider::kProtocol || !std::ranges::contains(hello->interfaces, gpu::kInterface)) return no("the graphics cards' provider does not speak this protocol");
    const auto what  = received(*first.end);
    const auto* takes = what ? std::get_if<gpu::Takes>(&what->message) : nullptr;
    if (!takes || takes->commands != gpu::kVenus) return no("the graphics cards' provider takes no commands a machine has");

    auto spare = std::make_shared<std::optional<link::Provider>>(std::move(first));
    return openhal::virtio::Cards{
        .takes = *takes,
        .meet = [another = std::move(another), spare](openhal::virtio::Cards::Heard heard) -> std::unique_ptr<openhal::virtio::Conversation> {
            auto with = std::exchange(*spare, std::nullopt);
            if (!with) {
                auto begun = another();
                if (!begun) {
                    std::println(std::cerr, "mvm: a program of the guest has no graphics card: {}", begun.error());
                    return nullptr;
                }
                with = *std::move(begun);
            }
            return std::make_unique<Talk>(*std::move(with), std::move(heard));
        },
        .memory = new_file};
}

std::expected<openhal::virtio::Cards, Reasons> cards_of(const std::string& named) {
    const auto another = [named] { return link::reach("OPENHAL_GPU", "openhal-gpu", {}, named); };
    auto first = another();
    if (!first) return std::unexpected(Reasons{first.error()});
    return cards_over(*std::move(first), another);
}

std::uint64_t mapped_at_most(std::uint64_t memory_bytes) { return std::max<std::uint64_t>(std::bit_ceil(memory_bytes), 16ull << 30); }

}  // namespace luban::mvm::program
