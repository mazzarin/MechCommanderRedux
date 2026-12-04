#include "stdafx.h"
#include "object/MCObjectList.h"
#include "appear/MCAppearance.h"
#include "appear/MCAppearanceType.h"
#include "camera/MCCamera.h"
#include "engine/MCElementBuffer.h"
#include "gui/MCGuiSystem.h"
#include "main/MCMissionGlobals.h"
#include "object/MCBigGameObject.h"
#include "object/MCObjectEvent.h"
#include "object/MCObjectQueue.h"
#include "object/MCObjectType.h"
#include "object/MCMiscTerrainObject.h"
#include "object/MCMiscTerrainObjectType.h"
#include "terrain/MCTerrain.h"

int UpdateObjects = 1;
int UpdateTerrainObjects = 0;
int RenderObjects = 1;
int RenderTerrainObjects = 1;

namespace
{
    /// <summary>Notes the elements <paramref name="object"/>'s render made from <paramref name="made"/> on when it's
    /// watched (DrawWatch).</summary>
    void NoteDraws(const MCBaseObject& object, size_t made)
    {
        MCDrawWatch& watch = DrawWatch();

        // With no object watched (as in play) the reference is empty, and locking it takes no count.
        if (const std::shared_ptr<const MCBaseObject> watched = watch.Object.lock(); watched.get() == &object)
        {
            watch.First = made;
            watch.End = ElementList().MadeCount();
            watch.RenderTurn = Turn;
        }
    }
}

MCObjectList::MCObjectList(std::string_view name, int32_t blockNumber) : BlockNumber(blockNumber), _Name(name)
{
}

MCObjectList::~MCObjectList()
{
    Clear();
}

auto MCObjectList::Clear() -> void
{
    // First to last, as the original's destroy deleted them; each goes with its slot already empty.
    for (auto slot = _Objects.begin(); slot != _Objects.end(); ++slot)
    {
        if (*slot != nullptr)
        {
            _Count--;
            std::shared_ptr<MCBaseObject> object = std::move(*slot);
            UnfilePart(slot, *object);
            object->MarkRemoved();
        }
    }

    _Objects.clear();
    _Parts.clear();
    _Count = 0;
}

auto MCObjectList::IsTerrainList() const -> bool
{
    return _Name.contains("TBlk") || _Name.contains("RBlk");
}

auto MCObjectList::After(const MCBaseObject& current) const -> std::shared_ptr<MCBaseObject>
{
    auto position = std::ranges::find_if(*this, [&current](const std::shared_ptr<MCBaseObject>& object)
                                         { return object.get() == &current; });

    if (position != end())
    {
        ++position;
    }

    if (position == end())
    {
        return nullptr;
    }

    return *position;
}

auto MCObjectList::Add(std::shared_ptr<MCBaseObject> object) -> std::shared_ptr<MCBaseObject>
{
    if (object == nullptr)
    {
        return nullptr;
    }

    _Count++;
    const auto slot = _Objects.insert(_Objects.cend(), std::move(object));
    FilePart(slot);
    return *slot;
}

auto MCObjectList::Release(const MCBaseObject& object) -> std::shared_ptr<MCBaseObject>
{
    const auto position = std::ranges::find(_Objects, &object, &std::shared_ptr<MCBaseObject>::get);

    if (position == _Objects.end())
    {
        return nullptr;
    }

    // The slot stays, empty, for a walk that is on it.
    _Count--;
    UnfilePart(position, **position);
    return std::move(*position);
}

auto MCObjectList::Remove(MCBaseObject& object) -> bool
{
    // Out of the list before it goes: its destructor may walk the lists.
    std::shared_ptr<MCBaseObject> removed = Release(object);

    if (removed == nullptr)
    {
        return false;
    }

    removed->MarkRemoved();
    return true;
}

auto MCObjectList::Compact() -> void
{
    // Only a list holding an empty slot is walked: a walk of every list every frame went through every object on the
    // map (on the M4 Pro about 1% of the game thread's work).
    if (_Count != _Objects.size())
    {
        std::erase(_Objects, nullptr);
    }
}

auto MCObjectList::Render() -> void
{
    const bool terrain = IsTerrainList();

    if (!((terrain && RenderTerrainObjects != 0) || (!terrain && RenderObjects != 0)))
    {
        return;
    }

    // The original breaks into the debugger (int 3) when "TBlk" is found other than at the start of the name.
    if (!BlockInList(BlockNumber))
    {
        // OB-192 (fixed): a block is drawn when a vertex of it is on the screen, so an object near a block's edge came
        // in with much of it in view already. A block near the view has its objects drawn where they reach into it.
        if (terrain && Terrain() != nullptr && Terrain()->BlockAtEdge(BlockNumber))
        {
            for (std::shared_ptr<MCBaseObject> object : *this)
            {
                const size_t made = ElementList().MadeCount();
                object->RenderAtEdge();
                NoteDraws(*object, made);
            }
        }

        return;
    }

    for (std::shared_ptr<MCBaseObject> object : *this)
    {
        const size_t made = ElementList().MadeCount();
        object->Render();
        NoteDraws(*object, made);
    }
}

auto MCObjectList::Update() -> void
{
    const bool terrain = IsTerrainList();

    if (!((terrain && UpdateTerrainObjects != 0) || (!terrain && UpdateObjects != 0)))
    {
        return;
    }

    if (!BlockInList(BlockNumber))
    {
        return;
    }

    // An update may delete objects of the list or add some at its end; the walk goes on from the object it updated,
    // as the original's did.
    for (auto position = _Objects.begin(); position != _Objects.end(); ++position)
    {
        // Pinned for its update: removed during it, it goes when the walk moves on.
        std::shared_ptr<MCBaseObject> object = *position;

        if (object == nullptr)
        {
            continue;
        }

        MCObjectQueue::ObjectsInList++;

        if (object->Update() == 0 && *position != nullptr && object->GetObjectType() != nullptr)
        {
            _Count--;
            std::shared_ptr<MCBaseObject> dead = std::move(*position);
            UnfilePart(position, *dead);
            dead->MarkRemoved();
        }
    }
}

auto MCObjectList::FindObjectFromEvent(MCObjectEvent& event, int skipDisabled) -> std::shared_ptr<MCBaseObject>
{
    if (!BlockInList(BlockNumber))
    {
        return nullptr;
    }

    for (std::shared_ptr<MCBaseObject> object : *this)
    {
        auto& gameObject = static_cast<MCGameObject&>(*object);
        std::shared_ptr<MCAppearance> appearance = object->GetAppearance();

        if (appearance == nullptr || appearance->Visible == 0)
        {
            // The original also tests objectClass 0x14 against floats at +0x94..+0xa0, but no class ever sets
            // 0x14 (see MCObjectClass), so that branch is dead and left out.
            if (object->ObjectClass != MCObjectClass::MiscTerrainObject)
            {
                continue;
            }

            const std::shared_ptr<MCGuiObject> window = event.Event.TargetObject();
            const std::shared_ptr<MCCamera> cam = window != nullptr ? window->GetCamera() : nullptr;

            if (cam == nullptr)
            {
                continue;
            }

            // Port: on the view's world surface, through the zoom.
            const MCVector2D mouse = MCWindowPoint(*window, event.Event.X, event.Event.Y);
            const float mouseX = mouse.X;
            const float mouseY = mouse.Y;
            auto& misc = static_cast<MCMiscTerrainObject&>(*object);
            int32_t block = misc.BlockNumber;
            int32_t vertex = misc.VertexNumber;

            if (block < 0)
            {
                block = 0;
            }

            if (block >= MCTerrain::TotalBlocks)
            {
                block = MCTerrain::TotalBlocks - 1;
            }

            if (vertex < 0)
            {
                vertex = 0;
            }

            if (vertex >= VerticesPerBlock)
            {
                vertex = VerticesPerBlock - 1;
            }

            const int32_t screenX = Terrain()->ScreenPosX[Terrain()->BlockOffsets[block] + vertex];

            if (screenX == 0x11111111)
            {
                continue;
            }

            // The box sits 70 pixels below the vertex: 50 pixels each way for a bridge, 30 otherwise.
            const float halfSize = misc.Kind == MCMiscTerrainKind::Bridge ? 50.0f : 30.0f;
            const float centerX = static_cast<float>(screenX);
            const float centerY =
                70.0f + static_cast<float>(Terrain()->ScreenPosY[Terrain()->BlockOffsets[block] + vertex]);

            if (centerX - halfSize <= mouseX && mouseX <= halfSize + centerX && centerY - halfSize <= mouseY &&
                mouseY <= halfSize + centerY)
            {
                return object;
            }

            continue;
        }

        if (gameObject.GetWindowsVisible() <= Turn - 3)
        {
            continue;
        }

        const std::shared_ptr<MCGuiObject> window = event.Event.TargetObject();
        const std::shared_ptr<MCCamera> camera = window->GetCamera();
        appearance->RecalcBounds(camera != nullptr ? MCOptionalRef<MCCamera>(*camera) : std::nullopt);
        // Port: on the view's world surface, through the zoom.
        const MCVector2D mouse = MCWindowPoint(*window, event.Event.X, event.Event.Y);
        const float mouseX = mouse.X;
        const float mouseY = mouse.Y;
        const std::shared_ptr<MCAppearanceType> type = appearance->GetAppearanceType();

        if (type != nullptr && (type->BoundsUpperLeftX != 0 || type->BoundsUpperLeftY != 0 ||
                                type->BoundsLowerRightX != 0 || type->BoundsLowerRightY != 0))
        {
            const int32_t left = type->BoundsUpperLeftX;
            const int32_t top = type->BoundsUpperLeftY;
            const int32_t right = type->BoundsLowerRightX;
            const int32_t bottom = type->BoundsLowerRightY;

            if (!(static_cast<float>(left) + appearance->GetScreenPos().X <= mouseX &&
                  mouseX <= static_cast<float>(right) + appearance->GetScreenPos().X &&
                  static_cast<float>(top) + appearance->GetScreenPos().Y <= mouseY &&
                  mouseY <= static_cast<float>(bottom) + appearance->GetScreenPos().Y))
            {
                continue;
            }
        }
        else if (mouseX < appearance->UpperLeft.X || appearance->LowerRight.X < mouseX ||
                 mouseY < appearance->UpperLeft.Y || appearance->LowerRight.Y < mouseY)
        {
            continue;
        }

        if (gameObject.IsDisabled() == 0 && gameObject.IsDestroyed() == 0)
        {
            return object;
        }

        if (skipDisabled == 0)
        {
            return object;
        }
    }

    return nullptr;
}

auto MCObjectList::HandleEvent(MCObjectEvent& event) -> std::shared_ptr<MCBaseObject>
{
    std::shared_ptr<MCBaseObject> object = FindObjectFromEvent(event, 0);

    if (object != nullptr)
    {
        object->HandleEvent(event);
    }

    return object;
}

auto MCObjectList::FindObject(MCVector3D position, float& distance) -> std::shared_ptr<MCBaseObject>
{
    std::shared_ptr<MCBaseObject> result;

    for (std::shared_ptr<MCBaseObject> object : *this)
    {
        if (static_cast<int32_t>(object->ObjectClass) <= 0)
        {
            continue;
        }

        auto& gameObject = static_cast<MCGameObject&>(*object);

        if (gameObject.InTransport() != 0)
        {
            continue;
        }

        const auto objectDistance = static_cast<float>(gameObject.DistanceFrom(position));
        std::shared_ptr<MCObjectType> type = gameObject.GetObjectType();
        const float extent = type != nullptr ? type->ExtentRadius : 0.0f;

        if (objectDistance < extent && objectDistance < distance)
        {
            distance = objectDistance;
            result = object;
        }
    }

    return result;
}

auto MCObjectList::FindPart(int32_t partId) const -> std::shared_ptr<MCBaseObject>
{
    const std::shared_ptr<MCBaseObject>* slot = FindPartSlot(partId);
    return slot != nullptr ? *slot : nullptr;
}

auto MCObjectList::FindPartSlot(int32_t partId) const -> const std::shared_ptr<MCBaseObject>*
{
    // The first slot holding the part id, walked to past the empty slots of removed objects.
    const auto walk = [this, partId]() -> std::optional<Objects::const_iterator>
    {
        for (auto slot = _Objects.cbegin(); slot != _Objects.cend(); ++slot)
        {
            if (*slot != nullptr && (*slot)->PartId == partId)
            {
                return slot;
            }
        }

        return std::nullopt;
    };

    if (!_PartsKept)
    {
        const std::optional<Objects::const_iterator> slot = walk();
        return slot.has_value() ? &**slot : nullptr;
    }

    // Port-only (Redux HD): from the part index; a part id none of the objects has is answered without a walk. The
    // first slot is walked to again only after the one there left or a part id changed.
    const auto entry = _Parts.find(partId);

    if (entry == _Parts.end())
    {
        return nullptr;
    }

    MCPartSlots& slots = entry->second;

    if (!slots.First.has_value() || **slots.First == nullptr || (**slots.First)->PartId != partId)
    {
        slots.First = walk();
    }

    return slots.First.has_value() ? &**slots.First : nullptr;
}

auto MCObjectList::FilePart(Objects::const_iterator slot) -> void
{
    MCBaseObject& object = **slot;

    // An object filed while a list holds it already (never in the original, whose objects were chained through their
    // own next): neither list keeps its index.
    if (object._List.has_value())
    {
        _PartsKept = false;
        object._List->get()._PartsKept = false;
    }

    object._List = *this;
    NoteListedPart(object.PartId);
    MCPartSlots& slots = _Parts[object.PartId];

    // Added at the end: the first of its part id only when it is the only one.
    if (slots.Count++ == 0)
    {
        slots.First = slot;
    }
}

auto MCObjectList::UnfilePart(Objects::const_iterator slot, MCBaseObject& object) -> void
{
    if (object._List.has_value() && &object._List->get() == this)
    {
        object._List.reset();
    }

    NoteListedPart(object.PartId);
    const auto entry = _Parts.find(object.PartId);

    if (entry == _Parts.end())
    {
        return;
    }

    if (--entry->second.Count == 0)
    {
        _Parts.erase(entry);
    }
    else if (entry->second.First == slot)
    {
        entry->second.First.reset();
    }
}

auto MCObjectList::RefilePart(const MCBaseObject& object, int32_t oldPartId) -> void
{
    if (const auto entry = _Parts.find(oldPartId); entry != _Parts.end())
    {
        if (--entry->second.Count == 0)
        {
            _Parts.erase(entry);
        }
        else if (entry->second.First.has_value() && (*entry->second.First)->get() == &object)
        {
            entry->second.First.reset();
        }
    }

    // Its place among the others of its new part id is walked to at the next look-up.
    MCPartSlots& slots = _Parts[object.PartId];
    slots.Count++;
    slots.First.reset();
}

auto DrawWatch() -> MCDrawWatch&
{
    static MCDrawWatch watch;
    return watch;
}

auto BlockInList(int32_t blockNumber) -> int
{
    return blockNumber == -1 || (Terrain() != nullptr && Terrain()->BlockUsed(blockNumber)) ? 1 : 0;
}
