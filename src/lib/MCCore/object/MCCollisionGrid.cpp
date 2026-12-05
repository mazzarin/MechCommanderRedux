#include "stdafx.h"
#include "object/MCCollisionGrid.h"
#include "lib/MCFatal.h"
#include "object/MCGameObject.h"

namespace
{
    /// <summary>Whether two objects never collide: turrets, gates, train cars and explosions among themselves.</summary>
    bool NeverCollide(MCObjectClass class1, MCObjectClass class2)
    {
        if (class1 == MCObjectClass::Turret && class2 == MCObjectClass::Turret)
        {
            return true;
        }

        if (class1 == MCObjectClass::Gate && (class2 == MCObjectClass::Gate || class2 == MCObjectClass::Turret))
        {
            return true;
        }

        if (class1 == MCObjectClass::Turret && class2 == MCObjectClass::Gate)
        {
            return true;
        }

        if (class1 == MCObjectClass::TrainCar && class2 == MCObjectClass::TrainCar)
        {
            return true;
        }

        return class1 == MCObjectClass::Explosion && class2 == MCObjectClass::Explosion;
    }

    /// <summary>
    /// <paramref name="object"/> as filed: with its class, and a turret or gate (whose place and type's extent never
    /// change) with its place and extent.
    /// </summary>
    MCCollisionGrid::MCFiled Filed(MCGameObject& object)
    {
        MCCollisionGrid::MCFiled filed{object.WeakAs<MCGameObject>(), object.ObjectClass};

        if (object.ObjectClass == MCObjectClass::Turret || object.ObjectClass == MCObjectClass::Gate)
        {
            const MCVector3D position = object.GetPosition();
            filed.Fixed = true;
            filed.X = position.X;
            filed.Y = position.Y;
            filed.Radius = object.GetExtentRadius();
        }

        return filed;
    }
}

MCCollisionGrid::MCCollisionGrid(uint32_t cellsAcross, uint32_t cellSize)
    : _CellsAcross(cellsAcross)
    , _CellSize(cellSize)
    , _XOffset(static_cast<float>(((cellsAcross + 1) * cellSize) >> 1))
    , _YOffset(static_cast<float>(((cellsAcross + 1) * cellSize) >> 1))
    , _XCheck(static_cast<float>(cellSize * cellsAcross))
    , _YCheck(static_cast<float>(cellSize * cellsAcross))
    , _Cells(static_cast<size_t>(cellsAcross) * cellsAcross)
{
}

auto MCCollisionGrid::Clear() -> void
{
    for (std::vector<MCFiled>& cell : _Cells)
    {
        cell.clear();
    }

    _Giants.clear();
}

auto MCCollisionGrid::Add(MCGameObject& object) -> void
{
    if (object.CollisionsOn == 0)
    {
        return;
    }

    if (!(object.GetExtentRadius() <= static_cast<float>(_CellSize)))
    {
        _Giants.push_back(Filed(object));
        return;
    }

    // Positions are centred on 0: shift by half the grid, clamp to it, and divide by the cell size.
    float x = object.GetPosition().X + _XOffset;

    if (x < 0.0f)
    {
        x = 0.0f;
    }

    if (_XCheck <= x)
    {
        x = _XCheck - 1.0f;
    }

    x = x / static_cast<float>(_CellSize);
    float y = object.GetPosition().Y + _YOffset;

    if (y < 0.0f)
    {
        y = 0.0f;
    }

    if (_YCheck <= y)
    {
        y = _YCheck - 1.0f;
    }

    const int32_t row = static_cast<int32_t>(std::floor(static_cast<double>(y / static_cast<float>(_CellSize))));
    const int32_t col = static_cast<int32_t>(std::floor(static_cast<double>(x)));
    const auto index = static_cast<uint32_t>(col + static_cast<int32_t>(_CellsAcross) * row);

    if (index >= _Cells.size())
    {
        Fatal(-1, " No More Collision Nodes ");
    }

    _Cells[index].push_back(Filed(object));
}

auto MCCollisionGrid::CheckArea(const MCFiled& object, std::span<const MCFiled> area, size_t count,
                                const std::function<void(MCGameObject&, MCGameObject&)>& detect) -> void
{
    // Port-only (Redux HD): the object's place and extent, for its pairs with fixed objects: read at the first such pair,
    // and again after each pair handed on (its collision may move the object, or remove it).
    bool read = false;
    float x = 0.0f;
    float y = 0.0f;
    float radius = 0.0f;

    for (size_t i = count; i-- > 0;)
    {
        const MCFiled& filed = area[i];

        // Port-only (Redux HD): a pair that never collides is passed by the classes filed, before either object is
        // locked; the Starbase's 370 turrets and 14 gates, all bigger than a cell, made 73,000 such pairs a frame.
        if (NeverCollide(object.Class, filed.Class))
        {
            continue;
        }

        // Port-only (Redux HD): a pair with a turret or gate out of reach is passed on the places filed, before
        // either object is locked: the collision system turns it down by the same test. A turret takes its targets
        // this way: the Starbase's 370 against its 37 units made 14,000 such pairs a frame.
        if (filed.Fixed)
        {
            if (!read)
            {
                const std::shared_ptr<MCGameObject> first = LockObject(object.Object);

                // Port fix (OB-169): gone, it takes part in no more pairs.
                if (first == nullptr)
                {
                    return;
                }

                const MCVector3D position = first->GetPosition();
                x = position.X;
                y = position.Y;
                radius = first->GetExtentRadius();
                read = true;
            }

            if (!InReach(x, y, radius, filed.X, filed.Y, filed.Radius))
            {
                continue;
            }
        }

        // Port fix (OB-169): an object a collision removed earlier in the pass takes part in no more pairs.
        const std::shared_ptr<MCGameObject> first = LockObject(object.Object);
        const std::shared_ptr<MCGameObject> other = LockObject(filed.Object);

        if (first == nullptr || other == nullptr)
        {
            continue;
        }

        detect(*first, *other);
        read = false;
    }
}

auto MCCollisionGrid::CellAlong(float value, float offset, float check) const -> std::optional<uint32_t>
{
    // As Add: shifted by half the grid, clamped to it (in that order, so a far place clamps to the edge's cell).
    float shifted = value + offset;

    if (std::isnan(shifted))
    {
        return std::nullopt;
    }

    if (shifted < 0.0f)
    {
        shifted = 0.0f;
    }

    if (check <= shifted)
    {
        shifted = check - 1.0f;
    }

    const double cell = std::floor(static_cast<double>(shifted) / static_cast<double>(_CellSize));
    return static_cast<uint32_t>(std::clamp(cell, 0.0, static_cast<double>(_CellsAcross - 1)));
}

auto MCCollisionGrid::IndexGiants() const -> void
{
    _FixedAt.clear();
    _Moving.clear();
    bool same = true;
    size_t fixedCount = 0;

    for (size_t i = 0; i < _Giants.size(); i++)
    {
        const MCFiled& giant = _Giants[i];

        if (!giant.Fixed)
        {
            _Moving.push_back(static_cast<uint32_t>(i));
            continue;
        }

        const MCFixedPlace place{giant.X, giant.Y, giant.Radius};
        same = same && fixedCount < _FixedPlaces.size() && _FixedPlaces[fixedCount] == place;
        _FixedAt.push_back(static_cast<uint32_t>(i));
        fixedCount++;
    }

    if (same && fixedCount == _FixedPlaces.size() && _FixedByCell.size() == _Cells.size())
    {
        return;
    }

    _FixedPlaces.clear();
    _FixedByCell.assign(_Cells.size(), {});
    // An object in a cell is at most a cell wide (wider, it's a giant); a world unit more for the rounding of
    // InReach's float distances.
    const float most = static_cast<float>(_CellSize) + 1.0f;

    for (const uint32_t index : _FixedAt)
    {
        const MCFiled& giant = _Giants[index];
        const auto order = static_cast<uint32_t>(_FixedPlaces.size());
        _FixedPlaces.push_back({giant.X, giant.Y, giant.Radius});
        const float reach = giant.Radius + most;
        const std::optional<uint32_t> left = CellAlong(giant.X - reach, _XOffset, _XCheck);
        const std::optional<uint32_t> right = CellAlong(giant.X + reach, _XOffset, _XCheck);
        const std::optional<uint32_t> top = CellAlong(giant.Y - reach, _YOffset, _YCheck);
        const std::optional<uint32_t> bottom = CellAlong(giant.Y + reach, _YOffset, _YCheck);

        // Not a number: no place meets it (InReach is false for every pair with it), so no cell lists it.
        if (!left || !right || !top || !bottom)
        {
            continue;
        }

        for (uint32_t row = *top; row <= *bottom; row++)
        {
            for (uint32_t col = *left; col <= *right; col++)
            {
                _FixedByCell[static_cast<size_t>(row) * _CellsAcross + col].push_back(order);
            }
        }
    }
}

auto MCCollisionGrid::CheckGiant(size_t index, const std::function<void(MCGameObject&, MCGameObject&)>& detect) const
    -> void
{
    if (!_Giants[index].Fixed)
    {
        CheckArea(_Giants[index], _Giants, index, detect);
        return;
    }

    // Two fixed giants never collide (NeverCollide): only those that aren't fixed, newest first, as CheckArea would.
    const MCFiled& object = _Giants[index];

    for (auto moving = std::ranges::lower_bound(_Moving, static_cast<uint32_t>(index)); moving != _Moving.begin();)
    {
        --moving;
        const MCFiled& filed = _Giants[*moving];

        if (NeverCollide(object.Class, filed.Class))
        {
            continue;
        }

        const std::shared_ptr<MCGameObject> first = LockObject(object.Object);
        const std::shared_ptr<MCGameObject> other = LockObject(filed.Object);

        if (first == nullptr || other == nullptr)
        {
            continue;
        }

        detect(*first, *other);
    }
}

auto MCCollisionGrid::CheckGiants(const MCFiled& object,
                                  const std::function<void(MCGameObject&, MCGameObject&)>& detect) const -> void
{
    // The giants that aren't fixed, all of them, and the fixed ones in the object's cell's list, merged newest first:
    // the pairs CheckArea hands on, in its order. A pair with a fixed giant left out is one CheckArea passes by, out of
    // the object's reach.
    size_t moving = _Moving.size();
    std::span<const uint32_t> fixed;
    size_t fixedLeft = 0;
    // The giants still to meet are those below this index.
    size_t below = _Giants.size();
    bool placed = false;
    float x = 0.0f;
    float y = 0.0f;
    float radius = 0.0f;
    // Wider than a cell (the list's reckoning), or of a negative extent (InReach's sum of the two extents can then
    // reach past a cell's), it meets every fixed giant, as CheckArea.
    bool everyFixed = false;

    if (_Moving.empty() && _FixedAt.empty())
    {
        return;
    }

    while (true)
    {
        if (!placed)
        {
            const std::shared_ptr<MCGameObject> first = LockObject(object.Object);

            // Port fix (OB-169): gone, it takes part in no more pairs (CheckArea locks it for each pair).
            if (first == nullptr)
            {
                return;
            }

            const MCVector3D position = first->GetPosition();
            x = position.X;
            y = position.Y;
            radius = first->GetExtentRadius();
            everyFixed = !(radius >= 0.0f && radius <= static_cast<float>(_CellSize));
            const std::optional<uint32_t> col = CellAlong(x, _XOffset, _XCheck);
            const std::optional<uint32_t> row = CellAlong(y, _YOffset, _YCheck);

            if (everyFixed)
            {
                fixed = {};
            }
            else if (col && row)
            {
                fixed = _FixedByCell[static_cast<size_t>(*row) * _CellsAcross + *col];
            }
            else
            {
                // Not a number: out of every fixed giant's reach.
                fixed = {};
            }

            // Those below the next index to meet.
            fixedLeft = static_cast<size_t>(
                std::ranges::partition_point(fixed, [this, below](uint32_t order) { return _FixedAt[order] < below; }) -
                fixed.begin());
            placed = true;
        }

        size_t index = 0;
        const size_t nextMoving = moving > 0 ? _Moving[moving - 1] : 0;
        size_t nextFixed = 0;
        bool hasFixed = false;

        if (everyFixed)
        {
            // Every fixed giant below, newest first.
            const auto at = std::ranges::lower_bound(_FixedAt, static_cast<uint32_t>(below));
            hasFixed = at != _FixedAt.begin();
            nextFixed = hasFixed ? *(at - 1) : 0;
        }
        else
        {
            hasFixed = fixedLeft > 0;
            nextFixed = hasFixed ? _FixedAt[fixed[fixedLeft - 1]] : 0;
        }

        if (moving == 0 && !hasFixed)
        {
            return;
        }

        if (moving > 0 && (!hasFixed || nextMoving > nextFixed))
        {
            index = nextMoving;
            moving--;
        }
        else
        {
            index = nextFixed;

            if (!everyFixed)
            {
                fixedLeft--;
            }
        }

        below = index;
        const MCFiled& filed = _Giants[index];

        if (NeverCollide(object.Class, filed.Class))
        {
            continue;
        }

        if (filed.Fixed && !InReach(x, y, radius, filed.X, filed.Y, filed.Radius))
        {
            continue;
        }

        const std::shared_ptr<MCGameObject> first = LockObject(object.Object);
        const std::shared_ptr<MCGameObject> other = LockObject(filed.Object);

        if (first == nullptr || other == nullptr)
        {
            continue;
        }

        detect(*first, *other);
        // Its collision may have moved the object, or removed it: its place, and its cell's list, read again.
        placed = false;
    }
}

auto MCCollisionGrid::CheckPairs(const std::function<void(MCGameObject&, MCGameObject&)>& detect) const -> void
{
    IndexGiants();

    for (size_t i = _Giants.size(); i-- > 0;)
    {
        CheckGiant(i, detect);
    }

    const auto width = static_cast<int32_t>(_CellsAcross);
    const int32_t height = width;

    for (int32_t row = 0; row < height; row++)
    {
        for (int32_t col = 0; col < width; col++)
        {
            const int32_t index = width * row + col;
            const std::vector<MCFiled>& cell = _Cells[index];

            for (size_t i = cell.size(); i-- > 0;)
            {
                const MCFiled& object = cell[i];
                CheckGiants(object, detect);
                CheckArea(object, cell, i, detect);

                // Original behaviour (OB-147): the cells to the right, below and below-right; never the cell below
                // to the left, so two objects in cells touching only at that corner are never checked.
                if (col < width - 1)
                {
                    CheckArea(object, _Cells[index + 1], _Cells[index + 1].size(), detect);

                    if (row < height - 1)
                    {
                        CheckArea(object, _Cells[index + width + 1], _Cells[index + width + 1].size(), detect);
                    }
                }

                if (row < height - 1)
                {
                    CheckArea(object, _Cells[index + width], _Cells[index + width].size(), detect);
                }
            }
        }
    }
}
