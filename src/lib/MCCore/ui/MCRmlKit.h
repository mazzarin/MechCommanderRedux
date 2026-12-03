#pragma once

#include <RmlUi/Core/ObserverPtr.h>

#include "lib/MCOptionalRef.h"

namespace Rml
{
    class Context;
    class Element;
    class ElementDocument;
    class Event;
}

/// <summary>
/// Port-only (SPEC-menus.md, "The look" and "Without a mouse"): the controls' behaviour, for every remade screen, over
/// the look's one style sheet (<c>ui/look.rcss</c>, which says each control's markup). Attached to a document, it
/// listens to its controls: buttons, list rows, tabs, switches, steppers, sliders (RmlUi's range input), text boxes,
/// windows, scrolled lists and texts, the hint line, each with 1998's interface sound. It draws the keys' focus as one ring over
/// the edge of what has it, so nothing moves, shown after a key and gone when the mouse moves.
/// </summary>
/// <remarks>
/// A control tells the screen what changed by RmlUi's <c>change</c> event on it, its parameter <c>value</c> the new
/// choice (a tab's, a switch's, a stepper's index) or level (a slider's, RmlUi's own).
/// </remarks>
class MCRmlKit
{
public:
    /// <summary>
    /// 1998's interface sounds (MCSoundSystem::PlayInterfaceSample), as the look's Sound names them. The button press
    /// is also a switch's or a stepper's change, either way, as 1998's toggles, spinners and option lists played it
    /// (MCSessionScreen's tech base buttons and spinners, MCLogOptionList's change).
    /// </summary>
    static constexpr uint32_t PressSound = 0x0f;
    static constexpr uint32_t TabSound = 0x36;
    /// <summary>A click on something off (a disabled button).</summary>
    static constexpr uint32_t OffClickSound = 0x33;
    /// <summary>A refusal (<see cref="Refuse"/>).</summary>
    static constexpr uint32_t RefuseSound = 0x46;
    /// <summary>
    /// A key's hint's turn to go when its hint line is too short for all it says (round 16), 1 first (ENTER, then SPACE:
    /// MCRmlScreen::ShowKeys); the mouse's hints go after every such key's, the rest stay (<see cref="Fit"/>).
    /// </summary>
    static constexpr const char* DropAttribute = "data-drop";

    /// <summary>What plays a sound (the game's: MCSoundSystem; a test's records them).</summary>
    using MCSound = std::function<void(uint32_t sample)>;

    explicit MCRmlKit(MCSound sound);
    ~MCRmlKit();
    MCRmlKit(const MCRmlKit&) = delete;
    MCRmlKit& operator=(const MCRmlKit&) = delete;

    /// <summary>Listens to <paramref name="document"/>'s controls, and sets its steppers' words and its ring.</summary>
    void Attach(Rml::ElementDocument& document);
    /// <summary>Lets go of <paramref name="document"/> (before it closes).</summary>
    void Detach(Rml::ElementDocument& document);

    /// <summary>Q and E: <paramref name="document"/>'s tabs moved by <paramref name="step"/>; whether it has any.</summary>
    bool StepTab(Rml::ElementDocument& document, int step);
    /// <summary>
    /// Z and C: <paramref name="document"/>'s list switch (a switch marked <c>subtabs</c>: PURCHASING's kinds, the 'MECH
    /// BAY's INVENTORY) moved by <paramref name="step"/>, round from its last choice to its first as Q and E's tabs;
    /// whether one shows.
    /// </summary>
    bool StepSubtab(Rml::ElementDocument& document, int step);

    /// <summary>
    /// The frame: each attached document's focus ring, its lists' fades, its texts' reach by the keys and its hint line
    /// kept up.
    /// </summary>
    void Update(Rml::Context& context);
    /// <summary>
    /// After the context's update: each shown hint line too short for all it says drops hints by their turns, and takes
    /// them back once there's room, its document laid out again then, so nothing drawn overlaps (round 16).
    /// </summary>
    void Fit(Rml::Context& context);

    /// <summary>The mouse moved: the focus's ring goes until the next key (RmlUi's <c>:focus-visible</c>).</summary>
    void MouseMoved(Rml::Context& context);

    /// <summary>The refusal's sound (a drop that doesn't fit, a part that can't go there).</summary>
    void Refuse();

    /// <summary>A switch's, stepper's or tab row's choice (its index; -1 for none or another element).</summary>
    static int Choice(Rml::Element& control);
    /// <summary>Sets <paramref name="control"/>'s choice, as the player would, without its sound.</summary>
    static void SetChoice(Rml::Element& control, int choice);

    /// <summary>Port-only, for the tests: from now on the sounds played are kept (<see cref="Played"/>); off, none.</summary>
    void KeepPlayed(bool keep) { _KeepPlayed = keep; }
    /// <summary>Port-only, for the tests: the sounds played while <see cref="KeepPlayed"/> was on.</summary>
    const std::vector<uint32_t>& Played() const { return _Played; }

    /// <summary>The kit's listener on a document (an Rml::EventListener).</summary>
    class MCListener;

    /// <summary>
    /// Port-only (hotfix 0.8.1): a chat's lines (look.rcss's .chat), and where their foot was when last laid out:
    /// none before they were first seen.
    /// </summary>
    struct MCChat
    {
        Rml::ObserverPtr<Rml::Element> Lines;
        std::optional<float> Foot;
    };

private:
    friend class MCListener;

    void Play(uint32_t sample);
    /// <summary>A click or a press in an attached document, on its way down; a keydown, on its way up.</summary>
    void OnClick(Rml::Event& event);
    void OnKeyDown(Rml::Event& event);
    /// <summary>
    /// Port-only (hotfix 0.8.1): a keydown in a chat (look.rcss's .chat), on its way down, before its line box's own:
    /// Page Up and Page Down scroll its lines a page; Up from the box goes into the lines, Up and Down a line at a time,
    /// Down from the newest back to the box.
    /// </summary>
    void OnChatKey(Rml::Event& event);
    void OnMouseDown(Rml::Event& event);
    /// <summary>The wheel over a list of whole lines: a line a notch, RmlUi's own scroll skipped.</summary>
    void OnWheel(Rml::Event& event);
    /// <summary>Moves a switch's or stepper's choice by <paramref name="step"/>, with its sound; whether it moved.</summary>
    bool Step(Rml::Element& control, int step);
    /// <summary>
    /// Moves the slider in <paramref name="steps"/> (a slider between arrows) <paramref name="step"/> of its steps, with
    /// a stepper's sound and RmlUi's change event; whether it moved (not past an end, nor while held).
    /// </summary>
    bool StepSlider(Rml::Element& steps, int step);
    /// <summary>Makes <paramref name="choice"/> the choice of <paramref name="control"/>, its look and its change event.</summary>
    void Choose(Rml::Element& control, int choice, bool tell);
    /// <summary>
    /// Port-only (hotfix 0.8.1): <paramref name="element"/>'s text to copy (its data-copy) on the clipboard, the element
    /// marked copied for a moment, with a button's press; whether it had any.
    /// </summary>
    bool Copy(Rml::Element& element);
    /// <summary>
    /// Port-only (hotfix 0.8.1): <paramref name="chat"/> kept at its foot as lines come, unless the player scrolled it
    /// up from there (its foot as last laid out).
    /// </summary>
    void Stick(MCChat& chat);

    MCSound _Sound;
    /// <summary>Port-only, for the tests (<see cref="KeepPlayed"/>): off in the game, so the list doesn't grow.</summary>
    bool _KeepPlayed = false;
    std::vector<uint32_t> _Played;
    std::unique_ptr<MCListener> _Listener;
    /// <summary>Port-only (hotfix 0.8.1): the listener to a chat's keys on their way down (<see cref="OnChatKey"/>).</summary>
    std::unique_ptr<MCListener> _ChatKeys;
    /// <summary>The wheel's turn over a list of whole lines not yet a line (a trackpad's small turns), down positive.</summary>
    float _WheelTurn = 0.0f;

    /// <summary>Port-only (hotfix 0.8.1): an element marked copied (<see cref="Copy"/>), until when (RmlUi's clock).</summary>
    struct MCCopied
    {
        Rml::ObserverPtr<Rml::Element> Element;
        double Until = 0.0;
    };

    std::vector<MCCopied> _Copied;
    /// <summary>
    /// A document attached, and the elements of it the frame keeps up, found once when it's attached (they're its own
    /// markup's: none is a list's row nor made by a screen's code), all watched: one RmlUi frees is passed over.
    /// </summary>
    struct MCAttached
    {
        Rml::ObserverPtr<Rml::Element> Document;
        /// <summary>The ring over what has the keys' focus (the kit's own last child of it).</summary>
        Rml::ObserverPtr<Rml::Element> Ring;
        /// <summary>Its scrolled lists' fades, its lists' boxes (their heads and texts to read) and its hint lines.</summary>
        std::vector<Rml::ObserverPtr<Rml::Element>> Fades;
        std::vector<Rml::ObserverPtr<Rml::Element>> Boxes;
        std::vector<Rml::ObserverPtr<Rml::Element>> Hints;
        /// <summary>Its hint lines, each the mouse's hints, any buttons and the keys' (<see cref="Fit"/>).</summary>
        std::vector<Rml::ObserverPtr<Rml::Element>> Lines;
        /// <summary>Port-only (hotfix 0.8.1): its chats' lines, each kept on its newest line (<see cref="Stick"/>).</summary>
        std::vector<MCChat> Chats;
    };

    /// <summary>
    /// The documents attached (RmlUi's, each detached before it closes): one RmlUi frees without a detach is passed over
    /// and dropped.
    /// </summary>
    std::vector<MCAttached> _Documents;
};
