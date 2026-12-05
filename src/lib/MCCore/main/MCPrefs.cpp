#include "stdafx.h"
#include "main/MCPrefs.h"
#include "gui/MCGuiGlobals.h"
#include "gui/MCGuiSystem.h"
#include "iface/MCKeyBindings.h"
#include "lib/MCFitIniFile.h"
#include "main/MCArtModes.h"
#include "main/MCBenchmark.h"
#include "main/MCPreviewMap.h"
#include "main/MCHdSettings.h"
#include "main/MCSystemConfig.h"
#include "platform/MCFileSystem.h"
#include "platform/MCPresenter.h"
#include "platform/MCRenderer.h"
#include "sound/MCSoundSystem.h"
#include "update/MCUpdateDisk.h"

#include <condition_variable>
#include <set>

int32_t GameDifficulty = 1;
bool Only45Pixel = false;
bool Force32MB = false;
bool Force16MB = false;
bool TouchpadNoticeSeen = MCPrefsDefaults::TouchpadNoticeSeen;

namespace
{
    /// <summary>Writes <paramref name="key"/> only when <paramref name="value"/> isn't its default.</summary>
    void WriteChanged(MCFitIniFile& prefs, std::string_view key, bool value, bool byDefault)
    {
        if (value != byDefault)
        {
            prefs.WriteIdBoolean(key, value);
        }
    }

    /// <summary>Writes <paramref name="key"/> only when <paramref name="value"/> isn't its default.</summary>
    void WriteChanged(MCFitIniFile& prefs, std::string_view key, int32_t value, int32_t byDefault)
    {
        if (value != byDefault)
        {
            prefs.WriteIdLong(key, value);
        }
    }

    /// <summary>Every setting at its default, as SavePrefs writes them: the format alone.</summary>
    void WriteDefaults(MCFitIniFile& prefs)
    {
        prefs.WriteBlock(PrefsBlock);
        prefs.WriteIdLong("PrefsVersion", PrefsVersion);
    }

    /// <summary>The settings as they are now (SavePrefs).</summary>
    void WriteSettings(MCFitIniFile& prefs)
    {
        // Port: the format, then only the settings that differ from their defaults (MCPrefsDefaults), so a missing key
        // follows the build and a release that changes a default reaches every player who never picked otherwise. The
        // original wrote them all, Use90Pixel and Force45Pixel too, which the port doesn't read.
        prefs.WriteBlock(PrefsBlock);
        prefs.WriteIdLong("PrefsVersion", PrefsVersion);
        WriteChanged(prefs, "PaletteCycle", GuiSystem().PaletteCycle != 0, MCPrefsDefaults::PaletteCycle);
        WriteChanged(prefs, "DirectDraw", GFullScreen != 0, MCPrefsDefaults::FullScreen);
        WriteChanged(prefs, "Force16Mb", Force16MB, MCPrefsDefaults::Force16Mb);
        WriteChanged(prefs, "Force32Mb", Force32MB, MCPrefsDefaults::Force32Mb);
        WriteChanged(prefs, "Difficulty", GameDifficulty, MCPrefsDefaults::Difficulty);
        WriteChanged(prefs, "Brightness", GuiSystem().GammaLevel, MCPrefsDefaults::Gamma);
        WriteChanged(prefs, "MusicVolume", int32_t{SoundSystem()->MusicLevel}, MCPrefsDefaults::MusicVolume);
        WriteChanged(prefs, "RadioVolume", int32_t{SoundSystem()->RadioLevel}, MCPrefsDefaults::RadioVolume);
        const int32_t effectsVolume = SoundSystem()->DigitalMasterVolume;
        WriteChanged(prefs, "SFXVolume", effectsVolume, MCPrefsDefaults::SfxVolume);
        // Port: the port-only keys. Original behaviour (OB-101): the hidden "Resolution" key is not written back.
        // The interface sounds play at the effects' volume when PREFS lacks theirs.
        WriteChanged(prefs, "InterfaceVolume", int32_t{SoundSystem()->InterfaceLevel}, effectsVolume);
        WriteChanged(prefs, "StretchToFit", GStretchToFit != 0, MCPrefsDefaults::StretchToFit);
        WriteChanged(prefs, "SoftwareCursor", GSoftwareCursor != 0, MCPrefsDefaults::SoftwareCursor);

        // VULKAN, the default, is where GRenderer starts.
        if (GRendererPreference != static_cast<int>(MCRendererKind::Vulkan))
        {
            prefs.WriteIdString("Renderer", MCRendererKindName(static_cast<MCRendererKind>(GRendererPreference)));
        }

        WriteChanged(prefs, "UIResolution", GUiResolution, MCPrefsDefaults::UiResolution);
        WriteChanged(prefs, "ScrollSpeed", GScrollSpeed, AutoScrollSpeed);
        WriteChanged(prefs, "InterfaceSize", GInterfaceSize, AutoInterfaceSize);
        WriteChanged(prefs, "ShowFps", GShowFpsPreference != 0, MCPrefsDefaults::ShowFps);
        WriteChanged(prefs, "TouchpadNoticeSeen", TouchpadNoticeSeen, MCPrefsDefaults::TouchpadNoticeSeen);
        // Port: never a debug console's art mode (MCArtModes.h), but the player's own.
        {
            const MCPlayersArtScope playersArt;
            MCHdSettings::Write(prefs);
        }

        MCKeyBindings::WritePrefs(prefs);
    }

    /// <summary>For the tests: the disk the settings are written to (MakeDisk's without one; SetPrefsDisk).</summary>
    std::function<std::unique_ptr<MCUpdateDisk>()>& PrefsDisk()
    {
        static std::function<std::unique_ptr<MCUpdateDisk>()> make;
        return make;
    }

    /// <summary>The disk the settings are written to: the tests' (SetPrefsDisk), else the game's.</summary>
    std::unique_ptr<MCUpdateDisk> MakePrefsDisk()
    {
        const std::function<std::unique_ptr<MCUpdateDisk>()>& make = PrefsDisk();
        return make ? make() : MakeDisk();
    }

    /// <summary>
    /// What <paramref name="fill"/> writes, as the settings file <paramref name="target"/> holds it, made in memory (the
    /// game's thread's only part of a save of the settings).
    /// </summary>
    std::string SettingsBytes(std::string_view target, const std::function<void(MCFitIniFile&)>& fill)
    {
        MCFitIniFile prefs;

        if (const int32_t result = prefs.Open(target, MCFileMode::CreateInMemory); result != 0)
        {
            SDL_Log("Settings: %.*s can't be made in memory (%#x)", static_cast<int>(target.size()), target.data(),
                    static_cast<uint32_t>(result));
            return {};
        }

        fill(prefs);
        const std::vector<uint8_t> image = prefs.CloseToImage();
        return {image.begin(), image.end()};
    }

    /// <summary>
    /// Port-only (Redux HD, the WIP 15 review's #6): the settings' saves (SavePrefs), written to the disk on a thread of
    /// its own, one at a time, so the frame never waits on the disk (the flushes, a Windows scanner holding the file):
    /// the latest snapshot asked for, a snapshot still waiting replaced by a newer one (which holds every setting).
    /// <see cref="Finish"/> waits for the last; the game's quit, and a read of prefs.cfg, call it.
    /// </summary>
    /// <remarks>Threads: any.</remarks>
    class MCPrefsWriter
    {
    public:
        MCPrefsWriter() = default;
        ~MCPrefsWriter() = default;
        MCPrefsWriter(const MCPrefsWriter&) = delete;
        MCPrefsWriter& operator=(const MCPrefsWriter&) = delete;

        /// <summary>The game's.</summary>
        static MCPrefsWriter& Game()
        {
            static MCPrefsWriter writer;
            return writer;
        }

        /// <summary>
        /// <paramref name="bytes"/> to be written to <paramref name="path"/> once the write under way (if any) is done;
        /// a snapshot still waiting is dropped for it.
        /// </summary>
        /// <returns>The write's number (<see cref="Ended"/>), from 1.</returns>
        uint64_t Write(std::filesystem::path path, std::string bytes)
        {
            const std::scoped_lock lock(_Lock);
            const uint64_t number = ++_Asked;
            _Next = MCJob{.Number = number, .Path = std::move(path), .Bytes = std::move(bytes)};

            if (!_Thread.joinable())
            {
                _Thread = std::jthread([this](std::stop_token stop) { Run(stop); });
            }

            _Asks.notify_one();
            return number;
        }

        /// <summary>
        /// Whether write <paramref name="number"/>'s settings are on the disk, once it has ended (or a newer one written
        /// in its place has): the latest write's result. None while it waits or runs.
        /// </summary>
        std::optional<bool> Ended(uint64_t number)
        {
            const std::scoped_lock lock(_Lock);
            return number > _EndedThrough ? std::nullopt : std::optional<bool>(_LastWritten);
        }

        /// <summary>Waits until every write asked has ended.</summary>
        void Finish()
        {
            std::unique_lock lock(_Lock);
            _Idle.wait(lock, [this] { return !_Next.has_value() && !_Writing; });
        }

    private:
        /// <summary>A snapshot of the settings to write, and where.</summary>
        struct MCJob
        {
            uint64_t Number = 0;
            std::filesystem::path Path;
            std::string Bytes;
        };

        /// <summary>The writer's thread: each snapshot written in turn; asked to stop, what waits is written first.</summary>
        void Run(const std::stop_token& stop)
        {
            std::unique_lock lock(_Lock);

            while (_Asks.wait(lock, stop, [this] { return _Next.has_value(); }))
            {
                const MCJob job = *std::exchange(_Next, std::nullopt);
                _Writing = true;
                lock.unlock();

                // Port-only (the WIP 16 review): what a crash mid-save left beside the file taken away, once a run.
                if (_Swept.insert(job.Path).second)
                {
                    SweepBeside(job.Path);
                }

                // None made in memory (SettingsBytes logged why): the file is left as it was, never emptied.
                const bool written = !job.Bytes.empty() && PutBytesDurably(*MakePrefsDisk(), job.Path, job.Bytes);

                if (!written)
                {
                    SDL_Log("Settings: %s isn't saved (write %llu); the file is as it was",
                            MCFileSystem::ToUtf8(job.Path).c_str(), static_cast<unsigned long long>(job.Number));
                }

                lock.lock();
                _Writing = false;
                _EndedThrough = job.Number;
                _LastWritten = written;
                _Idle.notify_all();
            }
        }

        std::mutex _Lock;
        /// <summary>Told when a snapshot is asked for (and when the thread is asked to stop).</summary>
        std::condition_variable_any _Asks;
        /// <summary>Told when a write ends.</summary>
        std::condition_variable _Idle;
        std::optional<MCJob> _Next;
        /// <summary>The files whose leftovers (SweepBeside) are taken away this run: the writer's thread's.</summary>
        std::set<std::filesystem::path> _Swept;
        bool _Writing = false;
        uint64_t _Asked = 0;
        /// <summary>The newest write ended (the snapshots before it too), and whether it was written.</summary>
        uint64_t _EndedThrough = 0;
        bool _LastWritten = true;
        /// <summary>Last, so it stops (writing what waits) before the rest goes.</summary>
        std::jthread _Thread;
    };
}

bool WritePrefsDurably(std::string_view target, const std::function<void(MCFitIniFile&)>& fill)
{
    // OB-245 (fixed): written beside it, then put in its place on the disk, so a write cut short (a power cut, a full
    // disk) leaves the old settings whole. The original emptied prefs.cfg first and checked no write: one cut short
    // lost the settings, and the game then refused to start until the file was deleted. Port-only (Redux HD): beside
    // it under a name of its own (BesideName), so two copies of the game never write into each other's; after the
    // saves asked before (SavePrefs), so they land in order.
    FinishPrefsWrites();
    const std::string bytes = SettingsBytes(target, fill);

    if (!bytes.empty() && PutBytesDurably(*MakePrefsDisk(), MCFileSystem::ResolveWrite(target), bytes))
    {
        return true;
    }

    SDL_Log("Settings: %.*s can't be written; it's kept as it was", static_cast<int>(target.size()), target.data());
    return false;
}

std::vector<uint8_t> DefaultPrefsImage()
{
    const std::string bytes = SettingsBytes(PrefsFile, WriteDefaults);
    return {bytes.begin(), bytes.end()};
}

bool WriteDefaultPrefs(std::string_view target)
{
    return WritePrefsDurably(target, WriteDefaults);
}

uint64_t SavePrefs()
{
    // Port-only (Redux HD): a benchmark's looks are its own, never the player's (main/MCBenchmark.h).
    if (MCBenchmark::Running())
    {
        SDL_Log("SavePrefs: a benchmark is running; the settings aren't saved");
        return 0;
    }

    // Port-only (Redux HD): nor is a map's preview's anything to keep (main/MCPreviewMap.h).
    if (MCPreviewMap::Running())
    {
        SDL_Log("SavePrefs: a map's preview is running; the settings aren't saved");
        return 0;
    }

    // Port-only (Redux HD, the WIP 15 review's #6): the settings as they are now made here, in memory; the disk's work
    // (the write, its flushes, the rename) on the writer's thread.
    const std::string target = MCFileSystem::SettingsToWrite(PrefsFile);
    return MCPrefsWriter::Game().Write(MCFileSystem::ResolveWrite(target), SettingsBytes(target, WriteSettings));
}

std::optional<bool> PrefsWritten(uint64_t write)
{
    return write == 0 ? std::optional<bool>(true) : MCPrefsWriter::Game().Ended(write);
}

void FinishPrefsWrites()
{
    MCPrefsWriter::Game().Finish();
}

void SetPrefsDisk(std::function<std::unique_ptr<MCUpdateDisk>()> make)
{
    FinishPrefsWrites();
    PrefsDisk() = std::move(make);
}

int SteppedInterfaceSize(int size, int steps)
{
    const auto found = std::ranges::find(InterfaceSizes, size);
    const ptrdiff_t index = found != InterfaceSizes.end() ? std::distance(InterfaceSizes.begin(), found) : 0;
    const ptrdiff_t last = std::ssize(InterfaceSizes) - 1;
    return InterfaceSizes[static_cast<size_t>(std::clamp<ptrdiff_t>(index + steps, 0, last))];
}

bool StepInterfaceSize(int steps)
{
    // AUTO steps on from the size it picks for the display, and a step back onto that size is AUTO again.
    const int autoSize = GuiSystem().AutoInterfaceSizeNow();
    const int size = GInterfaceSize == AutoInterfaceSize ? autoSize : GInterfaceSize;
    const int stepped = SteppedInterfaceSize(size, steps);

    if (stepped == size)
    {
        return false;
    }

    GInterfaceSize = stepped == autoSize ? AutoInterfaceSize : stepped;
    SavePrefs();
    return true;
}
