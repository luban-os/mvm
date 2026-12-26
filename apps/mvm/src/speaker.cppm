// luban.mvm.program.speaker: a machine's sound card upon a provider of sound (openhal §5): what the guest plays is heard here, and
// what is recorded here reaches it, where that was given.
export module luban.mvm.program.speaker;

import std;
import openhal.link;
import openhal.machine;

export namespace luban::mvm::program {

class Speaker {
public:
    // The error says why there is no sound.
    static std::expected<std::unique_ptr<Speaker>, std::string> on(openhal::link::Provider provider);
    ~Speaker();
    static constexpr std::string_view kDevice = "sound";
    void put(std::vector<openhal::machine::Device*>& devices) const;

private:
    struct State;
    explicit Speaker(std::unique_ptr<State> state);
    std::unique_ptr<State> s_;
};

}  // namespace luban::mvm::program

module :private;

import openhal.client.sound;
import openhal.virtio.sound;

namespace luban::mvm::program {

namespace audio = openhal::audio;
using openhal::machine::kSoundFormat;

namespace {
// Frames: 10 ms are moved at a time, and at most three such are between the guest and who hears them.
constexpr std::uint32_t kPiece = kSoundFormat.rate / 100, kHeld = 3 * kPiece, kRing = 2048;
}

struct Speaker::State {
    explicit State(std::shared_ptr<openhal::client::Sound> with)
        : sound{std::move(with)}, card{[this](audio::Direction direction, bool runs) {
              {
                  const std::lock_guard held{mutex};
                  running[direction == audio::Direction::input] = runs;
              }
              changed.notify_all();
          }} {}

    // One of the two directions, at the pace of its endpoint; at that of a clock where there is none, so that the guest's
    // programs go on.
    void carries(std::stop_token over, audio::Direction direction) {
        const bool out = direction == audio::Direction::output;
        const auto runs = [&] { return running[!out]; };
        std::vector<std::byte> piece(kPiece * kSoundFormat.frame_bytes());
        while (!over.stop_requested()) {
            {
                std::unique_lock held{mutex};
                if (!changed.wait(held, over, runs)) return;
            }
            std::shared_ptr<openhal::client::Stream> stream;
            if (sound->does(out ? audio::part::play : audio::part::record))
                if (auto made = sound->stream({.direction = direction, .format = kSoundFormat, .frames = kRing})) {
                    stream = *std::move(made);
                    // Silence first: the guest is asked for its sound at the pace it is heard at, from the beginning.
                    if (out) stream->put(std::vector<std::byte>((kHeld - kPiece) * kSoundFormat.frame_bytes()));
                    stream->start();
                }
            for (auto next = std::chrono::steady_clock::now(); !over.stop_requested();) {
                {
                    const std::lock_guard held{mutex};
                    if (!runs()) break;
                }
                if (!stream) std::this_thread::sleep_until(next += std::chrono::milliseconds{10});
                else if (!stream->wait(out ? kRing - kHeld + kPiece : kPiece, std::chrono::milliseconds{500})) {
                    if (stream->closed()) stream.reset(), next = std::chrono::steady_clock::now();
                    continue;
                }
                std::ranges::fill(piece, std::byte{0});
                if (out) {
                    card.play(piece);
                    if (stream) stream->put(piece);
                } else {
                    if (stream) stream->take(piece);
                    card.record(piece);
                }
            }
            if (stream && out && !over.stop_requested()) stream->drained(std::chrono::milliseconds{200});    // the end of what was played
        }
    }

    std::shared_ptr<openhal::client::Sound> sound;
    std::mutex                              mutex;
    std::condition_variable_any             changed;
    std::array<bool, 2>                     running {};    // out, in
    openhal::virtio::Sound                  card;
    std::jthread                            plays, records;    // last: they go first
};

Speaker::Speaker(std::unique_ptr<State> state) : s_{std::move(state)} {
    s_->plays   = std::jthread{[s = s_.get()](std::stop_token over) { s->carries(over, audio::Direction::output); }};
    s_->records = std::jthread{[s = s_.get()](std::stop_token over) { s->carries(over, audio::Direction::input); }};
}
Speaker::~Speaker() = default;

std::expected<std::unique_ptr<Speaker>, std::string> Speaker::on(openhal::link::Provider provider) {
    return openhal::client::Sound::at(std::move(provider)).transform([](auto sound) {
        return std::unique_ptr<Speaker>(new Speaker{std::make_unique<State>(std::move(sound))});
    });
}

void Speaker::put(std::vector<openhal::machine::Device*>& devices) const { devices.push_back(&s_->card); }

}  // namespace luban::mvm::program
