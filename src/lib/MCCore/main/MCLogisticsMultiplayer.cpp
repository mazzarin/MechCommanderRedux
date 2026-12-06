#include "stdafx.h"
#include "gui/MCScreenFlow.h"
#include "linkup/MCSessionManager.h"
#include "logistics/MCMenuScreens.h"
#include "main/MCLogistics.h"
#include "gui/MCGuiSystem.h"
#include "lib/MCFatal.h"
#include "lib/MCFile.h"
#include "lib/MCFitIniFile.h"
#include "linkup/MCFidpMessage.h"
#include "linkup/MCFidpPlayer.h"
#include "linkup/MCSessionManager.h"
#include "logistics/MCCampaignMenu.h"
#include "logistics/MCDeploy.h"
#include "logistics/MCMainMenuModel.h"
#include "logistics/MCChatView.h"
#include "logistics/MCLogChat.h"
#include "logistics/MCMissionLogisticsBridge.h"
#include "logistics/MCMenuDialog.h"
#include "gui/MCGuiRef.h"
#include "main/MCMPPlayerLights.h"
#include "main/MCForceMessages.h"
#include "main/MCGamePaths.h"
#include "main/MCLogisticsShared.h"
#include "main/MCGameStrings.h"
#include "main/MCMatchComputerUnits.h"
#include "main/MCWeaponBans.h"
#include "mission/MCCoopIds.h"
#include "mission/MCMission.h"
#include "mission/MCScenario.h"
#include "network/MCMultiPlayer.h"
#include "network/MCMatchFeatures.h"
#include "network/MCMultiPlayerHandlers.h"
#include "object/MCForces.h"
#include "object/MCMasterComponent.h"
#include "object/MCMoverGroup.h"
#include "sound/MCSoundSystem.h"
#include "sprite/MCHdArt.h"

namespace
{
    /// <summary>
    /// Reads a <c>net*.rsp</c> list from <c>ProfilePath</c>: one name per line (at most 0x28 characters), the line read
    /// when the end of the file is found left out.
    /// </summary>
    std::vector<std::string> ReadNameList(std::string_view name, std::string_view missingError)
    {
        MCFile file;
        const int32_t result = file.Open(GamePath(ProfilePath, name, ".rsp"));
        Assert(result == 0, static_cast<uint32_t>(result), missingError);
        std::vector<std::string> names;

        while (true)
        {
            std::array<char, 0x29> line{};
            file.ReadLine(line, 0x28);

            if (file.Eof())
            {
                break;
            }

            names.emplace_back(line.data());
        }

        file.Close();
        return names;
    }

    /// <summary>Item <paramref name="index"/> of a net name list (<c>netmechs.rsp</c>, ...), or empty past the end.</summary>
    std::string_view NetListItem(const std::vector<std::string>& list, size_t index)
    {
        return index < list.size() ? std::string_view(list[index]) : std::string_view();
    }

    /// <summary>The group of a deploy message's side.</summary>
    uint32_t SideGroupID(const MCDeployForce& force)
    {
        return force.ClanSide ? MultiPlayer()->ClanGroupID : MultiPlayer()->InnerSphereGroupID;
    }

    /// <summary>The master id of every component copy of <paramref name="inventory"/>, as a deploy message lists them.</summary>
    std::vector<uint8_t> DeployItems(const MCInventoryList& inventory)
    {
        std::vector<uint8_t> items;

        for (const std::shared_ptr<MCLogInventoryItem>& item : inventory.Items)
        {
            items.insert(items.end(), item->Stats.size(), item->MasterID);
        }

        return items;
    }

    /// <summary>Replaces the inventory of a part made from a deploy message with the message's components.</summary>
    void ReadDeployItems(MCLogPart& part, const MCDeployForce& force)
    {
        part.Inventory = std::make_unique<MCInventoryList>();

        for (size_t index = 0; index < force.Items.size(); index++)
        {
            // Issue #25: a component the master list doesn't have is left out (the message comes from another machine).
            if (force.Items[index] >= NumMasterComponents())
            {
                continue;
            }

            part.Inventory->AddItem(force.Items[index],
                                    part.Inventory->CreateStat(static_cast<uint8_t>(index), 0, 0, 1, 0xff), false);
        }
    }

    /// <summary>Sends a message's bytes to every player.</summary>
    void SendToAll(std::vector<uint8_t>& bytes)
    {
        MultiPlayer()->SessionManager->SendMessageToGroup(0, bytes);
    }

    /// <summary>
    /// The text an old-iostream <c>ofstream</c> would have written: strings as they are, integers in decimal,
    /// doubles as <c>%.6g</c> (the default precision), and every line end as CR LF (text mode). The original wrote
    /// the multiplayer start file and nomechlist.log this way; the port collects the text and writes it through
    /// <see cref="MCFile"/>.
    /// </summary>
    class MCTextStream
    {
    public:
        MCTextStream& operator<<(std::string_view text)
        {
            _Text += text;
            return *this;
        }

        MCTextStream& operator<<(char character)
        {
            _Text += character;
            return *this;
        }

        MCTextStream& operator<<(int value)
        {
            _Text += std::to_string(value);
            return *this;
        }

        MCTextStream& operator<<(unsigned long value)
        {
            _Text += std::to_string(value);
            return *this;
        }

        MCTextStream& operator<<(double value)
        {
            _Text += std::format("{:.6g}", value);
            return *this;
        }

        /// <summary>
        /// Writes the text to <paramref name="fileName"/>, doing nothing when it can't be created (the original's start
        /// file: silently).
        /// </summary>
        /// <returns>Whether it was written.</returns>
        bool WriteFile(std::string_view fileName) const
        {
            const std::string text = Text();
            MCFile file;

            if (file.Create(fileName) != 0)
            {
                return false;
            }

            const int32_t written = file.Write(std::span(reinterpret_cast<const uint8_t*>(text.data()), text.size()));
            file.Close();
            return std::cmp_equal(written, text.size());
        }

        /// <summary>The text as written, every line end CR LF.</summary>
        std::string Text() const
        {
            std::string text;
            text.reserve(_Text.size() + _Text.size() / 16);

            for (const char character : _Text)
            {
                if (character == '\n')
                {
                    text += '\r';
                }

                text += character;
            }

            return text;
        }

    private:
        std::string _Text;
    };

    /// <summary>What a match's start file says of a drop slot's unit beside the unit itself (WriteDropPart).</summary>
    struct MCDropPartFacts
    {
        int32_t PartNumber = 0;
        /// <summary>The server's 2, the other games' 3.</summary>
        int32_t ControlType = 0;
        int32_t TeamId = 0;
        /// <summary>Its paint: the slot's player's place among the players (MultiPlayerColors).</summary>
        size_t Colour = 0;
        /// <summary>Its drop zone and its place there.</summary>
        MCLogistics::DropZonePosition Zone;
        MCLogistics::DeploySlotInfo Place;
        /// <summary>The match's banned weapons, taken off it (MCWeaponBans.h).</summary>
        uint32_t WeaponBans = 0;
        /// <summary>A mech's pilot's warrior number.</summary>
        int32_t MechPilot = 0;
    };

    /// <summary>
    /// Writes <paramref name="part"/>, a drop slot's unit, as a match's start file has it: its profile of its own
    /// ("part&lt;n&gt;", every banned weapon off) and its block. A vehicle's crew is a warrior of its own, after the
    /// <paramref name="numWarriors"/> before it (counted on).
    /// </summary>
    void WriteDropPart(MCTextStream& out, MCLogPart& part, const MCDropPartFacts& facts, int32_t& numWarriors)
    {
        const int32_t partNumber = facts.PartNumber;
        const std::string profileName = std::format("part{}", partNumber);
        const int32_t partType = part.PartType;

        // Port: every machine takes the match's banned weapons off every unit, its own and the others', as the
        // mission is written, so none fights with one whatever its player's game let it carry (MCWeaponBans.h).
        if (partType == 1)
        {
            auto& mech = static_cast<MCLogMech&>(part);
            MCRemoveBannedWeapons(mech, facts.WeaponBans);
            MCMissionLogisticsBridge::LogisticsMechProfileWriter(profileName, mech, false);
        }
        else
        {
            auto& vehicle = static_cast<MCLogVehicle&>(part);
            MCRemoveBannedWeapons(vehicle, facts.WeaponBans);
            MCMissionLogisticsBridge::LogisticsVehicleProfileWriter(profileName, vehicle, false);
        }

        out << "[Part" << partNumber << "]" << '\n';
        out << "ul ObjectNumber         = " << static_cast<unsigned long>(part.Chassis) << '\n';
        out << "ul ControlType          = " << facts.ControlType << '\n';
        out << "b PlayerPart            = " << (part.LocalPart ? "True" : "False") << '\n';
        out << "ul ControlDataType      = " << partType << '\n';
        out << "c MyIcon                = 0" << '\n';
        out << "c TeamId\t\t\t\t= " << facts.TeamId << '\n';
        out << "l CommanderId\t\t    = " << part.CommanderID << '\n';
        out << "st ObjectProfile        = \"" << profileName << "\"" << '\n';
        out << "ul Gesture              = 2" << '\n';
        out << "l PaintScheme           = " << MultiPlayerColors[facts.Colour] << '\n';
        out << "f Velocity              = 0.0" << '\n';
        out << "l Active                = 1" << '\n';
        out << "l Exists                = 1" << '\n';
        // The sums were made on the x87 and printed as doubles.
        out << "f PositionX             = "
            << static_cast<double>(facts.Place.OffsetX) + static_cast<double>(facts.Zone.X) << '\n';
        out << "f PositionY             = "
            << static_cast<double>(facts.Zone.Y) + static_cast<double>(facts.Place.OffsetY) << '\n';
        out << "f PositionZ             = -1.0" << '\n';
        out << "f Rotation              = " << static_cast<double>(facts.Place.Rotation) << '\n';

        if (partType == 1)
        {
            out << "ul Pilot                = " << facts.MechPilot << '\n' << '\n';
        }
        else
        {
            // A vehicle gets a crew of its own.
            numWarriors++;
            out << "ul Pilot                = " << numWarriors << '\n' << '\n';
            out << "[Warrior" << numWarriors << "]" << '\n';
            out << "st Profile=\"PCREWB\"" << '\n';
            out << "st Brain=\"pbrain\"" << '\n' << '\n';
        }
    }

    /// <summary>
    /// The number among a match's players' pilots (<see cref="WritePlayersWarriors"/>, from 1) of mech
    /// <paramref name="part"/>'s: the local player's by its pilot index, another player's after the local player's
    /// <paramref name="numAssigned"/>, in <paramref name="others"/>; 0 for a vehicle (its crew is its own).
    /// </summary>
    int32_t PlayersPilot(const MCLogPart& part, const MCLogWarriorList& others, int32_t numAssigned)
    {
        if (part.PartType != 1)
        {
            return 0;
        }

        const auto& mech = static_cast<const MCLogMech&>(part);
        return mech.LocalPart ? mech.PilotIndex + 1
                              : others.GetWarriorIndex(mech.NetworkPilot.lock()) + numAssigned + 1;
    }

    /// <summary>
    /// The warrior blocks of a match's players' pilots, from <paramref name="first"/>: this game's player's
    /// (<paramref name="assigned"/>), then the other players' (<paramref name="others"/>); the number after the last.
    /// </summary>
    int32_t WritePlayersWarriors(MCTextStream& out, const MCLogWarriorList& assigned, const MCLogWarriorList& others,
                                 int32_t first)
    {
        int32_t warriorNumber = first;

        for (const MCLogWarriorList* list : {&assigned, &others})
        {
            for (const std::shared_ptr<MCLogWarrior>& warrior : list->Warriors)
            {
                out << "[Warrior" << warriorNumber << "]" << '\n';
                out << "st Profile = \"" << warrior->FileName << "\"" << '\n';
                out << "st Brain = \"pbrain\"\n\n";
                warriorNumber++;
            }
        }

        return warriorNumber;
    }

    /// <summary>
    /// Port-only (Redux HD): what a match's start file's own brain parameter file is named after it (its computer units'
    /// orders), as the map editor names a mission's (<c>&lt;mission&gt;Params</c>).
    /// </summary>
    constexpr std::string_view StartOrdersSuffix = "Params";

    /// <summary>
    /// Port-only (Redux HD): writes <paramref name="orders"/> (MCComputerUnitsText::Orders) as start file
    /// <paramref name="startFile"/>'s own brain parameter file beside it in the temporary save folder, where the
    /// scenario's load finds it (MCScenario::LoadWarriors); its name for the start file's [Warriors] block, none when
    /// there are no orders or it can't be written (logged: the units play without their orders).
    /// </summary>
    std::optional<std::string> WriteStartOrders(std::string_view startFile, std::string_view orders)
    {
        if (orders.empty())
        {
            return std::nullopt;
        }

        std::string name = std::format("{}{}", startFile, StartOrdersSuffix);
        const std::string path = GamePath(SaveTempPath, name, ".fit");
        MCTextStream file;
        file << "FITini\n" << orders << "FITend\n";

        if (!file.WriteFile(path))
        {
            SDL_Log("MCLogistics: could not write %s, the match's computer units' orders: they play without them",
                    path.c_str());
            return std::nullopt;
        }

        return name;
    }
}

auto MCLogistics::InitializeMultiplayer() -> void
{
    Assert(MultiPlayer() != nullptr, 0, "initializeMultiplayer failed: no MultiPlayer() object.");

    if (MultiplayerInitialized)
    {
        return;
    }

    std::ranges::fill(MultiPlayer()->PlayerSessionCheckIn, 0);
    MultiPlayer()->InLogistics = true;
    const uint32_t localId = MultiPlayer()->SessionManager->MyPlayer()->Id;
    const std::vector<uint32_t> teammates = MultiPlayer()->Match.TeamPlayerIds(true, localId);
    const auto numTeammates = static_cast<int32_t>(teammates.size());
    const std::vector<uint32_t> opponents = MultiPlayer()->Match.TeamPlayerIds(false, localId);
    const auto numOpponents = static_cast<int32_t>(opponents.size());

    // Port fix: a side of more than three players ran past the side's lists; the extra players get none.
    for (size_t side = 0; side < 2; ++side)
    {
        const std::vector<uint32_t>& ids = side == 0 ? teammates : opponents;
        const auto count = static_cast<size_t>(std::max(side == 0 ? numTeammates : numOpponents, 0));

        for (size_t player = 0; player < std::min(count, SidePlayers); ++player)
        {
            MpMechLists[side][player] = std::make_unique<MCLogMechList>();
            MpMechLists[side][player]->PlayerID = ids[player];
            MpVehicleLists[side][player] = std::make_unique<MCLogVehicleList>();
            MpVehicleLists[side][player]->PlayerID = ids[player];
        }
    }

    NetMechNames = ReadNameList("netmechs", "File <netmechs.rsp> not found");
    NetWarriorNames = ReadNameList("netwars", "File <netwars.rsp> not found");
    NetVehicleNames = ReadNameList("netvhcls", "File <netvehicles.rsp> not found");
    int32_t localIndex = -1;

    for (int32_t i = 0; i < numTeammates; ++i)
    {
        if (teammates[static_cast<size_t>(i)] == MultiPlayer()->SessionManager->MyPlayer()->Id)
        {
            localIndex = i;
            break;
        }
    }

    Assert(localIndex != -1, 0, "Local player not in teammate list.");

    // Port fix: a player its host started on no team (an older build's room, which miscounted the players on no team
    // after one left) gets no drop slots; the original divided by its empty team or wrote before the slots.
    if (localIndex < 0)
    {
        SDL_Log("Logistics: the match started with this player on no team: it gets no drop slots");
        LocalDropSlot.fill(false);
    }
    else
    {
        SetupSlotsForMultiplayer(localIndex, numTeammates);
    }

    MpMissionName.clear();
    MpWarriorList = std::make_unique<MCLogWarriorList>();
    MultiPlayer()->ChatCallback = LogisticsChatCallback;

    for (size_t lance = 0; lance < NumLances; ++lance)
    {
        for (size_t slot = 0; slot < LanceSlots; ++slot)
        {
            DropSlots[lance][slot] = {static_cast<int32_t>(lance), static_cast<int32_t>(slot), {}};
            OpponentDropSlots[lance][slot] = {static_cast<int32_t>(lance), static_cast<int32_t>(slot), {}};
        }
    }

    const MPMatchState& match = MultiPlayer()->Match;
    const int8_t techBase = MultiPlayer()->HomeTeam == 0 ? match.Team1TechBase : match.Team2TechBase;
    PurchaseFile = techBase == 1 ? "ispur" : "clanpur";
    MultiplayerInitialized = true;
}

auto MCLogistics::SetUpPlayerLights(std::span<const uint32_t> sortedIds) -> void
{
    if (PlayerLights == nullptr)
    {
        MakePlayerLights();
    }

    PlayerLights->SetNumPlayers(static_cast<int32_t>(sortedIds.size()));

    for (size_t index = 0; index < sortedIds.size(); ++index)
    {
        PlayerLights->SetPlayerID(static_cast<int32_t>(index), sortedIds[index]);
        // On a team (the session screen's lights read 1 once a name is dropped on one).
        PlayerLights->SetPlayerStatus(sortedIds[index], 1);
    }
}

MCCoopLance MCCoopBesideZone(const MCLogistics::DropZonePosition& zone,
                             const std::array<MCLogistics::DeploySlotInfo, MCLogistics::LanceSlots>& places)
{
    // The spacing of 1998's drop places (mission 1-1's: 71 world units between neighbours).
    constexpr float PlaceSpacing = 71.0f;
    const auto [least, most] =
        std::ranges::minmax(places | std::views::transform(&MCLogistics::DeploySlotInfo::OffsetX));
    const float across = (most - least + PlaceSpacing) * (zone.X <= 0.0f ? 1.0f : -1.0f);
    return {.Zone = {.X = zone.X + across, .Y = zone.Y}, .Places = places};
}

auto MCLogistics::SetupSlotsForMultiplayer(int32_t playerIndex, int32_t numPlayers) -> void
{
    // Port-only (Redux HD; the workspace's SPEC-coop.md): a co-op player's a lance of places, the host's the first.
    const int32_t slotsEach =
        MCCoopIds::Played() ? static_cast<int32_t>(LanceSlots) : static_cast<int32_t>(NumDropSlots) / numPlayers;
    const int32_t first = slotsEach * playerIndex;
    LocalDropSlot.fill(false);

    for (int32_t slot = first; slot < first + slotsEach; ++slot)
    {
        LocalDropSlot[static_cast<size_t>(slot)] = true;
    }
}

auto MCLogistics::DestroyMultiplayer() -> void
{
    if (!MultiplayerInitialized)
    {
        return;
    }

    MpMissionName.clear();

    if (MultiPlayer() != nullptr)
    {
        MultiPlayer()->ChatCallback = HandleAppChat;
    }

    NetMechNames.clear();
    NetWarriorNames.clear();
    NetVehicleNames.clear();

    // OB-095 (fixed): the original freed the third teammate's lists only when the next session's overwrote them.
    for (size_t player = 0; player < SidePlayers; ++player)
    {
        MpMechLists[0][player].reset();
        MpVehicleLists[0][player].reset();
        MpMechLists[1][player].reset();
        MpVehicleLists[1][player].reset();
    }

    MpWarriorList.reset();
    MultiplayerInitialized = false;
}

auto MCLogistics::HandleDeployForceMessage(uint32_t playerID, std::span<const uint8_t> message) -> void
{
    const std::optional<MCDeployForce> unpacked = UnpackDeployForce(message);
    const std::shared_ptr<MCFidpPlayer> sender = MultiPlayer()->SessionManager->GetPlayer(playerID);

    // Issue #25: the message comes from another machine, so everything it indexes is checked first (a lance past the
    // drop slots, a unit or pilot no list names, a sender already gone, or a list for it not made yet).
    const auto valid = [&]
    {
        if (!unpacked.has_value() || sender == nullptr || unpacked->Lance >= NumLances || unpacked->Slot >= LanceSlots)
        {
            return false;
        }

        const MCDeployForce& force = *unpacked;

        if (force.IsMech)
        {
            return static_cast<size_t>(force.NameIndex) * 3 + force.NameVariant < NetMechNames.size() &&
                   force.PilotNameIndex < NetWarriorNames.size();
        }

        return force.NameIndex < NetVehicleNames.size();
    };

    if (!valid())
    {
        SDL_Log("MCLogistics: dropped a deploy message from player %u", playerID);
        return;
    }

    const MCDeployForce& force = *unpacked;

    if (!MultiplayerInitialized)
    {
        InitializeMultiplayer();
    }

    Assert(playerID != MultiPlayer()->SessionManager->MyPlayer()->Id, 0, "Got a deploy message from ourselves!");
    // The sender is a teammate when the message's side is ours.
    const uint32_t homeGroup = MultiPlayer()->HomeTeamGroupID;
    const bool teammate = homeGroup == SideGroupID(force);
    Assert(homeGroup == MultiPlayer()->InnerSphereGroupID || homeGroup == MultiPlayer()->ClanGroupID, 0,
           "Local player is not on a team!");
    std::shared_ptr<MCLogPart> part;
    const int32_t commander = sender->PlayerNumber;
    const MCOptionalRef<MCLogMechList> mechList = FindMPMechList(playerID, teammate);
    const MCOptionalRef<MCLogVehicleList> vehicleList = FindMPVehicleList(playerID, teammate);
    MCDropSlot& dropSlot = teammate ? DropSlots[force.Lance][force.Slot] : OpponentDropSlots[force.Lance][force.Slot];

    // Issue #25: a slot holding another player's unit is not taken over, and a player without lists has nowhere to put
    // the unit.
    if (const std::shared_ptr<MCLogPart> held = dropSlot.Part.lock();
        (held != nullptr && held->CommanderID != commander) ||
        !(force.IsMech ? mechList.has_value() : vehicleList.has_value()))
    {
        SDL_Log("MCLogistics: dropped a deploy message from player %u", playerID);
        return;
    }

    if (!force.IsMech)
    {
        const std::shared_ptr<MCLogVehicle> vehicle = AddVehicleFromNetworkMessage(*vehicleList, force);
        vehicle->LocalPart = false;
        part = vehicle;
    }
    else
    {
        const std::shared_ptr<MCLogMech> mech = AddMechFromNetworkMessage(*mechList, force);
        mech->LocalPart = false;
        part = mech;

        // Port-only (SPEC-memory.md's manifest: every player's mechs): the other player's mech's HD art held from now,
        // as this player's own are as they're placed.
        MCHdArt::HoldMechAhead(mech->HdFolders);
    }

    part->CommanderID = commander;
    Assert(commander != MultiPlayer()->CheckInId, 0, "Wrong commander!");
    part->DropLance = force.Lance;
    part->DropSlot = force.Slot;
    dropSlot.Part = part;

    if (teammate)
    {
        // A teammate's unit counts in its lance's tons (the original also made the unit's block in its slot; DEPLOY
        // shows the slots as they are).
        MCDeploy::CountTons();
    }
}

auto MCLogistics::HandleRemoveForceMessage(uint32_t playerID, std::span<const uint8_t> message) -> void
{
    const bool teammate = MultiPlayer()->IsMyTeammate(playerID) != 0;
    const std::optional<int32_t> slotIndex = UnpackRemoveForce(message);
    const std::shared_ptr<MCFidpPlayer> sender = MultiPlayer()->SessionManager->GetPlayer(playerID);

    // Issue #25: only a drop slot that exists, and only the sender's own unit in it.
    if (!slotIndex.has_value() || *slotIndex < 0 || *slotIndex >= static_cast<int32_t>(NumLances * LanceSlots) ||
        sender == nullptr)
    {
        SDL_Log("MCLogistics: dropped a remove message from player %u", playerID);
        return;
    }

    const MCDropSlot& dropSlot =
        (teammate ? DropSlots : OpponentDropSlots)[static_cast<size_t>(*slotIndex) / LanceSlots]
                                                  [static_cast<size_t>(*slotIndex) % LanceSlots];

    if (const std::shared_ptr<MCLogPart> held = dropSlot.Part.lock();
        held != nullptr && held->CommanderID != sender->PlayerNumber)
    {
        SDL_Log("MCLogistics: dropped a remove message from player %u", playerID);
        return;
    }

    RemoveForceAtDropSlot(*slotIndex, playerID, teammate);
}

auto MCLogistics::HandleChatMessage(uint32_t playerID, std::span<const uint8_t> message) -> void
{
    // The chat's unseen mark and its sound, unless a match's briefing shows, its chat open (1998's operation tab, a
    // match's briefing's chat, the one shown there; the original also blinked the chat button of the screen shown).
    if (!MCMenuScreens::CampaignOn(MCMenuScreens::MCCampaignPage::Briefing))
    {
        MCChatView::SetUnread(true);
        SoundSystem()->PlayInterfaceSample(0x14);
    }

    Chat->HandleNetworkMessage(playerID, message);
}

auto MCLogistics::SendRemoveForceMessage(int lance, int slot) const -> void
{
    if (!MultiplayerInitialized || MultiPlayer() == nullptr)
    {
        return;
    }

    std::vector<uint8_t> message = PackRemoveForce(static_cast<uint8_t>(lance), static_cast<uint8_t>(slot));
    SendToAll(message);
}

namespace
{
    /// <summary>A drop slot's lance or slot as a deploy message holds it (two bits; the original left them 0 from 4 on).</summary>
    uint8_t SlotBits(int value)
    {
        return value < 4 ? static_cast<uint8_t>(value & 3) : 0;
    }
}

auto MCLogistics::SendAddMechMessage(const MCLogMech& mech, int lance, int slot) const -> void
{
    if (!MultiplayerInitialized || MultiPlayer() == nullptr)
    {
        return;
    }

    const uint32_t homeGroup = MultiPlayer()->HomeTeamGroupID;
    Assert(homeGroup == MultiPlayer()->InnerSphereGroupID || homeGroup == MultiPlayer()->ClanGroupID, 0,
           "Local player is not on a team!");
    std::shared_ptr<MCLogWarrior> pilot;
    AssignedWarriorList->GetWarriorInfo(mech.PilotIndex, pilot);
    MCDeployForce force;
    force.IsMech = true;
    force.ClanSide = homeGroup != MultiPlayer()->InnerSphereGroupID;
    force.NameVariant = mech.NameVariant < 4 ? static_cast<uint8_t>(mech.NameVariant & 3) : 0;
    force.Lance = SlotBits(lance);
    force.Slot = SlotBits(slot);
    force.NameIndex = static_cast<uint8_t>(mech.NameIndex);
    force.PilotNameIndex = static_cast<uint8_t>(pilot->NameIndex);
    force.Items = DeployItems(*mech.Inventory);
    std::vector<uint8_t> message = PackDeployForce(force);
    SendToAll(message);
}

auto MCLogistics::SendAddVehicleMessage(const MCLogVehicle& vehicle, int lance, int slot) const -> void
{
    if (!MultiplayerInitialized || MultiPlayer() == nullptr)
    {
        return;
    }

    MCDeployForce force;
    force.ClanSide = MultiPlayer()->HomeTeamGroupID != MultiPlayer()->InnerSphereGroupID;
    force.Lance = SlotBits(lance);
    force.Slot = SlotBits(slot);
    force.NameIndex = static_cast<uint8_t>(vehicle.NameIndex);
    force.Items = DeployItems(*vehicle.Inventory);
    std::vector<uint8_t> message = PackDeployForce(force);
    SendToAll(message);
}

auto MCLogistics::HandleLostPlayer(uint32_t playerID, int) const -> void
{
    // "<player> has left the game" (or, in a lobby game, the variant that ends it).
    const std::string text = LoadGameString(LaunchedFromLobby == 0 || MultiPlayer() == nullptr ? 0x35f : 0x365, 0xfe);
    HoldString = std::format("{} {}", MultiPlayer()->SessionManager->GetPlayer(playerID)->Name, text).substr(0, 0xff);

    // Port-only (SPEC-menus.md's stage 8): over the remade briefing the chat says it, as in the room: the host's line
    // to every game (MCMultiPlayer::PlayerLeftGame). The dialog's "Returning you to the Main Menu" returned nowhere.
    // A launcher's game ends as 1998's did: its dialog says the words that end it over the remade briefing, and its
    // answer or its five seconds end the game (LostPlayerHandler, CancelBool's KillTheGame).
    if (MCCampaignMenu::Shown() && LaunchedFromLobby == 0)
    {
        SDL_Log("MCLogistics: %s (the chat says so over the remade briefing)", HoldString.c_str());
        return;
    }

    MCMenuDialog& dialog = *Message;

    // A dialog already up whose button exits keeps showing; the message follows once it is answered.
    if (dialog.IsShowing() != 0 && dialog.Ok.Runs(DoExit))
    {
        dialog.Callback = LostPlayerHandler;
        return;
    }

    LostPlayerHandler(0);
}

auto MCLogistics::LoadMatchMission(std::string_view mission) -> bool
{
    InitializeMultiplayer();

    if (LoadCampaign(mission, ".MPK", false, false) != 0)
    {
        // What a refused file named is no mission to start (HandlePrepareScenarioMessage).
        MpMissionName.clear();
        return false;
    }

    // Port-only (SPEC-menus.md's stage 2): the briefing through the flow, with the one fade. The room it came from is
    // gone from the stack (the match started): the briefing's way back is the main menu's, or a launcher's end.
    MCScreenFlow::Land(LaunchedFromLobby ? std::vector<MCScreenFlow::MCScreenId>{MCMenuScreens::Campaign()}
                                         : std::vector{MCMenuScreens::Main(), MCMenuScreens::Campaign()});
    MCScreenFlow::Change("match briefing",
                         []
                         {
                             if (const std::shared_ptr<MCLogistics> logistics = GlobalLog(); logistics != nullptr)
                             {
                                 logistics->SetUpBriefingScreen();
                             }
                         });
    return true;
}

auto MCLogistics::HandlePrepareScenarioMessage() const -> bool
{
    if (MpMissionName.empty())
    {
        SDL_Log("MCLogistics: a match's start with no mission loaded, refused");
        return false;
    }

    SoundSystem()->PlayInterfaceSample(0x3a);
    Mission()->RequestScenario(MpMissionName);
    return true;
}

auto MCLogistics::PrepareMultiplayerScenario(std::string_view scenarioName, std::string_view startFile) -> int32_t
{
    // Port-only (Redux HD; the workspace's SPEC-coop.md): a co-op match's is single player's, with every player's drop.
    if (MCCoopIds::Played())
    {
        return WriteStartFile(scenarioName, startFile, true);
    }

    // The original wrote the start file through an ofstream; the port builds the same text (see MCTextStream).
    using DropSlotTable = std::array<std::array<MCDropSlot, LanceSlots>, NumLances>;
    MCTextStream out;
    const int32_t homePlayers = static_cast<int32_t>(MultiPlayer()->PlayersOnHomeTeam()->size());
    const bool clanHome = MultiPlayer()->HomeTeamGroupID == MultiPlayer()->ClanGroupID;
    // The Inner Sphere side's drop slots come first; team 0 is the Inner Sphere, 1 the Clans.
    DropSlotTable& isSlots = clanHome ? OpponentDropSlots : DropSlots;
    DropSlotTable& clanSlots = clanHome ? DropSlots : OpponentDropSlots;
    const int32_t ownTeam = clanHome ? 1 : 0;
    const int32_t otherTeam = clanHome ? 0 : 1;
    const std::string_view side = clanHome ? "Clan" : "IS";
    const int32_t clanPlayers = clanHome ? homePlayers : MultiPlayer()->NumPlayers() - homePlayers;
    const int32_t isPlayers = clanHome ? MultiPlayer()->NumPlayers() - homePlayers : homePlayers;
    const std::string outName = GamePath(SaveTempPath, startFile, ".fit");
    const std::string inName = GamePath(MissionPath, scenarioName, ".fit");

    // The mission file up to its [Campaign] block goes over as it is.
    std::array<char, 0x200> line{};
    {
        MCFile missionFile;
        const int32_t result = missionFile.Open(inName);
        Assert(result == 0, static_cast<uint32_t>(result), "Could not open input mission file");

        while (missionFile.Eof() == 0)
        {
            missionFile.ReadLine(line, 0x1ff);
            const std::string_view text(line.data());

            if (text.contains("[Campaign]") || text.contains("FITend"))
            {
                break;
            }

            out << text << '\n';
        }
    }

    // Port: the original allocated the FitIniFile.
    MCFitIniFile file;
    int32_t result = file.Open(inName);
    Assert(result == 0, static_cast<uint32_t>(result), "Could not open input mission file");
    result = file.SeekBlock("Campaign");
    Assert(result == 0, static_cast<uint32_t>(result), "Could not find campaign block");
    out << "[Campaign]" << '\n';
    // A text the file lacks leaves the one read before it (the last line copied), as the original's buffer did.
    std::string text(line.data());
    Assert(ReadText(file, "MapFile", 0x1ff, text), 0, "Could not find map file");
    out << "st MapFile = \"" << text << "\"" << '\n';
    int32_t value = 0;
    Assert(ReadEntry(file, "MaxTonnage", value), 0, "Could not find max tonnage");
    // Each player on the local team gets an equal share.
    value /= homePlayers;
    out << "l MaxTonnage = " << value << '\n';
    Assert(ReadEntry(file, "NumDropZones", value), 0, "Could not find numdropzones");
    out << "l NumDropZones = " << value << '\n';
    Assert(ReadText(file, std::format("{}BriefingFile", side), 0x1ff, text), 0, "Could not find briefing file");
    out << "st BriefingFile = \"" << text << "\"" << '\n' << '\n';

    // Each side's artillery, shared out among its players ([0] Inner Sphere, [1] Clans).
    std::array<int32_t, 2> largeStrikes{};
    std::array<int32_t, 2> smallStrikes{};
    std::array<int32_t, 2> sensorStrikes{};
    std::array<int32_t, 2> cameraStrikes{};
    auto share = [](int32_t strikes, int32_t players) { return players != 0 ? strikes / players : 0; };
    result = file.SeekBlock("ISArtillery");
    Assert(result == 0, 0, "No [ISArtillery] section in mission file");
    ReadEntry(file, "NumLargeStrikes", value);
    largeStrikes[0] = share(value, isPlayers);
    ReadEntry(file, "NumSmallStrikes", value);
    smallStrikes[0] = share(value, isPlayers);
    ReadEntry(file, "NumSensorStrikes", value);
    sensorStrikes[0] = share(value, isPlayers);
    ReadEntry(file, "NumCameraStrikes", value);
    cameraStrikes[0] = share(value, isPlayers);
    result = file.SeekBlock("ClanArtillery");
    Assert(result == 0, 0, "No [Clan Artillery] section in mission file");
    Assert(ReadEntry(file, "NumLargeStrikes", value), 0, "No Clan NumLargeStrikes section in mission file");
    largeStrikes[1] = share(value, clanPlayers);
    Assert(ReadEntry(file, "NumSmallStrikes", value), 0, "No Clan NumSmallStrikes section in mission file");
    smallStrikes[1] = share(value, clanPlayers);
    Assert(ReadEntry(file, "NumSensorStrikes", value), 0, "No Clan NumSensorStrikes section in mission file");
    sensorStrikes[1] = share(value, clanPlayers);
    Assert(ReadEntry(file, "NumCameraStrikes", value), 0, "No Clan NumCameraStrikes section in mission file");
    cameraStrikes[1] = share(value, clanPlayers);

    // A commander block per player with its side's share.
    for (const auto& player : MultiPlayer()->SessionManager->GetPlayers(nullptr))
    {
        const size_t sideIndex = player->IsInGroup(MultiPlayer()->InnerSphereGroupID) ? 0 : 1;
        out << "[Commander:" << static_cast<int>(player->PlayerNumber) << "]" << '\n';
        out << "l NumSmallStrikes\t\t= " << smallStrikes[sideIndex] << '\n';
        out << "l NumLargeStrikes\t\t= " << largeStrikes[sideIndex] << '\n';
        out << "l NumSensorStrikes\t\t= " << sensorStrikes[sideIndex] << '\n';
        out << "l NumCameraDrones\t\t= " << cameraStrikes[sideIndex] << '\n' << '\n';
    }

    // The pilots: the local player's, then the other players' (numbered on).
    MCLogWarriorList& networkPilots = *MpWarriorList;
    const int32_t numAssigned = AssignedWarriorList->GetWarriorCount();
    int32_t numWarriors = networkPilots.GetWarriorCount() + numAssigned;
    WritePlayersWarriors(out, *AssignedWarriorList, networkPilots, 1);
    TakeLocalDropSlots();

    // Every drop slot's unit as a part: a profile of its own ("part<n>") and its place in the side's drop zones.
    const int32_t controlType = MultiPlayer()->IsServer != 0 ? 2 : 3;
    const uint32_t numHome = static_cast<uint32_t>(MultiPlayer()->PlayersOnHomeTeam()->size());
    const uint32_t numEnemy = static_cast<uint32_t>(MultiPlayer()->PlayersOnEnemyTeam()->size());
    Assert(numEnemy != 0, numEnemy, " No Enemy Team ");
    Assert(numHome != 0, numHome, " No Home Team ");
    const int32_t homeSlotsPerPlayer = static_cast<int32_t>(NumDropSlots) / static_cast<int32_t>(numHome);
    const int32_t enemySlotsPerPlayer = static_cast<int32_t>(NumDropSlots) / static_cast<int32_t>(numEnemy);
    // Each part's commander, by part number (ended by 0xff); both sides' slots, part numbers from 1.
    std::vector<int32_t> partCommanders(NumDropSlots * 2 + 2, 0);
    int32_t partNumber = 1;
    const uint32_t weaponBans = MCPlayedWeaponBans();

    for (size_t zoneBase = 0; zoneBase < MaxDropZones; zoneBase += NumLances)
    {
        DropSlotTable& table = zoneBase == 0 ? isSlots : clanSlots;
        const bool ownTable = &table == &DropSlots;
        const int32_t slotsPerPlayer = ownTable ? homeSlotsPerPlayer : enemySlotsPerPlayer;
        const int32_t commanderBase = ownTable ? 0 : 3;

        for (size_t index = 0; index < NumDropSlots; index++)
        {
            const int32_t commander = static_cast<int32_t>(index) / slotsPerPlayer + commanderBase;
            const MCDropSlot& slot = table[index / LanceSlots][index % LanceSlots];
            const std::shared_ptr<MCLogPart> part = slot.Part.lock();

            if (part == nullptr)
            {
                continue;
            }

            const size_t zone = zoneBase + static_cast<size_t>(slot.Lance);
            WriteDropPart(out, *part,
                          {.PartNumber = partNumber,
                           .ControlType = controlType,
                           .TeamId = ownTable ? ownTeam : otherTeam,
                           .Colour = static_cast<size_t>(commander),
                           .Zone = DropZonePositions[zone],
                           .Place = DeploySlotPlacements[zone][static_cast<size_t>(slot.Slot)],
                           .WeaponBans = weaponBans,
                           .MechPilot = PlayersPilot(*part, networkPilots, numAssigned)},
                          numWarriors);
            const int32_t commanderID = part->CommanderID;
            partCommanders[static_cast<size_t>(partNumber)] = commanderID;
            partNumber++;
        }
    }

    // Port-only (Redux HD): a map whose match carries its computer units (MCMatchFeature::ComputerUnits, which every
    // player's game has) has them after the players', on every machine alike, so the rosters number them alike.
    const int32_t playersEnd = partNumber;
    MCComputerUnitsText computerUnits;
    std::optional<std::string> ordersFile;

    if ((MultiPlayer()->Played.Features & MCMatchFeature::ComputerUnits) != 0)
    {
        const MCComputerUnits units = MCReadComputerUnits(file);
        computerUnits = MCWriteComputerUnits(units, partNumber, numWarriors + 1, static_cast<uint32_t>(controlType));
        out << computerUnits.Warriors << computerUnits.Parts;
        // Their orders, under their pilots' numbers here, in a file of the start file's own.
        ordersFile = WriteStartOrders(startFile, computerUnits.Orders);
        partNumber += static_cast<int32_t>(units.Units.size());
        numWarriors += static_cast<int32_t>(units.Units.size());
        SDL_Log("MCLogistics: the match's start file carries its map's %zu computer units, parts %d to %d, %zu with "
                "orders",
                units.Units.size(), playersEnd, partNumber - 1,
                static_cast<size_t>(std::ranges::count_if(units.Units, [](const MCComputerUnit& unit)
                                                          { return unit.Orders.has_value(); })));
    }

    out << "[Parts]" << '\n';
    out << "ul NumParts = " << static_cast<int>(partNumber - 1) << '\n';
    out << "b AlliedTeam = False" << '\n';
    out << "[Warriors]\n";
    out << "ul NumWarriors = " << numWarriors << '\n';
    out << "uc CaptureChance = 0\n";

    if (ordersFile.has_value())
    {
        out << "st BrainParameterFile = \"" << *ordersFile << "\"\n";
    }

    out << '\n';

    // A group per commander and lance: the numbers of the parts that follow each other with the same commander,
    // split at every four slots (the next group of the same commander counts up).
    partCommanders[static_cast<size_t>(playersEnd)] = 0xff;
    int32_t currentCommander = partCommanders[1];
    int32_t partsSeen = 0;

    for (int32_t pass = 0; pass < 2; pass++)
    {
        const DropSlotTable& table = pass == 0 ? isSlots : clanSlots;
        int32_t groupNumber = 0;
        int32_t inGroup = 0;

        for (size_t index = 0; index < NumDropSlots;)
        {
            if (table[index / LanceSlots][index % LanceSlots].Part.lock() != nullptr)
            {
                partsSeen++;
                inGroup++;
            }

            index++;
            const int32_t nextCommander = partCommanders[static_cast<size_t>(partsSeen + 1)];

            if (index % LanceSlots != 0 && nextCommander == currentCommander)
            {
                continue;
            }

            if (inGroup > 0)
            {
                out << "[Commander" << currentCommander << "Group:" << groupNumber << "]" << '\n';
                out << "l[12] Mates             = ";

                for (int32_t mate = partsSeen - inGroup + 1; mate <= partsSeen; mate++)
                {
                    out << static_cast<int>(mate) << ", ";
                }

                for (int32_t count = 11 - inGroup; count > 0; count--)
                {
                    out << 0 << ", ";
                }

                out << 0 << '\n';

                if (nextCommander == currentCommander)
                {
                    groupNumber++;
                }
            }

            if (nextCommander != currentCommander)
            {
                groupNumber = 0;
            }

            currentCommander = nextCommander;
            inGroup = 0;
        }
    }

    out << computerUnits.Groups;
    out << '\n';
    out << "FITend" << '\n' << '\n';
    out.WriteFile(outName);
    return 0;
}

auto MCLogistics::TakeLocalDropSlots() -> void
{
    for (size_t index = 0; index < NumDropSlots; index++)
    {
        const DeploySlot& deploy = DeploySlots[index / LanceSlots][index % LanceSlots];
        MCDropSlot& slot = DropSlots[index / LanceSlots][index % LanceSlots];
        std::shared_ptr<MCLogPart> part;

        if (deploy.Unit >= 0)
        {
            std::shared_ptr<MCLogMech> mech;
            ForceMechList->GetMechInfo(deploy.Unit, mech);
            Assert(slot.Part.lock() == nullptr, 0, "local/remote mech conflict");
            part = mech;
        }
        else if (deploy.Vehicle >= 0)
        {
            std::shared_ptr<MCLogVehicle> vehicle;
            ForceVehicleList->GetVehicleInfo(deploy.Vehicle, vehicle);
            Assert(slot.Part.lock() == nullptr, 0, "local/remote vehicle conflict");
            part = vehicle;
        }
        else
        {
            continue;
        }

        slot.Part = part;
        part->CommanderID = MultiPlayer()->CheckInId;
    }
}

auto MCLogistics::CoopForceText(int32_t warriors, int32_t parts) -> MCCoopForce
{
    MCTextStream out;
    MCLogWarriorList& networkPilots = *MpWarriorList;
    const int32_t numAssigned = AssignedWarriorList->GetWarriorCount();
    // The players' pilots after the mission's, the local player's first; vehicles' crews after them.
    int32_t numWarriors = WritePlayersWarriors(out, *AssignedWarriorList, networkPilots, warriors + 1) - 1;
    TakeLocalDropSlots();
    const int32_t controlType = MultiPlayer()->IsServer != 0 ? 2 : 3;
    const uint32_t weaponBans = MCPlayedWeaponBans();
    int32_t partNumber = parts + 1;
    // Each player's lance: its units' part numbers in its slots' order, a group of its commander's.
    std::map<int32_t, std::array<int32_t, MCMoverGroup::MaxMovers>> groups;

    for (size_t lance = 0; lance < NumLances; lance++)
    {
        for (size_t place = 0; place < LanceSlots; place++)
        {
            const std::shared_ptr<MCLogPart> part = DropSlots[lance][place].Part.lock();

            if (part == nullptr)
            {
                continue;
            }

            WriteDropPart(out, *part,
                          {.PartNumber = partNumber,
                           .ControlType = controlType,
                           .TeamId = MCForces::InnerSphereId,
                           .Colour = lance,
                           .Zone = DropZonePositions[lance],
                           .Place = DeploySlotPlacements[lance][place],
                           .WeaponBans = weaponBans,
                           .MechPilot = warriors + PlayersPilot(*part, networkPilots, numAssigned)},
                          numWarriors);
            auto [group, made] = groups.try_emplace(part->CommanderID);

            if (made)
            {
                group->second.fill(0);
            }

            group->second[place] = partNumber;
            partNumber++;
        }
    }

    for (const auto& [commander, mates] : groups)
    {
        out << "[Commander" << commander << "Group:0]" << '\n';
        out << "l[12] Mates             = ";

        for (size_t mate = 0; mate < mates.size(); mate++)
        {
            out << mates[mate] << (mate + 1 < mates.size() ? ", " : "\n");
        }

        out << '\n';
    }

    return {.Text = out.Text(), .Warriors = numWarriors, .Parts = partNumber - 1};
}

auto MCLogistics::FindMPMechList(uint32_t playerID, bool teammate) -> MCOptionalRef<MCLogMechList>
{
    const auto& lists = MpMechLists[teammate ? 0 : 1];
    const auto found = std::ranges::find_if(lists, [&](const std::unique_ptr<MCLogMechList>& list)
                                            { return list != nullptr && list->PlayerID == playerID; });

    if (found == lists.end())
    {
        // Write what is known about the lists to nomechlist.log for the bug report the assert asks for.
        MCTextStream log;
        log << "Deploying mech - isTeammate = " << (teammate ? 1 : 0) << '\n';
        log << "Player is " << MultiPlayer()->SessionManager->GetPlayer(playerID)->Name
            << "with id: " << static_cast<unsigned long>(playerID) << '\n';

        for (size_t i = 0; i < SidePlayers; i++)
        {
            log << "Sanity Check!!!" << '\n';
            log << "Friendly List DPID " << static_cast<int>(i) << " = ";

            if (MpMechLists[0][i] == nullptr)
            {
                log << "NULL List!";
            }
            else
            {
                log << static_cast<int>(MpMechLists[0][i]->PlayerID);
            }

            log << '\n';
            log << "Enemy List DPID " << static_cast<int>(i) << " = ";

            if (MpMechLists[1][i] == nullptr)
            {
                log << "NULL List!";
            }
            else
            {
                log << static_cast<int>(MpMechLists[1][i]->PlayerID);
            }

            log << '\n';
        }

        log.WriteFile("nomechlist.log");
    }

    Assert(found != lists.end(), 0, " Could not find a List to add mech to.  Save nomechlist.log file!!!!!!!!! ");

    // No list is none (the original went on with the end of the table; issue #25).
    if (found == lists.end())
    {
        return std::nullopt;
    }

    return **found;
}

auto MCLogistics::FindMPVehicleList(uint32_t playerID, bool teammate) -> MCOptionalRef<MCLogVehicleList>
{
    const auto& lists = MpVehicleLists[teammate ? 0 : 1];
    const auto found = std::ranges::find_if(lists, [&](const std::unique_ptr<MCLogVehicleList>& list)
                                            { return list != nullptr && list->PlayerID == playerID; });
    Assert(found != lists.end(), 0, " Could not find a List to add vehicle to ");

    if (found == lists.end())
    {
        return std::nullopt;
    }

    return **found;
}

auto MCLogistics::AddMechFromNetworkMessage(MCLogMechList& list, const MCDeployForce& force) const
    -> std::shared_ptr<MCLogMech>
{
    // netmechs.rsp lists three variants per mech name.
    const size_t nameIndex = static_cast<size_t>(force.NameIndex) * 3 + force.NameVariant;
    const std::shared_ptr<MCLogMech> mech = list.AddMech(NetListItem(NetMechNames, nameIndex), false, true,
                                                         MultiPlayer()->HomeTeamGroupID == SideGroupID(force));
    // The pilot goes into the network pilot list (unsorted, so at its head).
    MpWarriorList->AddWarrior(NetListItem(NetWarriorNames, force.PilotNameIndex), false);
    std::shared_ptr<MCLogWarrior> pilot;
    MpWarriorList->GetWarriorInfo(0, pilot);
    mech->NetworkPilot = pilot;
    ReadDeployItems(*mech, force);
    return mech;
}

auto MCLogistics::AddVehicleFromNetworkMessage(MCLogVehicleList& list, const MCDeployForce& force) const
    -> std::shared_ptr<MCLogVehicle>
{
    const std::shared_ptr<MCLogVehicle> vehicle =
        list.AddVehicle(NetListItem(NetVehicleNames, force.NameIndex), false, false,
                        MultiPlayer()->HomeTeamGroupID == SideGroupID(force));
    ReadDeployItems(*vehicle, force);
    return vehicle;
}

auto MCLogistics::RemoveForceAtDropSlot(int32_t slotIndex, uint32_t playerID, bool teamTable) -> bool
{
    const auto lance = static_cast<size_t>(slotIndex) / LanceSlots;
    const auto slot = static_cast<size_t>(slotIndex) % LanceSlots;
    MCDropSlot& dropSlot = teamTable ? DropSlots[lance][slot] : OpponentDropSlots[lance][slot];
    const std::shared_ptr<MCLogPart> part = dropSlot.Part.lock();

    if (part == nullptr)
    {
        return false;
    }

    dropSlot.Part.reset();

    if (teamTable)
    {
        // Its lance's tons without it (the original's block went with the unit; DEPLOY shows the slot empty).
        MCDeploy::CountTons();
    }

    if (part->PartType != 1)
    {
        if (const MCOptionalRef<MCLogVehicleList> list = FindMPVehicleList(playerID, teamTable))
        {
            list->get().RemoveVehicle(static_cast<const MCLogVehicle&>(*part));
        }
    }
    else
    {
        const auto& mech = static_cast<const MCLogMech&>(*part);
        // Port-only (SPEC-memory.md's "The GPU from the briefing"): the mission's no more, as it was held when placed
        // (HandleDeployForceMessage).
        MCHdArt::MechTakenOff(mech.HdFolders);

        // Original behaviour (OB-098): the pilot is removed by its id compared as a byte.
        if (const std::shared_ptr<MCLogWarrior> pilot = mech.NetworkPilot.lock())
        {
            MpWarriorList->RemoveWarrior(static_cast<uint8_t>(pilot->Id));
        }

        if (const MCOptionalRef<MCLogMechList> list = FindMPMechList(playerID, teamTable))
        {
            list->get().RemoveMech(mech);
        }
    }

    // (The original painted the covered slot over a teammate's unit here; the screen draws its slots each frame.)
    return true;
}

auto LostPlayerHandler(int32_t answer) -> void
{
    if (answer == 1)
    {
        DoExit();
        return;
    }

    // Show HoldString (from HandleLostPlayer) with an OK button; it closes itself after five seconds.
    MCMenuDialog& dialog = *GlobalLog()->Message;
    dialog.SetText(HoldString);
    dialog.SetTwoButton(false);
    dialog.Callback = CancelBool;
    dialog.Ok.Exec = nullptr;
    dialog.Ok.SetPictures("bh_okay.tga", "bg_okay.tga");
    dialog.Ok.Disabled = false;
    dialog.Timeout = 5000;
    dialog.TimeoutResult = 1;
    dialog.Activate();
    dialog.KeepCallbacks = true;
}

auto LogisticsChatCallback(MCFidpMessage& message) -> void
{
    GlobalLog()->HandleChatMessage(message.FromID, message.Bytes());
}
