#include "stdafx.h"
#include "UnitSettingsDialog.h"
#include "EditorMap.h"
#include "MoverObject.h"
#include "ObjectLibrary.h"
#include "Objective.h"
#include "UnitBrain.h"
#include "UnitOrdersDialog.h"
#include "network/MCMapUnits.h"
#include "resource.h"

namespace
{
    /// <summary>The pilot ranks a mech's list offers (Vehicle Crew, Green and on).</summary>
    inline constexpr int32_t RANK_COUNT = 5;
    /// <summary>The paint schemes' names start at Red/White.</summary>
    inline constexpr UINT FIRST_PAINT_SCHEME_NAME = IDS_RED_WHITE;
    /// <summary>The variant buttons, which a vehicle doesn't use.</summary>
    inline constexpr UINT FIRST_VARIANT = IDC_VARIANT_A;
    inline constexpr UINT VARIANT_END = IDC_VARIANT_J + 1;
    /// <summary>The orders' descriptions start with the attack's.</summary>
    inline constexpr UINT FIRST_ORDER_DESCRIPTION = IDS_ORDERS_THE_UNIT_TO;
    /// <summary>A variant read from no mech.</summary>
    inline constexpr int NO_VARIANT = -1;
    /// <summary>The sides, and (Redux HD) a match map's third side.</summary>
    inline constexpr int32_t ENEMY_SIDE = 1;
    inline constexpr int32_t PLAYER_SIDE = 2;
    inline constexpr int32_t THIRD_SIDE = 3;
    /// <summary>The Alignment buttons, in their order (the choice is the index); the third only on a match map.</summary>
    inline constexpr UINT ALIGNMENT_BUTTONS[] = {IDC_ALLIED, IDC_ENEMY, IDC_THIRD_SIDE};
    inline constexpr int32_t ALIGNMENT_SIDES[] = {PLAYER_SIDE, ENEMY_SIDE, THIRD_SIDE};
    /// <summary>Port-only (Redux HD): the entry buttons' choices, and the most characters of a time ("99:59").</summary>
    inline constexpr int IN_PLAY_CHOICE = 0;
    inline constexpr int COMES_IN_CHOICE = 1;
    inline constexpr int OUT_OF_PLAY_CHOICE = 2;
    inline constexpr UINT ENTRY_TIME_CHARS = 5;
    /// <summary>Where the orders dialog sits in the Parameters group.</summary>
    inline constexpr int32_t ORDERS_OFFSET_X = 2;
    inline constexpr int32_t ORDERS_OFFSET_Y = 0xc;
    /// <summary>The answers of <see cref="UnitOrdersDialog::setSide"/>.</summary>
    inline constexpr int32_t RESET_ORDERS = -1;
    inline constexpr int32_t REFUSED = 0;
    /// <summary>The caption of the dialogs' message boxes ("MCEditor").</summary>
    inline constexpr UINT MESSAGE_CAPTION = 2;

    /// <summary>The type name of the mech or vehicle <paramref name="id"/>.</summary>
    CString moverTypeName(uint32_t id)
    {
        return objectLibrary->moverGroups[objectIdGroup(id)].types[objectIdType(id)].name.c_str();
    }

    /// <summary>The Alignment choice of a unit of <paramref name="side"/>: the third side's only on a match map.</summary>
    int alignmentOf(int32_t side, bool match)
    {
        if (side == PLAYER_SIDE)
        {
            return 0;
        }

        return side == THIRD_SIDE && match ? 2 : 1;
    }

    /// <summary>The side of Alignment choice <paramref name="choice"/>; the enemy's for none (Original behaviour).</summary>
    int32_t sideOfAlignment(int choice)
    {
        if (choice < 0 || choice >= static_cast<int>(std::size(ALIGNMENT_SIDES)))
        {
            return ENEMY_SIDE;
        }

        return ALIGNMENT_SIDES[choice];
    }

    /// <summary>Port-only (Redux HD): the entry choice of a unit of entry <paramref name="entry"/> (MCUnitEntry).</summary>
    int entryChoiceOf(int32_t entry)
    {
        if (entry == MCUnitEntry::InPlay)
        {
            return IN_PLAY_CHOICE;
        }

        return entry < 0 ? OUT_OF_PLAY_CHOICE : COMES_IN_CHOICE;
    }

    /// <summary>Asks <paramref name="message"/> in a Yes/No box.</summary>
    bool askYesNo(CWnd& window, const CString& message)
    {
        CString caption;
        caption.LoadString(MESSAGE_CAPTION);
        return window.MessageBox(message, caption, MB_YESNO) == IDYES;
    }
}

UnitSettingsDialog::UnitSettingsDialog(EditorMap& map, MoverObject& mover, CWnd* pParent)
    : CDialog(IDD, pParent), mover(mover), map(map)
{
}

UnitSettingsDialog::~UnitSettingsDialog()
{
    delete ordersDialog;
    delete newBrain;
}

BEGIN_MESSAGE_MAP(UnitSettingsDialog, CDialog)
ON_CBN_SELCHANGE(IDC_ORDERS, &UnitSettingsDialog::OnSelchangeOrders)
ON_COMMAND_RANGE(IDC_ALLIED, IDC_ENEMY, &UnitSettingsDialog::OnAlliedRange)
ON_COMMAND_RANGE(IDC_THIRD_SIDE, IDC_THIRD_SIDE, &UnitSettingsDialog::OnAlliedRange)
ON_COMMAND_RANGE(IDC_IN_PLAY, IDC_OUT_OF_PLAY, &UnitSettingsDialog::OnEntryRange)
END_MESSAGE_MAP()

void UnitSettingsDialog::DoDataExchange(CDataExchange* pDX)
{
    DDX_Control(pDX, IDC_PARAMETERS, parametersGroup);
    DDX_Control(pDX, IDC_UNIT_DESCRIPTION, description);
    DDX_Control(pDX, IDC_PILOT, pilotList);
    DDX_Control(pDX, IDC_ORDERS, ordersList);
    DDX_Control(pDX, IDC_PAINT_SCHEME, paintSchemeList);
    DDX_Radio(pDX, IDC_ALLIED, alignment);
    DDX_Radio(pDX, IDC_VARIANT_A, variant);
    DDX_Radio(pDX, IDC_IN_PLAY, entryChoice);
}

BOOL UnitSettingsDialog::OnInitDialog()
{
    CDialog::OnInitDialog();
    title = moverTypeName(mover.id);
    SetWindowText(title);
    const bool match = map.isMatchMap();
    alignment = alignmentOf(mover.side, match);
    checkedAlignment = ALIGNMENT_BUTTONS[alignment];
    CString text;

    // Port-only (Redux HD): a match map's units are Team 1's, Team 2's or its third side's; a single-player map has no
    // third side.
    if (match)
    {
        text.LoadString(IDS_SIDE_TEAM_1);
        SetDlgItemText(IDC_ALLIED, text);
        text.LoadString(IDS_SIDE_TEAM_2);
        SetDlgItemText(IDC_ENEMY, text);
    }
    else if (CWnd* third = GetDlgItem(IDC_THIRD_SIDE); third != nullptr)
    {
        third->EnableWindow(FALSE);
        third->ShowWindow(SW_HIDE);
    }

    // Port-only (Redux HD): when the unit comes into play, and its number there.
    entryChoice = entryChoiceOf(mover.entryTime);
    SendDlgItemMessage(IDC_ENTRY_TIME, EM_LIMITTEXT, ENTRY_TIME_CHARS, 0);

    if (entryChoice == COMES_IN_CHOICE)
    {
        SetDlgItemText(IDC_ENTRY_TIME, MCUnitEntryTimeText(mover.entryTime).c_str());
    }

    if (objectIdClass(mover.id) == OBJECT_CLASS_MECH)
    {
        variant = static_cast<MechObject&>(mover).variant;

        for (int32_t i = 0; i < RANK_COUNT; i++)
        {
            text.LoadString(IDS_RANK_VEHICLE_CREW + i);
            pilotList.AddString(text);
        }
    }
    else
    {
        for (UINT id = FIRST_VARIANT; id < VARIANT_END; id++)
        {
            if (CWnd* button = GetDlgItem(id); button != nullptr)
            {
                button->EnableWindow(FALSE);
            }
        }

        text.LoadString(IDS_RANK_VEHICLE_CREW);
        pilotList.AddString(text);
        pilotList.SetCurSel(0);
        pilotList.EnableWindow(FALSE);
    }

    UpdateData(FALSE);
    showEntryTime();
    showUnitNumber();

    for (int32_t i = 0; i < PAINT_SCHEME_COUNT; i++)
    {
        text.LoadString(FIRST_PAINT_SCHEME_NAME + i);
        paintSchemeList.AddString(text);
    }

    ordersList.SetCurSel(mover.brain->type);
    pilotList.SetCurSel(mover.rank);
    paintSchemeList.SetCurSel(mover.paintScheme);
    OnSelchangeOrders();
    return TRUE;
}

void UnitSettingsDialog::OnSelchangeOrders()
{
    const int32_t side = checkedSide();
    CString text;
    text.LoadString(FIRST_ORDER_DESCRIPTION + ordersList.GetCurSel());
    description.SetWindowText(text);

    if (ordersDialog == nullptr)
    {
        if (newBrain == nullptr)
        {
            // The first time: the unit's own orders, copied.
            newBrain = mover.brain->clone();
            ordersDialog = new UnitOrdersDialog(newBrain, side, this);
            ordersDialog->Create(UnitOrdersDialog::IDD, this);
            CRect group;
            parametersGroup.GetWindowRect(&group);
            ScreenToClient(&group);
            ordersDialog->SetWindowPos(nullptr, group.left + ORDERS_OFFSET_X, group.top + ORDERS_OFFSET_Y, 0, 0,
                                       SWP_NOSIZE | SWP_NOZORDER | SWP_SHOWWINDOW);
        }
    }
    else
    {
        UnitBrain* old = newBrain;
        newBrain = createBrain(ordersList.GetCurSel());
        ordersDialog->setBrain(newBrain);
        delete old;
    }
}

void UnitSettingsDialog::OnOK()
{
    UpdateData(TRUE);

    // Port-only (Redux HD): the time a unit comes in at is checked before anything is taken.
    int32_t entry = MCUnitEntry::InPlay;

    if (entryChoice == COMES_IN_CHOICE)
    {
        CString typed;
        GetDlgItemText(IDC_ENTRY_TIME, typed);
        const std::optional<int32_t> seconds = MCUnitEntryTimeOf(static_cast<LPCTSTR>(typed));

        if (!seconds.has_value())
        {
            CString message;
            message.LoadString(IDS_ENTRY_TIME_WRONG);
            CString caption;
            caption.LoadString(MESSAGE_CAPTION);
            MessageBox(message, caption, MB_OK);
            GotoDlgCtrl(GetDlgItem(IDC_ENTRY_TIME));
            return;
        }

        entry = *seconds;
    }
    else if (entryChoice == OUT_OF_PLAY_CHOICE)
    {
        entry = MCUnitEntry::OutOfPlay;
    }

    if (ordersDialog != nullptr)
    {
        if (!ordersDialog->save(map))
        {
            return;
        }

        if (newBrain->referencesObject(mover, map))
        {
            CString message;
            message.LoadString(IDS_ORDER_TARGETS_ITSELF);
            CString caption;
            caption.LoadString(MESSAGE_CAPTION);
            MessageBox(message, caption, MB_OK);
            return;
        }

        UnitBrain* old = mover.brain;
        mover.brain = newBrain;
        delete old;
        newBrain = nullptr;
    }

    mover.rank = pilotList.GetCurSel();
    mover.paintScheme = paintSchemeList.GetCurSel();
    mover.side = sideOfAlignment(alignment);
    mover.entryTime = entry;

    if (variant != NO_VARIANT && objectIdClass(mover.id) == OBJECT_CLASS_MECH)
    {
        static_cast<MechObject&>(mover).variant = variant;
    }

    CDialog::OnOK();
}

void UnitSettingsDialog::OnAlliedRange(UINT nID)
{
    int32_t answer = 1;
    bool proceed = true;

    // An objective about the unit goes when it changes sides.
    if (Objective* objective = map.objectiveFor(mover); objective != nullptr)
    {
        CString message;
        message.Format(IDS_THIS_S_IS_THE, static_cast<LPCTSTR>(title), static_cast<LPCTSTR>(objective->name));
        proceed = askYesNo(*this, message);

        if (proceed)
        {
            map.removeObjective(objective);
        }

        answer = proceed ? 1 : 0;
    }

    // So do the orders of the units that target it.
    for (EditorObject* object : map.movers)
    {
        auto& other = static_cast<MoverObject&>(*object);

        if (other.brain->referencesObject(mover, map))
        {
            const CString otherName = moverTypeName(other.id);
            CString message;
            message.Format(IDS_THIS_S_IS_TARGETED, static_cast<LPCTSTR>(moverTypeName(mover.id)),
                           static_cast<LPCTSTR>(otherName), static_cast<LPCTSTR>(otherName));

            if (askYesNo(*this, message))
            {
                other.resetBrain();
            }
            else
            {
                proceed = false;
                answer = 0;
            }
        }
    }

    if (proceed)
    {
        for (size_t i = 0; i < std::size(ALIGNMENT_BUTTONS); i++)
        {
            if (nID == ALIGNMENT_BUTTONS[i])
            {
                answer = ordersDialog->setSide(ALIGNMENT_SIDES[i]);
            }
        }
    }

    if (answer == RESET_ORDERS)
    {
        // Back to attack orders.
        ordersList.SetCurSel(0);
        OnSelchangeOrders();
    }
    else if (answer == REFUSED)
    {
        // The button checked before is checked again (port: the others unchecked, as a match map has three).
        for (const UINT button : ALIGNMENT_BUTTONS)
        {
            if (CWnd* radio = GetDlgItem(button); radio != nullptr)
            {
                radio->SendMessage(BM_SETCHECK, button == checkedAlignment ? BST_CHECKED : BST_UNCHECKED, 0);
            }
        }
    }
    else
    {
        checkedAlignment = nID;
    }

    showUnitNumber();
}

void UnitSettingsDialog::OnEntryRange([[maybe_unused]] UINT nID)
{
    showEntryTime();

    if (IsDlgButtonChecked(IDC_COMES_IN) != BST_UNCHECKED)
    {
        GotoDlgCtrl(GetDlgItem(IDC_ENTRY_TIME));
    }
}

int32_t UnitSettingsDialog::checkedSide()
{
    for (size_t i = 0; i < std::size(ALIGNMENT_BUTTONS); i++)
    {
        if (IsDlgButtonChecked(ALIGNMENT_BUTTONS[i]) != BST_UNCHECKED)
        {
            return ALIGNMENT_SIDES[i];
        }
    }

    return ENEMY_SIDE;
}

void UnitSettingsDialog::showEntryTime()
{
    if (CWnd* time = GetDlgItem(IDC_ENTRY_TIME); time != nullptr)
    {
        time->EnableWindow(IsDlgButtonChecked(IDC_COMES_IN) != BST_UNCHECKED ? TRUE : FALSE);
    }
}

void UnitSettingsDialog::showUnitNumber()
{
    SetDlgItemText(IDC_UNIT_NUMBER, MCUnitNumberText(map.unitPartId(mover, checkedSide())).c_str());
}
