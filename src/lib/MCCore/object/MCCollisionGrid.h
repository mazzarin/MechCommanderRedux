#pragma once

class MCGameObject;
enum class MCObjectClass : int32_t;

/// <summary>
/// The square grid of cells the colliding objects are sorted into each frame: each object is checked against those
/// of its own cell, the cells to its right and below, and the objects bigger than a cell (the giants).
/// </summary>
/// <remarks>
/// Original source: <c>object\collsn.cpp</c> (<c>CollisionGrid</c>). The original chained each cell's objects newest
/// first through a pool of 1200 nodes; a cell here keeps them in the order they came and is walked backwards, which
/// checks the pairs in the original's order.
/// </remarks>
class MCCollisionGrid
{
public:
    /// <summary>
    /// An object filed in a cell or among the giants, with its class (set when it is made); a turret or gate (fixed:
    /// its place and its type's extent never change) with its place and extent too.
    /// </summary>
    struct MCFiled
    {
        std::weak_ptr<MCGameObject> Object;
        MCObjectClass Class;
        bool Fixed = false;
        float X = 0.0f;
        float Y = 0.0f;
        float Radius = 0.0f;
    };

    /// <summary>A grid <paramref name="cellsAcross"/> cells a side, each <paramref name="cellSize"/> world units, on the
    /// map's centre.</summary>
    MCCollisionGrid(uint32_t cellsAcross, uint32_t cellSize);

    /// <summary>Empties every cell and the giants.</summary>
    void Clear();
    /// <summary>
    /// Adds a colliding object to its position's cell (clamped to the grid), or to the giants when its extent is
    /// bigger than a cell. Objects with collisions off are left out.
    /// </summary>
    void Add(MCGameObject& object);
    /// <summary>
    /// Hands every pair that may touch to <paramref name="detect"/>: the giants among themselves, then cell by cell
    /// each object against the giants, the rest of its cell and the cells right, down-right and down, skipping pairs
    /// that never collide (turrets, gates, train cars and explosions among themselves) and an object's pairs with a
    /// fixed one (a turret or gate) out of <see cref="InReach"/>, which the collision system's test (by distance, for
    /// any pair with a turret or gate) turns down.
    /// </summary>
    void CheckPairs(const std::function<void(MCGameObject&, MCGameObject&)>& detect) const;
    /// <summary>
    /// Whether two objects' extents (<paramref name="radius1"/> and <paramref name="radius2"/>) reach each other on the
    /// ground: the sum of the squares of their centres' distances under the square of the radii's sum, in double as
    /// the original's x87 compare.
    /// </summary>
    static bool InReach(float x1, float y1, float radius1, float x2, float y2, float radius2)
    {
        const float dx = x2 - x1;
        const float dy = y2 - y1;
        const double reach = static_cast<double>(radius2) + radius1;
        return static_cast<double>(dx) * dx + static_cast<double>(dy) * dy < reach * reach;
    }

    /// <summary>The objects of the cell at <paramref name="row"/>, <paramref name="col"/>, in the order they came.</summary>
    std::span<const MCFiled> Cell(uint32_t row, uint32_t col) const { return _Cells[row * _CellsAcross + col]; }

    /// <summary>The objects bigger than a cell, in the order they came.</summary>
    std::span<const MCFiled> Giants() const { return _Giants; }
    /// <summary>A cell's size in world units.</summary>
    uint32_t CellSize() const { return _CellSize; }

private:
    /// <summary>
    /// Checks <paramref name="object"/> against the first <paramref name="count"/> objects of
    /// <paramref name="area"/>, newest first.
    /// </summary>
    static void CheckArea(const MCFiled& object, std::span<const MCFiled> area, size_t count,
                          const std::function<void(MCGameObject&, MCGameObject&)>& detect);
    /// <summary>
    /// Port-only (Redux HD): checks <paramref name="object"/> (filed in a cell) against the giants, newest first, as
    /// <see cref="CheckArea"/> does, but meets only the fixed giants its cell's list holds (<see cref="_FixedByCell"/>):
    /// the others are out of its reach, and CheckArea passes them by. Its place is read again after each pair handed
    /// on (its collision may move it), and its list with it.
    /// </summary>
    void CheckGiants(const MCFiled& object, const std::function<void(MCGameObject&, MCGameObject&)>& detect) const;
    /// <summary>
    /// Port-only (Redux HD): checks the giant at <paramref name="index"/> against the giants before it, newest first,
    /// as <see cref="CheckArea"/> does; a fixed one meets only those that aren't fixed (two never collide).
    /// </summary>
    void CheckGiant(size_t index, const std::function<void(MCGameObject&, MCGameObject&)>& detect) const;
    /// <summary>Port-only (Redux HD): makes this frame's <see cref="_FixedAt"/> and <see cref="_Moving"/> from the
    /// giants, and <see cref="_FixedByCell"/> again when the fixed giants have changed.</summary>
    void IndexGiants() const;
    /// <summary>
    /// Port-only (Redux HD): the column (or row) of the grid a place's <paramref name="value"/> falls in, clamped to the
    /// grid as <see cref="Add"/> clamps an object's; never lower for a higher value. Not a number: none.
    /// </summary>
    std::optional<uint32_t> CellAlong(float value, float offset, float check) const;

    uint32_t _CellsAcross = 0;
    uint32_t _CellSize = 0;
    /// <summary>Half the grid's width in world units (positions are centred on 0).</summary>
    float _XOffset = 0.0f;
    float _YOffset = 0.0f;
    /// <summary>The grid's width in world units.</summary>
    float _XCheck = 0.0f;
    float _YCheck = 0.0f;
    std::vector<std::vector<MCFiled>> _Cells;
    std::vector<MCFiled> _Giants;

    /// <summary>Port-only (Redux HD): a fixed giant's place and extent, which its cells in <see cref="_FixedByCell"/>
    /// were found from.</summary>
    struct MCFixedPlace
    {
        float X = 0.0f;
        float Y = 0.0f;
        float Radius = 0.0f;

        bool operator==(const MCFixedPlace&) const = default;
    };

    /// <summary>
    /// Port-only (Redux HD): the fixed giants (turrets and gates bigger than a cell; the Starbase's 370 turrets and 14
    /// gates) indexed by the cells they reach, so an object meets only those in its reach, not all of them each frame.
    /// A cache: kept from frame to frame while the fixed giants are the same, in the same order, at the same places.
    /// </summary>
    /// <remarks>
    /// <see cref="_FixedByCell"/> lists, for each cell, the fixed giants (by their order among the fixed ones,
    /// ascending) whose extent and a cell's largest object's (<see cref="_CellSize"/>, past which an object is a giant)
    /// can meet anywhere in it, a world unit to spare for rounding: any object in the cell that
    /// <see cref="InReach"/> lets meet a fixed giant finds it there.
    /// </remarks>
    mutable std::vector<MCFixedPlace> _FixedPlaces;
    mutable std::vector<std::vector<uint32_t>> _FixedByCell;
    /// <summary>Port-only (Redux HD): this frame's giants: each fixed one's index by its order among the fixed, and
    /// the indexes of those that aren't, both ascending.</summary>
    mutable std::vector<uint32_t> _FixedAt;
    mutable std::vector<uint32_t> _Moving;
};
