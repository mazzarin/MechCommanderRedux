#include "stdafx.h"
#include "ui/MCRmlSystem.h"
#include "platform/MCDisplay.h"
#include "platform/MCInput.h"
#include "platform/MCUtf8Path.h"
#include "lib/MCFirstUse.h"
#include "ui/MCRmlArt.h"

#include <atomic>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <optional>

namespace
{
    constexpr double NanosecondsPerSecond = 1e9;

    /// <summary>The folder under the app's own that holds the menus' files.</summary>
    constexpr std::string_view UiFolder = "ui";

    /// <summary>RmlUi's warnings and errors so far (MCRmlSystem::Warnings).</summary>
    std::atomic<size_t> WarningsLogged = 0;

    /// <summary>The tests' clipboard (MCRmlSystem::KeepClipboardHere): none, the system's.</summary>
    struct MCKeptClipboard
    {
        std::mutex Lock;
        std::optional<std::string> Text;
    };

    MCKeptClipboard& KeptClipboard()
    {
        static MCKeptClipboard kept;
        return kept;
    }

    /// <summary>The tests' clipboard handed to <paramref name="use"/> while it's on; whether it is.</summary>
    bool KeptHere(const std::function<void(std::string& kept)>& use)
    {
        MCKeptClipboard& kept = KeptClipboard();
        const std::scoped_lock lock(kept.Lock);

        if (!kept.Text.has_value())
        {
            return false;
        }

        use(*kept.Text);
        return true;
    }

    /// <summary>The name RmlUi's messages of <paramref name="type"/> are logged with.</summary>
    std::string_view TypeName(Rml::Log::Type type)
    {
        switch (type)
        {
            case Rml::Log::LT_ERROR:
            case Rml::Log::LT_ASSERT:
                return "error";
            case Rml::Log::LT_WARNING:
                return "warning";
            case Rml::Log::LT_INFO:
                return "info";
            default:
                return "debug";
        }
    }
}

MCRmlSystem::MCRmlSystem(MCOptionalRef<SDL_Window> window)
    : _Window(window.has_value() ? std::optional(SDL_GetWindowID(&window->get())) : std::nullopt)
{
}

MCRmlSystem::~MCRmlSystem() = default;

void MCRmlSystem::SetClock(MCClock clock)
{
    _Clock = std::move(clock);
}

double MCRmlSystem::GetElapsedTime()
{
    return _Clock ? _Clock() : static_cast<double>(SDL_GetTicksNS()) / NanosecondsPerSecond;
}

bool MCRmlSystem::LogMessage(Rml::Log::Type type, const Rml::String& message)
{
    if (type == Rml::Log::LT_WARNING || type == Rml::Log::LT_ERROR || type == Rml::Log::LT_ASSERT)
    {
        ++WarningsLogged;
    }

    // RmlUi's debug messages say what it does every frame; the rest are worth the log.
    if (type != Rml::Log::LT_DEBUG)
    {
        SDL_Log("Menus (RmlUi) %.*s: %s", static_cast<int>(TypeName(type).size()), TypeName(type).data(),
                message.c_str());
    }

    return true;
}

size_t MCRmlSystem::Warnings()
{
    return WarningsLogged;
}

void MCRmlSystem::KeepClipboardHere(bool here)
{
    MCKeptClipboard& kept = KeptClipboard();
    const std::scoped_lock lock(kept.Lock);
    kept.Text = here ? std::optional(std::string()) : std::nullopt;
}

std::string MCRmlSystem::ClipboardKeptHere()
{
    MCKeptClipboard& kept = KeptClipboard();
    const std::scoped_lock lock(kept.Lock);
    return kept.Text.value_or(std::string());
}

void MCRmlSystem::SetClipboardText(const Rml::String& text)
{
    if (KeptHere([&text](std::string& kept) { kept = text; }))
    {
        return;
    }

    if (!SDL_SetClipboardText(text.c_str()))
    {
        SDL_Log("Menus: can't put %zu bytes of text on the clipboard: %s", text.size(), SDL_GetError());
    }
}

void MCRmlSystem::GetClipboardText(Rml::String& text)
{
    if (KeptHere([&text](const std::string& kept) { text = kept; }))
    {
        return;
    }

    char* clipboard = SDL_GetClipboardText();
    text = clipboard != nullptr ? clipboard : "";
    SDL_free(clipboard);
}

MCOptionalRef<SDL_Window> MCRmlSystem::TextWindow() const
{
    if (_Window.has_value())
    {
        return MCOptionalOf(SDL_GetWindowFromID(*_Window));
    }

    const std::shared_ptr<MCDisplay> display = MCInput::Display();
    return display != nullptr ? MCOptionalRef<SDL_Window>(display->Window()) : std::nullopt;
}

void MCRmlSystem::ActivateKeyboard(Rml::Vector2f caretPosition, float lineHeight)
{
    const MCOptionalRef<SDL_Window> window = TextWindow();

    if (!window.has_value())
    {
        return;
    }

    // The caret's place, in the window's points, for the system's input methods (their candidates beside it).
    const float density = std::max(SDL_GetWindowPixelDensity(&window->get()), 1.0f);
    const SDL_Rect area{static_cast<int>(caretPosition.x / density), static_cast<int>(caretPosition.y / density), 1,
                        std::max(static_cast<int>(lineHeight / density), 1)};
    SDL_SetTextInputArea(&window->get(), &area, 0);
    SetTextInput(window->get(), true);
}

void MCRmlSystem::DeactivateKeyboard()
{
    if (const MCOptionalRef<SDL_Window> window = TextWindow(); window.has_value())
    {
        SetTextInput(window->get(), false);
    }
}

void MCRmlSystem::SetTextInput(SDL_Window& window, bool on)
{
    if (on == _Typing)
    {
        return;
    }

    _Typing = on;

    // The game's window: the game's input keeps text input as asked (its chat asks too); another (a test's): SDL's.
    if (!_Window.has_value())
    {
        MCInput::SetTextInput(on);
    }
    else if (!(on ? SDL_StartTextInput(&window) : SDL_StopTextInput(&window)))
    {
        SDL_Log("Menus: SDL's text input didn't %s in window %u: %s", on ? "start" : "stop", SDL_GetWindowID(&window),
                SDL_GetError());
    }
}

/// <summary>
/// The files read ahead (MCRmlFiles::ReadAhead), by the path RmlUi opens each by: being read (none yet) or read; taken
/// by its open. Shared by the game's thread and the menus' readers, under its lock.
/// </summary>
struct MCRmlFiles::MCAhead
{
    std::mutex Lock;
    /// <summary>Told as each read ends.</summary>
    std::condition_variable Read;
    std::map<std::string, std::optional<std::expected<std::vector<char>, std::string>>, std::less<>> Files;
    /// <summary>
    /// The paths RmlUi has opened: a style sheet or template it keeps, which it never opens again, isn't read ahead.
    /// </summary>
    std::set<std::string, std::less<>> Opened;
};

namespace
{
    /// <summary>
    /// A document's head's end, and the tag and attribute naming a file it links (a style sheet, a template).
    /// </summary>
    constexpr std::string_view HeadEnd = "</head>";
    constexpr std::string_view LinkTag = "<link";
    constexpr std::string_view TagEnd = ">";
    constexpr std::string_view HrefStart = "href=\"";
    constexpr char HrefEnd = '"';

    /// <summary>
    /// The first <paramref name="most"/> bytes of <paramref name="path"/> under <paramref name="folder"/> (MCRmlFiles'
    /// paths: one reaching out of it refused), from any thread.
    /// </summary>
    std::expected<std::vector<char>, std::string> ReadUnder(const std::filesystem::path& folder, std::string_view path,
                                                            size_t most)
    {
        const std::filesystem::path relative = MCFileSystem::FromUtf8(std::string(path)).lexically_normal();

        if (path.empty() || relative.is_absolute() || relative.has_root_name() || relative.has_root_directory() ||
            std::any_of(relative.begin(), relative.end(),
                        [](const std::filesystem::path& part) { return part == ".."; }))
        {
            return std::unexpected(std::format("'{}' isn't a file of the menus' own", path));
        }

        const std::filesystem::path file = folder / relative;
        // Port-only (lib/MCFirstUse.h): a menus' file the game's thread reads in play (a screen over the battlefield).
        MCFirstUseScope use(
            MCFirstUseKind::Read, [&file] { return std::format("a menus' file: {}", MCFirstUses::FileName(file)); }, 0);
        std::ifstream stream(file, std::ios::binary);
        std::error_code error;
        const uintmax_t size = std::filesystem::file_size(file, error);

        if (!stream || error)
        {
            return std::unexpected(std::format("can't open {}{}", MCFileSystem::ToUtf8(file),
                                               error ? std::format(": {}", error.message()) : std::string()));
        }

        // In one read (a byte at a time took 17 ms for the 7.75 MB HD painting on the M4 Pro).
        std::vector<char> bytes(static_cast<size_t>(std::min<uintmax_t>(size, most)));
        stream.read(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        bytes.resize(static_cast<size_t>(std::max<std::streamsize>(stream.gcount(), 0)));
        use.Bytes = bytes.size();
        MCRmlFiles::BytesRead += bytes.size();
        return bytes;
    }

    /// <summary>
    /// The files the head of document <paramref name="text"/> (at <paramref name="document"/>) links, as RmlUi opens
    /// them: each link's href joined to the document's folder (RmlUi's JoinPath, for a relative path).
    /// </summary>
    std::vector<std::string> LinkedFiles(std::string_view text, std::string_view document)
    {
        std::vector<std::string> linked;
        const std::string_view head = text.substr(0, text.find(HeadEnd));
        const std::filesystem::path folder = MCFileSystem::FromUtf8(std::string(document)).parent_path();

        for (size_t at = head.find(LinkTag); at != std::string_view::npos; at = head.find(LinkTag, at + LinkTag.size()))
        {
            const std::string_view tag = head.substr(at, head.find(TagEnd, at) - at);
            const size_t start = tag.find(HrefStart);
            const size_t end =
                start != std::string_view::npos ? tag.find(HrefEnd, start + HrefStart.size()) : std::string_view::npos;

            if (end != std::string_view::npos)
            {
                const std::string_view href = tag.substr(start + HrefStart.size(), end - start - HrefStart.size());
                linked.push_back(
                    MCFileSystem::ToUtf8((folder / MCFileSystem::FromUtf8(std::string(href))).lexically_normal()));
            }
        }

        return linked;
    }

    /// <summary>
    /// On a reader: <paramref name="path"/> read into <paramref name="ahead"/>'s entry for it (made by whoever asked),
    /// those waiting told.
    /// </summary>
    std::expected<std::vector<char>, std::string> ReadInto(MCRmlFiles::MCAhead& ahead,
                                                           const std::filesystem::path& folder, const std::string& path)
    {
        std::expected<std::vector<char>, std::string> bytes =
            ReadUnder(folder, path, std::numeric_limits<size_t>::max());

        {
            const std::scoped_lock lock(ahead.Lock);

            if (const auto entry = ahead.Files.find(path); entry != ahead.Files.end())
            {
                entry->second = bytes;
            }
        }

        ahead.Read.notify_all();
        return bytes;
    }
}

MCRmlFiles::MCRmlFiles(std::filesystem::path folder) : _Folder(std::move(folder)), _Ahead(std::make_shared<MCAhead>())
{
}

MCRmlFiles::~MCRmlFiles() = default;

std::filesystem::path MCRmlFiles::AppFolder()
{
    // SDL's base path is the program's folder, or the Mac app's resources (null when it can't tell).
    const char* base = SDL_GetBasePath();
    return base != nullptr ? MCFileSystem::FromUtf8(base) / UiFolder : std::filesystem::path(UiFolder);
}

auto MCRmlFiles::Find(Rml::FileHandle file) -> MCOptionalRef<MCOpenFile>
{
    const auto found = _Open.find(file);
    return found != _Open.end() ? MCOptionalOf(found->second.get()) : std::nullopt;
}

std::expected<std::vector<char>, std::string> MCRmlFiles::ReadFile(std::string_view path) const
{
    return ReadStart(path, std::numeric_limits<size_t>::max());
}

std::expected<std::vector<char>, std::string> MCRmlFiles::ReadStart(std::string_view path, size_t most) const
{
    return ReadUnder(_Folder, path, most);
}

bool MCRmlFiles::Has(std::string_view path) const
{
    const std::filesystem::path relative = MCFileSystem::FromUtf8(std::string(path)).lexically_normal();
    std::error_code error;
    return !relative.is_absolute() && std::filesystem::is_regular_file(_Folder / relative, error);
}

void MCRmlFiles::ReadAhead(std::string_view document) const
{
    const std::string path(document);

    {
        const std::scoped_lock lock(_Ahead->Lock);

        // Read ahead already, and not opened since.
        if (!_Ahead->Files.try_emplace(path).second)
        {
            return;
        }
    }

    // The document first, then what its head links that RmlUi hasn't opened (nor is read ahead already).
    MCRmlArt::OnReader(
        [ahead = _Ahead, folder = _Folder, path]
        {
            const std::expected<std::vector<char>, std::string> text = ReadInto(*ahead, folder, path);

            if (!text)
            {
                return;
            }

            for (const std::string& linked : LinkedFiles(std::string_view(text->data(), text->size()), path))
            {
                {
                    const std::scoped_lock lock(ahead->Lock);

                    if (ahead->Opened.contains(linked) || !ahead->Files.try_emplace(linked).second)
                    {
                        continue;
                    }
                }

                ReadInto(*ahead, folder, linked);
            }
        });
}

std::optional<std::expected<std::vector<char>, std::string>> MCRmlFiles::TakeAhead(const std::string& path)
{
    std::unique_lock lock(_Ahead->Lock);
    _Ahead->Opened.insert(path);
    const auto entry = _Ahead->Files.find(path);

    if (entry == _Ahead->Files.end())
    {
        return std::nullopt;
    }

    // Port-only (lib/MCFirstUse.h): a read ahead not done yet, waited for on the game's thread.
    if (!entry->second.has_value())
    {
        MCFirstUseScope wait(
            MCFirstUseKind::Wait, [&path] { return std::format("a menus' file being read: {}", path); }, 0);
        _Ahead->Read.wait(lock, [&entry] { return entry->second.has_value(); });
    }

    std::expected<std::vector<char>, std::string> bytes = std::move(*entry->second);
    _Ahead->Files.erase(entry);
    return bytes;
}

Rml::FileHandle MCRmlFiles::Open(const Rml::String& path)
{
    std::optional<std::expected<std::vector<char>, std::string>> ahead = TakeAhead(path);
    std::expected<std::vector<char>, std::string> bytes = ahead.has_value() ? std::move(*ahead) : ReadFile(path);

    if (!bytes)
    {
        SDL_Log("Menus: %s", bytes.error().c_str());
        return 0;
    }

    auto open = std::make_unique<MCOpenFile>();
    open->Bytes = std::move(*bytes);
    const auto handle = reinterpret_cast<Rml::FileHandle>(open.get());
    _Open.emplace(handle, std::move(open));
    return handle;
}

void MCRmlFiles::Close(Rml::FileHandle file)
{
    _Open.erase(file);
}

size_t MCRmlFiles::Read(void* buffer, size_t size, Rml::FileHandle file)
{
    const MCOptionalRef<MCOpenFile> found = Find(file);

    if (!found.has_value())
    {
        return 0;
    }

    MCOpenFile& open = *found;
    const size_t count = std::min(size, open.Bytes.size() - open.At);
    std::copy_n(open.Bytes.begin() + static_cast<ptrdiff_t>(open.At), count, static_cast<char*>(buffer));
    open.At += count;
    return count;
}

bool MCRmlFiles::Seek(Rml::FileHandle file, long offset, int origin)
{
    const MCOptionalRef<MCOpenFile> found = Find(file);

    if (!found.has_value())
    {
        return false;
    }

    MCOpenFile& open = *found;
    const auto size = static_cast<int64_t>(open.Bytes.size());
    const int64_t from = origin == SEEK_SET ? 0 : origin == SEEK_CUR ? static_cast<int64_t>(open.At) : size;
    const int64_t to = from + offset;

    if (to < 0 || to > size)
    {
        return false;
    }

    open.At = static_cast<size_t>(to);
    return true;
}

size_t MCRmlFiles::Tell(Rml::FileHandle file)
{
    const MCOptionalRef<MCOpenFile> open = Find(file);
    return open.has_value() ? open->get().At : 0;
}

size_t MCRmlFiles::Length(Rml::FileHandle file)
{
    const MCOptionalRef<MCOpenFile> open = Find(file);
    return open.has_value() ? open->get().Bytes.size() : 0;
}
