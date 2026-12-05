#include "stdafx.h"
#include "MatchMapDialogs.h"
#include "SettingsPlayerDialog.h"
#include "network/MCMapNeeds.h"
#include "resource.h"

#include <algorithm>
#include <cctype>
#include <string>

// Port-only (Redux HD): a match map's Mission > Third Side, Time Limit and Match Options (MatchMapDialogs.h).

namespace
{
    /// <summary>The radio buttons of whom the third side fights, in order: both teams, then each team alongside.</summary>
    inline constexpr int FIGHTS_BOTH = 0;
    /// <summary>The first Match Options choice of every row: its value left to the host.</summary>
    const char* const HOSTS_CHOICE = "HOST'S CHOICE";

    /// <summary><paramref name="word"/> in capitals, as the room shows its values ("off": "OFF").</summary>
    CString inCapitals(std::string_view word)
    {
        std::string capitals(word);
        std::ranges::transform(capitals, capitals.begin(), [](char letter)
                               { return static_cast<char>(std::toupper(static_cast<unsigned char>(letter))); });
        return capitals.c_str();
    }
}

ThirdSideDialog::ThirdSideDialog(const MCThirdSide& start, CWnd* pParent)
    : CDialog(IDD, pParent)
    , side(start)
    , _name(start.Name.c_str())
    , _fights(start.Ally.has_value() ? FIGHTS_BOTH + 1 + *start.Ally : FIGHTS_BOTH)
{
}

void ThirdSideDialog::DoDataExchange(CDataExchange* pDX)
{
    CDialog::DoDataExchange(pDX);
    DDX_Text(pDX, IDC_THIRD_SIDE_NAME, _name);
    DDX_Radio(pDX, IDC_THIRD_SIDE_BOTH, _fights);
}

BOOL ThirdSideDialog::OnInitDialog()
{
    CDialog::OnInitDialog();
    static_cast<CEdit*>(GetDlgItem(IDC_THIRD_SIDE_NAME))->SetLimitText(static_cast<UINT>(MCThirdSideNameMost));
    return TRUE;
}

void ThirdSideDialog::OnOK()
{
    if (!UpdateData(TRUE))
    {
        return;
    }

    side.Name = MCThirdSideNameOf(static_cast<LPCTSTR>(_name));
    side.Ally = _fights > FIGHTS_BOTH ? std::optional<int32_t>(_fights - FIGHTS_BOTH - 1) : std::nullopt;
    EndDialog(IDOK);
}

TimeLimitDialog::TimeLimitDialog(long seconds, CWnd* pParent)
    : CDialog(IDD, pParent), _minutes(static_cast<UINT>((std::max)(seconds, 0L) / SECONDS_PER_MINUTE))
{
}

long TimeLimitDialog::seconds() const
{
    return static_cast<long>(_minutes) * SECONDS_PER_MINUTE;
}

void TimeLimitDialog::DoDataExchange(CDataExchange* pDX)
{
    CDialog::DoDataExchange(pDX);
    DDX_Text(pDX, IDC_TIME_LIMIT, _minutes);
    CheckTimeLimit(pDX, *this, _minutes, IDC_TIME_LIMIT);
}

BOOL TimeLimitDialog::OnInitDialog()
{
    CDialog::OnInitDialog();
    static_cast<CEdit*>(GetDlgItem(IDC_TIME_LIMIT))->SetLimitText(TIME_LIMIT_DIGITS);
    return TRUE;
}

MatchOptionsDialog::MatchOptionsDialog(const std::vector<MCMapOptionValue>& start, CWnd* pParent)
    : CDialog(IDD, pParent), options(start)
{
}

void MatchOptionsDialog::DoDataExchange(CDataExchange* pDX)
{
    CDialog::DoDataExchange(pDX);

    for (size_t row = 0; row < _boxes.size(); row++)
    {
        DDX_Control(pDX, IDC_MATCH_OPTION_FIRST + static_cast<int>(row), _boxes[row]);
    }
}

BOOL MatchOptionsDialog::OnInitDialog()
{
    CDialog::OnInitDialog();

    for (size_t row = 0; row < MCMapOptionKeys.size(); row++)
    {
        const MCMapOptionKey& key = MCMapOptionKeys[row];
        SetDlgItemText(IDC_MATCH_OPTION_LABEL_FIRST + static_cast<int>(row), inCapitals(key.Label));
        CComboBox& box = _boxes[row];
        box.AddString(HOSTS_CHOICE);

        for (const std::string_view value : key.Values)
        {
            box.AddString(inCapitals(value));
        }

        // The row's value, after the host's choice; the host's choice where the map sets none.
        const auto set = std::ranges::find(options, key.Key, &MCMapOptionValue::Key);
        const auto value = set != options.end() ? std::ranges::find(key.Values, set->Value) : key.Values.end();
        box.SetCurSel(value != key.Values.end() ? 1 + static_cast<int>(value - key.Values.begin()) : 0);
    }

    return TRUE;
}

void MatchOptionsDialog::OnOK()
{
    options.clear();

    for (size_t row = 0; row < MCMapOptionKeys.size(); row++)
    {
        const MCMapOptionKey& key = MCMapOptionKeys[row];

        if (const int choice = _boxes[row].GetCurSel(); choice > 0 && static_cast<size_t>(choice) <= key.Values.size())
        {
            options.push_back({.Key = std::string(key.Key), .Value = std::string(key.Values[choice - 1])});
        }
    }

    EndDialog(IDOK);
}
