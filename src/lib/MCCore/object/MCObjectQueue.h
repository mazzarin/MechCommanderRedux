#pragma once

#include "object/MCObjectList.h"

/// <summary>
/// A set of object lists: the game's (<see cref="ObjectList"/>), whose first list "DEFAULT" takes the effects and
/// other loose objects, and the scenario's objects waiting for the script.
/// </summary>
/// <remarks>Original source: <c>object\objque.cpp</c>, <c>object\objque.h</c> (a list of <c>ObjectQueueNode</c>s).</remarks>
class MCObjectQueue
{
public:
    /// <summary>The name of the first list.</summary>
    static constexpr std::string_view DefaultListName = "DEFAULT";

    /// <summary>A queue with its first list, "DEFAULT".</summary>
    MCObjectQueue();
    /// <summary>Empties the lists, first to last, and lets them go.</summary>
    ~MCObjectQueue();
    MCObjectQueue(const MCObjectQueue&) = delete;
    MCObjectQueue& operator=(const MCObjectQueue&) = delete;

    /// <summary>Appends <paramref name="list"/>; returns it.</summary>
    std::shared_ptr<MCObjectList> AddList(std::shared_ptr<MCObjectList> list);
    /// <summary>The list named <paramref name="name"/>, or null.</summary>
    std::shared_ptr<MCObjectList> FindList(std::string_view name) const;
    /// <summary>
    /// Port-only (Redux HD): terrain block <paramref name="blockNumber"/>'s lists "TBlk<n>" and "RBlk<n>", as
    /// <see cref="FindList"/> finds them (null for none), without formatting their names: kept from the first ask
    /// until a list is added or deleted.
    /// </summary>
    std::array<std::shared_ptr<MCObjectList>, 2> FindBlockLists(int32_t blockNumber) const;
    /// <summary>The list named <paramref name="name"/>, appended (for no block) when missing.</summary>
    std::shared_ptr<MCObjectList> FindOrAddList(std::string_view name);
    /// <summary>Takes <paramref name="list"/> out of the queue and empties it.</summary>
    void DeleteList(MCObjectList& list);
    /// <summary>The first list, "DEFAULT".</summary>
    MCObjectList& DefaultList() const { return *_Lists.front(); }
    /// <summary>The lists, in order.</summary>
    const std::vector<std::shared_ptr<MCObjectList>>& Lists() const { return _Lists; }
    /// <summary>Takes <paramref name="object"/> out of whichever list holds it and lets it go; false when none
    /// does.</summary>
    bool Remove(MCBaseObject& object);
    /// <summary>Renders every non-empty list.</summary>
    void Render();
    /// <summary>Updates every non-empty list.</summary>
    void Update();
    /// <summary>The object under a mouse event's cursor: the player's mechs first, then every list.</summary>
    std::shared_ptr<MCBaseObject> FindObjectFromEvent(MCObjectEvent& event);
    /// <summary>Sends <paramref name="event"/> to the first object found under its cursor.</summary>
    std::shared_ptr<MCBaseObject> HandleEvent(MCObjectEvent& event);
    /// <summary>Sends <paramref name="event"/> to the object with part id <paramref name="partId"/>.</summary>
    std::shared_ptr<MCBaseObject> HandleEvent(uint32_t partId, MCObjectEvent& event);
    /// <summary>
    /// The object nearest <paramref name="position"/> (within its extent and 100000) over every list.
    /// </summary>
    std::shared_ptr<MCBaseObject> FindObject(MCVector3D position);
    /// <summary>The first object whose type's id is <paramref name="typeId"/>.</summary>
    std::shared_ptr<MCBaseObject> FindObjectId(int32_t typeId) const;
    /// <summary>
    /// The object with part id <paramref name="partId"/>: a mover from the part table (below 0x1000), else a terrain
    /// object from its block's TBlk or RBlk list, else from the first list.
    /// </summary>
    std::shared_ptr<MCBaseObject> FindObjectFromPart(int32_t partId);
    /// <summary>
    /// The object after <paramref name="current"/> (the first when null) in an ABL group: 500 the Inner Sphere's
    /// awake mechs, 501 the clan's, 502 the Inner Sphere's asleep, 1..32 / 329..360 / 165..196 by commander.
    /// </summary>
    static std::shared_ptr<MCBaseObject> FindObjectInGroup(std::shared_ptr<MCBaseObject> current, int32_t groupId);
    /// <summary>The first object of any list that <paramref name="match"/> accepts, or null.</summary>
    std::shared_ptr<MCBaseObject> FindIf(const std::function<bool(MCBaseObject&)>& match) const;

    /// <summary>Objects updated this frame (counted by MCObjectList::Update).</summary>
    static int32_t ObjectsInList;

private:
    /// <summary>Hashes a list's name, held or viewed.</summary>
    struct MCNameHash
    {
        using is_transparent = void;
        size_t operator()(std::string_view name) const { return std::hash<std::string_view>{}(name); }
    };

    std::vector<std::shared_ptr<MCObjectList>> _Lists;
    /// <summary>
    /// Port-only (Redux HD): each name's first list in <see cref="_Lists"/>, for <see cref="FindList"/>: a part's
    /// look-up reads its block's two lists, and a map's blocks make hundreds.
    /// </summary>
    std::unordered_map<std::string, std::shared_ptr<MCObjectList>, MCNameHash, std::equal_to<>> _ListsByName;
    /// <summary>
    /// Port-only (Redux HD): <see cref="FindBlockLists"/>'s answers by block number (none: not asked since the lists
    /// last changed), for the blocks under <see cref="BlockListsKept"/>.
    /// </summary>
    mutable std::vector<std::optional<std::array<std::shared_ptr<MCObjectList>, 2>>> _BlockLists;
    /// <summary>The block numbers <see cref="_BlockLists"/> keeps; a higher one's lists are found by name.</summary>
    static constexpr int32_t BlockListsKept = 4096;

    /// <summary>
    /// The slot of the object with part id <paramref name="partId"/> (from MCObjectList::FirstListedPartId) that
    /// <see cref="FindObjectFromPart"/> answers: in its block's TBlk list, its RBlk list, then the first; null for none.
    /// </summary>
    const std::shared_ptr<MCBaseObject>* FindListedPart(int32_t partId) const;

    /// <summary>Port-only (Redux HD): a part id answered from the lists, and the slot found (null for none), when
    /// MCObjectList::ListedPartChanges was <see cref="Changes"/>.</summary>
    struct MCRecentPart
    {
        int32_t PartId = 0;
        uint64_t Changes = 0;
        const std::shared_ptr<MCBaseObject>* Slot = nullptr;
    };

    /// <summary>The bits of a part id's hash that place it in <see cref="_RecentParts"/>.</summary>
    static constexpr uint32_t RecentPartBits = 8;
    /// <summary>The golden ratio's 32-bit multiplier, which spreads part ids (eight apart for terrain objects) over
    /// <see cref="_RecentParts"/>.</summary>
    static constexpr uint32_t RecentPartHash = 0x9e3779b1u;
    /// <summary>
    /// Port-only (Redux HD): <see cref="FindObjectFromPart"/>'s recent answers from the lists, each in the place its
    /// part id's hash picks, given again while no list came or went and MCObjectList::ListedPartChanges stays: a
    /// pilot's brain asks after each of its contacts several times a run, and a turret's look-up read three lists'
    /// indexes.
    /// </summary>
    std::array<MCRecentPart, size_t{1} << RecentPartBits> _RecentParts{};
};
