#include "sound.hpp"
#include "library.hpp"

#include <windows.h>
#include <xaudio2.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstring>
#include <fstream>
#include <iterator>
#include <limits>
#include <stdexcept>

namespace catalog {
namespace {

std::filesystem::file_time_type stamp(const std::filesystem::path& file) {
    std::error_code none;
    const auto time = std::filesystem::last_write_time(file, none);
    return none ? std::filesystem::file_time_type{} : time;
}

}  // namespace

Cues read_cues(const std::filesystem::path& file) {
    std::ifstream in(file, std::ios::binary);
    if (!in) throw std::runtime_error("sounds.json could not be read");
    try {
        Cues all;
        const auto doc = nlohmann::json::parse(in);
        if (!doc.contains("clips")) return all;   // sounds that have no place in a clip yet
        for (const auto& [clip, list] : doc.at("clips").items())
            for (const auto& c : list) {
                Cue cue{c.at("sound").get<std::string>(), c.value("loop", false), {}};
                for (const auto& t : c.at("takes")) cue.takes.push_back({t.at("file").get<std::string>(), std::max(0.f, t.at("start").get<float>())});
                if (!cue.takes.empty()) all[clip].push_back(std::move(cue));
            }
        return all;
    } catch (const nlohmann::json::exception& e) {
        throw std::runtime_error(std::string("sounds.json: ") + e.what());
    }
}

Wave read_wave(const std::filesystem::path& file) {
    std::ifstream in(file, std::ios::binary);
    const std::string all((std::istreambuf_iterator<char>(in)), {});
    const auto number = [&](std::size_t at, int bytes) {
        std::uint32_t n = 0;
        std::memcpy(&n, all.data() + at, bytes);
        return n;
    };
    if (all.size() < 12 || all.compare(0, 4, "RIFF") || all.compare(8, 4, "WAVE")) throw std::runtime_error(file.filename().string() + " is not a wav file");
    Wave out;
    for (std::size_t at = 12; at + 8 <= all.size();) {
        const std::size_t body = at + 8, size = std::min<std::size_t>(number(at + 4, 4), all.size() - body);
        if (!all.compare(at, 4, "fmt ") && size >= 16) {
            const auto kind = number(body, 2);   // 0xfffe: the long form of the header, which the bits say enough about
            if ((kind != 1 && kind != 0xfffe) || number(body + 14, 2) != 16) throw std::runtime_error(file.filename().string() + " is not 16-bit PCM");
            out.channels = static_cast<int>(number(body + 2, 2));
            out.rate = static_cast<int>(number(body + 4, 4));
        } else if (!all.compare(at, 4, "data")) {
            out.samples.resize(size / 2);
            std::memcpy(out.samples.data(), all.data() + body, out.samples.size() * 2);
        }
        at = body + size + size % 2;
    }
    if (out.channels < 1 || out.channels > 2 || out.rate < 8000 || out.rate > 192000 || out.samples.size() < static_cast<std::size_t>(out.channels)) throw std::runtime_error(file.filename().string() + " holds no sound");
    out.samples.resize(out.samples.size() / out.channels * out.channels);
    return out;
}

// The sound card. Its engine runs only while a clip with sounds does.
struct Sounds::Card {
    IXAudio2* engine = nullptr;
    IXAudio2MasteringVoice* master = nullptr;
    std::vector<IXAudio2SourceVoice*> voices;
    ~Card() {
        silence();
        if (master) master->DestroyVoice();
        if (engine) engine->Release();
    }
    void silence() {
        for (auto* v : voices) v->DestroyVoice();   // waits until the card has let go of its samples
        voices.clear();
        if (engine) engine->StopEngine();
    }
    bool open() {
        if (master) return true;
        return !engine && SUCCEEDED(XAudio2Create(&engine)) && SUCCEEDED(engine->CreateMasteringVoice(&master));   // tried once: a computer may have no sound
    }
    void sweep() {
        std::erase_if(voices, [](IXAudio2SourceVoice* v) {
            XAUDIO2_VOICE_STATE state;
            v->GetState(&state, XAUDIO2_VOICE_NOSAMPLESPLAYED);
            if (!state.BuffersQueued) v->DestroyVoice();
            return !state.BuffersQueued;
        });
    }
};

Sounds::Sounds() = default;
Sounds::~Sounds() { hush(); }

void Sounds::open(const std::filesystem::path& folder) {
    if (folder == folder_) return refresh();
    hush();
    folder_ = folder;
    read_ = {};
    cues_.clear();
    waves_.clear();
    problem_.clear();
    refresh();
}

void Sounds::refresh() {
    const auto file = folder_ / "Audios/sounds.json";
    const auto now = stamp(file);
    if (now == read_) return;
    hush();
    read_ = now;
    cues_.clear();
    waves_.clear();
    problem_.clear();
    if (now == std::filesystem::file_time_type{}) return;
    try {
        cues_ = read_cues(file);
    } catch (const std::runtime_error& e) {
        problem_ = e.what();
    }
}

const std::vector<Cue>& Sounds::of(const std::string& clip) const {
    static const std::vector<Cue> none;
    const auto at = cues_.find(clip);
    return at == cues_.end() ? none : at->second;
}

void Sounds::hush() {
    if (clip_.empty()) return;
    if (card_) card_->silence();
    clip_.clear();
    started_.clear();
}

void Sounds::set_volume(float volume) {
    volume_ = std::clamp(volume, 0.f, 1.f);
    if (card_ && card_->master) card_->master->SetVolume(volume_ * volume_);   // the ear hears in ratios: the slider feels even
}

std::uint64_t Sounds::heard() const {
    std::uint64_t all = 0;
    if (card_)
        for (auto* v : card_->voices) {
            XAUDIO2_VOICE_STATE state;
            v->GetState(&state);
            all += state.SamplesPlayed;
        }
    return all;
}

const Wave* Sounds::wave(const std::string& file) {
    auto& kept = waves_[file];
    if (!kept) {
        kept = std::make_unique<Wave>();
        try {
            *kept = read_wave(folder_ / "Audios" / wide(file));
        } catch (const std::runtime_error& e) {
            problem_ = e.what();   // said once: the empty one stays
        }
    }
    return kept->samples.empty() ? nullptr : kept.get();
}

void Sounds::play(const std::string& clip, float from, float to, bool past_the_end, float speed) {
    if (cues_.empty()) return;
    const bool first = clip != clip_;
    if (first) {
        hush();
        refresh();
        clip_ = clip;
        ++round_;
        for (const auto& cue : of(clip)) for (const auto& t : cue.takes) wave(t.file);   // now, and not in the middle of the blow
    }
    if (card_) card_->sweep();
    const auto& cues = of(clip);
    const auto between = [&](float begin, float end) {   // the files take turns from round to round; within one, neighbours have different ones
        for (std::size_t i = 0; i < cues.size(); ++i) {
            const auto at = (i + round_) % cues[i].takes.size();
            const float moment = cues[i].takes[at].start;
            if (cues[i].loop ? first && begin == from : moment >= begin && moment < end) start(cues[i], at, speed);
        }
    };
    between(from, past_the_end ? std::numeric_limits<float>::max() : to);
    if (!past_the_end) return;
    ++round_;
    between(0, to);
}

void Sounds::start(const Cue& cue, std::size_t at, float speed) {
    const auto& file = cue.takes[at].file;
    const auto* sound = wave(file);
    if (!sound) return;
    started_.push_back(file);
    if (started_.size() > 200) started_.erase(started_.begin(), started_.begin() + 100);
    if (!device_) return;
    if (!card_) card_ = std::make_unique<Card>();
    if (!card_->open()) { problem_ = "This computer has no sound device."; return; }
    if (card_->voices.size() >= 24) return;   // a very short clip under a very long sound
    card_->master->SetVolume(volume_ * volume_);
    WAVEFORMATEX form{WAVE_FORMAT_PCM, static_cast<WORD>(sound->channels), static_cast<DWORD>(sound->rate), static_cast<DWORD>(sound->rate * sound->channels * 2), static_cast<WORD>(sound->channels * 2), 16, 0};
    IXAudio2SourceVoice* voice = nullptr;
    if (FAILED(card_->engine->CreateSourceVoice(&voice, &form))) return;
    card_->voices.push_back(voice);
    XAUDIO2_BUFFER buffer{};
    buffer.Flags = XAUDIO2_END_OF_STREAM;
    buffer.AudioBytes = static_cast<UINT32>(sound->samples.size() * 2);
    buffer.pAudioData = reinterpret_cast<const BYTE*>(sound->samples.data());
    buffer.LoopCount = cue.loop ? XAUDIO2_LOOP_INFINITE : 0;
    voice->SetFrequencyRatio(std::clamp(speed, .05f, 2.f));   // a slower clip has slower, deeper sounds: they stay with the movement
    voice->SubmitSourceBuffer(&buffer);
    voice->Start();
    card_->engine->StartEngine();
}

}  // namespace catalog
