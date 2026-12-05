#pragma once

// Probe (scratch, never merged): MCEDITOR_TIMES=<file> appends each timed step's milliseconds, nested, and after each
// outermost step the mission database's statements run inside it (SQLite's profile: count and time by first word).

#include <chrono>
#include <cstdio>
#include <cctype>
#include <cstdlib>
#include <share.h>
#include <map>
#include <mutex>
#include <string>

struct sqlite3;

namespace EditorTimes
{
    inline FILE* Log()
    {
        static FILE* const file = []
        {
            FILE* opened = nullptr;
            char* path = nullptr;
            size_t length = 0;

            if (_dupenv_s(&path, &length, "MCEDITOR_TIMES") == 0 && path != nullptr)
            {
                // Shared, so the log can be read while the editor runs (fopen_s's files aren't).
                opened = _fsopen(path, "a", _SH_DENYNO);
                std::free(path);
            }

            return opened;
        }();
        return file;
    }

    struct Statements
    {
        int Count = 0;
        double Ms = 0;
    };

    inline std::map<std::string, Statements>& Sql()
    {
        static std::map<std::string, Statements> sql;
        return sql;
    }

    inline int& Depth()
    {
        static int depth = 0;
        return depth;
    }

    inline void AddStatement(const char* text, unsigned long long ns)
    {
        std::string word;

        for (const char* c = text; c != nullptr && *c != '\0' && word.size() < 12; ++c)
        {
            if (*c == ' ' || *c == '\n' || *c == '\t' || *c == '(')
            {
                if (!word.empty())
                {
                    break;
                }

                continue;
            }

            word += static_cast<char>(std::toupper(static_cast<unsigned char>(*c)));
        }

        Statements& statements = Sql()[word];
        statements.Count++;
        statements.Ms += static_cast<double>(ns) / 1e6;
    }

    /// <summary>A line of its own, from any thread.</summary>
    inline void Note(const std::string& line)
    {
        static std::mutex mutex;
        const std::scoped_lock lock(mutex);

        if (FILE* file = Log(); file != nullptr)
        {
            std::fprintf(file, "      %s\n", line.c_str());
            std::fflush(file);
        }
    }

    inline double MsSince(std::chrono::steady_clock::time_point start)
    {
        return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    }

    class Step
    {
    public:
        explicit Step(const char* name, double over = 0) : _Name(name), _Over(over)
        {
            if (Depth()++ == 0)
            {
                Sql().clear();
            }
        }

        ~Step()
        {
            const double ms =
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - _Start).count();
            const int depth = --Depth();
            FILE* file = Log();

            if (file == nullptr || ms < _Over)
            {
                return;
            }

            std::fprintf(file, "%*s%s: %.1f ms\n", depth * 2, "", _Name, ms);

            if (depth == 0)
            {
                for (const auto& [word, statements] : Sql())
                {
                    std::fprintf(file, "    sql %s: %d, %.1f ms\n", word.c_str(), statements.Count, statements.Ms);
                }

                Sql().clear();
            }

            std::fflush(file);
        }

    private:
        const char* _Name;
        double _Over;
        std::chrono::steady_clock::time_point _Start = std::chrono::steady_clock::now();
    };
}

#define EDITOR_TIMES_JOIN2(a, b) a##b
#define EDITOR_TIMES_JOIN(a, b) EDITOR_TIMES_JOIN2(a, b)
#define EDITOR_TIME(...) const EditorTimes::Step EDITOR_TIMES_JOIN(editorTimesStep, __LINE__)(__VA_ARGS__)
