#pragma once

#include "lib/MCOptionalRef.h"

#include <RmlUi/Core/FileInterface.h>
#include <RmlUi/Core/SystemInterface.h>

#include <atomic>
#include <string>
#include <unordered_map>
#include <vector>

/// <summary>
/// Port-only (SPEC-menus.md, "How it's built"): what RmlUi asks of the system: the time (the game's clock unless a
/// test gives its own, so a test's frames are the same each run), its messages in the game's log, the clipboard
/// (SDL's), and SDL's text input, started while a text box has the focus (its caret's place given to the system's
/// input methods).
/// </summary>
class MCRmlSystem final : public Rml::SystemInterface
{
public:
    /// <summary>A clock in seconds.</summary>
    using MCClock = std::function<double()>;

    /// <summary>The system for the window <paramref name="window"/> (none: the game's display's).</summary>
    explicit MCRmlSystem(MCOptionalRef<SDL_Window> window);
    ~MCRmlSystem() override;
    MCRmlSystem(const MCRmlSystem&) = delete;
    MCRmlSystem& operator=(const MCRmlSystem&) = delete;

    /// <summary>Reads the time from <paramref name="clock"/> from now on (none: the game's clock).</summary>
    void SetClock(MCClock clock);

    double GetElapsedTime() override;
    bool LogMessage(Rml::Log::Type type, const Rml::String& message) override;
    void SetClipboardText(const Rml::String& text) override;
    void GetClipboardText(Rml::String& text) override;
    void ActivateKeyboard(Rml::Vector2f caretPosition, float lineHeight) override;
    void DeactivateKeyboard() override;

    /// <summary>Whether SDL's text input is on for a text box (tests).</summary>
    bool Typing() const { return _Typing; }
    /// <summary>RmlUi's warnings and errors logged so far, every window's (tests).</summary>
    static size_t Warnings();
    /// <summary>
    /// For the tests: the menus' clipboard kept here while <paramref name="here"/>, empty at first, so a test's copy
    /// never reaches the system's; the system's again once off.
    /// </summary>
    static void KeepClipboardHere(bool here);
    /// <summary>For the tests: what the menus put on the clipboard kept here (<see cref="KeepClipboardHere"/>).</summary>
    static std::string ClipboardKeptHere();

private:
    /// <summary>The window text is typed into, when there is one.</summary>
    MCOptionalRef<SDL_Window> TextWindow() const;
    /// <summary>Text input on or off for the menus' text boxes.</summary>
    void SetTextInput(SDL_Window& window, bool on);

    MCClock _Clock;
    /// <summary>The window asked for, by SDL's id, which never outlives it (none: the game's display's).</summary>
    std::optional<SDL_WindowID> _Window;
    bool _Typing = false;
};

/// <summary>
/// Port-only: the menus' documents and style sheets, read from a folder of the app's own (its <c>ui</c> folder: beside
/// the program, or in the Mac app's resources). A path is a document's, relative to that folder; one reaching out of it
/// (<c>..</c>, an absolute path) is refused.
/// </summary>
class MCRmlFiles final : public Rml::FileInterface
{
public:
    /// <summary>The files under <paramref name="folder"/>.</summary>
    explicit MCRmlFiles(std::filesystem::path folder);
    ~MCRmlFiles() override;
    MCRmlFiles(const MCRmlFiles&) = delete;
    MCRmlFiles& operator=(const MCRmlFiles&) = delete;

    /// <summary>The app's own <c>ui</c> folder.</summary>
    static std::filesystem::path AppFolder();

    const std::filesystem::path& Folder() const { return _Folder; }

    /// <summary>
    /// The file <paramref name="path"/>'s bytes (a path under the folder), or why not; from any thread.
    /// </summary>
    std::expected<std::vector<char>, std::string> ReadFile(std::string_view path) const;
    /// <summary>
    /// The first <paramref name="most"/> bytes of the file <paramref name="path"/> (fewer in a shorter file), as
    /// <see cref="ReadFile"/> reads them: a picture's header.
    /// </summary>
    std::expected<std::vector<char>, std::string> ReadStart(std::string_view path, size_t most) const;

    /// <summary>The bytes read through any of the menus' files since the start (the tests: what a load read).</summary>
    static inline std::atomic<uint64_t> BytesRead{0};
    /// <summary>Whether the folder has the file <paramref name="path"/>.</summary>
    bool Has(std::string_view path) const;

    /// <summary>
    /// Port-only (SPEC-menus.md: no stutter): the document <paramref name="document"/> (a path under the folder) and
    /// the files its head links (its style sheets, its templates) that RmlUi hasn't opened yet, read on the menus'
    /// readers (MCRmlArt::OnReader) ahead of the document's read: RmlUi's <see cref="Open"/> of each then takes its
    /// bytes, waiting for a read not done yet, and the game's thread reads none of them. One read ahead serves one
    /// open. The game's thread's.
    /// </summary>
    void ReadAhead(std::string_view document) const;

    /// <summary>The design system's tokens (tokens.rcss, SPEC-design-system.md): each name with its value.</summary>
    using MCTokens = std::unordered_map<std::string, std::string>;
    /// <summary>A text with its tokens written as their values, and the names it gives that aren't tokens.</summary>
    struct MCResolved
    {
        std::string Text;
        std::vector<std::string> Unknown;
    };

    /// <summary>The tokens a sheet sets (<c>--name: value;</c>), each its first value, its comments left out.</summary>
    static MCTokens ParseTokens(std::string_view sheet);
    /// <summary><paramref name="text"/> with each <c>var(--name)</c> of a token written as its value.</summary>
    static MCResolved ResolveTokens(std::string_view text, const MCTokens& tokens);
    /// <summary>
    /// Each sheet and document <see cref="Open"/> gives RmlUi from now on has its tokens written as their values, as a
    /// preprocessor would: RmlUi reads plain values (its own variables restyle a hovered row's every var() property and
    /// keep a var() length's old size when the window's unit changes, mikke89/RmlUi#966).
    /// </summary>
    void SetTokens(MCTokens tokens) { _Tokens = std::move(tokens); }

    Rml::FileHandle Open(const Rml::String& path) override;
    void Close(Rml::FileHandle file) override;
    size_t Read(void* buffer, size_t size, Rml::FileHandle file) override;
    bool Seek(Rml::FileHandle file, long offset, int origin) override;
    size_t Tell(Rml::FileHandle file) override;
    size_t Length(Rml::FileHandle file) override;

    /// <summary>An open file: its bytes, read whole, and where reading has got to.</summary>
    struct MCOpenFile
    {
        std::vector<char> Bytes;
        size_t At = 0;
    };

    /// <summary>The files read ahead (ReadAhead), shared with the readers reading them.</summary>
    struct MCAhead;

private:
    /// <summary>The open file <paramref name="file"/> stands for; none for a handle this didn't give.</summary>
    MCOptionalRef<MCOpenFile> Find(Rml::FileHandle file);
    /// <summary>
    /// The bytes of <paramref name="path"/> read ahead, taken (waited for if not read yet); none when not read ahead.
    /// </summary>
    std::optional<std::expected<std::vector<char>, std::string>> TakeAhead(const std::string& path);

    std::filesystem::path _Folder;
    std::map<Rml::FileHandle, std::unique_ptr<MCOpenFile>> _Open;
    std::shared_ptr<MCAhead> _Ahead;
    MCTokens _Tokens;
};
