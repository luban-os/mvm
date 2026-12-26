// luban.mvm.program.screen: a machine's screen, keyboard, pointer and touch screen upon a display of openhal's (§6, §7): a
// window of this system, or whatever its provider lends. The two sides speak of input in the same words, so that what a
// person does goes to the guest as it is.
export module luban.mvm.program.screen;

import std;
import openhal.link;
import openhal.machine;

export namespace luban::mvm::program {

class Screen {
public:
    struct Asked {
        std::string           title { "mvm" };
        std::uint32_t         width { 1280 }, height { 800 };    // where the provider lends a display
        std::function<void()> closes;                            // a person closes it, a second time: the first is told to the guest
    };
    // The error says why there is no display.
    static std::expected<std::unique_ptr<Screen>, std::string> on(openhal::link::Provider provider, Asked asked);
    ~Screen();
    static constexpr std::array<std::string_view, 4> kDevices{"gpu", "input", "input", "input"};
    void put(std::vector<openhal::machine::Device*>& devices) const;    // in that order

private:
    struct State;
    explicit Screen(std::unique_ptr<State> state);
    std::unique_ptr<State> s_;
};

}  // namespace luban::mvm::program

module :private;

import openhal.client.displays;
import openhal.input;
import openhal.virtio.gpu;
import openhal.virtio.input;

namespace luban::mvm::program {

namespace display = openhal::display;
namespace input = openhal::input;
namespace machine = openhal::machine;
namespace ev = openhal::input::ev;
using openhal::virtio::Gpu, openhal::virtio::Input;

namespace {

constexpr std::uint32_t kOurs = display::kAskedFor + 1, kPointerSide = 256;
constexpr std::uint16_t kLastKey = 248, kPowerKey = 116;

// One of the guest's input devices. What it has no room for waits.
class Hand {
public:
    explicit Hand(Input::Kind kind) : kind_{kind}, device_{kind, [this] { push(); }} {}

    Input& device() { return device_; }
    void give(std::span<const std::uint64_t> report) {
        std::vector<input::Event> events;
        for (const auto packed : report)
            if (const auto e = input::Event::of(packed); has(e)) events.push_back(e);
        if (events.empty()) return;
        {
            const std::lock_guard held{mutex_};
            if (waiting_.size() < kMost) waiting_.push_back(std::move(events));
        }
        push();
    }

private:
    static constexpr std::size_t kMost = 1024;    // for a guest that takes nothing
    bool has(const input::Event& e) const {
        const auto one_of = [&](auto... codes) { return ((e.code == codes) || ...); };
        switch (kind_) {
            case Input::Kind::keyboard: return e.type == ev::key && e.code >= 1 && e.code <= kLastKey;
            case Input::Kind::pointer:
                return e.type == ev::key ? e.code >= ev::left && e.code <= ev::extra : e.type == ev::rel ? one_of(ev::rel_wheel, ev::rel_hwheel) : e.type == ev::abs && one_of(ev::abs_x, ev::abs_y);
            case Input::Kind::touch:
                return e.type == ev::key ? e.code == ev::touch : e.type == ev::abs && one_of(ev::abs_x, ev::abs_y, ev::abs_slot, ev::abs_touch_x, ev::abs_touch_y, ev::abs_tracking);
        }
        return false;
    }
    void push() {
        const std::lock_guard held{pushing_};    // one report after another
        for (;;) {
            std::vector<input::Event> next;
            {
                const std::lock_guard one{mutex_};
                if (waiting_.empty()) return;
                next = waiting_.front();
            }
            if (!device_.give(next)) return;
            const std::lock_guard one{mutex_};
            waiting_.pop_front();
        }
    }
    Input::Kind                           kind_;
    std::mutex                            pushing_, mutex_;
    std::deque<std::vector<input::Event>> waiting_;
    Input                                 device_;
};

}  // namespace

struct Screen::State {
    State(std::shared_ptr<openhal::client::Displays> with, Asked asked, std::uint32_t display, display::Mode mode)
        : displays{std::move(with)}, asked{std::move(asked)}, display{display}, pictures{displays, display},
          gpu{within(mode.width), within(mode.height), [this](const machine::Picture& p, const machine::Area& a) { show(p, a); }, [this](const machine::Cursor& c) { point(c); }} {}

    static std::uint32_t within(std::uint32_t side) { return std::clamp(side, 64u, Gpu::kLargestSide); }

    // ── the guest draws: on the machine's thread, which goes on at once ──
    void show(const machine::Picture& picture, const machine::Area& changed) {
        const std::lock_guard held{mutex};
        auto area = changed;
        if (picture.width == 0) {
            std::ranges::fill(latest, 0xff000000u);    // nothing is shown
            area = {0, 0, width, height};
        } else {
            if (picture.width != width || picture.height != height) {
                width = picture.width, height = picture.height;
                latest.assign(std::size_t{width} * height, 0xff000000u);
                area = {0, 0, width, height};
            }
            for (std::uint32_t y = area.y; y < area.y + area.height; ++y)
                std::memcpy(&latest[std::size_t{width} * y + area.x], picture.pixels.data() + std::size_t{picture.stride} * y + std::size_t{4} * area.x, std::size_t{4} * area.width);
        }
        if (area.width == 0 || area.height == 0) return;
        const display::Rect more{static_cast<std::int32_t>(area.x), static_cast<std::int32_t>(area.y), static_cast<std::int32_t>(area.width), static_cast<std::int32_t>(area.height)};
        dirty = dirty ? around(*dirty, more) : more;
        draw();
    }
    static display::Rect around(const display::Rect& a, const display::Rect& b) {
        const auto x = std::min(a.x, b.x), y = std::min(a.y, b.y);
        return {x, y, std::max(a.x + a.width, b.x + b.width) - x, std::max(a.y + a.height, b.y + b.height) - y};
    }
    // The next picture, where one is waited for and the last was shown.
    void draw() {
        if (!dirty) return;
        auto canvas = pictures.next(width, height);
        if (!canvas) return;
        const bool other = shown_width != width || shown_height != height;
        const auto copy  = [&](display::Rect r) {
            r.x = std::max(r.x, 0), r.y = std::max(r.y, 0);
            r.width = std::min(r.width, static_cast<std::int32_t>(width) - r.x), r.height = std::min(r.height, static_cast<std::int32_t>(height) - r.y);
            for (auto y = r.y; y < r.y + r.height; ++y) {
                const auto* const from = &latest[std::size_t{width} * static_cast<std::uint32_t>(y) + static_cast<std::uint32_t>(r.x)];
                std::transform(from, from + r.width, canvas->row(static_cast<std::uint32_t>(y)) + r.x, [](std::uint32_t p) { return p | 0xff000000u; });
            }
        };
        for (const auto& r : canvas->stale) copy(r);
        copy(*dirty);
        pictures.show(other ? std::vector<display::Rect>{} : std::vector{*dirty});
        shown_width = width, shown_height = height;
        dirty.reset();
    }

    void point(const machine::Cursor& cursor) {
        const std::lock_guard held{mutex};
        const auto& p = cursor.picture;
        display::Pointer says{.display = display};
        std::vector<std::uint32_t> pixels;
        if (p.width != 0 && p.width <= kPointerSide && p.height <= kPointerSide) {
            pixels.resize(std::size_t{p.width} * p.height);
            for (std::uint32_t y = 0; y < p.height; ++y) std::memcpy(&pixels[std::size_t{p.width} * y], p.pixels.data() + std::size_t{p.stride} * y, std::size_t{4} * p.width);
            says.width = p.width, says.height = p.height, says.hot_x = cursor.hot_x, says.hot_y = cursor.hot_y;
        }
        // Where it is the person knows, whose pointer it is: only what it looks like is told.
        if (told && says.width == last.width && says.height == last.height && says.hot_x == last.hot_x && says.hot_y == last.hot_y && pixels == looks) return;
        if (!pixels.empty()) {
            auto& memory = shapes[++turns % 2];
            if (!memory) {
                auto made = openhal::client::Memory::share(displays, std::uint64_t{kPointerSide} * kPointerSide * 4);
                if (!made) return;
                memory = *std::move(made);
            }
            std::memcpy(memory->bytes().data(), pixels.data(), pixels.size() * 4);
            says.memory = memory->id();
        }
        displays->say(says);
        last = says, looks = std::move(pixels), told = true;
    }

    // ── a person: on a thread of its own ──
    void hears() {
        while (!displays->over()) {
            const auto said = displays->wait(std::chrono::seconds{3600});
            if (!said) continue;
            if (const auto* m = std::get_if<display::Shown>(&*said)) {
                const std::lock_guard held{mutex};
                if (pictures.shown(*m)) draw();
            } else if (const auto* m = std::get_if<display::Display>(&*said); m && m->display == display) {
                const auto mode = display::Mode::of(m->mode);
                gpu.resize(within(mode.width), within(mode.height));
            } else if (const auto* m = std::get_if<input::Capabilities>(&*said)) {
                kinds[m->device] = m->kinds;
            } else if (const auto* m = std::get_if<input::Report>(&*said)) {
                const auto kind = kinds[m->device];
                if (kind & input::kind::keyboard) keyboard.give(m->events);
                if (kind & input::kind::pointer) pointer.give(m->events);
                if (kind & input::kind::touch) touch.give(m->events);
            } else if (const auto* m = std::get_if<display::Asked>(&*said); m && m->display == display) {
                // As a computer's own button does: once, and the guest ends what it does; again, and it is off.
                if (std::exchange(closing, true) && asked.closes) asked.closes();
                for (const auto down : {1, 0}) keyboard.give(std::array{input::Event{ev::key, kPowerKey, down}.packed()});
            } else if (const auto* m = std::get_if<openhal::provider::Ended>(&*said)) {
                std::println(std::cerr, "mvm: the machine has no screen any more: {}", m->reason);
            }
        }
    }

    std::shared_ptr<openhal::client::Displays> displays;
    Asked                                      asked;
    std::uint32_t                              display;
    std::mutex                                 mutex;    // of what is drawn
    std::uint32_t                              width { 0 }, height { 0 }, shown_width { 0 }, shown_height { 0 };
    std::vector<std::uint32_t>                 latest;
    std::optional<display::Rect>               dirty;
    openhal::client::Pictures                  pictures;
    std::array<std::shared_ptr<openhal::client::Memory>, 2> shapes;
    std::size_t                                turns { 0 };
    display::Pointer                           last;
    std::vector<std::uint32_t>                 looks;
    bool                                       told { false }, closing { false };
    std::map<std::uint32_t, std::uint32_t>     kinds;
    Hand                                       keyboard { Input::Kind::keyboard }, pointer { Input::Kind::pointer }, touch { Input::Kind::touch };
    Gpu                                        gpu;
    std::jthread                               person;    // last: it goes first
};

Screen::Screen(std::unique_ptr<State> state) : s_{std::move(state)} {
    s_->person = std::jthread{[s = s_.get()] { s->hears(); }};
}
Screen::~Screen() {
    if (s_) s_->displays->end();
}

std::expected<std::unique_ptr<Screen>, std::string> Screen::on(openhal::link::Provider provider, Asked asked) {
    auto met = openhal::client::Displays::at(std::move(provider));
    if (!met) return std::unexpected(met.error());
    auto& displays = *met;
    const bool lends = displays->does(display::part::hosted);
    if (lends) displays->say(display::Open{.display = kOurs, .title = asked.title, .width = asked.width, .height = asked.height});
    std::map<std::uint32_t, std::uint32_t> kinds;
    for (const auto end = std::chrono::steady_clock::now() + std::chrono::seconds{20}; std::chrono::steady_clock::now() < end && !displays->over();) {
        const auto said = displays->wait(std::chrono::seconds{1});
        if (!said) continue;
        if (const auto* m = std::get_if<input::Capabilities>(&*said)) kinds[m->device] = m->kinds;
        if (const auto* m = std::get_if<openhal::provider::Ended>(&*said)) return std::unexpected(m->reason);
        if (const auto* m = std::get_if<openhal::provider::Gone>(&*said); m && m->number == kOurs) return std::unexpected(m->reason);
        const auto* there = std::get_if<display::Display>(&*said);
        if (!there || (lends && there->display != kOurs)) continue;
        if (!lends) displays->say(display::Take{there->display, there->mode});
        auto state = std::make_unique<State>(displays, std::move(asked), there->display, display::Mode::of(there->mode));
        state->kinds = std::move(kinds);
        return std::unique_ptr<Screen>(new Screen{std::move(state)});
    }
    return std::unexpected("the displays' provider has no display");
}

void Screen::put(std::vector<machine::Device*>& devices) const {
    devices.append_range(std::initializer_list<machine::Device*>{&s_->gpu, &s_->keyboard.device(), &s_->pointer.device(), &s_->touch.device()});
}

}  // namespace luban::mvm::program
