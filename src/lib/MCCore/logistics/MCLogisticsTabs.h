#pragma once

// Port-only (SPEC-menus.md's stage 8, step 2): PURCHASING and the 'MECH BAY remade, two tabs of the campaign's screen
// (logistics/MCCampaignMenu, ui/campaign.rml), which binds their values into its model and hands them its mouse, keys
// and frames while one shows. On both the left column is the INVENTORY (1998's word: what the player owns outside the
// force), its switch MECHS (the mechs and vehicles stored), MECHWARRIORS (those no mech carries) and COMPONENTS.
// PURCHASING: the store beside it (MECHS, MECHWARRIORS, COMPONENTS, VEHICLES, the INVENTORY's switch following it), the
// details of what is under the pointer, else what was picked, and its BUY or SELL; the buy (or sell) window is 1998's
// purchase dialog (each, how many, the total, the RP left). The 'MECH BAY: the force beside it ("11 / 15"), and the
// lab, the unit picked: its outline coloured for damage, the repairs as sliders moving point by point as 1998's knobs,
// its MechWarrior (or its empty seat), its payload, REPAIR ALL and REFIT ALL (a stored unit's INTO THE FORCE). Every
// rule is 1998's: logistics/MCStore and logistics/MCMechBay, which the 1998 screens' blocks call too; the messages are
// 1998's (shown in the remade dialog). The right button (and ENTER on the keys' focus) does each card's one move; the
// left button picks, or drags a card to where it goes.

#include "logistics/MCCampaignMenu.h"
#include "logistics/MCMechBay.h"

#include <RmlUi/Core/Input.h>

namespace Rml
{
    class Element;
    class Event;
}

class MCLogPart;
class MCLogVehicle;
class MCLogWarrior;
class MCPurMech;
class MCPurPilotData;
class MCPurVehicle;
class MCRmlModel;
struct MCLogInventoryItem;

class MCLogisticsTabs
{
public:
    /// <summary>
    /// PURCHASING's switch: what the store lists, and the INVENTORY with it.
    /// </summary>
    enum class MCKind : uint8_t
    {
        Mechs,
        MechWarriors,
        Components,
        Vehicles,
    };

    /// <summary>
    /// The INVENTORY's switch, the same four as the store's (the user's, 26 Nov: "align where possible"): the mechs
    /// stored (outside the force), the MechWarriors no mech carries, the spare parts, the vehicles stored. One choice
    /// on PURCHASING and the 'MECH BAY, the store's kind (the user's, 27 Nov: "it's not the same tab between the tab"),
    /// MECHS at each mission's start (<see cref="StartAtMechs"/>).
    /// </summary>
    enum class MCStock : uint8_t
    {
        Mechs,
        MechWarriors,
        Components,
        Vehicles,
    };

    /// <summary>
    /// Where a card is: the force, the INVENTORY's MECHS or VEHICLES (a unit stored outside the force), the store, the
    /// INVENTORY's MECHWARRIORS or COMPONENTS (its goods), the lab's fitted parts and MechWarrior; a FORCE card's
    /// MechWarrior, by their photo (its index the card's: the user's, 26 Nov, "pick the pilot out of the mech").
    /// </summary>
    enum class MCPlace : uint8_t
    {
        Force,
        Stored,
        Store,
        Stock,
        Fitted,
        Pilot,
        Aboard,
    };

    /// <summary>A line of the details' stats, a MechWarrior's skill (its bar's length the value, of 100).</summary>
    struct MCStat
    {
        std::string Label;
        std::string Value;
    };

    /// <summary>
    /// A store 'Mech's variant: a row of the details' VARIANT (its letter, its word, what it changes in the game's own
    /// words, how many are left), and a pip under its store card's picture.
    /// </summary>
    struct MCVariantRow
    {
        /// <summary>Its place among the store 'Mech's variants (1998's button: 0 A, 1 W, 2 J), as ChooseVariant takes it.</summary>
        int Variant = 0;
        std::string Letter;
        std::string Word;
        std::string Says;
        std::string Left;
        /// <summary>The one the store 'Mech shows (its row teal, its pip cyan while any are left).</summary>
        bool On = false;
        /// <summary>None left: its row dim, its pip an empty box.</summary>
        bool Off = false;
    };

    /// <summary>
    /// A row of a payload's list: how many, the part, and DAMAGED for an owned 'Mech's damaged copies; its range's class
    /// (r-short, r-medium, r-long, r-equipment: its dot's colour).
    /// </summary>
    struct MCKitRow
    {
        int Count = 0;
        std::string Name;
        std::string State;
        std::string Range;
    };

    /// <summary>
    /// A thing as a card (the INVENTORY's parts and MechWarriors) or a store's row (round 15: 1998's purchase block, its
    /// details in the row: AVAIL and COST, the stats, the description, COMBAT EFFECTIVENESS, the diagram and kit or a
    /// part's blueprint).
    /// </summary>
    struct MCGood
    {
        std::string Picture{MCCampaignScreen::NoPicture};
        std::string Who;
        std::string What;
        /// <summary>An owned 'Mech's variant letter, plain after its chassis (Who); none on the store's cards.</summary>
        std::string Letter;
        /// <summary>A store 'Mech's variants, as pips under its picture (none for anything else).</summary>
        std::vector<MCVariantRow> Variants;
        /// <summary>A MechWarrior in the INVENTORY: their health (pips kept, of six) over their portrait.</summary>
        bool Warrior = false;
        int Health = 0;
        /// <summary>An INVENTORY MechWarrior's four skills, as bars beside their name (the lab's pilot's, in 1998's order).</summary>
        std::vector<MCStat> Skills;
        /// <summary>Its price or count (cream), and the word after it (grey: "2 LEFT", "OWNED").</summary>
        std::string Price;
        std::string Note;
        /// <summary>Out of reach (dim): why, in its last line's place.</summary>
        std::string Why;
        bool Off = false;
        bool Picked = false;
        /// <summary>A part's picture (its square icon).</summary>
        bool Part = false;
        /// <summary>A name longer than the frames' (LongName): set smaller to fit its card.</summary>
        bool Long = false;
        /// <summary>A part's range's class (its card's band, its row's dots); none for the rest.</summary>
        std::string Range;
        /// <summary>A store row's AVAIL (none: unlimited, a match's store) and its fields (a 'Mech's or a part's).</summary>
        std::string Avail;
        std::vector<MCStat> Stats;
        std::string Description;
        /// <summary>A store 'Mech's COMBAT EFFECTIVENESS (its fill, a percentage).</summary>
        bool Rated = false;
        int Rating = 0;
        /// <summary>A store unit's diagram and kit; a part's blueprint (1998's 175x100).</summary>
        std::string Diagram{MCCampaignScreen::NoPicture};
        std::vector<MCKitRow> Kit;
        std::string Blueprint{MCCampaignScreen::NoPicture};
        /// <summary>The picked store row's BUY can buy it (points, room, one left).</summary>
        bool CanBuy = false;
    };

    struct MCFitRow
    {
        std::string Range;
        std::string Name;
        std::string Tons;
        std::string State;
    };

    /// <summary>A repair's line on the lab: what it stands at, what the rest costs, the slider's place and floor.</summary>
    struct MCRepair
    {
        std::string Now;
        std::string Cost;
        int Knob = MCMechBay::KnobLeft;
    };

    explicit MCLogisticsTabs(MCCampaignScreen& screen);
    ~MCLogisticsTabs();
    MCLogisticsTabs(const MCLogisticsTabs&) = delete;
    MCLogisticsTabs& operator=(const MCLogisticsTabs&) = delete;

    /// <summary>The values bound into the campaign's model, kept until <see cref="Unbind"/>.</summary>
    void Bind(MCRmlModel& model);
    /// <summary>
    /// A unit row's type and its own lists' (the skills' bars, the payload's ranges and parts) declared in
    /// <paramref name="model"/>: BRIEFING's foot row binds it before the 'MECH BAY's force rows.
    /// </summary>
    static void DeclareUnitRow(MCRmlModel& model);
    /// <summary>
    /// <paramref name="unit"/>'s row (MCCampaignScreen::MCUnitRow): BRIEFING's foot row's, and the 'MECH BAY's force's
    /// (there the lab's row is picked, its sliders live and its payload's parts the lab's).
    /// </summary>
    MCCampaignScreen::MCUnitRow UnitRow(const MCLogPart& unit) const;
    /// <summary>The model let go of: the campaign's goes as its screen is destroyed, before these tabs.</summary>
    void Unbind() { _Model.reset(); }

    /// <summary>PURCHASING (or the 'MECH BAY) shown: everything read afresh.</summary>
    void Show(MCCampaignScreen::MCTab tab);
    /// <summary>
    /// Port-only (SPEC-menus.md: no late read): the pictures every choice of the store's and the INVENTORY's switches
    /// draws (the parts' icons, the MechWarriors' portraits), its rows made only as it's chosen (COMPONENTS' 21 icons:
    /// 4.9-9.2 ms on the game's thread on the M4 Pro, 28 Nov), as RmlUi names them: read ahead with the screen's hidden
    /// ones (MCRmlScreen::LaterPictures). The units' outlines are drawn at their first draw.
    /// </summary>
    std::vector<std::string> PicturesAhead() const;
    /// <summary>
    /// Port-only (the WIP 15 review): the pictures the store's and the INVENTORY's lists draw at kind
    /// <paramref name="kind"/> (<see cref="PicturesAhead"/>'s part for it; the units' kinds only their parts' dot).
    /// </summary>
    std::vector<std::string> PicturesOf(MCKind kind) const;
    /// <summary>The store's kind the INVENTORY's switch at <paramref name="stock"/> chooses (one choice on both).</summary>
    static MCKind KindOf(MCStock stock);
    /// <summary>The tab left (or the screen hidden): a deal or a drag dropped, nothing kept.</summary>
    void Leave();
    /// <summary>A frame: the lists read again when the data changed; whether anything shown changed.</summary>
    bool OnFrame();
    /// <summary>A press, release or move of the mouse over the document.</summary>
    void OnMouse(Rml::Event& event);
    /// <summary>A key before RmlUi's: whether it was taken (<paramref name="focus"/> the keys' focus).</summary>
    bool OnKey(int key, MCOptionalRef<const Rml::Element> focus);
    /// <summary>Escape: the deal window closed, or a drag put back; false with neither.</summary>
    bool Back();
    /// <summary>The hint line's keys as the tab stands.</summary>
    std::vector<MCRmlKeyHint> Keys() const;

    /// <summary>A mission's briefing shown afresh: the switch at MECHS, nothing picked (the user's, 27 Nov).</summary>
    void StartAtMechs();

    // The controls' actions (the tests press them).
    void ChooseKind(MCKind kind);
    void ChooseStock(MCStock stock);
    /// <summary>The picked store 'Mech's variant <paramref name="variant"/> shown (1998's A W J); store row
    /// <paramref name="row"/>'s with <see cref="ChooseVariantOf"/>.</summary>
    void ChooseVariant(int variant);
    void ChooseVariantOf(size_t row, int variant);
    /// <summary>
    /// The left button's click on a card or row: an INVENTORY card into INVENTORY INFORMATION, a store row picked (its
    /// BUY), a force row into the lab (the 'MECH BAY's one worked on).
    /// </summary>
    void Pick(MCPlace place, size_t index);
    /// <summary>The right button (ENTER) on a card: its one move (buy, sell, in or out of the force, fit, take out).</summary>
    void Send(MCPlace place, size_t index);
    /// <summary>
    /// A card dragged from <paramref name="from"/> and let go over <paramref name="onto"/> (over its card
    /// <paramref name="card"/>, if over one: a FORCE card a MechWarrior boards).
    /// </summary>
    void Drop(MCPlace from, size_t index, std::optional<MCPlace> onto, std::optional<size_t> card = std::nullopt);
    /// <summary>The picked store row's BUY, else INVENTORY INFORMATION's SELL.</summary>
    void PressDeal();
    /// <summary>INVENTORY INFORMATION's SELL (PURCHASING): the INVENTORY's picked thing's sale.</summary>
    void Sell();
    /// <summary>
    /// A control in a row changed (OnChangeIn): a store row's A W J (<c>variants3</c>), the picked force row's sliders
    /// (<c>armor</c>, <c>structure</c>, <c>engine</c>).
    /// </summary>
    void RowChange(const std::string& control, int choice);
    /// <summary>A click in the rows: the picked store row's BUY, a force row's REFIT ALL or REPAIR ALL (its 'Mech's).</summary>
    void RowClick(Rml::Event& event);
    /// <summary>The deal window's HOW MANY (from one).</summary>
    void DealCount(int count);
    void DealConfirm();
    void DealCancel();
    /// <summary>A repair slider moved to <paramref name="position"/> (1998's knob pixels, KnobLeft to KnobRight).</summary>
    void MoveSlider(MCMechBay::MCKnob knob, int position);
    void RepairAll();
    /// <summary>
    /// The lab's REFIT ALL: its 'Mech's damaged weapons and equipment swapped for spares, the store's bought where there
    /// are none, what neither has coming off (<see cref="Refit"/>).
    /// </summary>
    void RefitAll();
    /// <summary>
    /// The FORCE's REPAIR FORCE (the user's, 26 Nov): each force 'Mech's REPAIR ALL in the force's order, at its cost, as
    /// far as the resource points go (short, 1998's message, as REPAIR ALL's).
    /// </summary>
    void RepairForce();
    /// <summary>The FORCE's REFIT FORCE (the user's, 27 Nov): each damaged force 'Mech's REFIT ALL, in the force's order.</summary>
    void RefitForce();

    /// <summary>What shows (the tests read it).</summary>
    MCKind Kind() const { return static_cast<MCKind>(_Kind); }
    /// <summary>The 'MECH BAY's force rows, in the force's order.</summary>
    const std::vector<MCCampaignScreen::MCUnitRow>& Rows() const { return _Rows; }
    /// <summary>INVENTORY INFORMATION: whether it shows, its name, its fields, SELL's price and whether it sells.</summary>
    bool InvShown() const { return _InvShown; }
    const std::string& InvName() const { return _InvName; }
    const std::vector<MCStat>& InvStats() const { return _InvStats; }
    const std::string& SellPrice() const { return _SellPrice; }
    bool CanSell() const { return _CanSell; }
    /// <summary>What the INVENTORY shows (PURCHASING: its store's kind's).</summary>
    MCStock Stock() const { return Shelf(); }
    const std::vector<MCCampaignScreen::MCCard>& ForceCards() const { return _Force; }
    /// <summary>The INVENTORY's MECHS or VEHICLES (as it shows): those stored outside the force.</summary>
    const std::vector<MCCampaignScreen::MCCard>& StoredCards() const { return _Stored; }
    /// <summary>The force's count against the most it holds ("11 / 15"), and the INVENTORY's ("3 mechs").</summary>
    const std::string& ForceCount() const { return _ForceCount; }
    /// <summary>What the FORCE's head says after its count: " · 385 tons · drop limit 300".</summary>
    const std::string& ForceWeight() const { return _ForceWeight; }
    const std::string& StockCount() const { return _StockCount; }
    const std::vector<MCGood>& StoreGoods() const { return _Store; }
    const std::vector<MCGood>& StockGoods() const { return _StockGoods; }
    const std::vector<MCFitRow>& FittedRows() const { return _Fits; }
    const std::string& DetailsName() const { return _InfoName; }
    /// <summary>The details' button (BUY or SELL) and the buy window's title (what it does).</summary>
    const std::string& DealWord() const { return _DealWord; }
    const std::string& DealTitle() const { return _DealTitle; }
    bool DealOpen() const { return _DealOpen; }
    int DealCountShown() const { return _Deal.has_value() ? _Deal->Count : 0; }
    const std::string& DealTotal() const { return _DealTotal; }
    const std::string& LabName() const { return _LabName; }
    const std::string& LabWhat() const { return _LabWhat; }
    /// <summary>The lab's 'Mech's SPEED ("18 m/s"), as PURCHASING's details give it.</summary>
    const std::string& LabSpeed() const { return _LabSpeed; }
    /// <summary>
    /// The lab's COMBAT EFFECTIVENESS bar: its grey fill and its red end (a MechWarrior's penalty, "0.0%" without),
    /// each a width of the bar ("18.7%").
    /// </summary>
    const std::string& LabRating() const { return _LabRating; }
    const std::string& LabPenalty() const { return _LabPenalty; }
    /// <summary>Whether the lab shows a stored unit (INTO THE FORCE at its foot).</summary>
    bool LabStored() const { return _LabStored; }
    /// <summary>How many times the lists have been filled (the tests: once a change).</summary>
    size_t Fills() const { return _Fills; }
    const MCRepair& ArmorRepair() const { return _Armor; }
    const MCRepair& StructureRepair() const { return _Structure; }
    const MCRepair& EngineRepair() const { return _Engine; }
    /// <summary>The unit the lab shows, the unit or thing picked.</summary>
    std::shared_ptr<MCLogPart> LabUnit() const { return _LabPart.lock(); }
    /// <summary>The store 'Mech's variants as the details' VARIANT rows show them.</summary>
    const std::vector<MCVariantRow>& VariantRows() const { return _VariantRows; }
    /// <summary>The unit a card stands for (<paramref name="place"/> Force or Stored), if any.</summary>
    std::shared_ptr<MCLogPart> UnitAt(MCPlace place, size_t index) const;
    /// <summary>Whether the lab's 'Mech can be repaired here (a force 'Mech's, outside a match): sliders, not meters.</summary>
    bool Repairs() const { return _Repairs; }
    /// <summary>REPAIR FORCE: whether anything in the force needs it, and its price ("" when it costs nothing).</summary>
    bool CanRepairForce() const { return _CanRepairForce; }
    const std::string& RepairForcePrice() const { return _RepairForcePrice; }
    /// <summary>REFIT FORCE: whether a force 'Mech has a part damaged, and what the store's parts cost, under its word.</summary>
    bool CanRefitForce() const { return _CanRefitForce; }
    const std::string& RefitForcePrice() const { return _RefitForcePrice; }
    /// <summary>REPAIR ALL's and REFIT ALL's prices under their words (the lab's 'Mech; "" when it costs nothing).</summary>
    const std::string& RepairAllPrice() const { return _RepairAllPrice; }
    const std::string& RefitAllPrice() const { return _RefitAllPrice; }
    /// <summary>The details' payload (PURCHASING): its rows.</summary>
    const std::vector<MCKitRow>& KitRows() const { return _Kit; }

private:
    /// <summary>What a card stands for: a unit, a store's good, a spare part or a MechWarrior (one is set).</summary>
    struct MCThing
    {
        std::weak_ptr<MCLogPart> Unit;
        std::weak_ptr<MCPurMech> StoreMech;
        std::weak_ptr<MCPurPilotData> StorePilot;
        std::weak_ptr<MCPurVehicle> StoreVehicle;
        /// <summary>A part: the store's (Store) or a spare (Stock); a fitted one is its mech's item and copy.</summary>
        std::weak_ptr<MCLogInventoryItem> Part;
        std::weak_ptr<MCLogWarrior> Warrior;
        uint8_t ItemNum = 0;
        MCPlace Place = MCPlace::Force;

        bool Same(const MCThing& other) const;
        bool Gone() const;
    };

    /// <summary>The deal window's: what, its price each (positive), how many at most, and 1998's dialog type.</summary>
    struct MCDeal
    {
        MCThing Thing;
        bool Sale = false;
        int32_t Each = 0;
        int32_t Most = 1;
        int32_t Count = 1;
        /// <summary>1998's purchase type: the arrows work for purchases and a part's sale.</summary>
        int32_t Type = 0;
    };

    /// <summary>A card held by the mouse: where from, which, and whether it moved far enough to be a drag.</summary>
    struct MCHold
    {
        MCPlace From = MCPlace::Force;
        size_t Index = 0;
        float StartX = 0;
        float StartY = 0;
        bool Dragging = false;
    };

    bool Purchasing() const { return _Screen.Tab() == MCCampaignScreen::MCTab::Purchasing; }
    /// <summary>What the INVENTORY shows: the kind chosen, on either tab.</summary>
    MCStock Shelf() const;
    /// <summary>Whether the INVENTORY shows units (its MECHS or VEHICLES), not goods.</summary>
    bool StocksUnits() const { return Stock() == MCStock::Mechs || Stock() == MCStock::Vehicles; }
    /// <summary>The lists made again from the logistics data; the details and the lab with them.</summary>
    void Fill();
    void FillUnits();
    void FillStore();
    void FillStock();
    void FillDetails();
    /// <summary>INVENTORY INFORMATION: the INVENTORY's picked thing (a stored unit, a MechWarrior, a part).</summary>
    void FillInvInfo();
    void FillLab();
    void FillDeal();
    /// <summary>The kinds', the INVENTORY's and the variants' switches marked at what the lists show.</summary>
    void MarkSwitches() const;
    /// <summary>
    /// Port-only (the WIP 14 review): what the lists are filled from as it stands, in short: the count of the
    /// logistics' changes marked elsewhere (MCDeploy::Revision: a teammate's unit, a cheat, a refit window's answer),
    /// and the resource points.
    /// </summary>
    struct MCSeen
    {
        uint64_t Revision = 0;
        int32_t Points = 0;
        bool operator==(const MCSeen&) const = default;
    };

    static MCSeen Seen();
    /// <summary>The lists filled now, from what <see cref="Seen"/> says (the tabs' own changes: once).</summary>
    void Refill();
    /// <summary>The thing a card at <paramref name="place"/> <paramref name="index"/> stands for.</summary>
    std::optional<MCThing> ThingAt(MCPlace place, size_t index) const;
    /// <summary>
    /// <paramref name="thing"/> where it is now: a pick stays as the tabs change while the 'MECH BAY moves what it stands
    /// for, so its place is read again from the logistics' lists. A unit is in the force or the INVENTORY; a MechWarrior
    /// a spare (Stock) or aboard a 'Mech (Aboard); a part a spare (Stock) or a 'Mech's own (Fitted).
    /// </summary>
    static MCThing Now(const MCThing& thing);
    /// <summary>
    /// Whether <paramref name="now"/> (where it is now, <see cref="Now"/>) sells, <paramref name="count"/> of it: SELL
    /// lights for it, its sale opens and is confirmed only so.
    /// </summary>
    static bool Sells(const MCThing& now, int32_t count = 1);
    /// <summary>The card the element is in (its id: force3, store0), if any.</summary>
    static std::optional<std::pair<MCPlace, size_t>> CardOf(MCOptionalRef<const Rml::Element> element);
    /// <summary>Where a drag is let go: the column, and the card under it if any (its index in its list).</summary>
    struct MCSpot
    {
        MCPlace Place = MCPlace::Force;
        std::optional<size_t> Card;
    };

    /// <summary>
    /// The column a point (pixels) is over: the force, the INVENTORY (Stored with its MECHS shown, else Stock), the
    /// store, the lab; with the card under it.
    /// </summary>
    std::optional<MCSpot> SpotAt(float x, float y) const;
    /// <summary>
    /// The FORCE card a held MechWarrior (an INVENTORY card's, the lab's, a FORCE card's photo) would board at a point
    /// (pixels): its edge cyan while held there, as BRIEFING's open slot.
    /// </summary>
    std::optional<size_t> LandingAt(float x, float y) const;
    /// <summary>
    /// The deal window opened for <paramref name="offered"/> where it is now (<see cref="Now"/>): a buy from the store,
    /// else a sale.
    /// </summary>
    void OfferDeal(const MCThing& offered);
    /// <summary>
    /// A force card's unit out of the force to the INVENTORY, a stored one into it (and picked): the 'MECH BAY's right
    /// button and drags.
    /// </summary>
    void MoveUnit(const MCThing& thing);
    /// <summary>A unit in or out of the force (1998's drag between the force and the inventory).</summary>
    /// <returns>Whether it joined (else the force is full, said as 1998's).</returns>
    bool IntoForce(MCLogPart& unit);
    void OutOfForce(MCLogPart& unit);
    /// <summary>A part fitted into the lab's mech, a part taken out to the spares, a MechWarrior boarding or leaving.</summary>
    void FitPart(MCLogInventoryItem& part);
    void TakeOutPart(size_t fitted);
    /// <summary>
    /// <paramref name="warrior"/> (a spare) boards <paramref name="mech"/>, the MechWarrior aboard it to the INVENTORY
    /// first; a MechWarrior leaves <paramref name="mech"/> for the INVENTORY; one moves from a 'Mech into another.
    /// </summary>
    void BoardPilot(MCLogWarrior& warrior, MCLogMech& mech);
    void PilotLeaves(MCLogMech& mech);
    void MovePilot(MCLogMech& from, MCLogMech& to);
    /// <summary>The 'Mech of FORCE card <paramref name="index"/> (none for a vehicle's).</summary>
    std::shared_ptr<MCLogMech> ForceMechAt(size_t index) const;
    /// <summary>The 'Mech a held MechWarrior comes from (the lab's, a FORCE card's photo's); none from the INVENTORY.</summary>
    std::shared_ptr<MCLogMech> PilotSource(MCPlace from, size_t index) const;
    /// <summary>REPAIR FORCE's label and whether it can act, as the force stands.</summary>
    void FillForceRepair();
    /// <summary>
    /// The lab's mech when it is one the player can work on (a force mech, not one stored in the INVENTORY).
    /// </summary>
    std::shared_ptr<MCLogMech> WorkedMech() const;
    /// <summary>Every binding marked changed; or the one bound as <paramref name="name"/>.</summary>
    void Changed();
    void Changed(const std::string& name);

    MCCampaignScreen& _Screen;
    MCOptionalRef<MCRmlModel> _Model;
    /// <summary>What the lists were filled from last (none: not yet), and whether they're due again (a note's end).</summary>
    std::optional<MCSeen> _Seen;
    bool _Due = false;
    size_t _Fills = 0;
    /// <summary>
    /// The picks (round 15: one each side): the store's row on PURCHASING (the 'MECH BAY's payload's part), and the
    /// INVENTORY's card on both (INVENTORY INFORMATION's).
    /// </summary>
    std::optional<MCThing> _Picked;
    std::optional<MCThing> _InvPicked;
    std::optional<MCDeal> _Deal;
    std::optional<MCHold> _Hold;
    /// <summary>The FORCE card a held MechWarrior would board (edged cyan).</summary>
    std::optional<size_t> _Landing;
    std::weak_ptr<MCLogPart> _LabPart;
    /// <summary>The lab mech's knobs (where it arrived), read as it is picked.</summary>
    MCMechBay::MCKnobs _Knobs;
    std::vector<MCThing> _ForceThings;
    std::vector<MCThing> _StoredThings;
    std::vector<MCThing> _StoreThings;
    std::vector<MCThing> _StockThings;
    std::vector<MCThing> _FitThings;
    /// <summary>A refused move's reason under its card, and when it goes.</summary>
    std::optional<MCThing> _WhyThing;
    std::string _WhyText;
    double _WhyUntil = 0;

    // The model's values.
    int _Kind = 0;
    /// <summary>What the INVENTORY shows (an MCStock): the kind's.</summary>
    int _StockKind = 0;
    std::string _ForceCount;
    std::string _ForceWeight;
    std::string _StockCount;
    std::string _StoreCount;
    std::vector<MCCampaignScreen::MCCard> _Force;
    std::vector<MCCampaignScreen::MCCard> _Stored;
    std::vector<MCCampaignScreen::MCUnitRow> _Rows;
    // INVENTORY INFORMATION.
    bool _InvShown = false;
    std::string _InvName;
    std::string _InvLetter;
    std::string _InvWhat;
    std::string _InvPicture{MCCampaignScreen::NoPicture};
    /// <summary>Its picture's shape: "mech", "face", "part".</summary>
    std::string _InvPicClass;
    std::vector<MCStat> _InvStats;
    std::vector<MCCampaignScreen::MCBar> _InvBars;
    std::string _InvNote;
    std::string _SellPrice;
    bool _CanSell = false;
    std::vector<MCGood> _Store;
    std::vector<MCGood> _StockGoods;
    /// <summary>The card a drag holds (one or none), and where it is (pixels).</summary>
    std::vector<MCGood> _Lifted;
    std::string _LiftedLeft;
    std::string _LiftedTop;
    bool _InfoShown = false;
    std::string _InfoName;
    std::string _InfoWhat;
    std::string _InfoPicture{MCCampaignScreen::NoPicture};
    /// <summary>A store mech's variants (1998's three: A, W and J), those the store has none of, and the one shown.</summary>
    /// <summary>The details' name's variant letter (an owned 'Mech's; a store 'Mech's VARIANT rows say it).</summary>
    std::string _InfoLetter;
    std::vector<MCVariantRow> _VariantRows;
    std::vector<MCStat> _Stats;
    bool _Rated = false;
    int _Rating = 0;
    std::vector<MCKitRow> _Kit;
    std::string _Description;
    std::string _InfoCost;
    std::string _InfoNote;
    std::string _DealWord;
    bool _CanDeal = false;
    bool _DealOpen = false;
    /// <summary>How many the deal window's stepper goes to.</summary>
    int32_t _DealCountMost = 1;
    std::string _DealTitle;
    std::string _DealPicture{MCCampaignScreen::NoPicture};
    std::string _DealName;
    std::string _DealWhat;
    std::string _DealEach;
    std::string _DealTotal;
    std::string _DealLeft;
    // The lab.
    int _LabKind = 0;
    std::string _LabName;
    /// <summary>The lab's 'Mech's variant letter, plain after its chassis.</summary>
    std::string _LabLetter;
    std::string _LabWhat;
    std::string _LabSpeed;
    std::string _LabRating;
    std::string _LabPenalty;
    std::string _LabPicture{MCCampaignScreen::NoPicture};
    bool _LabStored = false;
    MCRepair _Armor;
    MCRepair _Structure;
    MCRepair _Engine;
    bool _Repairs = false;
    bool _HasPilot = false;
    /// <summary>A 'Mech without a MechWarrior: its empty seat where the pilot shows.</summary>
    bool _Seat = false;
    std::string _PilotName;
    std::string _PilotRank;
    std::string _PilotPicture{MCCampaignScreen::NoPicture};
    int _PilotHealth = 0;
    std::vector<MCStat> _Skills;
    std::string _PayloadNow;
    std::string _PayloadOf;
    std::vector<MCFitRow> _Fits;
    std::string _Free;
    std::string _RepairAllPrice;
    bool _CanRepairAll = false;
    bool _CanRefit = false;
    std::string _RefitAllPrice;
    /// <summary>REPAIR FORCE and REFIT FORCE at the FORCE's foot: shown outside a match, their prices, whether they act.</summary>
    bool _ForceRepairs = false;
    std::string _RepairForcePrice;
    bool _CanRepairForce = false;
    std::string _RefitForcePrice;
    bool _CanRefitForce = false;

    /// <summary>A force 'Mech's or a stored one's first line, as its card's: a callsign, or its chassis.</summary>
    std::string MechName(const MCLogMech& mech) const;
    /// <summary>
    /// REFIT ALL and REFIT FORCE (the user's, 27 Nov): <paramref name="mechs"/>' damaged weapons and equipment, in
    /// order, from the spares, else bought from the store, else taken off (MCMechBay::PlanRefit). Nothing to buy or
    /// take off: refitted at once. Otherwise a window titled <paramref name="heading"/> says the price, then what
    /// comes off (each 'Mech's on its own line when <paramref name="force"/>); REFIT does it. Short of the price: the
    /// spares alone, then 1998's question whether to take off what is still damaged.
    /// </summary>
    void Refit(const std::vector<std::shared_ptr<MCLogMech>>& mechs, const std::string& heading, bool force);
    /// <summary>The refit with the spares alone, then 1998's question (the store's parts, <paramref name="cost"/> RP, not paid for).</summary>
    void RefitFromSpares(const std::vector<std::shared_ptr<MCLogMech>>& mechs, const std::string& heading, int32_t cost,
                         bool force);
};

namespace MCLogisticsTabsWords
{
    /// <summary>Why a part doesn't go into the lab's 'Mech, under its INVENTORY card.</summary>
    std::string FitWhy(MCMechBay::MCFit why);
}
