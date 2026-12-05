#pragma once

// Port-only (SPEC-menus.md's stage 8): a mission's briefing text (its mission file's BriefingFile, in the original's
// formatting codes: MCSmuti) read into the parts the remade BRIEFING and the loading screen show apart: the objectives
// numbered, the time limits, the fire support, the orders by paragraph and the tactical warnings. The 1998 briefing drew
// the text whole in its pane; the parts are found by the lines the campaigns' briefings all write ("1-Destroy ...",
// "MISSION TIME LIMIT- 15:00", "FIRE SUPPORT:", "**TACTICAL WARNING**", the rules of dashes between them). The title and
// the operation are MCMissionNames'.

namespace MCBriefingText
{
    /// <summary>What a mission's FIRE SUPPORT lines give: its artillery strikes, sensor probes and camera drones.</summary>
    struct MCFireSupport
    {
        int32_t SmallArtillery = 0;
        int32_t LargeArtillery = 0;
        int32_t SensorProbes = 0;
        int32_t CameraDrones = 0;

        bool operator==(const MCFireSupport&) const = default;
    };

    /// <summary>
    /// An objective: its words, on one line, its own time limit ("6:00"; empty with none), and whether it is secondary
    /// (known from the mission file: <see cref="UseBattle"/>).
    /// </summary>
    struct MCObjective
    {
        std::string Text;
        std::string TimeLimit;
        bool Secondary = false;

        bool operator==(const MCObjective&) const = default;
    };

    /// <summary>A briefing's parts, each in the case the briefing writes it, its formatting codes left out.</summary>
    struct MCRead
    {
        /// <summary>The objectives in their order (their numbers are the map's pins').</summary>
        std::vector<MCObjective> Objectives;
        /// <summary>
        /// The mission's time limit ("15:00"), however the briefing writes it ("MISSION TIME LIMIT- 15:00" under the
        /// objectives, "TIME LIMIT: 25 MINUTES" or "***25 MINUTE TIME LIMIT***" after the fire support); empty with none.
        /// </summary>
        std::string TimeLimit;
        /// <summary>The fire support, when the briefing has its lines (a match's have none).</summary>
        std::optional<MCFireSupport> FireSupport;
        /// <summary>The orders, a paragraph each (a briefing without a ***TITLE***: all its text).</summary>
        std::vector<std::string> Orders;
        /// <summary>The warnings' head as written ("TACTICAL WARNING", "TACTICAL NOTICE"); empty with none.</summary>
        std::string WarningsHead;
        /// <summary>The warnings, one each (their stars left out).</summary>
        std::vector<std::string> Warnings;
    };

    /// <summary>
    /// Port-only (Redux HD's fan campaigns, 4 Dec): what a mission file sets for the battle: the player's objectives (each
    /// its name and timer, secondary or not), the mission's time limit (empty with none), and its fire support.
    /// </summary>
    struct MCBattle
    {
        std::vector<MCObjective> Objectives;
        std::string TimeLimit;
        MCFireSupport FireSupport;
    };

    /// <summary>
    /// A line of a briefing's text as MCSmuti writes it: to its %n (the file's own line ends left out), its formatting
    /// codes left out and its runs of spaces one; whether it's centred (its %c: 1998's briefings centre their heads), and
    /// whether it starts at a tab (a line carried on).
    /// </summary>
    struct MCLine
    {
        std::string Text;
        bool Centred = false;
        bool Tabbed = false;
    };

    /// <summary>
    /// The lines of <paramref name="text"/>, a briefing's text as its file holds it (<see cref="MCLine"/>). Port-only (the
    /// WIP 15 review): the one reading of them, for its parts here and its title and headings (MCMissionNames).
    /// </summary>
    std::vector<MCLine> Lines(std::string_view text);

    /// <summary>The parts of <paramref name="text"/>, a briefing's text as its file holds it.</summary>
    MCRead Read(std::string_view text);

    /// <summary>
    /// Port-only (Redux HD's fan campaigns, 4 Dec, the user's call): <paramref name="read"/> with the battle's
    /// objectives, time limit and fire support in place of its text's, so the remade BRIEFING shows what the battle
    /// tracks. 45 fan missions' briefings listed objectives other than their battles' (one left out, another in its
    /// place), 56 timers went unmentioned and five gave the probes wrong; 1998's all match their missions. The fire
    /// support shows when the text has its lines or the battle gives any.
    /// </summary>
    void UseBattle(MCRead& read, const MCBattle& battle);

    /// <summary><paramref name="seconds"/> as a time limit reads ("15:00", "6:00").</summary>
    std::string Clock(int32_t seconds);

    /// <summary><paramref name="text"/> (a description, in MCSmuti's codes) as plain words, its lines run together.</summary>
    std::string Plain(std::string_view text);

    /// <summary>
    /// The fire support a line each: what is given, in the order the briefing lists it ("4 small artillery", "1 sensor
    /// probe"); "None" alone when it gives nothing.
    /// </summary>
    std::vector<std::string> FireSupportLines(const MCFireSupport& support);
}
