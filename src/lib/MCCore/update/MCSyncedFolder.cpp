// Built without the precompiled header on Windows (MCCore.vcxproj): windows.h must not meet the game's Win32
// stand-ins.

#include "update/MCSyncedFolder.h"

#ifdef _WIN32
// Not lean: the Cloud Files API uses types the lean windows.h leaves out.
#define NOMINMAX
#include <windows.h>

#include <array>
#include <cfapi.h>
#include <cwchar>

#include <SDL3/SDL_log.h>

namespace
{
    /// <summary>
    /// The Cloud Files API's library, found at run time rather than imported: Wine (Proton) has none, and a program
    /// importing it doesn't start there (5 Dec, mazzarin/MechCommanderRedux issue 5). Without it, the sync roots it
    /// would find go unseen, and OneDrive's variables below still are.
    /// </summary>
    constexpr const wchar_t* CloudFilesLibrary = L"cldapi.dll";
    constexpr const char* SyncRootFunction = "CfGetSyncRootInfoByPath";

    using SyncRootInfoFunction = decltype(&CfGetSyncRootInfoByPath);

    /// <summary>CfGetSyncRootInfoByPath from System32's cldapi.dll, loaded once and kept; null where there is none.</summary>
    SyncRootInfoFunction SyncRootInfo()
    {
        static const SyncRootInfoFunction found = []() -> SyncRootInfoFunction
        {
            const HMODULE library = LoadLibraryExW(CloudFilesLibrary, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);

            if (library == nullptr)
            {
                SDL_Log("Updates: no %ls (error %lu): sync roots unchecked, OneDrive's folders still are",
                        CloudFilesLibrary, GetLastError());
                return nullptr;
            }

            const FARPROC function = GetProcAddress(library, SyncRootFunction);

            if (function == nullptr)
            {
                SDL_Log("Updates: %ls has no %s (error %lu): sync roots unchecked, OneDrive's folders still are",
                        CloudFilesLibrary, SyncRootFunction, GetLastError());
                return nullptr;
            }

            return reinterpret_cast<SyncRootInfoFunction>(function);
        }();

        return found;
    }

    /// <summary>
    /// The variables OneDrive sets to its folders (the player's own, a work or school one): a folder synced without
    /// Files On-Demand may have no sync root.
    /// </summary>
    constexpr std::array<const wchar_t*, 3> OneDriveVariables = {L"OneDrive", L"OneDriveConsumer",
                                                                 L"OneDriveCommercial"};
    constexpr const char* OneDrive = "OneDrive";
    constexpr const char* SomeClient = "A sync client";

    std::string Narrow(std::wstring_view wide)
    {
        if (wide.empty())
        {
            return {};
        }

        const int length =
            WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr);
        std::string narrow(static_cast<size_t>(length), '\0');
        WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), narrow.data(), length, nullptr,
                            nullptr);
        return narrow;
    }

    /// <summary>Where <paramref name="folder"/> resolves, or the nearest folder holding it that exists.</summary>
    std::filesystem::path Resolved(const std::filesystem::path& folder)
    {
        std::error_code error;
        std::filesystem::path at = std::filesystem::absolute(folder, error);

        while (!std::filesystem::exists(at, error) && at.has_relative_path())
        {
            at = at.parent_path();
        }

        const std::filesystem::path real = std::filesystem::canonical(at, error);
        return error ? at : real;
    }

    /// <summary>Whether <paramref name="path"/> is <paramref name="folder"/> or in it, ignoring case as Windows does.</summary>
    bool Within(const std::filesystem::path& path, const std::filesystem::path& folder)
    {
        auto part = path.begin();

        for (const std::filesystem::path& wanted : folder)
        {
            if (wanted.empty())
            {
                continue;
            }

            if (part == path.end() || _wcsicmp(part->c_str(), wanted.c_str()) != 0)
            {
                return false;
            }

            ++part;
        }

        return true;
    }
}

std::optional<std::string> MCSyncedBy(const std::filesystem::path& folder)
{
    const std::filesystem::path real = Resolved(folder);

    if (const SyncRootInfoFunction syncRootInfo = SyncRootInfo())
    {
        CF_SYNC_ROOT_PROVIDER_INFO provider{};
        DWORD length = 0;
        const HRESULT result =
            syncRootInfo(real.c_str(), CF_SYNC_ROOT_INFO_PROVIDER, &provider, sizeof(provider), &length);

        if (SUCCEEDED(result) || result == HRESULT_FROM_WIN32(ERROR_MORE_DATA))
        {
            const std::string name = Narrow(provider.ProviderName);
            return name.empty() ? std::string(SomeClient) : name;
        }
    }

    for (const wchar_t* variable : OneDriveVariables)
    {
        std::array<wchar_t, MAX_PATH> value{};
        const DWORD written = GetEnvironmentVariableW(variable, value.data(), static_cast<DWORD>(value.size()));

        if (written > 0 && written < value.size() && Within(real, Resolved(std::filesystem::path(value.data()))))
        {
            return std::string(OneDrive);
        }
    }

    return std::nullopt;
}
#else
std::optional<std::string> MCSyncedBy(const std::filesystem::path&)
{
    return std::nullopt;
}
#endif
