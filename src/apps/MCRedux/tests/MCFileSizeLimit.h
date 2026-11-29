#pragma once

#if !defined(_WIN32)
#include <csignal>
#include <sys/resource.h>

/// <summary>
/// While it lives, no file this process writes grows past <paramref name="most"/> bytes: a write past it comes up short
/// (EFBIG, its signal ignored), as on a full disk. For an isolated test only (the limit is the whole process's); the Mac
/// only (Windows has no such limit).
/// </summary>
class MCFileSizeLimit
{
public:
    explicit MCFileSizeLimit(rlim_t most)
    {
        _Signal = std::signal(SIGXFSZ, SIG_IGN);
        _Set = getrlimit(RLIMIT_FSIZE, &_Was) == 0;

        if (_Set)
        {
            const rlimit limited{.rlim_cur = most, .rlim_max = _Was.rlim_max};
            _Set = setrlimit(RLIMIT_FSIZE, &limited) == 0;
        }
    }

    MCFileSizeLimit(const MCFileSizeLimit&) = delete;
    MCFileSizeLimit& operator=(const MCFileSizeLimit&) = delete;

    ~MCFileSizeLimit()
    {
        if (_Set)
        {
            setrlimit(RLIMIT_FSIZE, &_Was);
        }

        std::signal(SIGXFSZ, _Signal);
    }

    /// <summary>Whether the limit is in force (the test checks it, so it never passes without one).</summary>
    bool Set() const { return _Set; }

private:
    rlimit _Was{};
    bool _Set = false;
    void (*_Signal)(int) = SIG_DFL;
};
#endif
