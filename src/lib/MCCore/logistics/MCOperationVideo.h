#pragma once

// Port-only (SPEC-menus.md's stage 8, BRIEFING): the operation's video in a window docked at the foot of the remade
// briefing's orders. Space on BRIEFING opens it there, 1998's own size, the briefing around it as it was (the
// user's, 26 Nov: "a really small pop-out that downplays"): the mission's OperationCinema (a Smacker movie in
// data\movies\, with its sound) after Betty's "incoming transmission" over the operation's picture, as 1998's operation
// tab played it, each frame shown from the HD art pack's when the 1998 window would show it, under 1998's scan lines;
// PAUSE (Space) holds it, how far along beside it, CLOSE (Escape), its end or another tab closes it.

#include "platform/MCUiDraws.h"
#include "ui/MCRmlScreen.h"

#include <array>
#include <span>

class MCHdMovie;
class MCRmlModel;
struct MCSmackTag;

/// <summary>The operation's video played: its frames as the menus draw them (a live picture), held or going.</summary>
class MCOperationVideo
{
    /// <summary>Only <see cref="Open"/> makes one.</summary>
    struct Key
    {
        explicit Key() = default;
    };

public:
    /// <summary>
    /// The movie <paramref name="cinema"/> (the mission's OperationCinema) opened, from its first frame; with
    /// <paramref name="incoming"/>, after Betty's "incoming transmission" (1998's, with the operation's picture); why
    /// not, when it can't be read. Port-only (the WIP 14 review): the one opened ahead (MCVideoMenu::Prepare) when it
    /// is this movie, waited for if it is still opening; else opened here.
    /// </summary>
    static std::expected<std::unique_ptr<MCOperationVideo>, std::string> Open(std::string_view cinema, bool incoming);

    explicit MCOperationVideo(Key);
    ~MCOperationVideo();
    MCOperationVideo(const MCOperationVideo&) = delete;
    MCOperationVideo& operator=(const MCOperationVideo&) = delete;

    /// <summary>The video moved along: Betty's line first, then each frame as it is due; whether a frame was shown.</summary>
    bool Step();

    /// <summary>Holds it where it is (its clock and sound stopped), or lets it go on.</summary>
    void Pause(bool paused);
    bool Paused() const;
    /// <summary>Whether Betty's line still plays before the first frame.</summary>
    bool Incoming() const { return _Incoming; }
    /// <summary>Whether its last frame has shown.</summary>
    bool Over() const { return _Over; }

    /// <summary>The frames shown, and the movie's.</summary>
    uint32_t Shown() const { return _Shown; }
    uint32_t Frames() const;
    /// <summary>How long it is, and how far along, in seconds.</summary>
    double Seconds() const;
    double SecondsShown() const;
    /// <summary>The movie's size (its 1998 pixels).</summary>
    int32_t Width() const;
    int32_t Height() const;
    /// <summary>Whether its frames are the HD art pack's.</summary>
    bool Hd() const { return _Hd != nullptr; }

    /// <summary>The frame shown last as a picture (premultiplied RGBA8); none before the first.</summary>
    const std::shared_ptr<const MCUiTexture>& Picture() const { return _Picture; }

private:
    /// <summary>
    /// The frame just decoded (<paramref name="frame"/>, in <see cref="_Indices"/>) as a picture: an HD frame's planes
    /// for the GPU's menus to make its colours (MCUiTexture::Movie), as release 9 had the game's renderer make them;
    /// its colours made here for the software renderer's.
    /// </summary>
    std::shared_ptr<const MCUiTexture> Pictured(uint32_t frame);
    /// <summary>The scan lines' tables for HD frames <paramref name="height"/> rows high (none without scan lines).</summary>
    const std::shared_ptr<const std::vector<MCUiScanTable>>& ScanTablesFor(int32_t height);
    /// <summary>The HD frames dropped, saying why (the 1998 frames show on).</summary>
    void DropHd(std::string_view why);

    std::unique_ptr<MCSmackTag> _Movie;
    std::unique_ptr<MCHdMovie> _Hd;
    /// <summary>Once dropped, kept until the video closes: closing it waits for the frame it is decoding.</summary>
    std::unique_ptr<MCHdMovie> _HdDropped;
    /// <summary>The frame decoded last, its palette indices.</summary>
    std::vector<uint8_t> _Indices;
    /// <summary>The scan lines over the HD frames: how many (the 1998 movie's lit rows; none if it has no gaps), and
    /// each of the HD frame's rows' brightness as a table (MCVideoMenu::ScanLines and ScanTables, made at the first HD
    /// frame, and handed to the GPU's menus with each).</summary>
    int32_t _ScanLines = 0;
    std::shared_ptr<const std::vector<MCUiScanTable>> _ScanTables;
    /// <summary>The live picture its frames are (MCUiTexture::Live): the GPU writes each over the last.</summary>
    uint64_t _Live = 0;
    std::shared_ptr<const MCUiTexture> _Picture;
    uint32_t _Shown = 0;
    bool _Incoming = false;
    bool _Over = false;
};

/// <summary>The window: the video, its eyebrow and title, PAUSE, how far along, CLOSE.</summary>
class MCOperationVideoWindow final : public MCRmlScreen
{
public:
    MCOperationVideoWindow();
    ~MCOperationVideoWindow() override;

    /// <summary>
    /// Plays <paramref name="video"/> in the window, shown over the briefing: <paramref name="eyebrow"/> names the
    /// operation; <paramref name="still"/> is the operation's picture while Betty speaks (a decorator; none: black).
    /// </summary>
    void Play(std::unique_ptr<MCOperationVideo> video, std::string eyebrow, std::string still);

    /// <summary>
    /// Round 15: the strip docked at the foot of BRIEFING's orders, the box from <paramref name="left"/>, as wide as
    /// <paramref name="width"/>, ending at <paramref name="bottom"/> (the context's pixels), wherever the window's shape
    /// puts their column.
    /// </summary>
    void DockAt(float left, float width, float bottom);

    /// <summary>PAUSE (Space), and CLOSE (Escape): the window gone, the video with it.</summary>
    void TogglePause();
    void Close();

    /// <summary>The video playing (the tests read it); none once closed.</summary>
    MCOptionalRef<MCOperationVideo> Video() const;
    /// <summary>How far along it shows ("0:24 of 0:49"), and as a percentage.</summary>
    const std::string& TimeText() const { return _Time; }
    int Percent() const { return _Percent; }

    bool OnKey(int key, int modifiers) override;
    void OnFrame() override;
    void OnDestroy() override;

protected:
    void MakeModels(Rml::Context& context) override;
    void OnLoaded(Rml::ElementDocument& document) override;
    void OnHide() override;

private:
    /// <summary>How far along, the button's word and the keys as the video stands; the values that changed told.</summary>
    void Fill(bool all);

    std::unique_ptr<MCRmlModel> _Model;
    std::unique_ptr<MCOperationVideo> _Video;

    // The model's values.
    std::string _Eyebrow;
    std::string _Still;
    std::string _Height;
    bool _Playing = false;
    bool _Paused = false;
    int _Percent = 0;
    std::string _Time;
    /// <summary>The strip's place as last set (left, width, bottom), so it lays out again only when it moves.</summary>
    std::array<float, 3> _Docked{};
};

namespace MCVideoMenu
{
    /// <summary>The live picture the window's video draws (MCRmlRecorder::LiveScheme).</summary>
    inline constexpr std::string_view LiveSource = "live:video";
    /// <summary>The video's width in the window (units: 1998's own, its 176 pixels on the 640x480 screen).</summary>
    inline constexpr float VideoUnits = 176.0f;

    /// <summary>
    /// Port-only (the user's, 26 Nov: "what if you did today's version with the bars over it", then of three strengths
    /// "Strong makes sense"): 1998's scan lines over the HD frames, a bar for each row the 1998 movie lights. A gap's
    /// brightness against a bar's middle; the bar's shape a sine to this power; each pixel row averaged over this many
    /// points of it.
    /// </summary>
    inline constexpr float ScanGap = 0.15f;
    inline constexpr float ScanShape = 0.6f;
    inline constexpr int32_t ScanSamples = 8;

    /// <summary>
    /// Each of <paramref name="height"/> pixel rows' brightness under <paramref name="lines"/> scan lines, scaled so
    /// their average is 1 (the picture as bright as without them, its blacks still black).
    /// </summary>
    std::vector<float> ScanLines(int32_t height, int32_t lines);

    /// <summary>The rows of <paramref name="rgba"/> (RGBA8, <paramref name="width"/> pixels a row) times <paramref name="rows"/>.</summary>
    void ScanLinesOver(std::vector<uint8_t>& rgba, int32_t width, std::span<const float> rows);

    /// <summary>
    /// A row's brightness as a table: each value a colour's red, green or blue can have, times it, as
    /// <see cref="ScanLinesOver"/> rounds it (the GPU's menus take it as MCUiTexture::ScanTables).
    /// </summary>
    using MCScanTable = MCUiScanTable;

    /// <summary>Port-only (the WIP 13 review): each of <paramref name="rows"/>' brightness as a table.</summary>
    std::vector<MCScanTable> ScanTables(std::span<const float> rows);

    /// <summary>
    /// The rows of <paramref name="rgba"/> times their brightness, from its <paramref name="tables"/>: the same bytes as
    /// the brightness's (each colour's product rounded once a row rather than once a pixel: 1998's scan lines over an HD
    /// frame took about a millisecond a frame).
    /// </summary>
    void ScanLinesOver(std::vector<uint8_t>& rgba, int32_t width, std::span<const MCScanTable> tables);
    /// <summary>How far along: "0:24 of 0:49" (each a time as <see cref="TimeFormat"/> writes it).</summary>
    inline constexpr std::string_view AlongFormat = "{} of {}";
    inline constexpr std::string_view TimeFormat = "{}:{:02}";

    /// <summary>
    /// Opens the window over the briefing playing the operation's video <paramref name="cinema"/>, named by
    /// <paramref name="eyebrow"/>; false (the log says why) when the movie can't be read. Port-only (stage 9): where the
    /// window can't be read, the game stops (MCRmlFlow::Broken).
    /// </summary>
    bool Open(std::string_view cinema, std::string eyebrow);

    /// <summary>
    /// Port-only (the WIP 14 review): the operation's video <paramref name="cinema"/> opened ahead on a menus' reader,
    /// for <see cref="Open"/> to take: its file read and the HD art pack's frames decoding from the first, while
    /// BRIEFING prepares (the change into it waits for <see cref="Prepared"/>), and again while it shows without one
    /// (its video played). One opened for another movie is let go; one for this one kept.
    /// </summary>
    void Prepare(std::string_view cinema);
    /// <summary>Whether the video opened ahead plays at once: opened, its first HD frame decoded (so with none).</summary>
    bool Prepared();
    /// <summary>The video opened ahead let go (the briefing gone).</summary>
    void Unprepare();
    /// <summary>For the tests: the videos <see cref="Open"/> opened itself, none having been opened ahead.</summary>
    uint64_t OpenedInPlace();

    /// <summary>The window closed, the video with it (the briefing hidden, a mission begun).</summary>
    void Close();

    /// <summary>The window, while the menus have it.</summary>
    MCOptionalRef<MCOperationVideoWindow> Window();

    /// <summary>Whether it shows.</summary>
    bool Shown();

    /// <summary>A time in seconds as the window writes it ("0:49").</summary>
    std::string TimeText(double seconds);
}
