#pragma once

#include "network/MCMapPacket.h"
#include "network/MCMatchFeatures.h"

#include <array>
#include <vector>

// Port-only (Redux HD; the workspace's SPEC-editor.md, "What the map maker sees", steps 3 and 5): a match map's
// Mission > Third Side, Time Limit and Match Options.

/// <summary>The IDD_THIRD_SIDE_DIALOG dialog: the third side's name and whom it fights.</summary>
class ThirdSideDialog : public CDialog
{
public:
    /// <summary>The dialog template.</summary>
    enum
    {
        IDD = IDD_THIRD_SIDE_DIALOG
    };

    /// <summary>The dialog for the third side <paramref name="start"/>.</summary>
    ThirdSideDialog(const MCThirdSide& start, CWnd* pParent);

    /// <summary>The third side, as the map maker left it at OK: its name as its mission keeps it (MCThirdSideNameOf).</summary>
    MCThirdSide side;

protected:
    /// <summary>The name's box and the radio buttons of whom it fights.</summary>
    void DoDataExchange(CDataExchange* pDX) override;
    /// <summary>Limits the name to what its mission keeps.</summary>
    BOOL OnInitDialog() override;
    /// <summary>Takes the name and whom it fights into <see cref="side"/>.</summary>
    void OnOK() override;

private:
    /// <summary>The name as typed.</summary>
    CString _name;
    /// <summary>Whom it fights, its radio button's place: both teams, alongside Team 1, alongside Team 2.</summary>
    int _fights = 0;
};

/// <summary>The IDD_TIME_LIMIT_DIALOG dialog: the match's time limit, in minutes, 0 for none.</summary>
class TimeLimitDialog : public CDialog
{
public:
    /// <summary>The dialog template.</summary>
    enum
    {
        IDD = IDD_TIME_LIMIT_DIALOG
    };

    /// <summary>The dialog for a time limit of <paramref name="seconds"/>.</summary>
    TimeLimitDialog(long seconds, CWnd* pParent);

    /// <summary>The time limit in seconds, as the map maker left it at OK.</summary>
    long seconds() const;

protected:
    /// <summary>The minutes' box, refusing a limit under three minutes but 0 (CheckTimeLimit).</summary>
    void DoDataExchange(CDataExchange* pDX) override;
    /// <summary>Limits the box's digits.</summary>
    BOOL OnInitDialog() override;

private:
    UINT _minutes;
};

/// <summary>
/// The IDD_MATCH_OPTIONS_DIALOG dialog: each row of the room's MATCH OPTIONS a map can start at a value of its own
/// (MCMapOptionKeys), named as the room names it, at one of its values or left to the host.
/// </summary>
class MatchOptionsDialog : public CDialog
{
public:
    /// <summary>The dialog template.</summary>
    enum
    {
        IDD = IDD_MATCH_OPTIONS_DIALOG
    };

    /// <summary>The dialog for the rows <paramref name="start"/> sets.</summary>
    MatchOptionsDialog(const std::vector<MCMapOptionValue>& start, CWnd* pParent);

    /// <summary>The rows the map starts at values of its own, as the map maker left them at OK, in the rows' order.</summary>
    std::vector<MCMapOptionValue> options;

protected:
    /// <summary>The rows' boxes.</summary>
    void DoDataExchange(CDataExchange* pDX) override;
    /// <summary>Names each row, fills its box with the host's choice and its values, and picks its value.</summary>
    BOOL OnInitDialog() override;
    /// <summary>Takes each row's value into <see cref="options"/>.</summary>
    void OnOK() override;

private:
    /// <summary>Each row's box, in MCMapOptionKeys' order: the host's choice first, then the row's values.</summary>
    std::array<CComboBox, MCMapOptionKeys.size()> _boxes;
};
