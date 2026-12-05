#pragma once

#include <string>

/// <summary>
/// Port-only (Redux HD; the workspace's SPEC-editor.md, "The new-style briefing map and minimap"): draws the map's own
/// Redux HD briefing map and minimap at a save, from the files the save has just written beside
/// <paramref name="base"/> (the map's path without its extension: its .dat, .elv, .obj and 1998 pictures), and writes
/// them beside the 1998 pictures (<c>NAME.log.hd</c>, <c>NAME.tga.hd</c>), drawn by the game's own code
/// (terrain/MCMapPictures.h, MapOfFiles and DrawOwnPictures).
/// </summary>
/// <param name="objectFile">The game's object types (object2.pak), as the object library reads them.</param>
/// <param name="tilesFile">The editor's tile table (Teditor\Tiles.csv).</param>
/// <param name="gTiles">The map uses the GTiles terrain set, whose missions take the palettex palette.</param>
/// <returns>
/// Nothing when both pictures were written; otherwise what went wrong, in a sentence, with any pictures of an earlier
/// save removed (the game then shows the 1998 pictures, never stale ones).
/// </returns>
std::string writeOwnPictures(const char* base, const char* objectFile, const char* tilesFile, bool gTiles);
