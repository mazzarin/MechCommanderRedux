#include "stdafx.h"
#include "MCTest.h"
#include "object/MCBaseObject.h"
#include "object/MCObjectQueue.h"

#include <random>

namespace
{
    /// <summary>A plain object with part id <paramref name="partId"/>.</summary>
    std::shared_ptr<MCBaseObject> NewObject(int32_t partId)
    {
        auto object = std::make_shared<MCBaseObject>();
        object->SetPartId(partId);
        return object;
    }

    /// <summary>The part ids of a list's objects, in walk order.</summary>
    std::vector<int32_t> PartIds(const MCObjectList& list)
    {
        std::vector<int32_t> ids;

        for (std::shared_ptr<MCBaseObject> object : list)
        {
            ids.push_back(object->PartId);
        }

        return ids;
    }
}

/// <summary>
/// A mission script finds a building by its terrain part id (getterrainobjectpartid) and asks whether it is dead.
/// Buildings sit in their block's RBlk list; movers walking through the block go in its TBlk list. A mover in the
/// TBlk list must not hide the building: otherwise the lookup fails, the building counts as dead, and mission 1's
/// "destroy" objectives succeed on the first frame.
/// </summary>
TEST_CASE("objque: findObjectFromPart finds a building while a mover shares its block")
{
    // Mission 1's Camp Alpha HQ: block 15, cell 183.
    const int32_t buildingPartId = (15 * 400 + 183) * 8 + 0x1000;

    MCObjectQueue queue;
    const std::shared_ptr<MCObjectList> moverList = queue.AddList(std::make_shared<MCObjectList>("TBlk15"));
    const std::shared_ptr<MCObjectList> buildingList = queue.AddList(std::make_shared<MCObjectList>("RBlk15"));
    const std::shared_ptr<MCBaseObject> mover = moverList->Add(NewObject(0x200));
    const std::shared_ptr<MCBaseObject> building = buildingList->Add(NewObject(buildingPartId));

    CHECK(queue.FindObjectFromPart(buildingPartId) == building);

    // With the block's TBlk list empty, it is found the same way.
    CHECK(moverList->Remove(*mover));
    CHECK(moverList->Empty());
    CHECK(queue.FindObjectFromPart(buildingPartId) == building);

    // A part id that is in neither list is not found.
    CHECK(queue.FindObjectFromPart(buildingPartId + 8) == nullptr);
}

TEST_CASE("objque: a queue starts with its DEFAULT list and finds lists by name")
{
    MCObjectQueue queue;
    REQUIRE_EQ(queue.Lists().size(), 1u);
    CHECK_EQ(queue.DefaultList().Name(), std::string(MCObjectQueue::DefaultListName));
    CHECK(queue.FindList("DEFAULT").get() == &queue.DefaultList());
    CHECK(queue.FindList("TBlk3") == nullptr);

    const std::shared_ptr<MCObjectList> block = queue.FindOrAddList("TBlk3");
    CHECK(block->IsTerrainList());
    CHECK(!queue.DefaultList().IsTerrainList());
    CHECK(queue.FindOrAddList("TBlk3") == block);
    CHECK_EQ(queue.Lists().size(), 2u);

    queue.DeleteList(*block);
    CHECK(queue.FindList("TBlk3") == nullptr);
}

/// <summary>
/// An update or a collision deletes objects while their list is walked. MCX.EXE's walk went on from the deleted
/// object's stale next pointer; the port's leaves the deleted object's slot empty, so the walk goes on from it, passes
/// the empty slots and still reaches objects added at the end.
/// </summary>
TEST_CASE("objque: a walk goes on past objects removed under it and reaches ones added at the end")
{
    MCObjectList list("DEFAULT");

    for (int32_t id = 1; id <= 4; id++)
    {
        list.Add(NewObject(id));
    }

    std::vector<int32_t> walked;

    for (std::shared_ptr<MCBaseObject> object : list)
    {
        walked.push_back(object->PartId);

        if (object->PartId == 2)
        {
            // The object being walked removes itself and the one after it, and adds one at the end.
            std::shared_ptr<MCBaseObject> next = list.After(*object);
            CHECK(list.Remove(*object));
            CHECK(list.Remove(*next));
            list.Add(NewObject(5));
        }
    }

    const std::vector<int32_t> expectedWalk = {1, 2, 4, 5};
    const std::vector<int32_t> expectedLeft = {1, 4, 5};
    CHECK(walked == expectedWalk);
    CHECK_EQ(list.Size(), 3u);
    CHECK(PartIds(list) == expectedLeft);

    // Compacting drops the empty slots and keeps the order.
    list.Compact();
    CHECK_EQ(list.Size(), 3u);
    CHECK(PartIds(list) == expectedLeft);
    CHECK_EQ(list.First()->PartId, 1);
}

TEST_CASE("objque: release hands an object over without deleting it")
{
    MCObjectList from("ISMECH");
    MCObjectList to("CLANMEC");
    const std::shared_ptr<MCBaseObject> object = from.Add(NewObject(7));

    std::shared_ptr<MCBaseObject> taken = from.Release(*object);
    REQUIRE(taken == object);
    CHECK(from.Empty());
    CHECK(from.Release(*object) == nullptr);
    CHECK(!from.Remove(*object));

    to.Add(std::move(taken));
    CHECK(to.FindPart(7) == object);
    CHECK(to.After(*object) == nullptr);
    CHECK(to.After() == object);
}

TEST_CASE("objque: the queue removes an object from whichever list holds it")
{
    MCObjectQueue queue;
    const std::shared_ptr<MCObjectList> block = queue.FindOrAddList("RBlk2");
    const std::shared_ptr<MCBaseObject> first = queue.DefaultList().Add(NewObject(1));
    const std::shared_ptr<MCBaseObject> second = block->Add(NewObject(2));

    CHECK(queue.FindIf([](MCBaseObject& object) { return object.PartId == 2; }) == second);
    CHECK(queue.Remove(*second));
    CHECK(!queue.Remove(*second));
    CHECK(block->Empty());
    CHECK(queue.FindIf([](MCBaseObject& object) { return object.PartId == 2; }) == nullptr);
    CHECK(queue.DefaultList().First() == first);
}

/// <summary>
/// Port-only (Redux HD): a part's look-up reads the list's part index, which answers as the walk it replaced: the first
/// object of the part id in the list's order, as objects come, go, are handed between lists and change part id, part
/// ids shared (a vertex's eighth object on shares its seventh's).
/// </summary>
TEST_CASE("objque: a part's look-up finds the first of its id in the list's order as objects come, go and change id")
{
    MCObjectList first("DEFAULT");
    MCObjectList second("RBlk0");
    std::vector<std::shared_ptr<MCBaseObject>> outside;
    std::mt19937 dice(1998);
    constexpr int32_t PartIds = 6;
    constexpr int32_t Steps = 3000;

    // The walk the index replaced.
    const auto walked = [](const MCObjectList& list, int32_t partId) -> std::shared_ptr<MCBaseObject>
    {
        for (std::shared_ptr<MCBaseObject> object : list)
        {
            if (object->PartId == partId)
            {
                return object;
            }
        }

        return nullptr;
    };

    const auto pick = [&dice](const MCObjectList& list) -> std::shared_ptr<MCBaseObject>
    {
        const std::vector<std::shared_ptr<MCBaseObject>> objects(list.begin(), list.end());
        return objects.empty() ? nullptr : objects[dice() % objects.size()];
    };

    int32_t mismatches = 0;

    for (int32_t step = 0; step < Steps; step++)
    {
        const auto partId = static_cast<int32_t>(dice() % PartIds);
        MCObjectList& list = dice() % 2 == 0 ? first : second;
        MCObjectList& to = &list == &first ? second : first;

        switch (dice() % 8)
        {
            case 0:
            case 1:
                list.Add(NewObject(partId));
                break;
            case 2:
            {
                if (const std::shared_ptr<MCBaseObject> object = pick(list))
                {
                    CHECK(list.Remove(*object));
                }
                break;
            }
            case 3:
            {
                if (const std::shared_ptr<MCBaseObject> object = pick(list))
                {
                    outside.push_back(list.Release(*object));
                }
                break;
            }
            case 4:
            {
                if (!outside.empty())
                {
                    // Out of the lists, its part id changes, then it comes back at the end.
                    outside.back()->SetPartId(partId);
                    list.Add(std::move(outside.back()));
                    outside.pop_back();
                }
                break;
            }
            case 5:
            {
                if (const std::shared_ptr<MCBaseObject> object = pick(list))
                {
                    to.Add(list.Release(*object));
                }
                break;
            }
            case 6:
            {
                if (const std::shared_ptr<MCBaseObject> object = pick(list))
                {
                    object->SetPartId(partId);
                }
                break;
            }
            default:
                list.Compact();
                break;
        }

        for (const MCObjectList* checked : {&first, &second})
        {
            for (int32_t id = -1; id <= PartIds; id++)
            {
                mismatches += checked->FindPart(id) == walked(*checked, id) ? 0 : 1;
            }
        }
    }

    CHECK_EQ(mismatches, 0);
    CHECK(first.Size() + second.Size() > 0u);

    // Emptied, a list finds none.
    first.Clear();
    CHECK(first.FindPart(0) == nullptr);
}

TEST_CASE("objque: a part's look-up through the queue answers as its lists' walk as objects and lists come and go")
{
    MCObjectQueue queue;
    std::vector<std::shared_ptr<MCBaseObject>> outside;
    std::mt19937 dice(1998);
    constexpr int32_t BlockParts = 0xc80;
    constexpr int32_t Steps = 3000;
    // Two parts in each of blocks 0 and 1 (eight apart, as terrain objects' are), and one no list holds.
    const std::array<int32_t, 5> partIds{0x1000, 0x1008, 0x1000 + BlockParts, 0x1008 + BlockParts, 0x2000 + BlockParts};
    const std::shared_ptr<MCObjectList> trees = queue.AddList(std::make_shared<MCObjectList>("TBlk0", 0));
    const std::shared_ptr<MCObjectList> rest = queue.AddList(std::make_shared<MCObjectList>("RBlk0", 0));
    std::shared_ptr<MCObjectList> later;

    // The look-up without the queue's recent answers: the block's lists by name, then the first.
    const auto walked = [&queue](int32_t partId) -> std::shared_ptr<MCBaseObject>
    {
        const int32_t block = (partId - 0x1000) / BlockParts;

        for (const std::string& name : {std::format("TBlk{}", block), std::format("RBlk{}", block)})
        {
            if (const std::shared_ptr<MCObjectList> list = queue.FindList(name))
            {
                if (std::shared_ptr<MCBaseObject> object = list->FindPart(partId))
                {
                    return object;
                }
            }
        }

        return queue.DefaultList().FindPart(partId);
    };

    const auto pick = [&dice](const MCObjectList& list) -> std::shared_ptr<MCBaseObject>
    {
        const std::vector<std::shared_ptr<MCBaseObject>> objects(list.begin(), list.end());
        return objects.empty() ? nullptr : objects[dice() % objects.size()];
    };

    int32_t mismatches = 0;
    int32_t found = 0;

    for (int32_t step = 0; step < Steps; step++)
    {
        const int32_t partId = partIds[dice() % (partIds.size() - 1)];
        std::vector<MCObjectList*> lists{&queue.DefaultList(), trees.get(), rest.get()};

        if (later != nullptr)
        {
            lists.push_back(later.get());
        }

        MCObjectList& list = *lists[dice() % lists.size()];
        MCObjectList& to = *lists[dice() % lists.size()];

        switch (dice() % 10)
        {
            case 0:
            case 1:
                list.Add(NewObject(partId));
                break;
            case 2:
            {
                if (const std::shared_ptr<MCBaseObject> object = pick(list))
                {
                    CHECK(list.Remove(*object));
                }
                break;
            }
            case 3:
            {
                if (const std::shared_ptr<MCBaseObject> object = pick(list))
                {
                    outside.push_back(list.Release(*object));
                }
                break;
            }
            case 4:
            {
                if (!outside.empty())
                {
                    // Out of the lists, its part id changes, then it comes back at the end.
                    outside.back()->SetPartId(partId);
                    list.Add(std::move(outside.back()));
                    outside.pop_back();
                }
                break;
            }
            case 5:
            {
                if (const std::shared_ptr<MCBaseObject> object = pick(list))
                {
                    to.Add(list.Release(*object));
                }
                break;
            }
            case 6:
            {
                if (const std::shared_ptr<MCBaseObject> object = pick(list))
                {
                    object->SetPartId(dice() % 4 == 0 ? -1 : partId);
                }
                break;
            }
            case 7:
            {
                // Block 1's RBlk list comes, or goes with its objects.
                if (later == nullptr)
                {
                    later = queue.AddList(std::make_shared<MCObjectList>("RBlk1", 1));
                }
                else if (dice() % 4 == 0)
                {
                    queue.DeleteList(*later);
                    later.reset();
                }
                break;
            }
            default:
                list.Compact();
                break;
        }

        // Each part asked twice: the second answer is the recent one.
        for (int32_t round = 0; round < 2; round++)
        {
            for (const int32_t id : partIds)
            {
                const std::shared_ptr<MCBaseObject> answer = queue.FindObjectFromPart(id);
                mismatches += answer == walked(id) ? 0 : 1;
                found += answer != nullptr ? 1 : 0;
            }
        }
    }

    CHECK_EQ(mismatches, 0);
    CHECK(found > Steps);
}

TEST_CASE("objque: a block's lists by number are its lists by name as lists come and go")
{
    MCObjectQueue queue;
    const auto byName = [&queue](int32_t block)
    { return std::array{queue.FindList(std::format("TBlk{}", block)), queue.FindList(std::format("RBlk{}", block))}; };

    CHECK(queue.FindBlockLists(3) == byName(3));
    const std::shared_ptr<MCObjectList> rest = queue.AddList(std::make_shared<MCObjectList>("RBlk3", 3));
    CHECK(queue.FindBlockLists(3)[1] == rest);
    const std::shared_ptr<MCObjectList> trees = queue.AddList(std::make_shared<MCObjectList>("TBlk3", 3));
    const std::shared_ptr<MCObjectList> later = queue.AddList(std::make_shared<MCObjectList>("TBlk3", 3));
    CHECK(queue.FindBlockLists(3)[0] == trees);
    CHECK(queue.FindBlockLists(3) == byName(3));

    // The name's first list gone, the next of that name answers.
    queue.DeleteList(*trees);
    CHECK(queue.FindBlockLists(3)[0] == later);
    CHECK(queue.FindBlockLists(3) == byName(3));
    CHECK(queue.FindBlockLists(-1) == byName(-1));
    CHECK(queue.FindBlockLists(5000) == byName(5000));
}
