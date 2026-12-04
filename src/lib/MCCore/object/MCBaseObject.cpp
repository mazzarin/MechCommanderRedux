#include "stdafx.h"
#include "object/MCBaseObject.h"
#include "object/MCObjectList.h"

auto MCBaseObject::GetPositionFromHS(uint32_t) -> MCVector3D
{
    MCVector3D position;
    position.X = 0.0f;
    position.Y = 0.0f;
    position.Z = 0.0f;
    return position;
}

auto MCBaseObject::AssignPartId(int32_t newPartId) -> void
{
    const int32_t oldPartId = PartId;
    PartId._Value = newPartId;

    // In whichever lists hold it: a part's look-up of either id may answer differently.
    if (oldPartId != newPartId)
    {
        MCObjectList::NoteListedPart(oldPartId);
        MCObjectList::NoteListedPart(newPartId);
    }

    if (_List.has_value() && oldPartId != newPartId)
    {
        _List->get().RefilePart(*this, oldPartId);
    }
}
