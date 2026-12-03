#include "MCTest.h"
#include "../MCCrashTrace.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <expected>
#include <filesystem>
#include <future>
#include <iostream>
#include <mutex>
#include <source_location>
#include <span>
#include <string>
#include <thread>
#include <unordered_set>
#include <utility>

#include "iface/MCKeyBindings.h"
#include "lib/MCFatal.h"
#include "logistics/MCCampaignMenu.h"
#include "main/MCPrefs.h"
#include "MCPort.h"
#include "platform/MCAllocator.h"
#include "platform/MCFileSystem.h"
#include "platform/MCUtf8Path.h"
#include "sprite/MCHdArt.h"

namespace
{
    struct RunState
    {
        std::vector<std::string> Scopes;
        /// <summary>The open expected-assert scopes, innermost last.</summary>
        std::vector<std::reference_wrapper<MCTest::ExpectAssert>> ExpectedAsserts;
        std::string_view Current;
        size_t Passes = 0;
        size_t Failures = 0;
    };

    RunState& State()
    {
        static RunState state;
        return state;
    }

    /// <summary>The options given (<c>--name value</c>), by name without the dashes.</summary>
    std::vector<std::pair<std::string, std::string>>& Options()
    {
        static std::vector<std::pair<std::string, std::string>> options;
        return options;
    }

    std::string Lower(std::string_view text)
    {
        std::string lower(text);
        std::ranges::transform(lower, lower.begin(),
                               [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return lower;
    }

    /// <summary>Whether a test runs: no filters, or its name holds any filter, ignoring case.</summary>
    bool Selected(const MCTest::TestCase& test, const std::vector<std::string>& filters)
    {
        if (filters.empty())
        {
            return true;
        }

        const std::string name = Lower(test.Name);
        return std::ranges::any_of(filters,
                                   [&](const std::string& filter) { return name.find(filter) != std::string::npos; });
    }
}

namespace MCTest
{
    std::vector<TestCase>& Registry()
    {
        static std::vector<TestCase> registry;
        return registry;
    }

    Registrar::Registrar(std::string_view name, std::function<void()> body, std::string_view file, int line,
                         bool isolated)
    {
        Registry().push_back({name, std::move(body), file, line, isolated});
    }

    /// <summary>What <see cref="AtEnd"/> registered, in its order.</summary>
    std::vector<std::function<void()>>& EndRuns()
    {
        static std::vector<std::function<void()>> runs;
        return runs;
    }

    void AtEnd(std::function<void()> run)
    {
        EndRuns().push_back(std::move(run));
    }

    Scope::Scope(std::string_view text)
    {
        State().Scopes.emplace_back(text);
    }

    Scope::~Scope()
    {
        State().Scopes.pop_back();
    }

    void ReportFailure(std::string_view file, int line, std::string_view message)
    {
        RunState& state = State();
        ++state.Failures;
        std::cout << "  " << file << "(" << line << "): " << message << "\n";

        for (const std::string& scope : state.Scopes)
        {
            std::cout << "    in " << scope << "\n";
        }
    }

    void ReportPass()
    {
        ++State().Passes;
    }

    ExpectAssert::ExpectAssert(std::string_view text, int32_t count, const std::source_location& where)
        : _Text(Lower(text)), _Count(count), _Where(where)
    {
        State().ExpectedAsserts.emplace_back(*this);
    }

    ExpectAssert::~ExpectAssert()
    {
        std::vector<std::reference_wrapper<ExpectAssert>>& open = State().ExpectedAsserts;
        std::erase_if(open, [this](const ExpectAssert& expected) { return &expected == this; });

        if (_Count == AnyCount || _Seen == _Count)
        {
            ReportPass();
        }
        else
        {
            ReportFailure(_Where.file_name(), static_cast<int>(_Where.line()),
                          std::format("expected {} assert(s) holding \"{}\", saw {}", _Count, _Text, _Seen));
        }
    }

    void ReportAssert(std::string_view report, std::string_view file, int line)
    {
        const std::string lower = Lower(report);
        std::vector<std::reference_wrapper<ExpectAssert>>& open = State().ExpectedAsserts;

        for (auto expected = open.rbegin(); expected != open.rend(); ++expected)
        {
            if (lower.find(expected->get()._Text) != std::string::npos)
            {
                expected->get()._Seen++;
                return;
            }
        }

        ReportFailure(file, line, std::format("Assert failed: {}", report));
    }
}

std::optional<std::string_view> MCTest::Option(std::string_view name)
{
    for (const auto& [key, value] : Options())
    {
        if (key == name)
        {
            return value;
        }
    }

    return std::nullopt;
}

std::string_view MCTest::CurrentTestName()
{
    return State().Current;
}

namespace
{
    /// <summary>The runner's own option (not passed on to isolated tests' processes): how many isolated tests run at
    /// once.</summary>
    constexpr std::string_view JobsOption = "--jobs";
    /// <summary>The runner's own option: the temporary folder this process runs in (a worker's).</summary>
    constexpr std::string_view TempFolderOption = "--temp-folder";
    /// <summary>The runner's own option: this process runs only the selected tests that share a process (the ones
    /// run beside the isolated tests' workers).</summary>
    constexpr std::string_view InProcessOption = "--in-process";
    /// <summary>The runner's own option: the seconds after which this process ends as failed, whatever it's at (a
    /// peer's, which nothing else would stop).</summary>
    constexpr std::string_view EndAfterOption = "--end-after";
    /// <summary>The most a peer's process runs: past every wait of its test together, on a loaded machine.</summary>
    constexpr std::chrono::seconds PeerLife{600};

    /// <summary>What starts the line a test's end prints, by whether it passed, and what ends it after its time.</summary>
    constexpr std::string_view PassedMark = "[   OK ] ";
    constexpr std::string_view FailedMark = "[ FAIL ] ";
    constexpr std::string_view MsWords = " ms)";
    /// <summary>What starts each line the run's summary names a failure on.</summary>
    constexpr std::string_view FailedLine = "  FAILED: ";
    /// <summary>What starts the line naming a process's tests, before its output.</summary>
    constexpr std::string_view ProcMark = "[ PROC ] ";

    /// <summary>The temporary folder of each worker running isolated tests at once, under the run's own: a worker's
    /// tests keep their user folder (mc_tests_user) and scratch files apart from the other workers'.</summary>
    constexpr std::string_view WorkerFolderPrefix = "mc_tests_worker_";

    /// <summary>The bytes an isolated test's output is read in at a time.</summary>
    constexpr size_t OutputChunk = 4096;

    /// <summary>A folder argument quoted: a trailing backslash would escape the closing quote, so it is doubled.</summary>
    std::string Quoted(std::string_view value)
    {
        const size_t trailing = value.size() - (value.find_last_not_of('\\') + 1);
        return std::format("\"{}{}\"", value, std::string(trailing, '\\'));
    }

    /// <summary>
    /// The command (UTF-8) running this program again: with <paramref name="selection"/> (the runner's arguments
    /// choosing its tests) and the options, in <paramref name="tempFolder"/> when given, its output and errors together
    /// when <paramref name="joinErrors"/>.
    /// </summary>
    std::string ChildCommand(std::string_view program, std::string_view selection,
                             const std::optional<std::filesystem::path>& tempFolder, bool joinErrors)
    {
        std::string command = std::format("\"{}\" {}", program, selection);

        for (const auto& [key, value] : Options())
        {
            command += std::format(" --{} {}", key, Quoted(value));
        }

        if (tempFolder.has_value())
        {
            command += std::format(" {} {}", TempFolderOption, Quoted(MCFileSystem::ToUtf8(*tempFolder)));
        }

#ifdef _WIN32
        // cmd.exe drops the first and last quote of a command that starts with one.
        command = "\"" + command + "\"";
#endif
        return joinErrors ? command + " 2>&1" : command;
    }

    /// <summary>
    /// The command (UTF-8) running an isolated test in a process of its own: <see cref="ChildCommand"/> with
    /// <c>--only</c> and the test's name.
    /// </summary>
    std::string IsolatedCommand(std::string_view program, const MCTest::TestCase& test,
                                const std::optional<std::filesystem::path>& tempFolder, bool joinErrors)
    {
        return ChildCommand(program, std::format("--only \"{}\"", test.Name), tempFolder, joinErrors);
    }

    /// <summary>
    /// The command (UTF-8) running the selected tests that share a process in a process of their own, in the run's
    /// temporary folder: <see cref="ChildCommand"/> with <c>--in-process</c> and the run's name filters.
    /// </summary>
    std::string InProcessCommand(std::string_view program, std::span<const std::string> filters)
    {
        std::string selection(InProcessOption);

        for (const std::string& filter : filters)
        {
            selection += " " + Quoted(filter);
        }

        return ChildCommand(program, selection, std::nullopt, true);
    }

    /// <summary>The names of the tests a run's output says passed: its lines "[   OK ] name (n ms)".</summary>
    std::unordered_set<std::string> PassedNames(std::string_view output)
    {
        std::unordered_set<std::string> names;

        for (size_t start = 0; start < output.size();)
        {
            const size_t end = std::min(output.find('\n', start), output.size());
            std::string_view line = output.substr(start, end - start);
            start = end + 1;

            if (line.ends_with('\r'))
            {
                line.remove_suffix(1);
            }

            const size_t time = line.rfind(" (");

            if (line.starts_with(PassedMark) && line.ends_with(MsWords) && time != std::string_view::npos &&
                time >= PassedMark.size())
            {
                names.emplace(line.substr(PassedMark.size(), time - PassedMark.size()));
            }
        }

        return names;
    }

    /// <summary>Whether a command's output is printed as it comes, as well as kept.</summary>
    enum class Echo : uint8_t
    {
        No,
        Yes,
    };

    /// <summary>
    /// Runs <paramref name="command"/> (UTF-8), keeping what it prints, and printing it as it comes when
    /// <paramref name="echo"/> says.
    /// </summary>
    /// <returns>Whether it exited 0, and its output (or why it couldn't start).</returns>
    std::pair<bool, std::string> RunCaptured(const std::string& command, Echo echo)
    {
        std::cout << std::flush;
#ifdef _WIN32
        // The wide call keeps every character of the UTF-8 command; popen would read it in the ANSI code page.
        FILE* pipe = _wpopen(MCFileSystem::FromUtf8(command).c_str(), L"r");
#else
        FILE* pipe = popen(command.c_str(), "r");
#endif

        if (pipe == nullptr)
        {
            return {false, std::format("  can't start {}: {}\n", command,
                                       std::error_code(errno, std::generic_category()).message())};
        }

        std::string output;
        std::array<char, OutputChunk> chunk{};

        for (size_t read = 0; (read = std::fread(chunk.data(), 1, chunk.size(), pipe)) > 0;)
        {
            output.append(chunk.data(), read);

            if (echo == Echo::Yes)
            {
                std::cout.write(chunk.data(), static_cast<std::streamsize>(read)) << std::flush;
            }
        }

#ifdef _WIN32
        const int status = _pclose(pipe);
#else
        const int status = pclose(pipe);
#endif
        return {status == 0, std::move(output)};
    }

    /// <summary>The words between the numbers of the summary a run prints last (main's), read back from an isolated
    /// test's output.</summary>
    constexpr std::string_view TestsPassedWords = " tests passed, ";
    constexpr std::string_view ChecksPassedWords = " checks passed, ";
    constexpr std::string_view FailedWords = " failed (";

    /// <summary>An isolated test's run: whether it passed, and its checks passed and failed.</summary>
    struct IsolatedRun
    {
        bool Passed = false;
        size_t Passes = 0;
        size_t Failures = 0;
    };

    /// <summary>
    /// An isolated test's run, from whether its process exited 0 and its output: the checks its summary counts (the last
    /// in the output). One that failed counts a check failed at least, as one that crashed before its summary does.
    /// </summary>
    IsolatedRun RunOf(bool passed, std::string_view output)
    {
        IsolatedRun run{.Passed = passed};
        const size_t summary = output.rfind(TestsPassedWords);
        std::string_view rest = summary == std::string_view::npos ? std::string_view() : output.substr(summary);
        // The number after `words` in what's left, if they come next, leaving what follows it.
        const auto numberAfter = [&](std::string_view words, size_t& number)
        {
            if (!rest.starts_with(words))
            {
                return false;
            }

            rest.remove_prefix(words.size());
            const auto [end, error] = std::from_chars(rest.data(), rest.data() + rest.size(), number);
            rest.remove_prefix(static_cast<size_t>(end - rest.data()));
            return error == std::errc();
        };

        size_t passes = 0;
        size_t failures = 0;

        if (numberAfter(TestsPassedWords, passes) && numberAfter(ChecksPassedWords, failures) &&
            rest.starts_with(FailedWords))
        {
            run.Passes = passes;
            run.Failures = failures;
        }

        run.Failures = passed ? run.Failures : std::max<size_t>(run.Failures, 1);
        return run;
    }

    /// <summary>A command run beside the isolated tests' workers: what it is, and the name its output is printed under.</summary>
    struct BesideCommand
    {
        std::string Command;
        std::string Name;
    };

    /// <summary>What the isolated tests' workers ran: each test's run, in their order, and whether the command run
    /// beside them exited 0, and its output.</summary>
    struct WorkersRun
    {
        std::vector<IsolatedRun> Runs;
        std::optional<std::pair<bool, std::string>> Beside;
    };

    /// <summary>
    /// Runs <paramref name="tests"/> (isolated ones), <paramref name="jobs"/> at a time, each worker's in a temporary
    /// folder of its own under this run's, and <paramref name="beside"/>, if given, from the start beside them, printing
    /// each one's output whole as it ends.
    /// </summary>
    /// <returns>What they ran, or why the workers' folders can't be made.</returns>
    std::expected<WorkersRun, std::string> RunIsolatedAtOnce(
        std::string_view program, std::span<const std::reference_wrapper<const MCTest::TestCase>> tests, int32_t jobs,
        const std::optional<BesideCommand>& beside)
    {
        std::vector<std::filesystem::path> folders;

        for (int32_t worker = 0; worker < jobs; ++worker)
        {
            std::error_code error;
            const std::filesystem::path folder =
                std::filesystem::temp_directory_path(error) / std::format("{}{}", WorkerFolderPrefix, worker);

            if (!error)
            {
                std::filesystem::create_directories(folder, error);
            }

            if (error)
            {
                return std::unexpected(
                    std::format("can't make the folder {}: {}", MCFileSystem::ToUtf8(folder), error.message()));
            }

            folders.push_back(folder);
        }

        WorkersRun run{.Runs = std::vector<IsolatedRun>(tests.size())};
        std::atomic<size_t> next = 0;
        std::mutex lock;
        const auto print = [&](std::string_view name, std::string_view output)
        {
            const std::scoped_lock guard(lock);
            std::cout << ProcMark << name << "\n" << output << std::flush;
        };

        const auto work = [&](const std::filesystem::path& folder)
        {
            for (size_t i = next++; i < tests.size(); i = next++)
            {
                const MCTest::TestCase& test = tests[i];
                const auto [passed, output] = RunCaptured(IsolatedCommand(program, test, folder, true), Echo::No);
                run.Runs[i] = RunOf(passed, output);
                print(test.Name, output);
            }
        };

        std::vector<std::thread> workers;

        // First, as it is the longest run of all.
        if (beside.has_value())
        {
            workers.emplace_back(
                [&]
                {
                    auto result = RunCaptured(beside->Command, Echo::No);
                    print(beside->Name, result.second);
                    run.Beside = std::move(result);
                });
        }

        for (const std::filesystem::path& folder : folders)
        {
            workers.emplace_back(work, folder);
        }

        for (std::thread& worker : workers)
        {
            worker.join();
        }

        return run;
    }

    /// <summary>An option's whole number from one up; none when <paramref name="text"/> isn't one.</summary>
    std::optional<int32_t> CountOf(std::string_view text)
    {
        int32_t count = 0;
        const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), count);
        return error == std::errc() && end == text.data() + text.size() && count >= 1 ? std::optional(count)
                                                                                      : std::nullopt;
    }

    /// <summary>Ends this process as failed once <paramref name="life"/> is over, whatever it's at then.</summary>
    void EndAfter(std::chrono::seconds life)
    {
        std::thread(
            [life]
            {
                std::this_thread::sleep_for(life);
                std::cout << std::format("  ended after its {} seconds\n", life.count()) << std::flush;
                std::_Exit(1);
            })
            .detach();
    }

    /// <summary>
    /// Makes <paramref name="folder"/> (UTF-8) this process's temporary folder (what temp_directory_path gives).
    /// </summary>
    /// <returns>Whether it was set.</returns>
    bool SetTempFolder(std::string_view folder)
    {
#ifdef _WIN32
        // Wide, so a folder outside the ANSI code page keeps every character.
        const std::filesystem::path path = MCFileSystem::FromUtf8(folder);
        return _wputenv_s(L"TMP", path.c_str()) == 0 && _wputenv_s(L"TEMP", path.c_str()) == 0;
#else
        return setenv("TMPDIR", std::string(folder).c_str(), 1) == 0;
#endif
    }
}

namespace
{
    /// <summary>This program, as it was started (its first argument): what peers and isolated tests run.</summary>
    std::string& ProgramPath()
    {
        static std::string path;
        return path;
    }

    /// <summary>The peers started so far, which names each one's temporary folder.</summary>
    std::atomic<int32_t> PeersStarted = 0;

    /// <summary>
    /// What starts the name of the folder in this process's temporary folder that keeps its running test's settings,
    /// the process's id after it: two runs sharing a temporary folder (two runs of --only started by hand) each empty
    /// their own before each test, never the other's.
    /// </summary>
    constexpr std::string_view SettingsFolderPrefix = "mc_tests_settings_";

    /// <summary>MCTest::SettingsFolder: set once this process's temporary folder is (main's options read).</summary>
    std::filesystem::path& SettingsPath()
    {
        static std::filesystem::path path;
        return path;
    }

    /// <summary>
    /// Empties this process's settings folder and makes it the game's (MCFileSystem::SetSettingsRoot), as a test is
    /// about to start: what the last one saved, or one of another run, is gone, and a test that set another folder
    /// leaves the next one this.
    /// </summary>
    /// <returns>Why it couldn't be, or nothing.</returns>
    std::optional<std::string> FreshSettings()
    {
        // The test before's saves of the settings (written off the game's thread) land in its folder, not this one's.
        FinishPrefsWrites();
        const std::filesystem::path& folder = SettingsPath();
        std::error_code error;
        std::filesystem::remove_all(folder, error);

        if (error)
        {
            return std::format("can't empty the tests' settings folder {}: {}", MCFileSystem::ToUtf8(folder),
                               error.message());
        }

        if (!MCFileSystem::SetSettingsRoot(folder))
        {
            return std::format("can't make {} the game's settings folder", MCFileSystem::ToUtf8(folder));
        }

        return std::nullopt;
    }
}

std::filesystem::path MCTest::SettingsFolder()
{
    return SettingsPath();
}

std::future<MCTest::PeerResult> MCTest::StartPeer(std::string_view name,
                                                  std::vector<std::pair<std::string, std::string>> options,
                                                  std::optional<std::filesystem::path> tempFolder)
{
    std::error_code error;
    const std::filesystem::path folder = tempFolder.has_value() ? *std::move(tempFolder)
                                                                : std::filesystem::temp_directory_path(error) /
                                                                      std::format("mc_tests_peer_{}", PeersStarted++);
    std::filesystem::create_directories(folder, error);
    std::string command = std::format("\"{}\" --only \"{}\"", ProgramPath(), name);

    for (const auto& [key, value] : Options())
    {
        command += std::format(" --{} {}", key, Quoted(value));
    }

    for (const auto& [key, value] : options)
    {
        command += std::format(" --{} {}", key, Quoted(value));
    }

    command += std::format(" {} {} {} {}", TempFolderOption, Quoted(MCFileSystem::ToUtf8(folder)), EndAfterOption,
                           PeerLife.count());
#ifdef _WIN32
    // cmd.exe drops the first and last quote of a command that starts with one.
    command = "\"" + command + "\"";
#endif
    command += " 2>&1";
    return std::async(std::launch::async, [command] { return RunCaptured(command, Echo::No); });
}

/// <summary>
/// Runs the registered tests. Arguments are name filters (a test runs when its name holds any of them, ignoring case);
/// <c>--list</c> prints the names instead, and <c>--only &lt;name&gt;</c> runs the one test of exactly that name in this
/// process (how isolated tests are run). <c>--jobs &lt;n&gt;</c> runs the isolated tests n at a time, each worker's in a
/// temporary folder of its own (its own user folder: a test that reads what earlier ones saved there may see less), and
/// the others beside them, in one process of their own (<c>--in-process</c>). Each test starts with a settings folder of
/// its own, empty (<see cref="MCTest::SettingsFolder"/>). Any other <c>--name value</c> is an option the tests read
/// (<see cref="MCTest::Option"/>). Exits 0 when every selected test passed.
/// </summary>
#ifdef _WIN32
// Windows hands main the command line in the ANSI code page, which can't spell every folder; wmain gets it whole.
int wmain(int argc, wchar_t** argv)
#else
int main(int argc, char** argv)
#endif
{
    if (const auto allocator = MCInitializeAllocator(); !allocator)
    {
        std::cerr << allocator.error() << "\n";
        return 1;
    }

    // A fatal error fails the test process; a message box would wait for someone to click it. A crash (or a CRT
    // assertion) prints its stack and writes mc_tests.dmp instead of showing a dialog.
    MCNoMessageBoxes = true;
    // The tests start campaigns at the first mission, whose briefing plays the operation's video by itself (1998's
    // AutoPlay): off but where a test of it turns it on, so each briefing opens as it shows.
    MCCampaignMenu::AutoPlaysVideo = false;
    MCCrashTrace::Install();
    // A failed Assert fails the test it happens in (the game only logs it), unless the test expects it.
    MCAssertHook = [](std::string_view report, const std::source_location& where)
    { MCTest::ReportAssert(report, where.file_name(), static_cast<int>(where.line())); };
    // The CONTROLS screen names keys as a US keyboard does, whatever this machine's layout, so its pictures are the
    // same on every machine.
    MCKeyBindings::SetLayout(nullptr);
    std::vector<std::string> arguments;

    for (int i = 0; i < argc; i++)
    {
        // A path converts the wide argument to UTF-8; on other systems it is UTF-8 already.
        arguments.push_back(MCFileSystem::ToUtf8(std::filesystem::path(argv[i])));
    }

    ProgramPath() = arguments[0];

    std::vector<std::string> filters;
    bool list = false;
    bool inProcess = false;
    std::optional<std::string_view> only;
    int32_t jobs = 1;

    for (int i = 1; i < argc; ++i)
    {
        std::string_view arg = arguments[i];

        if (arg == "--list")
        {
            list = true;
        }
        else if (arg == InProcessOption)
        {
            inProcess = true;
        }
        else if (arg == "--only" && i + 1 < argc)
        {
            only = arguments[++i];
        }
        else if (arg == JobsOption && i + 1 < argc)
        {
            const std::optional<int32_t> given = CountOf(arguments[++i]);

            if (!given.has_value())
            {
                std::cerr << JobsOption << " takes a number of tests to run at once, not \"" << arguments[i] << "\"\n";
                return 1;
            }

            jobs = *given;
        }
        else if (arg == EndAfterOption && i + 1 < argc)
        {
            const std::optional<int32_t> given = CountOf(arguments[++i]);

            if (!given.has_value())
            {
                std::cerr << EndAfterOption << " takes a number of seconds, not \"" << arguments[i] << "\"\n";
                return 1;
            }

            EndAfter(std::chrono::seconds(*given));
        }
        else if (arg == TempFolderOption && i + 1 < argc)
        {
            const std::string_view folder = arguments[++i];

            if (!SetTempFolder(folder))
            {
                std::cerr << "can't make " << folder << " the temporary folder\n";
                return 1;
            }
        }
        else if (arg.starts_with("--") && arg.size() > 2 && i + 1 < argc)
        {
            Options().emplace_back(std::string(arg.substr(2)), arguments[++i]);
        }
        else
        {
            filters.push_back(Lower(arg));
        }
    }

    std::vector<std::reference_wrapper<const MCTest::TestCase>> selected;

    for (const MCTest::TestCase& test : MCTest::Registry())
    {
        if ((only ? test.Name == *only : Selected(test, filters)) && !(inProcess && test.Isolated))
        {
            selected.emplace_back(test);
        }
    }

    if (list)
    {
        for (const MCTest::TestCase& test : selected)
        {
            std::cout << test.Name << "\n";
        }

        return 0;
    }

    {
        std::error_code error;
        SettingsPath() = std::filesystem::temp_directory_path(error) /
                         std::format("{}{}", SettingsFolderPrefix, MCPort::ProcessId());

        if (error)
        {
            std::cerr << "no temporary folder for the tests' settings: " << error.message() << "\n";
            return 1;
        }
    }

    RunState& state = State();
    std::vector<std::reference_wrapper<const MCTest::TestCase>> failed;
    // The isolated tests run by the workers, and the tests run here.
    std::vector<std::reference_wrapper<const MCTest::TestCase>> atOnce;
    std::vector<std::reference_wrapper<const MCTest::TestCase>> here;

    for (const MCTest::TestCase& test : selected)
    {
        (test.Isolated && !only && jobs > 1 ? atOnce : here).emplace_back(test);
    }

    // Beside the workers, the tests that share a process run in one of their own: run here, the sockets they open would
    // pass to each isolated test's process started meanwhile (popen hands a child what this process holds open),
    // keeping a port bound after its test closed it, and a closed link's other end from seeing it end.
    std::vector<std::reference_wrapper<const MCTest::TestCase>> sharing;

    if (!atOnce.empty())
    {
        sharing = std::exchange(here, {});
    }

    const auto runStart = std::chrono::steady_clock::now();
    // An isolated test's checks and result, counted in this run's.
    const auto count = [&](const MCTest::TestCase& test, const IsolatedRun& run)
    {
        state.Passes += run.Passes;
        state.Failures += run.Failures;

        if (!run.Passed)
        {
            failed.emplace_back(test);
        }
    };

    for (const MCTest::TestCase& test : here)
    {
        if (test.Isolated && !only)
        {
            std::cout << ProcMark << test.Name << std::endl;
            const auto [passed, output] =
                RunCaptured(IsolatedCommand(arguments[0], test, std::nullopt, true), Echo::Yes);
            count(test, RunOf(passed, output));
            continue;
        }

        std::cout << "[ RUN  ] " << test.Name << std::endl;
        const size_t failuresBefore = state.Failures;
        const auto start = std::chrono::steady_clock::now();
        state.Current = test.Name;

        try
        {
            if (const std::optional<std::string> problem = FreshSettings())
            {
                FAIL(*problem);
            }

            test.Body();
        }
        catch (const MCTest::RequireFailed&)
        {
        }
        catch (const std::exception& e)
        {
            MCTest::ReportFailure(test.File, test.Line, std::string("uncaught exception: ") + e.what());
        }
        catch (...)
        {
            MCTest::ReportFailure(test.File, test.Line, "uncaught exception");
        }

        state.Scopes.clear();
        state.Current = {};
        const auto ms =
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
        const bool passed = state.Failures == failuresBefore;

        if (!passed)
        {
            failed.emplace_back(test);
        }

        std::cout << (passed ? PassedMark : FailedMark) << test.Name << " (" << ms << MsWords << std::endl;
    }

    // The process the tests sharing one ran in beside the workers, when it failed past what its tests' lines show (its
    // exit after the last one's): named so the run fails.
    std::optional<std::string> besideFailed;

    if (!atOnce.empty())
    {
        const std::optional<BesideCommand> besideCommand =
            sharing.empty() ? std::nullopt
                            : std::optional<BesideCommand>({.Command = InProcessCommand(arguments[0], filters),
                                                            .Name = std::format("the other {} tests", sharing.size())});
        const auto workers = RunIsolatedAtOnce(arguments[0], atOnce, jobs, besideCommand);

        if (!workers)
        {
            std::cerr << workers.error() << "\n";
            return 1;
        }

        for (size_t i = 0; i < atOnce.size(); ++i)
        {
            count(atOnce[i], workers->Runs[i]);
        }

        if (workers->Beside.has_value())
        {
            // Their checks by their process's summary; a test failed unless its line says it passed (so all those after
            // a crash fail too).
            const auto& [passed, output] = *workers->Beside;
            const IsolatedRun run = RunOf(passed, output);
            state.Passes += run.Passes;
            state.Failures += run.Failures;
            const std::unordered_set<std::string> passedNames = PassedNames(output);
            const size_t failedBefore = failed.size();

            for (const MCTest::TestCase& test : sharing)
            {
                if (!passedNames.contains(std::string(test.Name)))
                {
                    failed.emplace_back(test);
                }
            }

            if (!passed && failed.size() == failedBefore)
            {
                besideFailed = std::format("{}' process, which failed after them", besideCommand->Name);
            }
        }
    }

    for (const std::function<void()>& run : MCTest::EndRuns())
    {
        run();
    }

    // The HD art's readers end before the statics they use go: one still reading as the process ended locked the held
    // streams' freed mutex and aborted (1 Dec, 3 of 20 runs of LOAD GAME's pick tests).
    MCHdArt::StopReaders();
    // The settings' last save written first (the WIP 16 review: the writer's thread was left running at exit).
    FinishPrefsWrites();

    // This process's settings folder, named by its id, goes with it, so the runs' folders don't pile up.
    {
        std::error_code error;
        std::filesystem::remove_all(SettingsPath(), error);

        if (error)
        {
            std::cerr << "can't remove the tests' settings folder " << MCFileSystem::ToUtf8(SettingsPath()) << ": "
                      << error.message() << "\n";
        }
    }

    const auto totalMs =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - runStart).count();
    std::cout << "\n"
              << selected.size() - failed.size() << " of " << selected.size() << TestsPassedWords << state.Passes
              << ChecksPassedWords << state.Failures << FailedWords << totalMs << MsWords << "\n";

    for (const MCTest::TestCase& test : failed)
    {
        std::cout << FailedLine << test.Name << "\n";
    }

    if (besideFailed.has_value())
    {
        std::cout << FailedLine << *besideFailed << "\n";
    }

    return failed.empty() && !besideFailed.has_value() ? 0 : 1;
}
