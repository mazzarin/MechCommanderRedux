#include "stdafx.h"
#include "MCTest.h"
#include "fakes/MCManualClock.h"
#include "fakes/MCNullAudioDevice.h"
#include "gameos/MCSoundChannel.h"
#include "gameos/MCSoundRenderer.h"
#include "gameos/MCSoundResource.h"
#include "lib/MCFirstUse.h"
#include "lib/MCPacketFile.h"
#include "main/MCGameContext.h"
#include "main/MCMissionGlobals.h"
#include "platform/MCFlac.h"
#include "object/MCMechWarrior.h"
#include "sound/MCHdAudio.h"
#include "sound/MCMusicAhead.h"
#include "sound/MCRadioMessage.h"
#include "sound/MCSoundSystem.h"
#include "sprite/MCHdArt.h"
#include "sprite/MCWeather.h"

#include <numbers>

namespace
{
    /// <summary>The bytes the hex digits <paramref name="hex"/> spell.</summary>
    std::vector<uint8_t> BytesOf(std::string_view hex)
    {
        std::vector<uint8_t> bytes;

        for (size_t i = 0; i < hex.size(); i += 2)
        {
            bytes.push_back(static_cast<uint8_t>(std::stoul(std::string(hex.substr(i, 2)), nullptr, 16)));
        }

        return bytes;
    }

    // libFLAC 1.4.3: 960 stereo frames at 48000 Hz, signed PCM16 (1000 left, -2000 right).
    std::vector<uint8_t> Flac()
    {
        return BytesOf(
            "664c614300000022100010000000100000100bb802f0000003c09bf6bd9cc5a10655125d927e2b6ff8f68400002820000000726566"
            "6572656e6365206c6962464c414320312e342e3320323032333036323300000000fff87a180003bfab01207d011f838b4a");
    }

    // libFLAC 1.5.0: Flac()'s format and length, silent.
    std::vector<uint8_t> SilentFlac()
    {
        return BytesOf(
            "664c614300000022100010000000100000100bb802f0000003c0f2588652aee084985b858efac30352b98400002820000000726566"
            "6572656e6365206c6962464c414320312e352e3020323032353032313100000000fff87a180003bfab0000000000001943");
    }

    std::vector<uint8_t> Original(uint32_t frames = 441)
    {
        std::vector<uint8_t> wave;
        const auto word = [&wave](uint32_t value, int bytes)
        {
            for (int i = 0; i < bytes; ++i)
            {
                wave.push_back(static_cast<uint8_t>(value >> (8 * i)));
            }
        };

        const auto tag = [&wave](std::string_view text) { wave.insert(wave.end(), text.begin(), text.end()); };
        tag("RIFF");
        word(36 + frames, 4);
        tag("WAVEfmt ");
        word(16, 4);
        word(1, 2);
        word(1, 2);
        word(22050, 4);
        word(22050, 4);
        word(1, 2);
        word(8, 2);
        tag("data");
        word(frames, 4);
        wave.resize(44 + frames, 128);
        return wave;
    }

    /// <summary>The mixer's rate: a stream at it plays sample for sample, so its mix shows each frame exactly.</summary>
    constexpr uint32_t RampRate = MCAudio::OutputRate;
    /// <summary>The frames of a quarter second and of a timer tick (50 ms) at the mixer's rate.</summary>
    constexpr size_t QuarterSecond = RampRate / 4;
    constexpr size_t TickFrames = RampRate / 20;

    /// <summary>The left sample of a ramp's frame <paramref name="frame"/> (never 0, so silence shows); its right is
    /// the negation.</summary>
    int16_t RampSample(size_t frame)
    {
        constexpr size_t Steps = 30000;
        return static_cast<int16_t>(frame % Steps + 1);
    }

    /// <summary>A 16-bit stereo wave at the mixer's rate of <paramref name="frames"/> ramp frames (RampSample).</summary>
    std::vector<uint8_t> Ramp(uint32_t frames)
    {
        std::vector<uint8_t> wave;
        const auto word = [&wave](uint32_t value, int bytes)
        {
            for (int i = 0; i < bytes; ++i)
            {
                wave.push_back(static_cast<uint8_t>(value >> (8 * i)));
            }
        };

        const auto tag = [&wave](std::string_view text) { wave.insert(wave.end(), text.begin(), text.end()); };
        tag("RIFF");
        word(36 + frames * 4, 4);
        tag("WAVEfmt ");
        word(16, 4);
        word(1, 2);
        word(2, 2);
        word(RampRate, 4);
        word(RampRate * 4, 4);
        word(4, 2);
        word(16, 2);
        tag("data");
        word(frames * 4, 4);

        for (uint32_t frame = 0; frame < frames; ++frame)
        {
            const auto left = static_cast<uint16_t>(RampSample(frame));
            word(left, 2);
            word(static_cast<uint16_t>(-static_cast<int16_t>(left)), 2);
        }

        return wave;
    }

    /// <summary>
    /// Signed 16-bit stereo PCM at the mixer's rate: <paramref name="frames"/> frames of a 1 kHz tone at
    /// <paramref name="amplitude"/> of full scale, alike on both sides (whole periods in every 48 frames).
    /// </summary>
    std::vector<uint8_t> Tone(size_t frames, float amplitude)
    {
        constexpr double ToneHz = 1000.0;
        constexpr double FullScale = 32767.0;
        std::vector<uint8_t> pcm;
        pcm.reserve(4 * frames);

        for (size_t frame = 0; frame < frames; ++frame)
        {
            const double phase = 2.0 * std::numbers::pi * ToneHz * static_cast<double>(frame) / RampRate;
            const auto sample =
                static_cast<uint16_t>(static_cast<int16_t>(std::lround(amplitude * FullScale * std::sin(phase))));

            for (int side = 0; side < 2; ++side)
            {
                pcm.push_back(static_cast<uint8_t>(sample));
                pcm.push_back(static_cast<uint8_t>(sample >> 8));
            }
        }

        return pcm;
    }

    /// <summary>
    /// Mixes <paramref name="frames"/> frames and counts those that are a ramp of <paramref name="length"/> frames,
    /// looping, from its frame <paramref name="first"/> on (or silence, with no <paramref name="first"/>), in order.
    /// </summary>
    size_t MixedAsRamp(MCAudio& mixer, size_t frames, std::optional<size_t> first, size_t length)
    {
        std::vector<float> out(2 * frames);
        mixer.Render(out);
        size_t matching = 0;

        for (size_t frame = 0; frame < frames; ++frame)
        {
            const float left = first.has_value() ? RampSample((*first + frame) % length) / 32768.0f : 0.0f;
            matching += out[2 * frame] == left && out[2 * frame + 1] == -left;
        }

        return matching;
    }

    void Write(const std::filesystem::path& path, std::span<const uint8_t> bytes)
    {
        std::filesystem::create_directories(path.parent_path());
        std::ofstream file(path, std::ios::binary);
        file.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    }

    /// <summary>A pack in its own temporary folder with HD audio on; the folder, setting and pack go back after.</summary>
    struct Fixture
    {
        int PreviousSetting = GHdAudio;
        std::filesystem::path Root =
            std::filesystem::temp_directory_path() /
            std::format("mc_tests_hd_audio_{}", std::chrono::steady_clock::now().time_since_epoch().count());
        Fixture()
        {
            GHdAudio = HdAudioOn;
            MCHdArt::SetPackFolder(Root);
            Config();
        }

        ~Fixture()
        {
            GHdAudio = PreviousSetting;
            MCHdArt::SetPackFolder({});
            MCHdAudio::Forget();
            std::error_code error;
            std::filesystem::remove_all(Root, error);
        }

        /// <summary>Writes the pack's audio.cfg of <paramref name="format"/> and forgets what was found.</summary>
        void Config(int format = 1)
        {
            const std::string cfg = std::format("FITini\n[HDAudioPack]\nl Format={}\nFITend\n", format);
            Write(Root / "audio/audio.cfg", std::span(reinterpret_cast<const uint8_t*>(cfg.data()), cfg.size()));
            MCHdAudio::Forget();
        }

        std::filesystem::path Sample(std::span<const uint8_t> wave)
        {
            return Root / "audio/samples" / (MCHdAudio::SampleKey(wave) + ".flac");
        }
    };
}

TEST_CASE("HD audio: FLAC decoding, seeking and corrupt input")
{
    Fixture fixture;
    const auto path = fixture.Root / "fixture.flac";
    Write(path, Flac());
    auto flac = MCFlac::Open(path);
    CHECK(flac != nullptr);

    if (!flac)
    {
        return;
    }

    CHECK_EQ(flac->Frames(), uint64_t{960});
    CHECK_EQ(flac->Format().Rate, uint32_t{48000});
    CHECK_EQ(flac->Format().Channels, uint16_t{2});
    CHECK(flac->Validate());
    CHECK(flac->CheckEnd());
    std::array<uint8_t, 4> first{};
    CHECK_EQ(flac->Read(first), size_t{4});
    CHECK_EQ(first[0], uint8_t{0xe8});
    CHECK(flac->Seek(959));
    std::array<uint8_t, 8> pcm{};
    CHECK_EQ(flac->Read(pcm), size_t{4});
    CHECK_EQ(pcm[0], uint8_t{0xe8});
    CHECK_EQ(pcm[1], uint8_t{0x03});
    CHECK_EQ(pcm[2], uint8_t{0x30});
    CHECK_EQ(pcm[3], uint8_t{0xf8});
    CHECK(!flac->Seek(960));
    auto broken = Flac();
    broken.resize(broken.size() - 3);
    Write(path, broken);
    // The header is whole, so the file opens; both checks find its end missing.
    flac = MCFlac::Open(path);
    REQUIRE(flac != nullptr);
    CHECK(!flac->Validate());
    CHECK(!flac->CheckEnd());
    Write(path, Original());
    CHECK(MCFlac::Open(path) == nullptr);
}

TEST_CASE("HD audio: PCM identity ignores unrelated trailing allocation bytes")
{
    auto wave = Original();
    const auto key = MCHdAudio::SampleKey(wave);
    CHECK_EQ(key.size(), size_t{16});
    wave.resize(wave.size() + 40, 99);
    CHECK_EQ(MCHdAudio::SampleKey(wave), key);
    wave[44] = 129;
    CHECK(MCHdAudio::SampleKey(wave) != key);
    CHECK(MCHdAudio::SampleKey({}).empty());
}

TEST_CASE("HD audio: sample substitution keeps duration, pan, volume, frequency and loops")
{
    Fixture fixture;
    Write(fixture.Sample(Original()), Flac());
    MCSoundResource resource(Original());
    CHECK_EQ(resource.Format.nSamplesPerSec, uint32_t{48000});
    CHECK_EQ(resource.Format.nChannels, uint16_t{2});
    CHECK_EQ(resource.WaveSize, uint32_t{3840});
    auto mixer = MCAudio::CreateSilent();
    auto buffer = mixer->CreateBuffer({48000, 2, 16}, resource.WaveData());
    CHECK(buffer.has_value());

    if (!buffer)
    {
        return;
    }

    (*buffer)->SetVolume(-600);
    (*buffer)->SetPan(-10000);
    (*buffer)->SetFrequency(96000);
    (*buffer)->Play(false);
    std::vector<float> out(962);
    mixer->Render(out);
    CHECK(!(*buffer)->IsPlaying());
    CHECK(out[0] > 0.0f);
    CHECK_EQ(out[1], 0.0f);
    (*buffer)->SetFrequency(0);
    (*buffer)->Play(true);
    mixer->Render(out);
    CHECK((*buffer)->IsPlaying());
}

TEST_CASE("HD audio: missing, future, corrupt and wrong-length entries keep the original")
{
    Fixture fixture;
    Write(fixture.Sample(Original()), {});
    MCSoundResource missing(Original());
    CHECK_EQ(missing.WaveSize, uint32_t{441});
    Write(fixture.Sample(Original()), Flac());
    fixture.Config(2);
    MCSoundResource future(Original());
    CHECK_EQ(future.WaveSize, uint32_t{441});
    fixture.Config();
    Write(fixture.Sample(Original(882)), Flac());
    MCSoundResource wrong(Original(882));
    CHECK_EQ(wrong.Format.nSamplesPerSec, uint32_t{22050});
    auto broken = Flac();
    broken.resize(broken.size() - 4);
    Write(fixture.Sample(Original()), broken);
    MCHdAudio::Forget();
    MCSoundResource corrupt(Original());
    CHECK_EQ(corrupt.WaveSize, uint32_t{441});
}

TEST_CASE("HD audio: music selection, streaming silence and short seamless loops")
{
    Fixture fixture;
    const auto source = fixture.Root / "MUSIC02.WAV";
    Write(source, Original());
    const auto music = fixture.Root / "audio/music/stereo/MUSIC02.flac";
    Write(music, Flac());
    CHECK(MCHdAudio::Music("data\\sound\\music02.wav").has_value());
    CHECK(!MCHdAudio::Music("../../arbitrary.wav").has_value());
    MCSoundResource stream(MCSoundResourceType::Stream, source.string());
    CHECK_EQ(stream.Format.nSamplesPerSec, uint32_t{48000});
    CHECK_EQ(stream.DurationMs, uint32_t{20});
    CHECK_EQ(stream.WaveSize, uint32_t{0});
    std::vector<uint8_t> block(3840 * 5);
    CHECK_EQ(stream.Read(block, true), uint32_t{19200});

    for (size_t i = 0; i < block.size(); i += 4)
    {
        CHECK_EQ(block[i], uint8_t{0xe8});
        CHECK_EQ(block[i + 2], uint8_t{0x30});
    }

    stream.Rewind();
    stream.Read(block, false);
    CHECK_EQ(block[3840], uint8_t{0});
    // ORCHESTRAL takes the pack's orchestral music where it has some, its stereo music elsewhere; OFF the original.
    // The preferences offer ORCHESTRAL only once the pack has orchestral music.
    GHdAudio = HdAudioOrchestral;
    CHECK(!MCHdAudio::HasOrchestral());
    // Compared normalised: Windows writes the pack's path with its own separators.
    CHECK_EQ(MCHdAudio::Music(source.string())->lexically_normal().string(), music.lexically_normal().string());
    Write(fixture.Root / "audio/music/orchestral/MUSIC02.flac", Flac());
    MCHdAudio::Forget();
    CHECK(MCHdAudio::HasOrchestral());
    CHECK(MCHdAudio::Music(source.string())->parent_path().filename() == "orchestral");
    GHdAudio = HdAudioOff;
    CHECK(!MCHdAudio::Music(source.string()).has_value());
    MCSoundResource original(MCSoundResourceType::Stream, source.string());
    CHECK_EQ(original.Format.nSamplesPerSec, uint32_t{22050});
}

TEST_CASE("HD audio: an absent audio configuration disables otherwise valid replacements")
{
    Fixture fixture;
    const auto disabled = fixture.Root / "no_config";
    Write(disabled / "audio/samples" / (MCHdAudio::SampleKey(Original()) + ".flac"), Flac());
    Write(disabled / "audio/music/stereo/MUSIC02.flac", Flac());
    MCHdArt::SetPackFolder(disabled);
    CHECK(!MCHdAudio::PackReadable());
    CHECK(MCHdAudio::Sample(Original()) == nullptr);
    CHECK(!MCHdAudio::Music("MUSIC02.WAV").has_value());
    MCSoundResource resource(Original());
    CHECK_EQ(resource.Format.nSamplesPerSec, uint32_t{22050});
    CHECK_EQ(resource.WaveSize, uint32_t{441});
}

TEST_CASE("HD audio: corrupt and wrong-duration music fall back before playback")
{
    Fixture fixture;
    const auto source = fixture.Root / "MUSIC02.WAV";
    const auto music = fixture.Root / "audio/music/stereo/MUSIC02.flac";
    Write(source, Original());
    auto corrupt = Flac();
    corrupt.resize(corrupt.size() - 4);
    Write(music, corrupt);
    MCSoundResource broken(MCSoundResourceType::Stream, source.string());
    CHECK_EQ(broken.Format.nSamplesPerSec, uint32_t{22050});
    CHECK_EQ(broken.DurationMs, uint32_t{20});
    Write(music, Flac());
    Write(source, Original(882));
    MCSoundResource wrongLength(MCSoundResourceType::Stream, source.string());
    CHECK_EQ(wrongLength.Format.nSamplesPerSec, uint32_t{22050});
    CHECK_EQ(wrongLength.DurationMs, uint32_t{40});
}

/// <summary>
/// Port-only (Redux HD's fan campaigns, SPEC-campaigns.md): a music track's loose FLAC of its name plays in place of
/// its WAV, as a fan campaign's package carries its music: alone, over a WAV (the package's over the install's), and
/// opened ahead; one that won't play leaves the WAV; HD's music never stands in for it, as it does for the WAV.
/// </summary>
TEST_CASE("music: a track's loose FLAC plays in place of its WAV, as a fan campaign's package carries it")
{
    Fixture fixture;
    const std::string wave = (fixture.Root / "MUSIC48.WAV").string();
    const std::filesystem::path flac = fixture.Root / "MUSIC48.flac";
    constexpr uint32_t FlacRate = 48000;
    constexpr uint32_t WaveRate = 22050;
    constexpr uint8_t FlacFirst = 0xe8;
    constexpr size_t FlacBytes = 3840;
    const auto first = [](MCSoundResource& stream)
    {
        std::vector<uint8_t> block(FlacBytes);
        stream.Read(block, false);
        return block[0];
    };

    CHECK(!MCSoundResource::MusicExists(wave));
    Write(flac, Flac());
    CHECK(MCSoundResource::MusicExists(wave));
    CHECK(!MCSoundResource::FlacInPlaceOf((fixture.Root / "MUSIC48.PAK").string()).has_value());
    {
        MCSoundResource stream(MCSoundResourceType::Stream, wave);
        CHECK_EQ(stream.Format.nSamplesPerSec, FlacRate);
        CHECK_EQ(stream.DurationMs, uint32_t{20});
        std::vector<uint8_t> block(FlacBytes);
        CHECK_EQ(stream.Read(block, false), uint32_t{FlacBytes});
        CHECK_EQ(block[0], FlacFirst);
        CHECK_EQ(block[2], uint8_t{0x30});
    }

    Write(fixture.Root / "MUSIC48.WAV", Original());
    CHECK_EQ(MCSoundResource(MCSoundResourceType::Stream, wave).Format.nSamplesPerSec, FlacRate);

    // Each stream on the FLAC is closed before the file is written again or removed, which Windows refuses while a
    // stream holds it open.
    {
        const std::shared_ptr<MCSoundResource> ahead = MCSoundResource::OpenAhead(wave, std::nullopt);
        REQUIRE(ahead != nullptr);
        CHECK_EQ(ahead->Format.nSamplesPerSec, FlacRate);
        CHECK_EQ(ahead->DurationMs, uint32_t{20});
    }

    auto broken = Flac();
    broken.resize(broken.size() - 3);
    Write(flac, broken);
    const MCSoundResource fallback(MCSoundResourceType::Stream, wave);
    CHECK_EQ(fallback.Format.nSamplesPerSec, WaveRate);
    CHECK_EQ(fallback.DurationMs, uint32_t{20});

    // HD's music of its name and length stands in for the WAV, never for the track's own FLAC (music a campaign
    // changed), opened or ahead.
    Write(flac, Flac());
    Write(fixture.Root / "audio/music/stereo/MUSIC48.flac", SilentFlac());
    MCHdAudio::Forget();
    REQUIRE(MCHdAudio::Music(wave).has_value());
    {
        MCSoundResource own(MCSoundResourceType::Stream, wave);
        CHECK_EQ(first(own), FlacFirst);
        const std::shared_ptr<MCSoundResource> ownAhead = MCSoundResource::OpenAhead(wave, MCHdAudio::Music(wave));
        REQUIRE(ownAhead != nullptr);
        CHECK_EQ(first(*ownAhead), FlacFirst);
    }

    std::filesystem::remove(flac);
    MCSoundResource hd(MCSoundResourceType::Stream, wave);
    CHECK_EQ(hd.Format.nSamplesPerSec, FlacRate);
    CHECK_EQ(first(hd), uint8_t{0});
}

TEST_CASE("HD audio: a music track's end is checked once a file, ahead as the sounds are prepared")
{
    Fixture fixture;
    const auto source = fixture.Root / "MUSIC02.WAV";
    const auto music = fixture.Root / "audio/music/stereo/MUSIC02.flac";
    const auto cutCopy = fixture.Root / "cut.flac";
    Write(source, Original());
    Write(music, Flac());
    auto cut = Flac();
    cut.resize(cut.size() - 4);
    Write(cutCopy, cut);

    // Checked ahead (the names without a replacement, as the sound file's NONE, are passed over): asked again, the
    // answer is the check's, whatever reader is handed in (a cut-short one here would fail its own check).
    const std::array names = {std::string("MUSIC02"), std::string("NONE"), std::string("MUSIC02")};
    MCHdAudio::Prepare({}, names);
    MCHdAudio::FinishPreparing();
    const std::unique_ptr<MCFlac> cutReader = MCFlac::Open(cutCopy);
    REQUIRE(cutReader != nullptr);
    CHECK(!cutReader->CheckEnd());
    CHECK(MCHdAudio::MusicEndPlays(music, *cutReader));
    MCSoundResource played(MCSoundResourceType::Stream, source.string());
    CHECK_EQ(played.Format.nSamplesPerSec, uint32_t{48000});

    // The file changed: checked again, now.
    Write(music, cut);
    const std::unique_ptr<MCFlac> again = MCFlac::Open(music);
    REQUIRE(again != nullptr);
    CHECK(!MCHdAudio::MusicEndPlays(music, *again));
    MCSoundResource fellBack(MCSoundResourceType::Stream, source.string());
    CHECK_EQ(fellBack.Format.nSamplesPerSec, uint32_t{22050});
}

TEST_CASE("HD audio: OFF plays the game's own sounds with a pack in place")
{
    Fixture fixture;
    Write(fixture.Sample(Original()), Flac());
    const auto source = fixture.Root / "MUSIC02.WAV";
    Write(source, Original());
    Write(fixture.Root / "audio/music/stereo/MUSIC02.flac", Flac());
    GHdAudio = HdAudioOff;
    CHECK(MCHdAudio::PackReadable());
    CHECK(MCHdAudio::Sample(Original()) == nullptr);
    MCSoundResource sample(Original());
    CHECK_EQ(sample.Format.nSamplesPerSec, uint32_t{22050});
    CHECK_EQ(sample.WaveSize, uint32_t{441});
    MCSoundResource stream(MCSoundResourceType::Stream, source.string());
    CHECK_EQ(stream.Format.nSamplesPerSec, uint32_t{22050});
}

TEST_CASE("HD audio: a sample played again comes from memory, and a wave without one is remembered too")
{
    Fixture fixture;
    Write(fixture.Sample(Original()), Flac());
    const auto first = MCHdAudio::Sample(Original());
    REQUIRE(first != nullptr);
    CHECK_EQ(first->Pcm.size(), size_t{3840});

    // With the file gone, the decoded copy still plays: nothing is read from disk again, and it isn't copied.
    std::filesystem::remove(fixture.Sample(Original()));
    CHECK(MCHdAudio::Sample(Original()) == first);
    MCSoundResource again(Original());
    CHECK_EQ(again.WaveSize, uint32_t{3840});
    CHECK(again.WaveData().data() == first->Pcm.data());
    CHECK(again.SharedWaveData().get() == &first->Pcm);

    // Given the wave's id, kept by its caller (the sound system keeps each loaded bite's), it isn't hashed again: the
    // id finds it, whatever the bytes.
    const std::optional<uint64_t> id = MCHdAudio::SampleId(Original());
    REQUIRE(id.has_value());
    CHECK(MCHdAudio::SampleId(Original(882)) != id);
    CHECK(!MCHdAudio::SampleId({}).has_value());
    CHECK(MCHdAudio::Sample(Original(882), id) == first);
    MCSoundResource byId(Original(882), id);
    CHECK(byId.WaveData().data() == first->Pcm.data());

    // A buffer plays it where it is; written to, it takes a copy of its own, and the decoded samples stay as they are.
    auto mixer = MCAudio::CreateSilent();
    auto buffer = mixer->CreateBuffer(first->Format, again.SharedWaveData());
    REQUIRE(buffer.has_value());
    CHECK_EQ((*buffer)->Size(), uint32_t{3840});
    (*buffer)->Play(false);
    std::vector<float> out(2 * 960);
    mixer->Render(out);
    CHECK_EQ(out[0], 1000.0f / 32768.0f);
    CHECK_EQ(out[2 * 959 + 1], -2000.0f / 32768.0f);
    (*buffer)->Write(0, std::vector<uint8_t>(4, 0));
    CHECK_EQ((*buffer)->Size(), uint32_t{3840});
    CHECK_EQ(first->Pcm[0], uint8_t{0xe8});
    (*buffer)->SetCurrentPosition(0);
    (*buffer)->Play(false);
    mixer->Render(out);
    CHECK_EQ(out[0], 0.0f);
    CHECK_EQ(out[2], 1000.0f / 32768.0f);

    // A wave the pack has nothing for stays without one when a file appears, until the pack is looked at again.
    CHECK(MCHdAudio::Sample(Original(882)) == nullptr);
    Write(fixture.Sample(Original(882)), Flac());
    CHECK(MCHdAudio::Sample(Original(882)) == nullptr);
    MCHdAudio::Forget();
    CHECK(MCHdAudio::Sample(Original()) == nullptr);
}

/// <summary>
/// The sounds that play the moment they are asked for are decoded ahead on a thread of their own (Prepare), and kept:
/// their first plays read nothing. One played before its turn is decoded as it plays, the same sound. With HD audio
/// off there is nothing to prepare.
/// </summary>
TEST_CASE("HD audio: sounds handed over ahead are decoded on a thread of their own, the same as decoded as they play")
{
    Fixture fixture;
    // Three 20 ms waves (the fixture's length), the third without a replacement.
    auto second = Original();
    second[44] = 129;
    auto third = Original();
    third[44] = 130;
    Write(fixture.Sample(Original()), Flac());
    Write(fixture.Sample(second), Flac());
    CHECK(!MCHdAudio::Prepared());
    MCHdAudio::Prepare({Original(), second, third});
    CHECK(MCHdAudio::Prepared());
    // Played at once: decoded here, or waited for while the thread is on it.
    const std::shared_ptr<const MCHdAudio::Decoded> early = MCHdAudio::Sample(second);
    REQUIRE(early != nullptr);
    CHECK_EQ(early->Pcm.size(), size_t{3840});
    MCHdAudio::FinishPreparing();
    CHECK(MCHdAudio::Sample(second) == early);

    // The others were decoded ahead: with the files gone, they still play (and the one the pack hasn't stays without).
    std::filesystem::remove(fixture.Sample(Original()));
    std::filesystem::remove(fixture.Sample(second));
    const std::shared_ptr<const MCHdAudio::Decoded> ahead = MCHdAudio::Sample(Original());
    REQUIRE(ahead != nullptr);
    CHECK(ahead->Pcm == early->Pcm);
    CHECK(MCHdAudio::Sample(third) == nullptr);

    // A new look at the pack forgets them; with HD audio off there is nothing to prepare.
    MCHdAudio::Forget();
    CHECK(!MCHdAudio::Prepared());
    GHdAudio = HdAudioOff;
    CHECK(MCHdAudio::Prepared());
    MCHdAudio::Prepare({Original()});
    MCHdAudio::FinishPreparing();
    GHdAudio = HdAudioOn;
    CHECK(!MCHdAudio::Prepared());
}

/// <summary>
/// A radio message's speech has its replacement decoded ahead as the message is queued, behind its static: by the time
/// it plays, it is decoded.
/// </summary>
TEST_CASE("HD audio: a queued radio message's speech is decoded ahead, behind its static")
{
    Fixture fixture;
    Write(fixture.Sample(Original()), Flac());
    MCTestContextScope scope;
    scope.Context().SetAudio(std::make_unique<MCNullAudioDevice>());
    scope.Context().SetSoundSystem(std::make_unique<MCSoundSystem>());
    const std::shared_ptr<MCSoundSystem> sound = SoundSystem();
    const auto pilot = std::make_shared<MCMechWarrior>();
    auto message = std::make_unique<MCRadioMessage>();
    message->Pilot = pilot;
    message->Priority = 2;
    message->Fragments.push_back(Original());
    CHECK(sound->QueueRadioMessage(std::move(message)));
    MCHdAudio::FinishPreparing();
    std::filesystem::remove(fixture.Sample(Original()));
    const std::shared_ptr<const MCHdAudio::Decoded> speech = MCHdAudio::Sample(Original());
    REQUIRE(speech != nullptr);
    CHECK_EQ(speech->Pcm.size(), size_t{3840});
    sound->PurgeSoundSystem();
}

TEST_CASE("HD audio: HD music streams through a sound channel's ring, looping")
{
    Fixture fixture;
    const auto source = fixture.Root / "MUSIC02.WAV";
    Write(source, Original());
    Write(fixture.Root / "audio/music/stereo/MUSIC02.flac", Flac());
    MCTestContextScope scope;
    MCNullAudioDevice& device = scope.Context().SetAudio(std::make_unique<MCNullAudioDevice>());
    MCSoundRenderer& renderer = MCSoundRenderer::Install(2);
    const std::shared_ptr<MCSoundResource> music =
        renderer.CreateResource(MCSoundResourceType::Stream, source.string());
    REQUIRE(music != nullptr);
    CHECK_EQ(music->Format.nSamplesPerSec, uint32_t{48000});
    CHECK_EQ(music->Format.nChannels, uint16_t{2});

    // The ring holds seconds of a 20 ms track: it is filled by looping, and serviced as it plays.
    renderer.SetChannelLooping(1, true);
    renderer.Play(1, music);
    CHECK_CALLED(device.Played, 1);
    CHECK(renderer.IsPlaying(1));

    for (int32_t update = 0; update < 10; ++update)
    {
        renderer.ServiceStreams();
    }

    CHECK(renderer.IsPlaying(1));
    renderer.Stop(1);
    renderer.DestroyResource(*music);
    MCSoundRenderer::Uninstall();
}

/// <summary>
/// A music change primes only a quarter second of the stream's 4 s ring on the game's thread (the original filled all
/// of it there); the rest of the ring stays silent until the timer thread's next tick fills it.
/// </summary>
TEST_CASE("HD audio: a music change primes a quarter second of the ring, and the pack's music no more")
{
    Fixture fixture;
    const auto source = fixture.Root / "MUSIC02.WAV";
    Write(source, Ramp(RampRate * 6));
    const auto music = fixture.Root / "audio/music/stereo/MUSIC02.flac";
    MCTestContextScope scope;
    scope.Context().SetAudio(std::make_unique<MCNullAudioDevice>());
    MCSoundRenderer& renderer = MCSoundRenderer::Install(2);
    MCAudio& mixer = renderer.Mixer();
    renderer.SetChannelLooping(1, true);

    // The game's music: a quarter second, then the silence of the ring not yet filled.
    const std::shared_ptr<MCSoundResource> original =
        renderer.CreateResource(MCSoundResourceType::Stream, source.string());
    renderer.Play(1, original);
    CHECK_EQ(MixedAsRamp(mixer, QuarterSecond, 0, RampRate * 6), QuarterSecond);
    CHECK_EQ(MixedAsRamp(mixer, TickFrames, std::nullopt, 1), TickFrames);
    renderer.Stop(1);
    renderer.DestroyResource(*original);

    // The pack's music likewise (its fixture is 20 ms of a constant 1000, -2000, looped, for a 20 ms original).
    Write(source, Original());
    Write(music, Flac());
    const std::shared_ptr<MCSoundResource> hd = renderer.CreateResource(MCSoundResourceType::Stream, source.string());
    REQUIRE_EQ(hd->Format.nSamplesPerSec, uint32_t{48000});
    renderer.Play(1, hd);
    std::vector<float> out(2 * (QuarterSecond + TickFrames));
    mixer.Render(out);
    size_t heard = 0;

    for (size_t frame = 0; frame < QuarterSecond + TickFrames; ++frame)
    {
        heard += out[2 * frame] == 1000.0f / 32768.0f && out[2 * frame + 1] == -2000.0f / 32768.0f;
    }

    CHECK_EQ(heard, QuarterSecond);
    renderer.Stop(1);
    renderer.DestroyResource(*hd);
    MCSoundRenderer::Uninstall();
}

/// <summary>
/// A stream filled at the timer's ticks plays seamlessly: every frame of the music in order, round the 4 s ring and
/// round the music's own loop, whether the ticks come every 50 ms or the end checks every 550 ms.
/// </summary>
TEST_CASE("HD audio: a stream filled at the timer's ticks plays every frame in order, round its ring and its loop")
{
    Fixture fixture;
    constexpr uint32_t Frames = RampRate * 6;
    const auto source = fixture.Root / "RAMP.WAV";
    Write(source, Ramp(Frames));
    MCTestContextScope scope;
    scope.Context().SetAudio(std::make_unique<MCNullAudioDevice>());
    MCSoundRenderer& renderer = MCSoundRenderer::Install(2);
    MCAudio& mixer = renderer.Mixer();
    const std::shared_ptr<MCSoundResource> music =
        renderer.CreateResource(MCSoundResourceType::Stream, source.string());
    renderer.SetChannelLooping(1, true);
    renderer.Play(1, music);

    // 15 s: nearly four laps of the ring and two and a half of the music; the ends are checked every 11th tick.
    constexpr int32_t Ticks = 300;
    size_t played = 0;
    size_t inOrder = 0;

    for (int32_t tick = 0; tick < Ticks; ++tick)
    {
        inOrder += MixedAsRamp(mixer, TickFrames, played, Frames);
        played += TickFrames;
        renderer.ServiceStreams(tick % 11 == 10);
    }

    CHECK_EQ(inOrder, played);
    CHECK(renderer.IsPlaying(1));
    renderer.Stop(1);
    renderer.DestroyResource(*music);
    MCSoundRenderer::Uninstall();
}

namespace
{
    /// <summary>Counts the calling thread's first uses as the game's in play, while it lives.</summary>
    struct MCCountedPlay
    {
        MCCountedPlay() { MCFirstUses::PlayStarted(); }
        ~MCCountedPlay() { MCFirstUses::PlayEnded(); }
        MCCountedPlay(const MCCountedPlay&) = delete;
        MCCountedPlay& operator=(const MCCountedPlay&) = delete;
    };
}

/// <summary>
/// Port-only (the workspace's SPEC-first-use.md: music): a track opened ahead (MCSoundResource::OpenAhead, as
/// MCMusicAhead opens them) starts playing with nothing opened or read on the game's thread, its prime taken from
/// memory, then plays every frame in order round the ring and round its own loop, its file read on from the prime's end
/// and again from its start; a track opened as it plays opens and reads its file there.
/// </summary>
TEST_CASE(
    "HD audio: music opened ahead starts reading nothing, then plays every frame in order round its ring and loop")
{
    Fixture fixture;
    constexpr uint32_t Frames = RampRate * 6;
    const auto source = fixture.Root / "RAMP.WAV";
    Write(source, Ramp(Frames));
    MCTestContextScope scope;
    scope.Context().SetAudio(std::make_unique<MCNullAudioDevice>());
    MCSoundRenderer& renderer = MCSoundRenderer::Install(2);
    MCAudio& mixer = renderer.Mixer();
    renderer.SetChannelLooping(1, true);

    // The control: opened as it plays, the game's thread opens and reads the file.
    {
        const MCCountedPlay play;
        const std::shared_ptr<MCSoundResource> opened =
            renderer.CreateResource(MCSoundResourceType::Stream, source.string());
        renderer.Play(1, opened);
        CHECK(!MCFirstUses::Take().empty());
        renderer.Stop(1);
        renderer.DestroyResource(*opened);
    }

    const std::shared_ptr<MCSoundResource> music = MCSoundResource::OpenAhead(source.string(), std::nullopt);
    REQUIRE(music != nullptr);
    CHECK_EQ(music->PrimedBytes(), size_t{MCSoundChannel::PrimeBytes(music->Format)});

    {
        const MCCountedPlay play;
        renderer.Play(1, renderer.Adopt(music));

        for (const MCFirstUse& use : MCFirstUses::Take())
        {
            FAIL_CHECK(std::format("the game's thread at its start: {} {}", MCFirstUses::KindName(use.Kind), use.What));
        }
    }

    // 15 s: nearly four laps of the ring and two and a half of the music; the ends are checked every 11th tick.
    constexpr int32_t Ticks = 300;
    size_t played = 0;
    size_t inOrder = 0;

    for (int32_t tick = 0; tick < Ticks; ++tick)
    {
        inOrder += MixedAsRamp(mixer, TickFrames, played, Frames);
        played += TickFrames;
        renderer.ServiceStreams(tick % 11 == 10);
    }

    CHECK_EQ(inOrder, played);
    renderer.Stop(1);
    renderer.DestroyResource(*music);
    MCSoundRenderer::Uninstall();
}

/// <summary>
/// Port-only (the workspace's SPEC-first-use.md: music): MCMusicAhead holds the tracks handed to it, gives each once
/// opened, opens it again behind the one taken, opens it again for the HD audio setting the player changed to, and
/// lets them all go; a track opened ahead with the pack's music plays it, from its prime on.
/// </summary>
TEST_CASE("HD audio: music held ahead is taken once opened, opened again behind it and for a changed setting")
{
    Fixture fixture;
    const auto source = fixture.Root / "MUSIC02.WAV";
    Write(source, Original());
    Write(fixture.Root / "audio/music/stereo/MUSIC02.flac", Flac());
    const std::string name = source.string();
    const std::vector<std::string> names{name};
    MCMusicAhead::Hold(names);
    MCMusicAhead::FinishHolding();
    std::shared_ptr<MCSoundResource> held = MCMusicAhead::Take(name);
    REQUIRE(held != nullptr);
    CHECK_EQ(held->Format.nSamplesPerSec, uint32_t{48000});
    CHECK(held->PrimedBytes() > 0);
    CHECK(MCMusicAhead::Take(fixture.Root.string() + "/MUSIC03.WAV") == nullptr);
    // The one opened behind it, before the test's game context comes and goes.
    MCMusicAhead::FinishHolding();

    // The pack's music from the prime on (its fixture: 20 ms of a constant 1000, -2000, looped).
    {
        MCTestContextScope scope;
        scope.Context().SetAudio(std::make_unique<MCNullAudioDevice>());
        MCSoundRenderer& renderer = MCSoundRenderer::Install(2);
        renderer.SetChannelLooping(1, true);
        renderer.Play(1, renderer.Adopt(held));
        std::vector<float> out(2 * (QuarterSecond + TickFrames));
        renderer.Mixer().Render(out);
        size_t heard = 0;

        for (size_t frame = 0; frame < QuarterSecond + TickFrames; ++frame)
        {
            heard += out[2 * frame] == 1000.0f / 32768.0f && out[2 * frame + 1] == -2000.0f / 32768.0f;
        }

        CHECK_EQ(heard, QuarterSecond);
        renderer.Stop(1);
        renderer.DestroyResource(*held);
        MCSoundRenderer::Uninstall();
    }

    // Another opened behind the one taken.
    held = MCMusicAhead::Take(name);
    REQUIRE(held != nullptr);
    CHECK_EQ(held->Format.nSamplesPerSec, uint32_t{48000});

    // With HD audio turned off since it was opened, the one held is let go of, and the original's opened in its place.
    MCMusicAhead::FinishHolding();
    GHdAudio = HdAudioOff;
    CHECK(MCMusicAhead::Take(name) == nullptr);
    MCMusicAhead::FinishHolding();
    held = MCMusicAhead::Take(name);
    REQUIRE(held != nullptr);
    CHECK_EQ(held->Format.nSamplesPerSec, uint32_t{22050});

    // A track no longer handed over, and every track at the end, is let go of.
    MCMusicAhead::FinishHolding();
    MCMusicAhead::Hold({});
    CHECK(MCMusicAhead::Take(name) == nullptr);
    MCMusicAhead::Hold(names);
    MCMusicAhead::FinishHolding();
    MCMusicAhead::LetGo();
    CHECK(MCMusicAhead::Take(name) == nullptr);
}

/// <summary>
/// A fill that comes after the prime has played out (a timer starved of the processor) doesn't leave the ring a lap
/// behind: after a short silence the music goes on from where the prime ended, and on seamlessly.
/// </summary>
TEST_CASE("HD audio: a stream's fill coming after its prime played out goes on after a moment's silence")
{
    Fixture fixture;
    constexpr uint32_t Frames = RampRate * 6;
    const auto source = fixture.Root / "RAMP.WAV";
    Write(source, Ramp(Frames));
    MCTestContextScope scope;
    scope.Context().SetAudio(std::make_unique<MCNullAudioDevice>());
    MCSoundRenderer& renderer = MCSoundRenderer::Install(2);
    MCAudio& mixer = renderer.Mixer();
    const std::shared_ptr<MCSoundResource> music =
        renderer.CreateResource(MCSoundResourceType::Stream, source.string());
    renderer.SetChannelLooping(1, true);
    renderer.Play(1, music);
    CHECK_EQ(MixedAsRamp(mixer, QuarterSecond, 0, Frames), QuarterSecond);
    CHECK_EQ(MixedAsRamp(mixer, TickFrames, std::nullopt, 1), TickFrames);

    // The late fill: the 50 ms just ahead of the play cursor stay silent, then the music from the prime's end on.
    renderer.ServiceStreams(false);
    CHECK_EQ(MixedAsRamp(mixer, TickFrames, std::nullopt, 1), TickFrames);
    size_t played = QuarterSecond;
    size_t inOrder = 0;

    for (int32_t tick = 0; tick < 100; ++tick)
    {
        inOrder += MixedAsRamp(mixer, TickFrames, played, Frames);
        played += TickFrames;
        renderer.ServiceStreams(false);
    }

    CHECK_EQ(inOrder, played - QuarterSecond);
    renderer.Stop(1);
    renderer.DestroyResource(*music);
    MCSoundRenderer::Uninstall();
}

/// <summary>
/// A fill taken before the game's thread plays the stream again (or stops it), and written after, reads nothing: the
/// new play starts from the music's start and goes on seamlessly, as if the old fill never ran.
/// </summary>
TEST_CASE("HD audio: a stream's fill taken before a new play or a stop reads nothing of the stream after it")
{
    Fixture fixture;
    constexpr uint32_t Frames = RampRate * 6;
    const auto source = fixture.Root / "RAMP.WAV";
    Write(source, Ramp(Frames));
    MCTestContextScope scope;
    scope.Context().SetAudio(std::make_unique<MCNullAudioDevice>());
    MCSoundRenderer& renderer = MCSoundRenderer::Install(2);
    MCAudio& mixer = renderer.Mixer();
    const std::shared_ptr<MCSoundResource> music =
        renderer.CreateResource(MCSoundResourceType::Stream, source.string());
    MCSoundChannel channel(mixer);
    channel.Looping = true;
    // As the renderer plays a stream.
    const auto play = [&]
    {
        channel.StopStream();
        channel.CreateStreamBuffer(music);
        music->Rewind();
        channel.PlayStream();
    };

    play();
    CHECK_EQ(MixedAsRamp(mixer, TickFrames, 0, Frames), TickFrames);
    std::optional<MCSoundChannel::MCStreamFill> stale = channel.BeginFill();
    REQUIRE(stale.has_value());
    // Taken while a fill is under way, there is none.
    CHECK(!channel.BeginFill().has_value());
    play();
    channel.WriteFill(*stale);
    CHECK_EQ(stale->Written, uint32_t{0});
    channel.EndFill(*stale);

    size_t played = 0;
    size_t inOrder = 0;

    for (int32_t tick = 0; tick < 100; ++tick)
    {
        inOrder += MixedAsRamp(mixer, TickFrames, played, Frames);
        played += TickFrames;

        if (std::optional<MCSoundChannel::MCStreamFill> fill = channel.BeginFill(); fill.has_value())
        {
            channel.WriteFill(*fill);
            channel.EndFill(*fill);
        }
    }

    CHECK_EQ(inOrder, played);

    // A stop: the fill taken before it writes nothing, and none is taken after it.
    CHECK_EQ(MixedAsRamp(mixer, TickFrames, played, Frames), TickFrames);
    stale = channel.BeginFill();
    REQUIRE(stale.has_value());
    channel.StopStream();
    channel.WriteFill(*stale);
    CHECK_EQ(stale->Written, uint32_t{0});
    channel.EndFill(*stale);
    CHECK(!channel.BeginFill().has_value());
    renderer.DestroyResource(*music);
    MCSoundRenderer::Uninstall();
}

/// <summary>
/// A stream that doesn't loop stops once its length has played, at the timer's 550 ms end checks only, as the original's
/// stream timer stopped it; the 50 ms fills between leave it playing.
/// </summary>
TEST_CASE("HD audio: a stream that doesn't loop stops at the timer's 550 ms end checks, not at its fills")
{
    Fixture fixture;
    const auto source = fixture.Root / "RAMP.WAV";
    Write(source, Ramp(RampRate));
    MCTestContextScope scope;
    MCManualClock& clock = scope.Context().SetClock(std::make_unique<MCManualClock>());
    scope.Context().SetAudio(std::make_unique<MCNullAudioDevice>());
    MCSoundRenderer& renderer = MCSoundRenderer::Install(2);
    MCAudio& mixer = renderer.Mixer();
    const std::shared_ptr<MCSoundResource> music =
        renderer.CreateResource(MCSoundResourceType::Stream, source.string());
    CHECK_EQ(music->DurationMs, uint32_t{1000});
    renderer.SetChannelLooping(1, false);
    renderer.Play(1, music);
    clock.Advance(1100ull * 1000 * 1000);
    MixedAsRamp(mixer, RampRate, 0, RampRate);
    renderer.ServiceStreams(false);
    CHECK(renderer.IsPlaying(1));
    renderer.ServiceStreams(true);
    CHECK(!renderer.IsPlaying(1));
    renderer.DestroyResource(*music);
    MCSoundRenderer::Uninstall();
}

/// <summary>
/// HD weather's rain bed: the pack's rain loop plays round and round, never running dry, at the effects volume as loud
/// as the rain is heard, easing in and out over the frames' time; whatever HD audio is set to, as the rain is an option
/// of its own. Without the pack's loop there is none till the purge. A downpour is heard louder than rain, and no rain
/// at all while none is drawn (here, without the GPU).
/// </summary>
TEST_CASE(
    "HD audio: the rain bed streams the pack's rain loop round and round at the effects volume, easing in and out")
{
    Fixture fixture;
    const std::filesystem::path loop = fixture.Root / "audio/ambience/rain.flac";
    Write(loop, Flac());
    GHdAudio = HdAudioOff;
    MCTestContextScope scope;
    scope.Context().SetAudio(std::make_unique<MCNullAudioDevice>());
    scope.Context().SetSoundSystem(std::make_unique<MCSoundSystem>());
    const std::shared_ptr<MCSoundSystem> sound = SoundSystem();
    MCAudio& mixer = SoundRenderer()->Mixer();
    sound->DigitalMasterVolume = 96;
    const float savedFrame = FrameLength;
    // A quarter of the way a frame (RainFade is 2 s).
    FrameLength = 0.5f;
    // The loop's left channel (its right is twice as loud the other way), 16-bit.
    constexpr float LoopLeft = 1000.0f / 32768.0f;
    constexpr size_t Frames = 12000;
    std::vector<float> out(2 * Frames);

    // As loud as the effects volume and the level make a channel, every frame: the 20 ms loop came round many times.
    const auto heardAt = [&](float level)
    {
        const float gain = MCAudio::GainFromHundredthsDb(
            MCSoundChannel::BufferVolume(static_cast<float>(sound->DigitalMasterVolume) / 128.0f * level));
        mixer.Render(out);
        size_t right = 0;

        for (size_t frame = 0; frame < Frames; ++frame)
        {
            right += std::abs(out[2 * frame] - LoopLeft * gain) <= LoopLeft * gain * 0.01f &&
                     std::abs(out[2 * frame + 1] + 2.0f * out[2 * frame]) <= LoopLeft * gain * 0.01f;
        }

        return right == Frames;
    };

    const auto silent = [&]
    {
        mixer.Render(out);
        return std::ranges::all_of(out, [](float sample) { return sample == 0.0f; });
    };

    for (const float level : {0.25f, 0.5f, 0.75f, 1.0f, 1.0f})
    {
        sound->UpdateRain(1.0f);
        CHECK_EQ(sound->RainLevel(), level);
        CHECK(heardAt(level));
    }

    // Easing out to none, and stopped there.
    sound->UpdateRain(0.0f);
    CHECK_EQ(sound->RainLevel(), 0.75f);
    CHECK(heardAt(0.75f));

    for (int32_t frame = 0; frame < 3; ++frame)
    {
        sound->UpdateRain(0.0f);
    }

    CHECK_EQ(sound->RainLevel(), 0.0f);
    CHECK(silent());

    // Outside a scenario Update hears none: it eases the rain out.
    sound->UpdateRain(1.0f);
    sound->Update();
    CHECK_EQ(sound->RainLevel(), 0.0f);

    // Without the pack's loop, none; one put in after isn't looked for till the purge (a mission's end).
    std::filesystem::remove(loop);
    sound->UpdateRain(1.0f);
    CHECK(silent());
    Write(loop, Flac());
    sound->UpdateRain(1.0f);
    CHECK(silent());
    sound->PurgeSoundSystem();
    CHECK_EQ(sound->RainLevel(), 0.0f);
    sound->UpdateRain(1.0f);
    CHECK(heardAt(0.25f));

    // A mission whose weather rains decodes the loop as it loads (21 Nov: it was opened and decoded on the game's thread
    // as the rain began): the rain bed reads nothing as it starts or after, round and round as the streamed one, till
    // the purge.
    sound->PurgeSoundSystem();
    const int shownWeather = GHdWeather;
    GHdWeather = HdWeatherRain;
    sound->PrepareRain();
    GHdWeather = shownWeather;
    CHECK(sound->RainPrepared());
    std::filesystem::remove(loop);

    for (const float level : {0.25f, 0.5f, 0.75f, 1.0f, 1.0f})
    {
        sound->UpdateRain(1.0f);
        CHECK(heardAt(level));
    }

    Write(loop, Flac());
    sound->PurgeSoundSystem();
    CHECK(!sound->RainPrepared());

    // A downpour is heard louder than rain, and a clear sky not at all; nothing is heard while no rain is drawn.
    CHECK(MCWeather::LookOf(MCWeatherKind::Downpour).Heard > MCWeather::LookOf(MCWeatherKind::Rain).Heard);
    CHECK_EQ(MCWeather::LookOf(MCWeatherKind::Clear).Heard, 0.0f);
    const int savedWeather = GHdWeather;
    GHdWeather = HdWeatherDownpour;
    CHECK_EQ(MCWeather::Heard(), 0.0f);
    GHdWeather = savedWeather;
    FrameLength = savedFrame;
}

/// <summary>
/// HD weather's thunder: a lightning strike's clap plays the pack's thunder once at the effects volume, the nearest
/// as loud as heard and a farther one fainter, from its side; a newer clap fades out one still rolling. None with
/// none heard. Without the pack's thunder there is none till the purge. Only a downpour has lightning, and none is
/// heard while none is drawn (here, without the GPU).
/// </summary>
TEST_CASE(
    "HD audio: a lightning strike's thunder plays the pack's thunder once, farther fainter, a newer fading an older")
{
    Fixture fixture;
    const std::filesystem::path thunder = fixture.Root / "audio/ambience/thunder.flac";
    Write(thunder, Flac());
    GHdAudio = HdAudioOff;
    MCTestContextScope scope;
    scope.Context().SetAudio(std::make_unique<MCNullAudioDevice>());
    scope.Context().SetSoundSystem(std::make_unique<MCSoundSystem>());
    const std::shared_ptr<MCSoundSystem> sound = SoundSystem();
    MCAudio& mixer = SoundRenderer()->Mixer();
    sound->DigitalMasterVolume = 96;
    const float savedFrame = FrameLength;
    FrameLength = 0.25f;
    constexpr float Heard = 0.5f;
    // The thunder's left channel (its right is twice as loud the other way), 16-bit; a quarter second plays the 20 ms
    // thunder through, however slow.
    constexpr float ThunderLeft = 1000.0f / 32768.0f;
    constexpr size_t Frames = 12000;
    std::vector<float> out(2 * Frames);
    const float nearest = MCAudio::GainFromHundredthsDb(
        MCSoundChannel::BufferVolume(static_cast<float>(sound->DigitalMasterVolume) / 128.0f * Heard));

    // A frame's thunder: its loudest left sample (0: none), checking it is heard as the thunder is.
    const auto loudest = [&]
    {
        mixer.Render(out);
        float most = 0.0f;
        bool asThunder = true;

        for (size_t frame = 0; frame < Frames; ++frame)
        {
            const float left = out[2 * frame];
            const float right = out[2 * frame + 1];
            asThunder = asThunder && left >= 0.0f && right <= 0.0f && left <= ThunderLeft * nearest * 1.01f &&
                        -right <= 2.0f * ThunderLeft * nearest * 1.01f;
            most = std::max(most, left);
        }

        CHECK(asThunder);
        return most;
    };

    // The nearest clap from the middle: as loud as heard; it plays once and is done.
    const MCWeather::MCThunderClap near{.Far = 0.0f, .Side = 0.0f};
    sound->UpdateThunder(Heard, near);
    CHECK_EQ(sound->ThunderRolls(), size_t{1});
    const float nearLoudest = loudest();
    CHECK(nearLoudest >= ThunderLeft * nearest * 0.99f);
    sound->UpdateThunder(Heard, std::nullopt);
    CHECK_EQ(sound->ThunderRolls(), size_t{0});
    CHECK(loudest() == 0.0f);

    // The farthest is fainter.
    const MCWeather::MCThunderClap far{.Far = 1.0f, .Side = 0.0f};
    sound->UpdateThunder(Heard, far);
    const float farLoudest = loudest();
    CHECK(farLoudest > 0.0f);
    CHECK(farLoudest < nearLoudest * 0.8f);
    sound->UpdateThunder(Heard, std::nullopt);

    // A newer clap while one rolls: the older fades out under it (the frames before it is all heard).
    sound->UpdateThunder(Heard, far);
    sound->UpdateThunder(Heard, near);
    CHECK_EQ(sound->ThunderRolls(), size_t{2});

    // The thunder's file was read once: with it gone, another clap still rolls.
    std::filesystem::remove(thunder);
    sound->UpdateThunder(Heard, near);
    CHECK_EQ(sound->ThunderRolls(), size_t{3});
    Write(thunder, Flac());

    // None heard: no clap.
    sound->PurgeSoundSystem();
    sound->UpdateThunder(0.0f, near);
    CHECK_EQ(sound->ThunderRolls(), size_t{0});

    // Without the pack's thunder, none; one put in after isn't looked for till the purge.
    std::filesystem::remove(thunder);
    sound->UpdateThunder(Heard, near);
    CHECK_EQ(sound->ThunderRolls(), size_t{0});
    Write(thunder, Flac());
    sound->UpdateThunder(Heard, near);
    CHECK_EQ(sound->ThunderRolls(), size_t{0});
    sound->PurgeSoundSystem();
    sound->UpdateThunder(Heard, near);
    CHECK_EQ(sound->ThunderRolls(), size_t{1});

    // A mission whose weather strikes lightning reads the thunder as it loads: its first clap reads nothing.
    sound->PurgeSoundSystem();
    const int shownWeather = GHdWeather;
    GHdWeather = HdWeatherDownpour;
    sound->PrepareThunder();
    GHdWeather = shownWeather;
    std::filesystem::remove(thunder);
    sound->UpdateThunder(Heard, near);
    CHECK_EQ(sound->ThunderRolls(), size_t{1});
    sound->PurgeSoundSystem();
    Write(thunder, Flac());

    // Decoded as the mission loads, a clap queues it from memory (nothing decoded at the clap): the same sound as a
    // clap that reads the file.
    const auto clapHeard = [&](bool loaded)
    {
        sound->PurgeSoundSystem();

        if (loaded)
        {
            GHdWeather = HdWeatherDownpour;
            sound->PrepareThunder();
            GHdWeather = shownWeather;
        }

        sound->UpdateThunder(Heard, near);
        mixer.Render(out);
        return out;
    };

    const std::vector<float> streamed = clapHeard(false);
    CHECK(std::ranges::any_of(streamed, [](float sample) { return sample != 0.0f; }));
    CHECK(clapHeard(true) == streamed);
    sound->PurgeSoundSystem();

    // Only a downpour has lightning; nothing is heard while no rain is drawn.
    CHECK(MCWeather::LookOf(MCWeatherKind::Downpour).Strikes > 0.0f);
    CHECK(MCWeather::LookOf(MCWeatherKind::Downpour).ThunderHeard > 0.0f);
    CHECK_EQ(MCWeather::LookOf(MCWeatherKind::Rain).Strikes, 0.0f);
    CHECK_EQ(MCWeather::LookOf(MCWeatherKind::Clear).Strikes, 0.0f);
    const int savedWeather = GHdWeather;
    GHdWeather = HdWeatherDownpour;
    CHECK_EQ(MCWeather::HeardLook().ThunderHeard, 0.0f);
    GHdWeather = savedWeather;
    FrameLength = savedFrame;
}

/// <summary>
/// Voice priority (with HD audio): a voice plays 6 dB louder, and while one speaks the rest is turned down as far as it
/// takes to keep the voice 6 dB over it, never more than 12 dB, staying down through the gaps between words and coming
/// back once it ends. Off, the mix is the plain sum.
/// </summary>
TEST_CASE("HD audio: the voices are kept over the rest: the rest turned down while one speaks, as far as it takes")
{
    const MCSoundFormat format{RampRate, 2, 16};
    constexpr size_t Second = RampRate;
    constexpr float RestAmplitude = 0.5f;
    constexpr float VoiceAmplitude = 0.25f;
    // A voice at half the rest's level, lifted 6 dB, is as loud as it: the rest goes down 6 dB to keep the margin.
    constexpr float HalfDown = 0.5f;
    constexpr float MostDown = 0.25118864f;
    constexpr float VoiceLift = 1.99526231f;
    constexpr float Near = 0.02f;
    std::vector<float> out(2 * Second);
    const auto play = [&](MCAudio& mixer, float amplitude, bool voice, bool looping)
    {
        auto buffer = mixer.CreateBuffer(format, std::span<const uint8_t>(Tone(Second, amplitude)));
        REQUIRE(buffer.has_value());
        (*buffer)->SetVoice(voice);
        (*buffer)->Play(looping);
        return *buffer;
    };

    // Off, a voice mixes as everything else does.
    {
        const auto both = MCAudio::CreateSilent();
        const auto voiceAlone = MCAudio::CreateSilent();
        const auto restAlone = MCAudio::CreateSilent();
        const std::array voices{play(*both, VoiceAmplitude, true, true), play(*voiceAlone, VoiceAmplitude, true, true)};
        const std::array rests{play(*both, RestAmplitude, false, true), play(*restAlone, RestAmplitude, false, true)};
        std::vector<float> voiceOut(out.size());
        std::vector<float> restOut(out.size());
        both->Render(out);
        voiceAlone->Render(voiceOut);
        restAlone->Render(restOut);
        CHECK(!both->VoicePriority());
        CHECK_EQ(both->VoiceDuck(), 1.0f);
        size_t summed = 0;

        for (size_t i = 0; i < out.size(); ++i)
        {
            summed += std::abs(out[i] - (voiceOut[i] + restOut[i])) <= 1e-6f;
        }

        CHECK_EQ(summed, out.size());
    }

    // A voice alone plays 6 dB louder, nothing turned down.
    {
        const auto mixer = MCAudio::CreateSilent();
        const auto voice = play(*mixer, VoiceAmplitude, true, true);
        std::vector<float> plain(out.size());
        mixer->Render(plain);
        mixer->SetVoicePriority(true);
        mixer->Render(out);
        CHECK_EQ(mixer->VoiceDuck(), 1.0f);
        size_t lifted = 0;

        for (size_t i = 0; i < out.size(); ++i)
        {
            lifted += std::abs(out[i] - plain[i] * VoiceLift) <= 1e-5f;
        }

        CHECK_EQ(lifted, out.size());
    }

    // The rest is turned down as far as it takes, and comes back once the voice ends.
    {
        const auto mixer = MCAudio::CreateSilent();
        mixer->SetVoicePriority(true);
        const auto rest = play(*mixer, RestAmplitude, false, true);
        mixer->Render(out);
        CHECK_EQ(mixer->VoiceDuck(), 1.0f);
        const auto voice = play(*mixer, VoiceAmplitude, true, false);
        mixer->Render(out);
        CHECK(std::abs(mixer->VoiceDuck() - HalfDown) <= Near);
        // Through a gap between words (a fifth of a second) the rest stays down.
        std::vector<float> gap(out.size() / 5);
        mixer->Render(gap);
        CHECK(std::abs(mixer->VoiceDuck() - HalfDown) <= Near);

        for (int second = 0; second < 3; ++second)
        {
            mixer->Render(out);
        }

        CHECK(!voice->IsPlaying());
        CHECK(mixer->VoiceDuck() >= 1.0f - Near);
    }

    // A faint voice turns the rest down no more than 12 dB.
    {
        constexpr float FaintVoice = 0.05f;
        const auto mixer = MCAudio::CreateSilent();
        mixer->SetVoicePriority(true);
        const std::array sounds{play(*mixer, RestAmplitude, false, true), play(*mixer, FaintVoice, true, true)};
        mixer->Render(out);
        CHECK(std::abs(mixer->VoiceDuck() - MostDown) <= Near);
        mixer->SetVoicePriority(false);
        CHECK_EQ(mixer->VoiceDuck(), 1.0f);
    }
}

/// <summary>The pilots' radio and Betty are the voices, kept over the rest while HD audio is on (set at the update).
/// </summary>
TEST_CASE("HD audio: the radio and Betty are kept over the rest while HD audio is on")
{
    Fixture fixture;
    MCTestContextScope scope;
    scope.Context().SetAudio(std::make_unique<MCNullAudioDevice>());
    scope.Context().SetSoundSystem(std::make_unique<MCSoundSystem>());
    const std::shared_ptr<MCSoundSystem> sound = SoundSystem();
    const std::shared_ptr<MCSoundRenderer> renderer = SoundRenderer();
    REQUIRE(renderer != nullptr);

    for (int32_t channel = 0; channel < renderer->ChannelCount(); ++channel)
    {
        CHECK_EQ(renderer->ChannelVoice(channel), channel == PILOT_SPEECH_CHANNEL || channel == BETTY_CHANNEL);
    }

    for (const int setting : {HdAudioOff, HdAudioOn, HdAudioOrchestral, HdAudioOff})
    {
        GHdAudio = setting;
        sound->Update();
        CHECK_EQ(renderer->Mixer().VoicePriority(), setting != HdAudioOff);
    }

    sound->PurgeSoundSystem();
}

TEST_CASE("tool: --hd-audio-pack verifies every generated music, effect and voice against the game's reader")
{
    const auto pack = MCTest::Option("hd-audio-pack");
    const auto game = MCTest::Option("game");

    if (!pack.has_value() || !game.has_value())
    {
        return;
    }

    MCHdArt::SetPackFolder(std::filesystem::path(*pack));
    struct Restore
    {
        int Setting = GHdAudio;
        ~Restore()
        {
            GHdAudio = Setting;
            MCHdArt::SetPackFolder({});
            MCHdAudio::Forget();
        }
    } restore;
    GHdAudio = HdAudioOn;
    MCHdAudio::Forget();
    size_t samples = 0;
    size_t music = 0;
    const bool samplesOnly = MCTest::Option("hd-audio-samples-only").has_value();
    const auto checkSample = [&](std::span<const uint8_t> wave)
    {
        const auto original = MCAudio::ParseWave(wave);

        if (!original)
        {
            return;
        }

        CHECK(MCHdAudio::Sample(wave) != nullptr);
        auto decoded =
            MCFlac::Open(std::filesystem::path(*pack) / "audio/samples" / (MCHdAudio::SampleKey(wave) + ".flac"));
        CHECK(decoded != nullptr);

        if (!decoded)
        {
            return;
        }

        CHECK(decoded->Validate());
        CHECK(MCHdAudio::MatchesLength(*decoded, original->Samples.size() / original->Format.BlockAlign(),
                                       original->Format.Rate));
        MCSoundResource resource(wave);
        CHECK_EQ(resource.Format.nSamplesPerSec, uint32_t{48000});
        CHECK_EQ(resource.WaveSize, static_cast<uint32_t>(decoded->Frames() * decoded->Format().BlockAlign()));
        ++samples;
    };

    for (const auto& entry : std::filesystem::directory_iterator(std::filesystem::path(*game) / "data" / "sound"))
    {
        const auto name = entry.path().filename().string();
        std::string extension = entry.path().extension().string();
        std::transform(extension.begin(), extension.end(), extension.begin(),
                       [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
        MCTest::Scope scope(name);

        if (extension == ".PAK")
        {
            MCPacketFile file;
            CHECK_EQ(file.Open(entry.path().string()), 0);

            for (int32_t packet = 0; packet < file.GetNumPackets(); ++packet)
            {
                MCTest::Scope packetScope(std::format("packet {}", packet));

                if (file.SeekPacket(packet) != 0 || file.GetPacketSize() == 0)
                {
                    continue;
                }

                std::vector<uint8_t> wave(static_cast<size_t>(file.GetPacketSize()));
                CHECK_EQ(file.ReadPacket(packet, wave), file.GetPacketSize());
                checkSample(wave);
            }
        }
        else if (extension == ".WAV")
        {
            if (name.starts_with("MUSIC"))
            {
                if (samplesOnly)
                {
                    continue;
                }

                const auto path = MCHdAudio::Music(entry.path().string());
                CHECK(path.has_value());
                MCSoundResource stream(MCSoundResourceType::Stream, entry.path().string());
                CHECK_EQ(stream.Format.nSamplesPerSec, uint32_t{48000});
                CHECK_EQ(stream.Format.nChannels, uint16_t{2});
                CHECK_EQ(stream.WaveSize, uint32_t{0});
                ++music;
            }
            else
            {
                std::ifstream file(entry.path(), std::ios::binary);
                std::vector<uint8_t> wave(static_cast<size_t>(entry.file_size()));
                file.read(reinterpret_cast<char*>(wave.data()), static_cast<std::streamsize>(wave.size()));
                checkSample(wave);
            }
        }
    }

    CHECK(samples > 0);
    CHECK(music > 0 || samplesOnly);
    std::cout << "  verified " << music << " music tracks and " << samples << " samples with the engine's PAK reader\n";
}
