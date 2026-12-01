#include "stdafx.h"
#include "logistics/MCOperationVideo.h"
#include "ai/MCMoveGeometry.h"
#include "lib/MCFile.h"
#include "logistics/MCCampaignMenu.h"
#include "main/MCLogistics.h"
#include "main/MCGamePaths.h"
#include "platform/MCDisplay.h"
#include "platform/MCFrameLog.h"
#include "platform/MCInput.h"
#include "platform/MCNeverDestroyed.h"
#include "platform/MCSmacker.h"
#include "sound/MCSoundSystem.h"
#include "sprite/MCHdMovie.h"
#include "ui/MCRmlArt.h"
#include "ui/MCRmlFlow.h"
#include "ui/MCRmlMenus.h"
#include "ui/MCRmlModel.h"
#include "ui/MCRmlRecorder.h"

#include <RmlUi/Core/ElementDocument.h>
#include <RmlUi/Core/Input.h>

#include <cmath>
#include <numbers>

namespace
{
    constexpr const char* WindowDocument = "video.rml";
    constexpr const char* WindowModel = "video";
    constexpr const char* PauseId = "pause";
    constexpr const char* CloseId = "close";
    constexpr const char* PlayerId = "player";
    constexpr const char* PixelsFormat = "{:.2f}px";
    constexpr const char* NoHeight = "0dp";
    /// <summary>SmackOpen's flags and extra buffers: the port's player needs neither.</summary>
    constexpr uint32_t NoFlags = 0;
    constexpr int32_t NoExtraBuffers = -1;
    /// <summary>Betty's "incoming transmission" before the operation's video, and the channel she speaks on (1998's).</summary>
    constexpr uint32_t IncomingBetty = 0x1a;
    constexpr int32_t BettyChannel = 0xe;
    /// <summary>A picture's bytes a pixel (RGBA8), and a palette's a colour (RGB8).</summary>
    constexpr size_t PixelBytes = 4;
    constexpr size_t PaletteBytes = 3;
    constexpr uint8_t Opaque = 0xff;
    constexpr double MicrosecondsPerSecond = 1000000.0;
    constexpr int SecondsPerMinute = 60;
    constexpr int WholePercent = 100;
    constexpr double NanosecondsPerMillisecond = 1000000.0;

    MCGuiHandle<MCOperationVideoWindow>& TheWindow()
    {
        static MCGuiHandle<MCOperationVideoWindow> window;
        return window;
    }

    /// <summary>The live picture the window shows from now on (none: nothing).</summary>
    void ShowLive(std::shared_ptr<const MCUiTexture> picture)
    {
        if (const MCOptionalRef<MCRmlMenus> menus = MCRmlMenus::Running(); menus.has_value())
        {
            menus->get().ShowLive(std::string(MCVideoMenu::LiveSource), std::move(picture));
        }
    }

    /// <summary>
    /// Port-only (the WIP 14 review): whether the GPU draws the menus (MCVulkanPresenter's MCUiGpu), making an HD
    /// frame's colours from its planes; the software renderer's are made on the CPU.
    /// </summary>
    bool MenusOnGpu()
    {
        const std::shared_ptr<MCDisplay> display = MCInput::Display();
        return display != nullptr && display->RendererKind() == MCRendererKind::Vulkan;
    }

    /// <summary>A movie opened: the Smacker file, and the HD art pack's frames over it (none: the 1998 frames show).</summary>
    struct MCOpened
    {
        std::unique_ptr<MCSmackTag> Movie;
        std::unique_ptr<MCHdMovie> Hd;
    };

    /// <summary>The movie at <paramref name="path"/> opened, its HD frames decoding from the first.</summary>
    MCOpened OpenMovie(const std::string& path)
    {
        MCOpened opened{.Movie = SmackOpen(path, NoFlags, NoExtraBuffers), .Hd = nullptr};

        // The pack's frames whatever the game's screen (the remade briefing's is never a sharp 640x480 one: before 26
        // Nov its video never showed them).
        if (opened.Movie != nullptr && opened.Movie->Player != nullptr)
        {
            opened.Hd = MCHdMovie::ForPicture(*opened.Movie);
        }

        return opened;
    }

    /// <summary>The operation's video being opened ahead on a menus' reader (MCVideoMenu::Prepare), until taken.</summary>
    struct MCOpening
    {
        std::string Cinema;
        std::mutex Lock;
        std::condition_variable Done;
        /// <summary>Set by the reader once opened.</summary>
        std::optional<MCOpened> Opened;
    };

    /// <summary>The video opened ahead, if any (never destroyed: its movie's threads and sound outlive no exit).</summary>
    std::shared_ptr<MCOpening>& Ahead()
    {
        static MCNeverDestroyed<std::shared_ptr<MCOpening>> ahead;
        return *ahead;
    }

    uint64_t& InPlace()
    {
        static uint64_t opened = 0;
        return opened;
    }

    /// <summary>
    /// The movie opened ahead for <paramref name="cinema"/>, waited for while it opens (asked for as BRIEFING showed,
    /// before the reader was done: the wait logged); none when none was (the one for another movie let go).
    /// </summary>
    std::optional<MCOpened> TakeOpened(std::string_view cinema)
    {
        const std::shared_ptr<MCOpening> opening = std::exchange(Ahead(), nullptr);

        if (opening == nullptr || opening->Cinema != cinema)
        {
            return std::nullopt;
        }

        std::unique_lock lock(opening->Lock);

        if (!opening->Opened.has_value())
        {
            const uint64_t from = SDL_GetTicksNS();
            opening->Done.wait(lock, [&opening] { return opening->Opened.has_value(); });
            SDL_Log("Menus: the operation's video %s waited %.1f ms for its opening ahead", opening->Cinema.c_str(),
                    static_cast<double>(SDL_GetTicksNS() - from) / NanosecondsPerMillisecond);
        }

        std::optional<MCOpened> opened = std::move(opening->Opened);
        opening->Opened.reset();
        return opened;
    }
}

// MCOperationVideo

MCOperationVideo::MCOperationVideo(Key)
{
}

MCOperationVideo::~MCOperationVideo() = default;

std::expected<std::unique_ptr<MCOperationVideo>, std::string> MCOperationVideo::Open(std::string_view cinema,
                                                                                     bool incoming)
{
    const std::string path = GamePath(MoviePath, cinema, ".smk");
    std::optional<MCOpened> opened = TakeOpened(cinema);

    if (!opened.has_value())
    {
        ++InPlace();
        opened = OpenMovie(path);
    }

    std::unique_ptr<MCSmackTag>& movie = opened->Movie;

    if (movie == nullptr || movie->Player == nullptr)
    {
        return std::unexpected(std::format("the operation's video {} can't be read", path));
    }

    auto video = std::make_unique<MCOperationVideo>(Key{});
    const MCSmackerPlayer& player = *movie->Player;
    video->_Indices.resize(static_cast<size_t>(player.Width()) * static_cast<size_t>(player.Height()));
    // 1998's scan lines over the HD frames: one for each row an interlaced movie lights, its others black.
    const uint32_t flags = movie->Player->Decoder().Flags();

    if ((flags & MCSmacker::FlagYInterlaced) != 0 && (flags & MCSmacker::FlagYDoubled) == 0)
    {
        video->_ScanLines = player.Height() / 2;
    }

    video->_Movie = std::move(movie);
    video->_Live = MCUiNewLive();
    video->_Hd = std::move(opened->Hd);

    if (incoming && SoundSystem() != nullptr)
    {
        SoundSystem()->PlayBettySample(IncomingBetty);
        video->_Incoming = true;
    }

    return video;
}

bool MCOperationVideo::Step()
{
    if (_Over || Paused())
    {
        return false;
    }

    // Betty's line first, as 1998's operation tab waited for it.
    if (_Incoming)
    {
        if (SoundSystem() != nullptr && SoundSystem()->IsChannelPlaying(BettyChannel))
        {
            return false;
        }

        _Incoming = false;
    }

    // Port-only (the WIP 14 review): the first HD frame waited for over the game's frames, never in one (it was
    // primed while the briefing prepared): the 1998 movie's clock starts with it.
    if (_Shown == 0 && _Hd != nullptr && !_Hd->Ahead())
    {
        return false;
    }

    MCSmackerPlayer& player = *_Movie->Player;

    if (player.Wait())
    {
        return false;
    }

    const uint32_t frame = player.FrameNum();

    if (const std::expected<void, std::string> done = player.DoFrame(); !done)
    {
        SDL_Log("Menus: the operation's video %s stops at frame %u: %s", _Movie->FileName.c_str(), frame,
                done.error().c_str());
        _Over = true;
        return false;
    }

    player.CopyFrame(_Indices, 0, 0, player.Width(), player.Height());

    if (MCFrameLog::Scope part("menus.video.picture"); true)
    {
        _Picture = Pictured(frame);
    }

    _Shown = frame + 1;

    if (_Shown >= player.Frames())
    {
        _Over = true;
    }
    else
    {
        player.NextFrame();
    }

    return true;
}

std::shared_ptr<const MCUiTexture> MCOperationVideo::Pictured(uint32_t frame)
{
    const MCSmackerPlayer& player = *_Movie->Player;
    const int32_t width = player.Width();
    const int32_t height = player.Height();

    if (_Hd != nullptr)
    {
        std::expected<std::shared_ptr<const MCHdArt::Frame>, std::string> hd =
            _Hd->Next(_Indices, width, height, width);

        if (!hd)
        {
            DropHd(std::format("frame {}: {}", frame, hd.error()));
        }
        else if (MenusOnGpu())
        {
            // Port-only (the WIP 14 review): its planes for the GPU, which makes its colours (the CPU's conversion took
            // 1-4 ms of the game's thread a frame).
            return MCUiMakeMovieTexture(*hd, ScanTablesFor((*hd)->Height), _Live);
        }
        else if (std::expected<std::vector<uint8_t>, std::string> colors = MCHdMovie::Rgba(**hd); colors)
        {
            if (const std::shared_ptr<const std::vector<MCUiScanTable>>& tables = ScanTablesFor((*hd)->Height);
                tables != nullptr)
            {
                MCVideoMenu::ScanLinesOver(*colors, (*hd)->Width, *tables);
            }

            return MCRmlRecorder::MakeTexture((*hd)->Width, (*hd)->Height, std::move(*colors), true, _Live);
        }
        else
        {
            DropHd(std::format("frame {}: {}", frame, colors.error()));
        }
    }

    // The movie's own colours (1998's window remapped them to the game's palette, its screen being 8-bit), its pixels
    // drawn as the 1998 art's are; an interlaced movie's rows between its own black, as 1998's window left them (its
    // pane wiped to the game palette's black).
    const std::array<uint8_t, 768>& palette = player.Palette();
    const bool gaps = _ScanLines > 0;
    std::vector<uint8_t> pixels(_Indices.size() * PixelBytes);

    for (size_t at = 0; at < _Indices.size(); ++at)
    {
        uint8_t* pixel = pixels.data() + at * PixelBytes;
        pixel[3] = Opaque;

        if (gaps && (at / static_cast<size_t>(width)) % 2 != 0)
        {
            continue;
        }

        const size_t colour = static_cast<size_t>(_Indices[at]) * PaletteBytes;
        pixel[0] = palette[colour];
        pixel[1] = palette[colour + 1];
        pixel[2] = palette[colour + 2];
    }

    return MCRmlRecorder::MakeTexture(width, height, std::move(pixels), false, _Live);
}

const std::shared_ptr<const std::vector<MCUiScanTable>>& MCOperationVideo::ScanTablesFor(int32_t height)
{
    if (_ScanLines > 0 && (_ScanTables == nullptr || _ScanTables->size() != static_cast<size_t>(std::max(height, 0))))
    {
        _ScanTables = std::make_shared<const std::vector<MCUiScanTable>>(
            MCVideoMenu::ScanTables(MCVideoMenu::ScanLines(height, _ScanLines)));
    }

    return _ScanTables;
}

void MCOperationVideo::DropHd(std::string_view why)
{
    SDL_Log("HD movie: %s: %.*s; the original plays on", _Movie->FileName.c_str(), static_cast<int>(why.size()),
            why.data());
    _HdDropped = std::move(_Hd);
}

void MCOperationVideo::Pause(bool paused)
{
    _Movie->Player->Pause(paused);
}

bool MCOperationVideo::Paused() const
{
    return _Movie->Player->Paused();
}

uint32_t MCOperationVideo::Frames() const
{
    return _Movie->Player->Frames();
}

double MCOperationVideo::Seconds() const
{
    return Frames() * static_cast<double>(_Movie->Player->Decoder().MicrosecondsPerFrame()) / MicrosecondsPerSecond;
}

double MCOperationVideo::SecondsShown() const
{
    return _Shown * static_cast<double>(_Movie->Player->Decoder().MicrosecondsPerFrame()) / MicrosecondsPerSecond;
}

int32_t MCOperationVideo::Width() const
{
    return _Movie->Player->Width();
}

int32_t MCOperationVideo::Height() const
{
    return _Movie->Player->Height();
}

// MCOperationVideoWindow

MCOperationVideoWindow::MCOperationVideoWindow()
{
    SetDocument(WindowDocument);
    // Docked beside the briefing, not over it: the briefing takes the mouse and the keys the window leaves.
    Modal = false;
    PassesKeys = true;
    Back = [this] { Close(); };
    // No picture and no height until a video plays (the bound styles are read as the document loads).
    _Still = MCCampaignScreen::NoPicture;
    _Height = NoHeight;
}

MCOperationVideoWindow::~MCOperationVideoWindow() = default;

void MCOperationVideoWindow::MakeModels(Rml::Context& context)
{
    _Model = std::make_unique<MCRmlModel>(context, WindowModel);
    MCRmlModel& model = *_Model;
    model.Value("eyebrow", _Eyebrow);
    model.Value("still", _Still);
    model.Value("height", _Height);
    model.Value("playing", _Playing);
    model.Value("paused", _Paused);
    model.Value("percent", _Percent);
    model.Value("time", _Time);
}

void MCOperationVideoWindow::OnLoaded(Rml::ElementDocument& /*document*/)
{
    OnClick(PauseId, [this] { TogglePause(); });
    OnClick(CloseId, [this] { Close(); });
    // Space pauses wherever the focus is (RmlUi's own would press the button with it).
    TakeKeysFirst();
}

void MCOperationVideoWindow::OnDestroy()
{
    _Video.reset();
    ShowLive(nullptr);
    _Model.reset();
    MCRmlScreen::OnDestroy();
}

void MCOperationVideoWindow::OnHide()
{
    // The video goes with the window (its sound stopped), and its last frame's picture.
    _Video.reset();
    ShowLive(nullptr);
}

void MCOperationVideoWindow::Play(std::unique_ptr<MCOperationVideo> video, std::string eyebrow, std::string still)
{
    _Video = std::move(video);
    ShowLive(nullptr);
    _Eyebrow = std::move(eyebrow);
    _Still = std::move(still);
    const float height =
        _Video->Width() > 0 ? MCVideoMenu::VideoUnits * static_cast<float>(_Video->Height()) / _Video->Width() : 0.0f;
    _Height = std::format("{:.1f}dp", height);
    Fill(true);
}

void MCOperationVideoWindow::DockAt(float left, float width, float bottom)
{
    const MCOptionalRef<Rml::ElementDocument> document = Document();
    Rml::Element* player = document.has_value() ? document->get().GetElementById(PlayerId) : nullptr;
    Rml::Element* place = player != nullptr ? player->GetParentNode() : nullptr;
    const std::array<float, 3> docked = {left, width, bottom};

    if (place == nullptr || docked == _Docked)
    {
        return;
    }

    // Placed in its place's box (the player is absolute in it), its own height kept.
    _Docked = docked;
    const Rml::Vector2f corner = place->GetAbsoluteOffset(Rml::BoxArea::Padding);
    const Rml::Vector2f size = place->GetBox().GetSize(Rml::BoxArea::Padding);
    player->SetProperty("left", std::format(PixelsFormat, left - corner.x));
    player->SetProperty("right", "auto");
    player->SetProperty("width", std::format(PixelsFormat, width));
    player->SetProperty("bottom", std::format(PixelsFormat, corner.y + size.y - bottom));
}

MCOptionalRef<MCOperationVideo> MCOperationVideoWindow::Video() const
{
    return _Video != nullptr ? MCOptionalRef<MCOperationVideo>(*_Video) : std::nullopt;
}

void MCOperationVideoWindow::TogglePause()
{
    if (_Video == nullptr)
    {
        return;
    }

    _Video->Pause(!_Video->Paused());
    Fill(false);
}

void MCOperationVideoWindow::Close()
{
    Hide();
}

void MCOperationVideoWindow::Fill(bool all)
{
    const bool playing = _Video != nullptr && _Video->Picture() != nullptr;
    const bool paused = _Video != nullptr && _Video->Paused();
    const int percent = _Video != nullptr && _Video->Frames() > 0
                            ? static_cast<int>(_Video->Shown() * static_cast<uint64_t>(WholePercent) / _Video->Frames())
                            : 0;
    const std::string time = _Video != nullptr
                                 ? std::format(MCVideoMenu::AlongFormat, MCVideoMenu::TimeText(_Video->SecondsShown()),
                                               MCVideoMenu::TimeText(std::round(_Video->Seconds())))
                                 : std::string();
    const bool keys = all || paused != _Paused;
    const auto keep = [this, all](auto& value, auto made, const char* name)
    {
        if (all || value != made)
        {
            value = std::move(made);

            if (_Model != nullptr && !all)
            {
                _Model->Changed(name);
            }
        }
    };

    keep(_Playing, playing, "playing");
    keep(_Paused, paused, "paused");
    keep(_Percent, percent, "percent");
    keep(_Time, time, "time");

    if (all && _Model != nullptr)
    {
        _Model->Changed();
    }

    if (keys)
    {
        Keys = {{"Space", _Paused ? "Play" : "Pause"}, {"Esc", "Close"}};
        ShowKeys();
    }
}

bool MCOperationVideoWindow::OnKey(int key, int /*modifiers*/)
{
    if (key != Rml::Input::KI_SPACE)
    {
        return false;
    }

    TogglePause();
    return true;
}

void MCOperationVideoWindow::OnFrame()
{
    if (!Shown() || _Video == nullptr)
    {
        return;
    }

    if (_Video->Step())
    {
        ShowLive(_Video->Picture());
    }

    // At its end, back to the briefing (1998's window closed with the movie).
    if (_Video->Over())
    {
        Close();
        return;
    }

    Fill(false);
}

// MCVideoMenu

bool MCVideoMenu::Open(std::string_view cinema, std::string eyebrow)
{
    // Port-only (stage 9): no 1998 operation tab plays it in its place.
    MCOperationVideoWindow& made = MCRmlFlow::Needed(TheWindow(), "the operation's video");

    // 1998's operation tab: Betty's "incoming transmission" over the operation's picture, when the mission names an
    // operation, then the movie.
    const std::shared_ptr<MCLogistics> logistics = GlobalLog();
    const int32_t operation = logistics != nullptr ? logistics->Operation : 0;
    std::expected<std::unique_ptr<MCOperationVideo>, std::string> video =
        MCOperationVideo::Open(cinema, operation != 0);

    if (!video)
    {
        SDL_Log("Menus: %s", video.error().c_str());
        return false;
    }

    std::string still(MCCampaignScreen::NoPicture);

    if (operation != 0)
    {
        still = std::format("image(art:logart/{}{} contain center center)", CurPlanet == 0 ? "lsb_op" : "mcxcard",
                            operation);
    }

    made.Play(std::move(*video), std::move(eyebrow), std::move(still));
    made.Show();
    return true;
}

void MCVideoMenu::Prepare(std::string_view cinema)
{
    std::shared_ptr<MCOpening>& ahead = Ahead();

    if (ahead != nullptr && ahead->Cinema == cinema)
    {
        return;
    }

    ahead = std::make_shared<MCOpening>();
    ahead->Cinema = cinema;
    MCRmlArt::OnReader(
        [opening = ahead, path = GamePath(MoviePath, cinema, ".smk")]
        {
            MCOpened opened = OpenMovie(path);

            {
                const std::scoped_lock lock(opening->Lock);
                opening->Opened = std::move(opened);
            }

            opening->Done.notify_all();
        });
}

bool MCVideoMenu::Prepared()
{
    const std::shared_ptr<MCOpening>& ahead = Ahead();

    if (ahead == nullptr)
    {
        return true;
    }

    const std::scoped_lock lock(ahead->Lock);
    return ahead->Opened.has_value() && (ahead->Opened->Hd == nullptr || ahead->Opened->Hd->Ahead());
}

void MCVideoMenu::Unprepare()
{
    Ahead().reset();
}

uint64_t MCVideoMenu::OpenedInPlace()
{
    return InPlace();
}

void MCVideoMenu::Close()
{
    if (const MCOptionalRef<MCOperationVideoWindow> window = Window(); window.has_value() && window->get().Shown())
    {
        window->get().Close();
    }
}

MCOptionalRef<MCOperationVideoWindow> MCVideoMenu::Window()
{
    return MCRmlFlow::Alive(TheWindow());
}

bool MCVideoMenu::Shown()
{
    const MCOptionalRef<MCOperationVideoWindow> window = Window();
    return window.has_value() && window->get().Shown();
}

std::vector<float> MCVideoMenu::ScanLines(int32_t height, int32_t lines)
{
    std::vector<float> rows(static_cast<size_t>(std::max(height, 0)), 1.0f);

    if (height <= 0 || lines <= 0)
    {
        return rows;
    }

    double total = 0.0;

    for (int32_t row = 0; row < height; ++row)
    {
        float sum = 0.0f;

        for (int32_t sample = 0; sample < ScanSamples; ++sample)
        {
            const float at = (static_cast<float>(row) + (static_cast<float>(sample) + 0.5f) / ScanSamples) *
                             static_cast<float>(lines) / static_cast<float>(height);
            const float along = at - std::floor(at);
            sum += ScanGap + (1.0f - ScanGap) * std::pow(std::sin(std::numbers::pi_v<float> * along), ScanShape);
        }

        rows[static_cast<size_t>(row)] = sum / ScanSamples;
        total += rows[static_cast<size_t>(row)];
    }

    const auto mean = static_cast<float>(total / height);

    for (float& row : rows)
    {
        row /= mean;
    }

    return rows;
}

void MCVideoMenu::ScanLinesOver(std::vector<uint8_t>& rgba, int32_t width, std::span<const float> rows)
{
    ScanLinesOver(rgba, width, ScanTables(rows));
}

std::vector<MCVideoMenu::MCScanTable> MCVideoMenu::ScanTables(std::span<const float> rows)
{
    std::vector<MCScanTable> tables(rows.size());

    for (size_t row = 0; row < rows.size(); ++row)
    {
        for (size_t value = 0; value < tables[row].size(); ++value)
        {
            tables[row][value] =
                static_cast<uint8_t>(std::min(std::lround(static_cast<int>(value) * rows[row]), long{Opaque}));
        }
    }

    return tables;
}

void MCVideoMenu::ScanLinesOver(std::vector<uint8_t>& rgba, int32_t width, std::span<const MCScanTable> tables)
{
    const size_t rowBytes = static_cast<size_t>(std::max(width, 0)) * PixelBytes;

    for (size_t row = 0; row < tables.size() && (row + 1) * rowBytes <= rgba.size(); ++row)
    {
        uint8_t* pixel = rgba.data() + row * rowBytes;
        const MCScanTable& table = tables[row];

        for (size_t at = 0; at < rowBytes; at += PixelBytes)
        {
            // Red, green and blue; the alpha as it was (the frames are opaque).
            for (size_t channel = 0; channel < PixelBytes - 1; ++channel)
            {
                pixel[at + channel] = table[pixel[at + channel]];
            }
        }
    }
}

std::string MCVideoMenu::TimeText(double seconds)
{
    const auto whole = static_cast<int>(std::max(seconds, 0.0));
    return std::format(TimeFormat, whole / SecondsPerMinute, whole % SecondsPerMinute);
}
