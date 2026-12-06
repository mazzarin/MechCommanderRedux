#include "stdafx.h"
#include "ui/MCRmlKit.h"

#include <RmlUi/Core/ComputedValues.h>
#include <RmlUi/Core/Context.h>
#include <RmlUi/Core/Element.h>
#include <RmlUi/Core/ElementDocument.h>
#include <RmlUi/Core/Event.h>
#include <RmlUi/Core/EventListener.h>
#include <RmlUi/Core/Input.h>
#include <RmlUi/Core/StringUtilities.h>
#include <RmlUi/Core/SystemInterface.h>

#include <cmath>

namespace
{
    // The look's classes for the controls (ui/look.rcss says each one's markup).
    constexpr const char* ButtonClass = "button";
    constexpr const char* MainClass = "main";
    constexpr const char* OffClass = "off";
    constexpr const char* TabsClass = "tabs";
    constexpr const char* TabClass = "tab";
    constexpr const char* NowClass = "now";
    constexpr const char* SwitchClass = "switch";
    /// <summary>A switch Q and E step as tabs (a screen's groups: LOAD GAME's campaigns).</summary>
    constexpr const char* TabsSwitchAttribute = "data-tabs";
    /// <summary>
    /// A list's switch Z and C step, as Q and E the tabs over it (PURCHASING's kinds, the 'MECH BAY's INVENTORY).
    /// </summary>
    constexpr const char* SubtabsClass = "subtabs";
    constexpr const char* OnClass = "on";
    /// <summary>A switch's choice held (the room's TEAM while the player is on no team): it can't be chosen.</summary>
    constexpr const char* HeldClass = "held";
    constexpr const char* StepperClass = "stepper";
    constexpr const char* ArrowClass = "arrow";
    constexpr const char* StepValueClass = "step-value";
    /// <summary>
    /// A slider between a stepper's two arrows (ui/look.rcss), its range input inside: each arrow a step of its level,
    /// as RmlUi's own Left and Right.
    /// </summary>
    constexpr const char* SliderStepsClass = "slider-steps";
    constexpr const char* SliderSelector = "input";
    /// <summary>A range input's bounds, step and level, and what holds it (RmlUi's attributes).</summary>
    constexpr const char* MinAttribute = "min";
    constexpr const char* MaxAttribute = "max";
    constexpr const char* StepAttribute = "step";
    constexpr const char* DisabledAttribute = "disabled";
    constexpr float DefaultStep = 1.0f;
    constexpr const char* RowClass = "list-row";
    constexpr const char* FieldClass = "field";
    /// <summary>The mouse's left button, in RmlUi's events (their button parameter).</summary>
    constexpr int LeftButton = 0;
    constexpr const char* PickedClass = "picked";
    constexpr const char* RingClass = "focus-ring";
    constexpr const char* FadeClass = "fade";
    /// <summary>A list of whole lines (a payload's, round 16): the wheel steps it a line at a time, never a part of one.</summary>
    constexpr const char* LinesClass = "lines";
    /// <summary>A line of a list of whole lines, whose height is the list's step.</summary>
    constexpr const char* LineClass = "pline";
    /// <summary>The wheel's parameter: its turn, down positive.</summary>
    constexpr const char* WheelDeltaY = "wheel_delta_y";
    /// <summary>A list's room (look.rcss: its rows scroll in its scroller), the list's head above it, and the class that leaves
    /// the head the rail's room while the rail shows.</summary>
    constexpr const char* ScrollBoxClass = "scroll-box";
    constexpr const char* ListHeadClass = "list-head";
    constexpr const char* RailRoomClass = "rail-room";
    /// <summary>
    /// A text to read in a list's room (a map's description), and the class it has while longer than its room: the keys
    /// reach it then (look.rcss), and scroll it.
    /// </summary>
    constexpr const char* ReadingClass = "reading";
    constexpr const char* LongClass = "long";
    constexpr const char* HintsClass = "mouse-hints";
    /// <summary>A hint line (look.rcss), and a hint it dropped for room (<see cref="MCRmlKit::Fit"/>).</summary>
    constexpr const char* HintLineClass = "hints";
    constexpr const char* DroppedClass = "dropped";
    /// <summary>
    /// A hint line's keys (MCRmlScreen::ShowKeys), a key's hint, and a part of the line holding others in its own room.
    /// </summary>
    constexpr const char* KeysClass = "keys";
    constexpr const char* HintClass = "hint";
    constexpr const char* HintPartClass = "hint-part";
    /// <summary>The hint a hint line shows now.</summary>
    constexpr const char* ShownHintAttribute = "data-shown-hint";
    constexpr const char* FocusVisible = "focus-visible";
    /// <summary>A stepper's words, apart by this, and the one shown (its index).</summary>
    constexpr const char* ChoicesAttribute = "data-choices";
    constexpr const char* ChoiceAttribute = "data-choice";
    constexpr char ChoicesSeparator = '|';
    /// <summary>What a click on an element does with the mouse's left button, for the hint line.</summary>
    constexpr const char* HintAttribute = "data-hint";
    /// <summary>
    /// Port-only (stage 8): what its right button does (DEPLOY's send), and with 1, 2 or 3 held (the send to that group).
    /// </summary>
    constexpr const char* RightHintAttribute = "data-hint-right";
    constexpr const char* GroupHintAttribute = "data-hint-group";
    constexpr std::string_view GroupKeys =
        "<span class=\"key\">1</span><span class=\"key\">2</span><span class=\"key\">3</span>";
    constexpr std::string_view MouseLeft = "<span class=\"mouse left\"><span class=\"buttons\"></span><span "
                                           "class=\"split\"></span><span class=\"press\"></span></span>";
    constexpr std::string_view MouseRight = "<span class=\"mouse right\"><span class=\"buttons\"></span><span "
                                            "class=\"split\"></span><span class=\"press\"></span></span>";
    /// <summary>The change event's parameter (RmlUi's own for its form controls).</summary>
    constexpr const char* ValueParameter = "value";
    /// <summary>How far a scrolled list may be from its foot and still be at it (RmlUi's layout is floats).</summary>
    constexpr float ScrollSlack = 0.5f;
    /// <summary>The mouse's right button, in RmlUi's events.</summary>
    constexpr int RightButton = 1;
    /// <summary>
    /// Port-only (hotfix 0.8.1): a chat's lines in its box (look.rcss's .chat), kept on the newest line unless the player
    /// has scrolled up; the chat that holds them, and its line box (a text box marked data-line).
    /// </summary>
    constexpr const char* ChatLinesClass = "chat-lines";
    constexpr const char* ChatBoxClass = "chat-box";
    constexpr const char* ChatClass = "chat";
    constexpr const char* LineAttribute = "data-line";
    /// <summary>
    /// Port-only (hotfix 0.8.1): what an element puts on the clipboard (a chat's line), by its right-click, Enter or
    /// Ctrl+C (Command+C on the Mac) while it has the keys' focus; and the class it shows for a moment after.
    /// </summary>
    constexpr const char* CopyAttribute = "data-copy";
    constexpr const char* CopiedClass = "copied";
    /// <summary>How long a copied line shows it was copied, in seconds.</summary>
    constexpr double CopiedSeconds = 1.0;
    /// <summary>The modifiers of a key event, as RmlUi's parameters name them.</summary>
    constexpr const char* CtrlParameter = "ctrl_key";
    constexpr const char* MetaParameter = "meta_key";
    constexpr const char* AltParameter = "alt_key";
    /// <summary>A hint line's overflow, in pixels, below which it fits: a layout's rounding.</summary>
    constexpr float FitSlack = 0.5f;

    /// <summary>The nearest of <paramref name="element"/> and its ancestors with class <paramref name="name"/>.</summary>
    Rml::Element* Up(Rml::Element* element, const char* name)
    {
        for (; element != nullptr; element = element->GetParentNode())
        {
            if (element->IsClassSet(name))
            {
                return element;
            }
        }

        return nullptr;
    }

    /// <summary>The index of <paramref name="child"/> among its parent's children; -1 with none.</summary>
    int IndexOf(Rml::Element& child)
    {
        Rml::Element* parent = child.GetParentNode();

        for (int i = 0; parent != nullptr && i < parent->GetNumChildren(); ++i)
        {
            if (parent->GetChild(i) == &child)
            {
                return i;
            }
        }

        return -1;
    }

    /// <summary>The way <paramref name="arrow"/> steps the control it is one of two arrows of: back the first, on the last.</summary>
    int ArrowStep(Rml::Element& control, Rml::Element& arrow)
    {
        Rml::ElementList arrows;
        control.GetElementsByClassName(arrows, ArrowClass);
        return !arrows.empty() && arrows.front() == &arrow ? -1 : 1;
    }

    /// <summary>A stepper's words.</summary>
    std::vector<std::string> ChoicesOf(Rml::Element& stepper)
    {
        Rml::StringList words;
        Rml::StringUtilities::ExpandString(words, stepper.GetAttribute<Rml::String>(ChoicesAttribute, ""),
                                           ChoicesSeparator);
        return {words.begin(), words.end()};
    }

    /// <summary>How many choices <paramref name="control"/> has.</summary>
    int ChoiceCount(Rml::Element& control)
    {
        return control.IsClassSet(StepperClass) ? static_cast<int>(ChoicesOf(control).size())
                                                : control.GetNumChildren();
    }

    /// <summary>The class a tab row's or a switch's chosen child has.</summary>
    const char* ChosenClass(Rml::Element& control)
    {
        return control.IsClassSet(TabsClass) ? NowClass : OnClass;
    }

    /// <summary>The ring <paramref name="document"/> has (the kit's last child of it).</summary>
    Rml::Element* RingOf(Rml::ElementDocument& document)
    {
        return document.QuerySelector(std::string(".") + RingClass);
    }

    /// <summary><paramref name="document"/>'s elements of class <paramref name="name"/>, each watched.</summary>
    std::vector<Rml::ObserverPtr<Rml::Element>> Watched(Rml::ElementDocument& document, const char* name)
    {
        Rml::ElementList found;
        document.GetElementsByClassName(found, name);
        std::vector<Rml::ObserverPtr<Rml::Element>> watched;
        watched.reserve(found.size());
        std::ranges::transform(found, std::back_inserter(watched),
                               [](Rml::Element* element) { return element->GetObserverPtr(); });
        return watched;
    }

    /// <summary>Port-only (hotfix 0.8.1): <paramref name="document"/>'s chats' lines, each watched, its foot not yet seen.</summary>
    std::vector<MCRmlKit::MCChat> ChatsOf(Rml::ElementDocument& document)
    {
        Rml::ElementList found;
        document.QuerySelectorAll(found, std::format(".{} > .{}", ChatBoxClass, ChatLinesClass));
        std::vector<MCRmlKit::MCChat> chats;
        std::ranges::transform(found, std::back_inserter(chats),
                               [](Rml::Element* lines) { return MCRmlKit::MCChat{.Lines = lines->GetObserverPtr()}; });
        return chats;
    }

    /// <summary>Port-only (hotfix 0.8.1): the chat <paramref name="element"/> is in (look.rcss's .chat), its lines; none outside one.</summary>
    Rml::Element* ChatLinesAround(Rml::Element& element)
    {
        Rml::Element* chat = Up(&element, ChatClass);
        return chat != nullptr ? chat->QuerySelector(std::format(".{} > .{}", ChatBoxClass, ChatLinesClass)) : nullptr;
    }

    /// <summary>The line shown after (<paramref name="later"/>) or before <paramref name="line"/> in its chat; none at an end.</summary>
    Rml::Element* LineBeside(Rml::Element& line, bool later)
    {
        Rml::Element* next = later ? line.GetNextSibling() : line.GetPreviousSibling();

        while (next != nullptr && !next->IsVisible())
        {
            next = later ? next->GetNextSibling() : next->GetPreviousSibling();
        }

        return next;
    }

    /// <summary>The newest of <paramref name="lines"/>' lines shown whole in its room (its last one when none is).</summary>
    Rml::Element* NewestLineShown(Rml::Element& lines)
    {
        const float foot = lines.GetAbsoluteTop() + lines.GetClientTop() + lines.GetClientHeight();
        Rml::Element* newest = nullptr;

        for (int child = lines.GetNumChildren() - 1; child >= 0; --child)
        {
            Rml::Element* line = lines.GetChild(child);

            if (!line->IsVisible())
            {
                continue;
            }

            newest = newest != nullptr ? newest : line;

            if (line->GetAbsoluteTop() + line->GetBox().GetSize(Rml::BoxArea::Border).y <= foot + ScrollSlack)
            {
                return line;
            }
        }

        return newest;
    }

    /// <summary>Sets a length property in window pixels, only when it changes (a change lays the document out again).</summary>
    // Each set only when it changes: a property set dirties the element's layout, and its draws are made again.
    void SetPixels(Rml::Element& element, Rml::PropertyId id, float value)
    {
        const Rml::Property* now = element.GetLocalProperty(id);

        if (now == nullptr || now->unit != Rml::Unit::PX || now->Get<float>() != value)
        {
            element.SetProperty(id, Rml::Property(value, Rml::Unit::PX));
        }
    }

    /// <summary>Whether <paramref name="list"/> holds more than its room shows.</summary>
    bool Longer(Rml::Element& list)
    {
        return list.GetScrollHeight() > list.GetClientHeight() + ScrollSlack;
    }

    /// <summary>The nearest of <paramref name="element"/> and its ancestors that copies (<see cref="CopyAttribute"/>).</summary>
    Rml::Element* Copying(Rml::Element* element)
    {
        for (; element != nullptr; element = element->GetParentNode())
        {
            if (element->HasAttribute(CopyAttribute))
            {
                return element;
            }
        }

        return nullptr;
    }

    /// <summary>The foot a scrolled list can go to (its scroll top there).</summary>
    float FootOf(Rml::Element& list)
    {
        return std::max(list.GetScrollHeight() - list.GetClientHeight(), 0.0f);
    }

    /// <summary>A hint line's hints dropped for room, as the line would have them.</summary>
    using MCDropped = std::vector<const Rml::Element*>;

    /// <summary>
    /// The width the parts of <paramref name="box"/> (a hint line, or a part of one holding others) need side by side,
    /// those in <paramref name="dropped"/> left out (<see cref="Needs"/>).
    /// </summary>
    float Holds(Rml::Element& box, const MCDropped& dropped);

    /// <summary>
    /// The width <paramref name="part"/> of a hint line needs shown, whether it is or not (one dropped is still laid out,
    /// unseen and out of the line's flow: look.rcss): a part holding others (.hint-part) its own width or all they need,
    /// whichever is more; the keys all their hints shown need (their left margin may be free room); the mouse's hints
    /// their border box or all their hints need side by side, whichever is more (a part narrower than they are wraps
    /// them in a box no wider than itself; their right margin is free room); any other part or hint its margin box.
    /// </summary>
    float Needs(Rml::Element& part, const MCDropped& dropped)
    {
        const Rml::Box& box = part.GetBox();

        if (part.IsClassSet(HintPartClass))
        {
            return std::max(box.GetSize(Rml::BoxArea::Margin).x, Holds(part, dropped));
        }

        if (part.IsClassSet(KeysClass))
        {
            return Holds(part, dropped);
        }

        if (part.IsClassSet(HintsClass))
        {
            return std::max(box.GetSize(Rml::BoxArea::Border).x, Holds(part, dropped));
        }

        return box.GetSize(Rml::BoxArea::Margin).x;
    }

    float Holds(Rml::Element& box, const MCDropped& dropped)
    {
        float needs = 0.0f;

        for (int i = 0; i < box.GetNumChildren(); ++i)
        {
            Rml::Element* part = box.GetChild(i);

            if (part->GetComputedValues().display() != Rml::Style::Display::None &&
                std::ranges::find(dropped, part) == dropped.end())
            {
                needs += Needs(*part, dropped);
            }
        }

        return needs;
    }

    /// <summary>How much more room <paramref name="line"/> and its parts holding others need, together, than they have.</summary>
    float Overflow(Rml::Element& line, const MCDropped& dropped)
    {
        const auto over = [&](Rml::Element& box)
        { return std::max(Holds(box, dropped) - box.GetBox().GetSize(Rml::BoxArea::Content).x, 0.0f); };
        float overflow = over(line);
        Rml::ElementList parts;
        line.GetElementsByClassName(parts, HintPartClass);

        for (Rml::Element* part : parts)
        {
            if (part->IsVisible())
            {
                overflow += over(*part);
            }
        }

        return overflow;
    }

    /// <summary>
    /// The hints <paramref name="line"/> drops when it's too short, in their turns: its keys' with a turn by it (in a
    /// part of it or not), then the mouse's.
    /// </summary>
    std::vector<Rml::Element*> DropTurns(Rml::Element& line)
    {
        Rml::ElementList hints;
        line.GetElementsByClassName(hints, HintClass);
        std::vector<std::pair<int, Rml::Element*>> keys;

        for (Rml::Element* hint : hints)
        {
            if (const int turn = hint->GetAttribute<int>(MCRmlKit::DropAttribute, 0); turn > 0)
            {
                keys.emplace_back(turn, hint);
            }
        }

        std::ranges::stable_sort(keys, {}, &std::pair<int, Rml::Element*>::first);
        std::vector<Rml::Element*> turns;

        for (const auto& [turn, hint] : keys)
        {
            turns.push_back(hint);
        }

        Rml::ElementList mouse;
        line.GetElementsByClassName(mouse, HintsClass);
        turns.insert(turns.end(), mouse.begin(), mouse.end());
        return turns;
    }

    /// <summary>
    /// Drops hints from <paramref name="line"/> in their turns while it's too short for what it shows, each only if it
    /// gives room (ENTER doesn't, beside buttons holding their place), or takes them back, the last dropped first, while
    /// there's room for them; whether it changed.
    /// </summary>
    bool FitLine(Rml::Element& line)
    {
        const std::vector<Rml::Element*> turns = DropTurns(line);
        MCDropped dropped;

        for (const Rml::Element* hint : turns)
        {
            if (hint->IsClassSet(DroppedClass))
            {
                dropped.push_back(hint);
            }
        }

        const MCDropped before = dropped;

        if (float overflow = Overflow(line, dropped); overflow > FitSlack)
        {
            for (const Rml::Element* hint : turns)
            {
                if (overflow <= FitSlack)
                {
                    break;
                }

                if (std::ranges::find(dropped, hint) != dropped.end())
                {
                    continue;
                }

                MCDropped tried = dropped;
                tried.push_back(hint);

                if (const float less = Overflow(line, tried); less < overflow - FitSlack)
                {
                    dropped = std::move(tried);
                    overflow = less;
                }
            }
        }
        else
        {
            for (auto back = turns.rbegin(); back != turns.rend(); ++back)
            {
                const auto at = std::ranges::find(dropped, *back);

                if (at == dropped.end())
                {
                    continue;
                }

                MCDropped tried = dropped;
                tried.erase(tried.begin() + (at - dropped.begin()));

                if (Overflow(line, tried) > FitSlack)
                {
                    break;
                }

                dropped = std::move(tried);
            }
        }

        if (dropped == before)
        {
            return false;
        }

        for (Rml::Element* hint : turns)
        {
            hint->SetClass(DroppedClass, std::ranges::find(dropped, hint) != dropped.end());
        }

        return true;
    }

    /// <summary>
    /// Scrolls <paramref name="box"/> <paramref name="step"/> pixels, held at its ends; whether it moved more than the
    /// slack.
    /// </summary>
    bool ScrollBy(Rml::Element& box, float step)
    {
        const float now = box.GetScrollTop();
        const float next = std::clamp(now + step, 0.0f, std::max(box.GetScrollHeight() - box.GetClientHeight(), 0.0f));

        if (std::abs(next - now) <= ScrollSlack)
        {
            return false;
        }

        box.SetScrollTop(next);
        return true;
    }

    /// <summary>
    /// <paramref name="key"/> on a text to read with the keys' focus: Up and Down scroll it a line, Page Up and Page Down
    /// a page. Whether it took the key: an arrow at its end leaves it to the focus's move that way.
    /// </summary>
    bool ScrollText(Rml::Element& text, Rml::Input::KeyIdentifier key)
    {
        const float line = text.GetComputedValues().line_height().value;
        const float page = std::max(text.GetClientHeight() - line, line);
        float step = 0.0f;

        switch (key)
        {
            case Rml::Input::KI_UP:
                step = -line;
                break;
            case Rml::Input::KI_DOWN:
                step = line;
                break;
            case Rml::Input::KI_PRIOR:
                step = -page;
                break;
            case Rml::Input::KI_NEXT:
                step = page;
                break;
            default:
                return false;
        }

        return ScrollBy(text, step) || key == Rml::Input::KI_PRIOR || key == Rml::Input::KI_NEXT;
    }

    /// <summary>
    /// What the arrow Left (<paramref name="right"/> false) or Right takes the keys' focus to from
    /// <paramref name="from"/>, across the edge of a list RmlUi's own moves don't cross (they search a list's rows only
    /// inside the list): from a list's row a text to read beside the list that the keys reach (its .long), from such a
    /// text the picked row of a list beside it; the nearest that way, none when there's none.
    /// </summary>
    Rml::Element* Beside(Rml::Element& from, bool right)
    {
        Rml::ElementDocument* document = from.GetOwnerDocument();

        if (document == nullptr)
        {
            return nullptr;
        }

        Rml::ElementList candidates;
        document->QuerySelectorAll(candidates, from.IsClassSet(RowClass)
                                                   ? std::format(".scroller.{}.{}", ReadingClass, LongClass)
                                                   : std::format(".{}.{}", RowClass, PickedClass));
        const float left = from.GetAbsoluteLeft();
        const float width = from.GetBox().GetSize(Rml::BoxArea::Border).x;
        Rml::Element* nearest = nullptr;
        float nearestGap = 0.0f;

        for (Rml::Element* candidate : candidates)
        {
            if (!candidate->IsVisible(true))
            {
                continue;
            }

            const float candidateLeft = candidate->GetAbsoluteLeft();
            const float candidateWidth = candidate->GetBox().GetSize(Rml::BoxArea::Border).x;
            const float gap = right ? candidateLeft - (left + width) : left - (candidateLeft + candidateWidth);

            if (gap >= -ScrollSlack && (nearest == nullptr || gap < nearestGap))
            {
                nearest = candidate;
                nearestGap = gap;
            }
        }

        return nearest;
    }

    void SetShown(Rml::Element& element, bool shown)
    {
        const Rml::Style::Display display = shown ? Rml::Style::Display::Block : Rml::Style::Display::None;
        const Rml::Property* now = element.GetLocalProperty(Rml::PropertyId::Display);

        if (now == nullptr || now->unit != Rml::Unit::KEYWORD ||
            static_cast<Rml::Style::Display>(now->Get<int>()) != display)
        {
            element.SetProperty(Rml::PropertyId::Display, Rml::Property(display));
        }
    }
}

class MCRmlKit::MCListener final : public Rml::EventListener
{
public:
    /// <param name="chatKeys">
    /// Port-only (hotfix 0.8.1): the listener to the keys on their way down, a chat's alone (OnChatKey): its own, so a
    /// key at the document itself (its target and both ways' listeners) goes to each handler once.
    /// </param>
    MCListener(MCRmlKit& kit, bool chatKeys) : _Kit(kit), _ChatKeys(chatKeys) {}

    void ProcessEvent(Rml::Event& event) override
    {
        if (_ChatKeys)
        {
            if (event == Rml::EventId::Keydown)
            {
                _Kit.OnChatKey(event);
            }

            return;
        }

        if (event == Rml::EventId::Click)
        {
            _Kit.OnClick(event);
        }
        else if (event == Rml::EventId::Keydown)
        {
            _Kit.OnKeyDown(event);
        }
        else if (event == Rml::EventId::Mousedown)
        {
            _Kit.OnMouseDown(event);
        }
        else if (event == Rml::EventId::Mousescroll)
        {
            _Kit.OnWheel(event);
        }
    }

private:
    MCRmlKit& _Kit;
    bool _ChatKeys;
};

MCRmlKit::MCRmlKit(MCSound sound)
    : _Sound(std::move(sound))
    , _Listener(std::make_unique<MCListener>(*this, false))
    , _ChatKeys(std::make_unique<MCListener>(*this, true))
{
}

MCRmlKit::~MCRmlKit() = default;

void MCRmlKit::Play(uint32_t sample)
{
    if (_KeepPlayed)
    {
        _Played.push_back(sample);
    }

    if (_Sound)
    {
        _Sound(sample);
    }
}

void MCRmlKit::Refuse()
{
    Play(RefuseSound);
}

void MCRmlKit::Attach(Rml::ElementDocument& document)
{
    if (std::ranges::find(_Documents, document.GetObserverPtr(), &MCAttached::Document) != _Documents.end())
    {
        return;
    }

    // Clicks first, on their way down (a disabled button's goes no further); keys on their way up, before the
    // document's own moves (Tab, the arrows' nav, Enter's click), which a control's keys stop. A held text box takes no
    // click (RmlUi's disabled: its parent does): its press, on its way down.
    document.AddEventListener(Rml::EventId::Click, _Listener.get(), true);
    document.AddEventListener(Rml::EventId::Keydown, _Listener.get(), false);
    // Port-only (hotfix 0.8.1): a chat's keys on their way down, before its line box's own (OnChatKey).
    document.AddEventListener(Rml::EventId::Keydown, _ChatKeys.get(), true);
    document.AddEventListener(Rml::EventId::Mousedown, _Listener.get(), true);
    // The wheel on its way up: a list of whole lines takes it before RmlUi's own scroll, which a stopped event skips.
    document.AddEventListener(Rml::EventId::Mousescroll, _Listener.get(), false);

    // The steppers' words and arrows, as their choices stand.
    Rml::ElementList steppers;
    document.GetElementsByClassName(steppers, StepperClass);

    for (Rml::Element* stepper : steppers)
    {
        Choose(*stepper, Choice(*stepper), false);
    }

    // One ring over whatever has the keys' focus, hidden until a key moves it there.
    Rml::Element* ring = RingOf(document);

    if (ring == nullptr)
    {
        Rml::ElementPtr made = document.CreateElement("div");
        made->SetClass(RingClass, true);
        made->SetProperty("display", "none");
        ring = document.AppendChild(std::move(made));
    }

    // Port-only (the WIP 14 review): what the frame keeps up, found now, not searched for in each frame.
    _Documents.push_back(MCAttached{.Document = document.GetObserverPtr(),
                                    .Ring = ring->GetObserverPtr(),
                                    .Fades = Watched(document, FadeClass),
                                    .Boxes = Watched(document, ScrollBoxClass),
                                    .Hints = Watched(document, HintsClass),
                                    .Lines = Watched(document, HintLineClass),
                                    .Chats = ChatsOf(document)});
}

void MCRmlKit::Detach(Rml::ElementDocument& document)
{
    const auto found = std::ranges::find(_Documents, document.GetObserverPtr(), &MCAttached::Document);

    if (found == _Documents.end())
    {
        return;
    }

    document.RemoveEventListener(Rml::EventId::Click, _Listener.get(), true);
    document.RemoveEventListener(Rml::EventId::Keydown, _Listener.get(), false);
    document.RemoveEventListener(Rml::EventId::Keydown, _ChatKeys.get(), true);
    document.RemoveEventListener(Rml::EventId::Mousedown, _Listener.get(), true);
    document.RemoveEventListener(Rml::EventId::Mousescroll, _Listener.get(), false);
    _Documents.erase(found);
}

int MCRmlKit::Choice(Rml::Element& control)
{
    if (control.IsClassSet(StepperClass))
    {
        const int count = ChoiceCount(control);
        return count > 0 ? std::clamp(control.GetAttribute<int>(ChoiceAttribute, 0), 0, count - 1) : -1;
    }

    if (!control.IsClassSet(TabsClass) && !control.IsClassSet(SwitchClass))
    {
        return -1;
    }

    const char* chosen = ChosenClass(control);

    for (int i = 0; i < control.GetNumChildren(); ++i)
    {
        if (control.GetChild(i)->IsClassSet(chosen))
        {
            return i;
        }
    }

    return -1;
}

void MCRmlKit::SetChoice(Rml::Element& control, int choice)
{
    // No sound and no change event: the screen set it.
    if (control.IsClassSet(StepperClass) || control.IsClassSet(TabsClass) || control.IsClassSet(SwitchClass))
    {
        const int count = ChoiceCount(control);

        if (count > 0)
        {
            choice = std::clamp(choice, 0, count - 1);

            if (control.IsClassSet(StepperClass))
            {
                control.SetAttribute(ChoiceAttribute, choice);
                const std::vector<std::string> words = ChoicesOf(control);
                Rml::ElementList parts;
                control.GetElementsByClassName(parts, StepValueClass);

                for (Rml::Element* part : parts)
                {
                    part->SetInnerRML(words[static_cast<size_t>(choice)]);
                }

                Rml::ElementList arrows;
                control.GetElementsByClassName(arrows, ArrowClass);

                for (size_t i = 0; i < arrows.size(); ++i)
                {
                    // The first arrow steps back, the last on: each dim at its end.
                    const bool back = i == 0;
                    arrows[i]->SetClass(OffClass, back ? choice == 0 : choice == count - 1);
                }

                return;
            }

            const char* chosen = ChosenClass(control);

            for (int i = 0; i < count; ++i)
            {
                control.GetChild(i)->SetClass(chosen, i == choice);
            }
        }
    }
}

void MCRmlKit::Choose(Rml::Element& control, int choice, bool tell)
{
    SetChoice(control, choice);

    if (tell)
    {
        Rml::Dictionary parameters;
        parameters[ValueParameter] = Choice(control);
        control.DispatchEvent(Rml::EventId::Change, parameters);
    }
}

bool MCRmlKit::Step(Rml::Element& control, int step)
{
    const int count = ChoiceCount(control);
    const int now = Choice(control);
    const int next = std::clamp(now + step, 0, std::max(count - 1, 0));

    if (count == 0 || next == now)
    {
        // At the end already: nothing moves (a stepper's arrow is dim there).
        return false;
    }

    if (control.IsClassSet(SwitchClass) && control.GetChild(next) != nullptr &&
        control.GetChild(next)->IsClassSet(HeldClass))
    {
        // A choice held: nothing moves onto it.
        return false;
    }

    // 1998's button press, on or back.
    Play(PressSound);
    Choose(control, next, true);
    return true;
}

bool MCRmlKit::StepSlider(Rml::Element& steps, int step)
{
    Rml::Element* slider = steps.QuerySelector(SliderSelector);

    // A held slider (disabled) doesn't move.
    if (slider == nullptr || slider->HasAttribute(DisabledAttribute))
    {
        return false;
    }

    const float least = slider->GetAttribute<float>(MinAttribute, 0.0f);
    const float most = slider->GetAttribute<float>(MaxAttribute, least);
    const float now = slider->GetAttribute<float>(ValueParameter, least);
    const float next = now + static_cast<float>(step) * slider->GetAttribute<float>(StepAttribute, DefaultStep);

    if (most < least || next < least || next > most)
    {
        // At the end already: nothing moves (its arrow is dim there).
        return false;
    }

    // 1998's button press, as a stepper's. The level set first (RmlUi's slider tells nothing of a level set so), then
    // told as RmlUi's slider tells a move: its screen can still put it back.
    Play(PressSound);
    slider->SetAttribute(ValueParameter, next);
    Rml::Dictionary parameters;
    parameters[ValueParameter] = next;
    slider->DispatchEvent(Rml::EventId::Change, parameters);
    return true;
}

bool MCRmlKit::StepTab(Rml::ElementDocument& document, int step)
{
    Rml::ElementList rows;
    document.GetElementsByClassName(rows, TabsClass);

    // The screen's first shown tab row is the one Q and E change.
    for (Rml::Element* tabs : rows)
    {
        if (!tabs->IsVisible(true) || tabs->GetNumChildren() == 0)
        {
            continue;
        }

        // Past a tab held (.off), to the next one that isn't, round as ever.
        const int count = tabs->GetNumChildren();
        int next = std::max(Choice(*tabs), 0);

        for (int passed = 0; passed < count; ++passed)
        {
            next = (next + step + count) % count;

            if (!tabs->GetChild(next)->IsClassSet(OffClass))
            {
                break;
            }
        }

        Play(TabSound);
        Choose(*tabs, next, true);
        return true;
    }

    // Port-only (stage 5): a screen without tabs whose groups are a switch's (LOAD GAME's ALL and campaigns, marked
    // data-tabs) has Q and E step it, as tabs, round from its last to its first. One whose groups are a stepper's
    // (SOLO MISSIONS' sources, LOAD GAME's campaigns with fan campaigns got; 6 Dec) steps as its arrows do, to its ends,
    // where nothing moves.
    Rml::ElementList switches;
    Rml::ElementList steppers;
    document.QuerySelectorAll(switches, std::format(".{}[{}]", SwitchClass, TabsSwitchAttribute));
    document.QuerySelectorAll(steppers, std::format(".{}[{}]", StepperClass, TabsSwitchAttribute));
    switches.insert(switches.end(), steppers.begin(), steppers.end());

    for (Rml::Element* control : switches)
    {
        if (!control->IsVisible(true) || ChoiceCount(*control) == 0)
        {
            continue;
        }

        if (control->IsClassSet(StepperClass))
        {
            Step(*control, step);
            return true;
        }

        const int count = control->GetNumChildren();
        Play(TabSound);
        Choose(*control, (std::max(Choice(*control), 0) + step + count) % count, true);
        return true;
    }

    return false;
}

bool MCRmlKit::StepSubtab(Rml::ElementDocument& document, int step)
{
    Rml::ElementList switches;
    document.QuerySelectorAll(switches, std::format(".{}.{}", SwitchClass, SubtabsClass));

    // Port-only (the user's, 26 Nov): the screen's first shown list switch, round from its last choice to its first as
    // Q and E's tabs; its change sounds as a click on it does. A data-for's choices are the shown ones before its
    // pattern, which RmlUi keeps after them, never shown (a match's results' players).
    for (Rml::Element* control : switches)
    {
        int count = control->GetNumChildren();

        while (count > 0 && !control->GetChild(count - 1)->IsVisible())
        {
            --count;
        }

        if (!control->IsVisible(true) || count == 0 || control->IsClassSet(OffClass))
        {
            continue;
        }

        Play(PressSound);
        Choose(*control, (std::clamp(Choice(*control), 0, count - 1) + step + count) % count, true);
        return true;
    }

    return false;
}

void MCRmlKit::OnClick(Rml::Event& event)
{
    Rml::Element* target = event.GetTargetElement();

    // Something off (a button, or a held switch or stepper): its own sound, and the click goes no further (its screen
    // never sees it).
    if (Rml::Element* off = Up(target, OffClass);
        off != nullptr &&
        (Up(off, ButtonClass) == off || off->IsClassSet(SwitchClass) || off->IsClassSet(StepperClass)))
    {
        Play(OffClickSound);
        event.StopPropagation();
        return;
    }

    if (Rml::Element* tab = Up(target, TabClass);
        tab != nullptr && tab->GetParentNode() != nullptr && tab->GetParentNode()->IsClassSet(TabsClass))
    {
        Rml::Element& tabs = *tab->GetParentNode();

        // A tab held (a match's ready player's PURCHASING): the refusal of something off, as a held switch's choice.
        if (tab->IsClassSet(OffClass))
        {
            Play(OffClickSound);
            event.StopPropagation();
            return;
        }

        if (IndexOf(*tab) != Choice(tabs))
        {
            Play(TabSound);
            Choose(tabs, IndexOf(*tab), true);
        }

        return;
    }

    if (Rml::Element* arrow = Up(target, ArrowClass); arrow != nullptr)
    {
        if (Rml::Element* stepper = Up(arrow, StepperClass); stepper != nullptr)
        {
            if (!Step(*stepper, ArrowStep(*stepper, *arrow)))
            {
                Play(OffClickSound);
            }
        }
        else if (Rml::Element* steps = Up(arrow, SliderStepsClass); steps != nullptr)
        {
            if (!StepSlider(*steps, ArrowStep(*steps, *arrow)))
            {
                Play(OffClickSound);
            }
        }

        return;
    }

    if (Rml::Element* control = Up(target, SwitchClass); control != nullptr)
    {
        for (Rml::Element* choice = target; choice != nullptr && choice != control; choice = choice->GetParentNode())
        {
            if (choice->GetParentNode() == control)
            {
                // A choice held refuses the click, as a held switch does (its screen never sees it).
                if (choice->IsClassSet(HeldClass))
                {
                    Play(OffClickSound);
                    event.StopPropagation();
                    break;
                }

                Step(*control, IndexOf(*choice) - Choice(*control));
                break;
            }
        }

        return;
    }

    if (Rml::Element* row = Up(target, RowClass); row != nullptr && !row->IsClassSet(OffClass))
    {
        // A list's rows: the one clicked picked, the rest not.
        if (Rml::Element* list = row->GetParentNode(); list != nullptr)
        {
            for (int i = 0; i < list->GetNumChildren(); ++i)
            {
                Rml::Element* other = list->GetChild(i);
                other->SetClass(PickedClass, other == row);
            }
        }

        return;
    }

    if (Up(target, ButtonClass) != nullptr)
    {
        Play(PressSound);
    }
}

void MCRmlKit::OnMouseDown(Rml::Event& event)
{
    const int button = event.GetParameter<int>("button", LeftButton);

    // A held text box (the room's points on a locked map): the refusal of something off, as a held switch's click.
    if (Rml::Element* field = Up(event.GetTargetElement(), FieldClass);
        field != nullptr && field->IsClassSet(OffClass) && button == LeftButton)
    {
        Play(OffClickSound);
    }

    // Port-only (hotfix 0.8.1): a right-click on what copies (a chat's line) copies it, as the room's cards take
    // REMOVE.
    if (Rml::Element* copying = Copying(event.GetTargetElement()); copying != nullptr && button == RightButton)
    {
        Copy(*copying);
    }
}

bool MCRmlKit::Copy(Rml::Element& element)
{
    const Rml::String text = element.GetAttribute<Rml::String>(CopyAttribute, "");
    Rml::SystemInterface* system = Rml::GetSystemInterface();

    if (text.empty() || system == nullptr)
    {
        return false;
    }

    system->SetClipboardText(text);
    element.SetClass(CopiedClass, true);
    std::erase_if(_Copied, [&element](const MCCopied& copied) { return copied.Element.get() == &element; });
    _Copied.push_back(MCCopied{.Element = element.GetObserverPtr(), .Until = system->GetElapsedTime() + CopiedSeconds});
    Play(PressSound);
    return true;
}

void MCRmlKit::Stick(MCChat& chat)
{
    Rml::Element* list = chat.Lines.get();

    // A chat not shown (BRIEFING's closed, or none on this side of the screen) starts at its newest line once shown.
    if (list == nullptr || !list->IsVisible(true))
    {
        chat.Foot.reset();
        return;
    }

    // At the foot it was left at (or not yet seen: a chat just shown starts at its newest line), it stays at the foot
    // as lines come; scrolled up (the wheel, a drag, the keys, the rail), it stays where the player put it. A box grown
    // taller (a bigger window) clamps the scroll to its nearer foot: still at the foot.
    const float top = list->GetScrollTop();

    if (!chat.Foot.has_value() || top >= std::min(*chat.Foot, FootOf(*list)) - ScrollSlack)
    {
        if (const float foot = FootOf(*list); std::abs(foot - top) > ScrollSlack)
        {
            list->SetScrollTop(foot);
        }
    }

    chat.Foot = FootOf(*list);
}

void MCRmlKit::Fit(Rml::Context& context)
{
    for (MCAttached& attached : _Documents)
    {
        // Only documents are attached (Attach); as Update, the context's own shown ones.
        Rml::ElementDocument* document = static_cast<Rml::ElementDocument*>(attached.Document.get());

        if (document == nullptr || document->GetContext() != &context)
        {
            continue;
        }

        // Port-only (hotfix 0.8.1): each chat on its newest line, laid out with this frame's lines, unless scrolled up;
        // a hidden screen's starts there again when it shows.
        for (MCChat& chat : attached.Chats)
        {
            if (document->IsVisible())
            {
                Stick(chat);
            }
            else
            {
                chat.Foot.reset();
            }
        }

        if (!document->IsVisible())
        {
            continue;
        }

        bool changed = false;

        for (const Rml::ObserverPtr<Rml::Element>& watched : attached.Lines)
        {
            if (Rml::Element* line = watched.get(); line != nullptr && line->IsVisible(true))
            {
                changed = FitLine(*line) || changed;
            }
        }

        // Laid out again now, before it's drawn: a dropped hint never shows over what's beside it.
        if (changed)
        {
            document->UpdateDocument();
        }
    }
}

void MCRmlKit::OnWheel(Rml::Event& event)
{
    Rml::Element* list = Up(event.GetTargetElement(), LinesClass);
    Rml::Element* line = list != nullptr ? list->QuerySelector(std::string(".") + LineClass) : nullptr;

    if (line == nullptr)
    {
        return;
    }

    // A notch a line; a trackpad's small turns add up to one first. RmlUi's own scroll (80 units a notch) never runs.
    _WheelTurn += event.GetParameter<float>(WheelDeltaY, 0.0f);
    const float lines = std::trunc(_WheelTurn);
    _WheelTurn -= lines;
    event.StopPropagation();

    if (lines != 0.0f)
    {
        ScrollBy(*list, lines * line->GetBox().GetSize(Rml::BoxArea::Margin).y);
    }
}

void MCRmlKit::OnChatKey(Rml::Event& event)
{
    const auto key = static_cast<Rml::Input::KeyIdentifier>(event.GetParameter<int>("key_identifier", 0));
    Rml::Element* target = event.GetTargetElement();
    Rml::Element* lines = target != nullptr ? ChatLinesAround(*target) : nullptr;

    if (lines == nullptr)
    {
        return;
    }

    const bool box = target->HasAttribute(LineAttribute);
    const bool line = target->GetParentNode() == lines;
    Rml::Element* next = nullptr;

    // Page Up and Page Down: the lines a page, from the line box (RmlUi's text box keeps them, its one line a page) or
    // a line.
    if ((key == Rml::Input::KI_PRIOR || key == Rml::Input::KI_NEXT) && (box || line))
    {
        const float height = lines->GetComputedValues().line_height().value;
        const float page = std::max(lines->GetClientHeight() - height, height);
        ScrollBy(*lines, key == Rml::Input::KI_PRIOR ? -page : page);
        event.StopPropagation();
        return;
    }

    // Up from the line box: the newest line shown; Up and Down a line at a time in the lines, Down from the newest back
    // to the box. RmlUi's own arrows never go into a scrolled box, nor to what isn't a Tab stop (the lines aren't).
    if (box && key == Rml::Input::KI_UP)
    {
        next = NewestLineShown(*lines);
    }
    else if (line && (key == Rml::Input::KI_UP || key == Rml::Input::KI_DOWN))
    {
        next = LineBeside(*target, key == Rml::Input::KI_DOWN);

        if (next == nullptr && key == Rml::Input::KI_DOWN)
        {
            next = Up(target, ChatClass)->QuerySelector(std::format("[{}]", LineAttribute));
        }
        else if (next == nullptr)
        {
            // The oldest line: it stays.
            event.StopPropagation();
            return;
        }
    }

    if (next != nullptr && next->Focus(true))
    {
        next->ScrollIntoView(Rml::ScrollAlignment::Nearest);
        event.StopPropagation();
    }
}

void MCRmlKit::OnKeyDown(Rml::Event& event)
{
    const auto key = static_cast<Rml::Input::KeyIdentifier>(event.GetParameter<int>("key_identifier", 0));
    Rml::Element* target = event.GetTargetElement();

    if (target == nullptr)
    {
        return;
    }

    // Left and Right between a list and a text to read beside it.
    if ((key == Rml::Input::KI_LEFT || key == Rml::Input::KI_RIGHT) &&
        (target->IsClassSet(RowClass) || target->IsClassSet(ReadingClass)))
    {
        if (Rml::Element* beside = Beside(*target, key == Rml::Input::KI_RIGHT); beside != nullptr)
        {
            beside->Focus(true);
            event.StopPropagation();
            return;
        }
    }

    // A text to read with the focus takes Up, Down, Page Up and Page Down, but an arrow at its end.
    if (target->IsClassSet(ReadingClass) && target->IsClassSet(LongClass) && ScrollText(*target, key))
    {
        event.StopPropagation();
        return;
    }

    // Port-only (hotfix 0.8.1): what copies (a chat's line) with the focus copies on Enter, or on Ctrl+C (Command+C on
    // the Mac), as a text box's selection does.
    const bool shortcut =
        event.GetParameter<int>(CtrlParameter, 0) != 0 || event.GetParameter<int>(MetaParameter, 0) != 0;

    if (target->HasAttribute(CopyAttribute) &&
        (key == Rml::Input::KI_RETURN || key == Rml::Input::KI_NUMPADENTER || (key == Rml::Input::KI_C && shortcut)) &&
        event.GetParameter<int>(AltParameter, 0) == 0)
    {
        Copy(*target);
        event.StopPropagation();
        return;
    }

    // A switch or stepper with the focus takes Left and Right.
    if ((key == Rml::Input::KI_LEFT || key == Rml::Input::KI_RIGHT) &&
        (target->IsClassSet(SwitchClass) || target->IsClassSet(StepperClass)))
    {
        // A held one doesn't move.
        if (target->IsClassSet(OffClass) || !Step(*target, key == Rml::Input::KI_LEFT ? -1 : 1))
        {
            Play(OffClickSound);
        }

        event.StopPropagation();
        return;
    }

    if (key != Rml::Input::KI_RETURN && key != Rml::Input::KI_NUMPADENTER)
    {
        return;
    }

    // Enter on a list's row: picked, and the screen's main action pressed (JOIN GAME, LOAD).
    if (target->IsClassSet(RowClass))
    {
        target->Click();

        if (Rml::ElementDocument* document = target->GetOwnerDocument(); document != nullptr)
        {
            if (Rml::Element* main = document->QuerySelector(std::string(".") + ButtonClass + "." + MainClass);
                main != nullptr && !main->IsClassSet(OffClass))
            {
                main->Click();
            }
        }

        event.StopPropagation();
        return;
    }
}

void MCRmlKit::MouseMoved(Rml::Context& context)
{
    if (Rml::Element* focus = context.GetFocusElement(); focus != nullptr && focus->IsPseudoClassSet(FocusVisible))
    {
        focus->SetPseudoClass(FocusVisible, false);
    }
}

void MCRmlKit::Update(Rml::Context& context)
{
    Rml::Element* focus = context.GetFocusElement();
    Rml::Element* hover = context.GetHoverElement();

    // A document RmlUi freed without a detach is gone from the list (its element's watch says so).
    std::erase_if(_Documents, [](const MCAttached& attached) { return !attached.Document; });

    // Port-only (hotfix 0.8.1): a copied line's mark gone after its moment.
    if (Rml::SystemInterface* system = Rml::GetSystemInterface(); system != nullptr && !_Copied.empty())
    {
        const double now = system->GetElapsedTime();
        std::erase_if(_Copied,
                      [now](const MCCopied& copied)
                      {
                          Rml::Element* element = copied.Element.get();

                          if (element != nullptr && now < copied.Until)
                          {
                              return false;
                          }

                          if (element != nullptr)
                          {
                              element->SetClass(CopiedClass, false);
                          }

                          return true;
                      });
    }

    for (const MCAttached& attached : _Documents)
    {
        // Only documents are attached (Attach).
        Rml::ElementDocument* document = static_cast<Rml::ElementDocument*>(attached.Document.get());

        // The context's own documents: the other layer's are kept up by its own update, with its own hover and focus.
        // Port-only (the WIP 13 review): a hidden one is left as it is (INTERNET's, kept under a room, walked each frame
        // before), and walked again once it shows, before it's drawn.
        if (document->GetContext() != &context || !document->IsVisible())
        {
            continue;
        }

        // The ring over the edge of what has the keys' focus, in the document's own pixels.
        if (Rml::Element* ring = attached.Ring.get(); ring != nullptr)
        {
            const bool ringed = focus != nullptr && focus != document && focus->GetOwnerDocument() == document &&
                                focus->IsPseudoClassSet(FocusVisible) && focus->IsVisible(true);

            if (ringed)
            {
                const Rml::Vector2f at =
                    focus->GetAbsoluteOffset(Rml::BoxArea::Border) - document->GetAbsoluteOffset(Rml::BoxArea::Border);
                const Rml::Vector2f size = focus->GetBox().GetSize(Rml::BoxArea::Border);
                SetPixels(*ring, Rml::PropertyId::Left, at.x);
                SetPixels(*ring, Rml::PropertyId::Top, at.y);
                SetPixels(*ring, Rml::PropertyId::Width, size.x);
                SetPixels(*ring, Rml::PropertyId::Height, size.y);
            }

            SetShown(*ring, ringed);
        }

        // A scrolled list's fade, only while more of it lies below (the fade follows the list it fades).
        for (const Rml::ObserverPtr<Rml::Element>& watched : attached.Fades)
        {
            Rml::Element* fade = watched.get();

            if (fade == nullptr)
            {
                continue;
            }

            Rml::Element* list = fade->GetPreviousSibling();
            const bool more = list != nullptr &&
                              list->GetScrollTop() + list->GetClientHeight() < list->GetScrollHeight() - ScrollSlack;
            SetShown(*fade, more);
        }

        // A list's head as wide as its rows: the rail's room left at its right while the rail shows.
        for (const Rml::ObserverPtr<Rml::Element>& watched : attached.Boxes)
        {
            Rml::Element* box = watched.get();

            if (box == nullptr)
            {
                continue;
            }

            Rml::Element* head = box->GetPreviousSibling();
            Rml::Element* list = box->GetNumChildren() > 0 ? box->GetChild(0) : nullptr;

            if (head != nullptr && list != nullptr && head->IsClassSet(ListHeadClass))
            {
                head->SetClass(RailRoomClass, Longer(*list));
            }

            // A text to read longer than its room: the keys reach it (look.rcss).
            if (list != nullptr && list->IsClassSet(ReadingClass))
            {
                list->SetClass(LongClass, Longer(*list));
            }
        }

        // The hint line's left: what the mouse's left button does with the thing under the pointer.
        std::string hint;
        std::string right;
        std::string group;

        // Each the nearest's: a card with only a right button's (the room's REMOVE) keeps it under its parents.
        for (Rml::Element* under = hover; under != nullptr && under->GetOwnerDocument() == document && hint.empty();
             under = under->GetParentNode())
        {
            hint = under->GetAttribute<Rml::String>(HintAttribute, "");

            if (right.empty())
            {
                right = under->GetAttribute<Rml::String>(RightHintAttribute, "");
            }

            if (group.empty())
            {
                group = under->GetAttribute<Rml::String>(GroupHintAttribute, "");
            }
        }

        // The right button's first (as DEPLOY's frames: the send, the send to a group, then the drag), each a hint.
        std::string rml;

        if (!right.empty())
        {
            rml += std::format("<span class=\"hint\">{}{}</span>", MouseRight, right);
        }

        if (!group.empty())
        {
            rml += std::format("<span class=\"hint\">{}{}{}</span>", GroupKeys, MouseRight, group);
        }

        if (!hint.empty())
        {
            rml += rml.empty() ? std::format("{}{}", MouseLeft, hint)
                               : std::format("<span class=\"hint\">{}{}</span>", MouseLeft, hint);
        }

        // The hint shown is kept by all it says.
        hint = std::format("{}|{}|{}", right, group, hint);

        for (const Rml::ObserverPtr<Rml::Element>& watched : attached.Hints)
        {
            Rml::Element* line = watched.get();

            // The hint it shows kept on it: its RML read back isn't what was set.
            if (line != nullptr && line->GetAttribute<Rml::String>(ShownHintAttribute, "") != hint)
            {
                line->SetAttribute(ShownHintAttribute, hint);
                line->SetInnerRML(rml);
            }
        }
    }
}
