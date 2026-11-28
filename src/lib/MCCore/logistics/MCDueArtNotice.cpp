#include "stdafx.h"
#include "logistics/MCDueArtNotice.h"
#include "logistics/MCMenuDialog.h"
#include "logistics/MCMenuScreens.h"
#include "logistics/MCUpdateScreen.h"
#include "main/MCBenchmark.h"
#include "main/MCLogistics.h"
#include "main/MCUpdater.h"
#include "network/MCLobbyUpdate.h"
#include "network/MCMultiPlayer.h"

namespace
{
    using MCUpdater::MCStage;

    /// <summary>
    /// What the notice says while the new HD art downloads, or its download is stopped (STOP), then once it's in,
    /// waiting for a restart.
    /// </summary>
    constexpr std::string_view DownloadingText =
        "The new HD art is still downloading. Until you restart with it, the game shows the old art.";
    constexpr std::string_view StoppedText =
        "The new HD art's download is stopped. Until it's in and you restart, the game shows the old art.";
    constexpr std::string_view ReadyText =
        "The new HD art is ready. Until you restart with it, the game shows the old art.";
    constexpr std::array NoticeTexts = {DownloadingText, StoppedText, ReadyText};

    /// <summary>The briefing's logistics state, and the session screen's.</summary>
    constexpr int32_t BriefingState = 3;
    constexpr int32_t SessionState = 8;

    /// <summary>The player has seen it this run: it closed (OK, Enter, Escape, or its screen left).</summary>
    bool Seen = false;

    /// <summary>What the notice says now: nothing unless the new HD art downloads or waits for its restart.</summary>
    std::string_view NoticeText()
    {
        if (!MCUpdater::DueArt())
        {
            return {};
        }

        const MCStage stage = MCUpdater::Status().Stage;

        // As the main menu's foot and UPDATE say it (MCUpdateModel's DueArtLineText): STOP keeps the stage.
        if (stage == MCStage::Downloading)
        {
            return MCUpdater::DownloadStopped() ? StoppedText : DownloadingText;
        }

        return stage == MCStage::Ready ? ReadyText : std::string_view();
    }

    /// <summary>
    /// Whether <paramref name="logistics"/> shows where the notice goes: a mission's briefing in single player, or a
    /// match's room (the session screen) before the match.
    /// </summary>
    bool OnNoticeScreen(MCLogistics& logistics)
    {
        if (MultiPlayer() == nullptr)
        {
            return logistics.LogisticsState == BriefingState &&
                   MCMenuScreens::CampaignOn(MCMenuScreens::MCCampaignPage::Briefing);
        }

        return logistics.LogisticsState == SessionState && MCMenuScreens::Top() == MCMenuScreens::Room() &&
               !MCLobbyUpdate::MatchUnderWay();
    }

    /// <summary>Whether <paramref name="dialog"/> shows the notice.</summary>
    bool ShowsNotice(MCMenuDialog& dialog)
    {
        return dialog.IsShowing() && std::ranges::find(NoticeTexts, dialog.Text) != NoticeTexts.end();
    }

    /// <summary>However it closed, the player has seen it.</summary>
    void Closed(int32_t /*result*/)
    {
        Seen = true;
    }
}

void ShowDueArtNotice()
{
    const std::shared_ptr<MCLogistics> logistics = GlobalLog();

    if (logistics == nullptr || logistics->Message == nullptr || logistics->Question == nullptr)
    {
        return;
    }

    MCMenuDialog& dialog = *logistics->Message;

    // Its screen left (the room on to its match, say), it closes: it holds nothing up.
    if (ShowsNotice(dialog))
    {
        if (!OnNoticeScreen(*logistics))
        {
            SDL_Log("Updater: the old HD art's notice closes: its screen was left");
            dialog.Deactivate(0);
        }

        return;
    }

    const std::string_view text = NoticeText();

    // A benchmark's run (main/MCBenchmark.h) goes through the briefing by itself: nothing stops it.
    if (Seen || text.empty() || MCBenchmark::Running() || !OnNoticeScreen(*logistics) || dialog.IsShowing() ||
        logistics->Question->IsShowing() || MCUpdateScreen::Shows())
    {
        return;
    }

    SDL_Log("Updater: the notice says the game shows the old HD art until the new art is in (%s)",
            MCUpdater::Status().Stage == MCStage::Ready ? "ready"
            : MCUpdater::DownloadStopped()              ? "stopped"
                                                        : "downloading");
    ShowMenuMessage(text, Closed);
}
