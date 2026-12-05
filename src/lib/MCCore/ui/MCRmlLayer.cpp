#include "stdafx.h"
#include "ui/MCRmlLayer.h"
#include "ui/MCRmlKit.h"
#include "platform/MCInput.h"

#include <RmlUi/Core/Context.h>
#include <RmlUi/Core/ElementDocument.h>
#include <RmlUi/Core/Input.h>

#include <bitset>

namespace
{
    /// <summary>SDL's keys the menus use, as RmlUi names them (the rest are the game's).</summary>
    constexpr std::array<std::pair<SDL_Keycode, Rml::Input::KeyIdentifier>, 26> Keys = {{
        {SDLK_UP, Rml::Input::KI_UP},
        {SDLK_DOWN, Rml::Input::KI_DOWN},
        {SDLK_LEFT, Rml::Input::KI_LEFT},
        {SDLK_RIGHT, Rml::Input::KI_RIGHT},
        {SDLK_RETURN, Rml::Input::KI_RETURN},
        {SDLK_KP_ENTER, Rml::Input::KI_NUMPADENTER},
        {SDLK_ESCAPE, Rml::Input::KI_ESCAPE},
        {SDLK_TAB, Rml::Input::KI_TAB},
        {SDLK_BACKSPACE, Rml::Input::KI_BACK},
        {SDLK_DELETE, Rml::Input::KI_DELETE},
        {SDLK_HOME, Rml::Input::KI_HOME},
        {SDLK_END, Rml::Input::KI_END},
        {SDLK_PAGEUP, Rml::Input::KI_PRIOR},
        {SDLK_PAGEDOWN, Rml::Input::KI_NEXT},
        {SDLK_SPACE, Rml::Input::KI_SPACE},
        {SDLK_Q, Rml::Input::KI_Q},
        {SDLK_E, Rml::Input::KI_E},
        {SDLK_M, Rml::Input::KI_M},
        {SDLK_A, Rml::Input::KI_A},
        {SDLK_C, Rml::Input::KI_C},
        {SDLK_V, Rml::Input::KI_V},
        {SDLK_X, Rml::Input::KI_X},
        {SDLK_Z, Rml::Input::KI_Z},
        // DEPLOY's groups (SPEC-menus.md's cards): the unit the ring shows sent to group 1, 2 or 3, or one held while
        // the right button sends a unit there.
        {SDLK_1, Rml::Input::KI_1},
        {SDLK_2, Rml::Input::KI_2},
        {SDLK_3, Rml::Input::KI_3},
    }};

    /// <summary>
    /// Which of the menus' keys are down now (Keys' order): the keyboard's, whichever layer's events say so, its screens
    /// shown or not (a key let go as the screens change still counts).
    /// </summary>
    std::array<bool, Keys.size()> TheHeld{};

    /// <summary>
    /// Port-only (hotfix 0.8.1): the keys whose press the layers left to the game (Alt+Enter's full screen switch), by
    /// SDL's scancode, so their letting go goes there too: the game's key state never keeps one held.
    /// </summary>
    std::bitset<SDL_SCANCODE_COUNT> TheGames{};

    /// <summary>Where SDL's key <paramref name="key"/> is in <see cref="Keys"/>; none for a key the menus don't use.</summary>
    std::optional<size_t> KeyAt(SDL_Keycode key)
    {
        const auto found = std::ranges::find(Keys, key, &std::pair<SDL_Keycode, Rml::Input::KeyIdentifier>::first);
        return found != Keys.end() ? std::optional(static_cast<size_t>(found - Keys.begin())) : std::nullopt;
    }

    Rml::Input::KeyIdentifier KeyOf(SDL_Keycode key)
    {
        const std::optional<size_t> at = KeyAt(key);
        return at.has_value() ? Keys[*at].second : Rml::Input::KI_UNKNOWN;
    }

    /// <summary>A key event of the menus' keys noted in <see cref="TheHeld"/>: down or let go.</summary>
    void NoteHeld(const SDL_Event& event)
    {
        if (event.type != SDL_EVENT_KEY_DOWN && event.type != SDL_EVENT_KEY_UP)
        {
            return;
        }

        if (const std::optional<size_t> at = KeyAt(event.key.key); at.has_value())
        {
            TheHeld[*at] = event.type == SDL_EVENT_KEY_DOWN;
        }
    }

    /// <summary>
    /// DEPLOY's group keys, 1, 2 and 3: held for the right button as well as pressed, so a press goes once, not once a
    /// repeat, and doesn't show the focus's ring (a mouse player's hold sends nothing of its own).
    /// </summary>
    bool GroupKey(Rml::Input::KeyIdentifier key)
    {
        return key == Rml::Input::KI_1 || key == Rml::Input::KI_2 || key == Rml::Input::KI_3;
    }

    int ModifiersOf(SDL_Keymod modifiers)
    {
        int state = 0;
        state |= (modifiers & SDL_KMOD_CTRL) != 0 ? Rml::Input::KM_CTRL : 0;
        state |= (modifiers & SDL_KMOD_SHIFT) != 0 ? Rml::Input::KM_SHIFT : 0;
        state |= (modifiers & SDL_KMOD_ALT) != 0 ? Rml::Input::KM_ALT : 0;
        state |= (modifiers & SDL_KMOD_GUI) != 0 ? Rml::Input::KM_META : 0;
        return state;
    }

    /// <summary>Whether the build is the Mac's, whose text boxes edit with Command.</summary>
    constexpr bool CommandEdits =
#if defined(__APPLE__)
        true;
#else
        false;
#endif

    /// <summary>A text box's editing keys, RmlUi's with Control: select all, copy, cut and paste.</summary>
    constexpr std::array<Rml::Input::KeyIdentifier, 4> EditingKeys = {Rml::Input::KI_A, Rml::Input::KI_C,
                                                                      Rml::Input::KI_X, Rml::Input::KI_V};
    /// <summary>The editing keys that put a text box's selection on the clipboard: copy and cut.</summary>
    constexpr std::array<Rml::Input::KeyIdentifier, 2> CopyingKeys = {Rml::Input::KI_C, Rml::Input::KI_X};
    /// <summary>A text box's type (its input's type attribute) whose letters are a password's.</summary>
    constexpr std::string_view PasswordType = "password";

    /// <summary>Whether <paramref name="element"/> is a password's box (MCO's locked room's).</summary>
    bool IsPasswordBox(const Rml::Element& element)
    {
        return element.GetTagName() == "input" && element.GetAttribute<Rml::String>("type", "text") == PasswordType;
    }

    /// <summary>
    /// Port-only (Redux HD): the modifiers RmlUi gets for <paramref name="key"/> pressed in a text box with
    /// <paramref name="modifiers"/> held. On the Mac, Command with an editing key is sent as Control, which RmlUi's
    /// text box edits with (SDL's Mac menus have no Edit menu to take Command-V); Command stays itself with every
    /// other key, and out of a text box (the game's bindings).
    /// </summary>
    int TextBoxModifiers(Rml::Input::KeyIdentifier key, int modifiers)
    {
        if (!CommandEdits || (modifiers & Rml::Input::KM_META) == 0 ||
            std::ranges::find(EditingKeys, key) == EditingKeys.end())
        {
            return modifiers;
        }

        return (modifiers & ~Rml::Input::KM_META) | Rml::Input::KM_CTRL;
    }

    /// <summary>RmlUi's number for SDL's mouse button <paramref name="button"/> (left, right, middle); -1 for another.</summary>
    int ButtonOf(uint8_t button)
    {
        switch (button)
        {
            case SDL_BUTTON_LEFT:
                return 0;
            case SDL_BUTTON_RIGHT:
                return 1;
            case SDL_BUTTON_MIDDLE:
                return 2;
            default:
                return -1;
        }
    }

    /// <summary>RmlUi's pseudo-class for a focus the keys moved (the ring shows on it).</summary>
    constexpr const char* FocusVisible = "focus-visible";
    /// <summary>No modifier key held (RmlUi's modifiers are flags).</summary>
    constexpr int NoModifiers = 0;
    /// <summary>The modifiers that make a letter a shortcut (Ctrl, Alt, Command), not a menu's key.</summary>
    constexpr int ShortcutModifiers = Rml::Input::KM_CTRL | Rml::Input::KM_ALT | Rml::Input::KM_META;
    /// <summary>A text box's button that Enter in it presses (its id), and the look's class of a button that's off.</summary>
    constexpr const char* EnterAttribute = "data-enter";
    /// <summary>
    /// Port-only (SPEC-menus.md's stage 4): a text box that says a line (the room's chat, the briefing's): Enter is its
    /// own, RmlUi's change with its linebreak, the focus staying in the box.
    /// </summary>
    constexpr const char* LineAttribute = "data-line";
    constexpr const char* OffClass = "off";

    /// <summary>The window pixels a window point is (SDL's mouse events are in points).</summary>
    float PixelsPerPoint(SDL_WindowID id)
    {
        SDL_Window* window = SDL_GetWindowFromID(id);
        const float density = window != nullptr ? SDL_GetWindowPixelDensity(window) : 0.0f;
        return density > 0.0f ? density : 1.0f;
    }

    int Pixel(float point, float density)
    {
        return static_cast<int>(std::floor(point * density));
    }

    /// <summary>
    /// Port-only (hotfix 0.8.1): whether a finger on <paramref name="touch"/> touches the screen itself (a touch
    /// screen's), not a trackpad (the Mac's, whose fingers move the pointer and the wheel).
    /// </summary>
    bool OnTheScreen(SDL_TouchID touch)
    {
        return SDL_GetTouchDeviceType(touch) == SDL_TOUCH_DEVICE_DIRECT;
    }

    /// <summary>
    /// Port-only (hotfix 0.8.1): a finger as RmlUi takes it, at its place (SDL's, across the window from 0 to 1) in the
    /// window's pixels, the menus' <paramref name="window"/>.
    /// </summary>
    Rml::Touch TouchOf(const SDL_TouchFingerEvent& finger, Rml::Vector2i window)
    {
        return Rml::Touch{.identifier = static_cast<Rml::TouchId>(finger.fingerID),
                          .position = Rml::Vector2f(finger.x * static_cast<float>(window.x),
                                                    finger.y * static_cast<float>(window.y))};
    }

    /// <summary>
    /// Port-only (hotfix 0.8.1): Alt+Enter, the game's switch between full screen and a window (gui/MCGuiInput.cpp's
    /// WindowProc), on every screen: the menus leave it to the game, and never press a button with it.
    /// </summary>
    bool SwitchesFullScreen(const SDL_KeyboardEvent& key)
    {
        return (key.key == SDLK_RETURN || key.key == SDLK_KP_ENTER) && (key.mod & SDL_KMOD_ALT) != 0 &&
               (key.mod & SDL_KMOD_CTRL) == 0;
    }

    /// <summary>
    /// <paramref name="key"/> to the layer's top screen while it takes the keys first (MCRmlScreen::TakesKeys); whether
    /// it used it. Pinned while it runs: what it does with the key can close it.
    /// </summary>
    bool GiveRawKey(const MCRmlLayer& layer, const SDL_KeyboardEvent& key)
    {
        const MCOptionalRef<MCRmlScreen> top = layer.Top();

        if (!top.has_value() || !top->get().TakesKeys())
        {
            return false;
        }

        const std::shared_ptr<MCRmlScreen> screen = top->get().shared_from_this();
        return screen->OnRawKey(key);
    }
}

MCRmlLayer::MCRmlLayer(Key, Rml::Context& context, MCKind kind, MCUnit unit, MCRmlKit& kit)
    : _Context(context), _Kind(kind), _Unit(std::move(unit)), _Kit(kit)
{
}

MCRmlLayer::~MCRmlLayer()
{
    // Each screen destroyed while the layer and its context are still here, the newest first.
    while (!_Screens.empty())
    {
        MCGuiRef<MCRmlScreen> last = std::move(_Screens.back());
        _Screens.pop_back();
        last.reset();
    }
}

void MCRmlLayer::Remove(const MCRmlScreen& screen)
{
    const auto found = std::ranges::find_if(_Screens, [&screen](const MCGuiRef<MCRmlScreen>& kept)
                                            { return kept.Pin().get() == &screen; });

    if (found != _Screens.end())
    {
        // Taken off first, then destroyed (its Destroy calls here again and finds nothing).
        MCGuiRef<MCRmlScreen> taken = std::move(*found);
        _Screens.erase(found);
        taken.reset();
    }
}

float MCRmlLayer::Unit() const
{
    return _Unit(_Width, _Height);
}

void MCRmlLayer::SetWindow(int32_t width, int32_t height)
{
    width = std::max(width, 1);
    height = std::max(height, 1);
    const float unit = _Unit(width, height);

    if (width == _Width && height == _Height && unit == _Context.GetDensityIndependentPixelRatio())
    {
        return;
    }

    _Width = width;
    _Height = height;
    _Context.SetDimensions(Rml::Vector2i(width, height));
    _Context.SetDensityIndependentPixelRatio(unit);
}

MCOptionalRef<MCRmlScreen> MCRmlLayer::Top() const
{
    for (auto shown = _ShownOrder.rbegin(); shown != _ShownOrder.rend(); ++shown)
    {
        if (const std::shared_ptr<MCRmlScreen> screen = shown->Lock(); screen != nullptr && screen->Shown())
        {
            return MCOptionalRef<MCRmlScreen>(*screen);
        }
    }

    return std::nullopt;
}

void MCRmlLayer::Shown(MCRmlScreen& screen)
{
    Hidden(screen);
    _ShownOrder.emplace_back(screen.shared_from_this());
}

void MCRmlLayer::Hidden(MCRmlScreen& screen)
{
    std::erase_if(_ShownOrder, [&screen](const MCGuiHandle<MCRmlScreen>& shown) { return !shown || shown.Is(screen); });
}

std::vector<std::shared_ptr<MCRmlScreen>> MCRmlLayer::ShownTopFirst() const
{
    std::vector<std::shared_ptr<MCRmlScreen>> shown;

    for (auto at = _ShownOrder.rbegin(); at != _ShownOrder.rend(); ++at)
    {
        if (std::shared_ptr<MCRmlScreen> screen = at->Lock(); screen != nullptr && screen->Shown())
        {
            shown.push_back(std::move(screen));
        }
    }

    return shown;
}

bool MCRmlLayer::TakeKey(int key, int modifiers)
{
    // Pinned for the key's length: its Back can close one (a window's CANCEL), which mustn't free it while Back runs.
    for (const std::shared_ptr<MCRmlScreen>& screen : ShownTopFirst())
    {
        if (TakeKeyOn(*screen, key, modifiers))
        {
            return true;
        }

        if (!screen->PassesKeys)
        {
            return false;
        }
    }

    return false;
}

bool MCRmlLayer::GiveTyped(const SDL_KeyboardEvent& key)
{
    if (Typing())
    {
        return false;
    }

    // Pinned as TakeKey's: a window that passes keys (the operation's video docked at BRIEFING's orders) passes what's
    // typed too.
    for (const std::shared_ptr<MCRmlScreen>& screen : ShownTopFirst())
    {
        if (screen->OnTyped(key))
        {
            return true;
        }

        if (!screen->PassesKeys)
        {
            return false;
        }
    }

    return false;
}

bool MCRmlLayer::TakeKeyOn(MCRmlScreen& screen, int key, int modifiers)
{
    switch (key)
    {
        case Rml::Input::KI_ESCAPE:
        {
            // Back one screen, or the window's CANCEL (its Back).
            if (screen.Back)
            {
                screen.Back();
            }
            else
            {
                screen.Hide();
            }

            return true;
        }
        case Rml::Input::KI_Q:
        case Rml::Input::KI_E:
        {
            if (const MCOptionalRef<Rml::ElementDocument> document = screen.Document(); document.has_value())
            {
                return _Kit.StepTab(document->get(), key == Rml::Input::KI_Q ? -1 : 1);
            }

            return false;
        }
        case Rml::Input::KI_Z:
        case Rml::Input::KI_C:
        {
            // Port-only (the user's, 26 Nov): Z and C step the screen's list switch as Q and E its tabs. A window that
            // takes every key (PURCHASING's buy window) has them first; with Ctrl, Alt or Command they're shortcuts
            // (copy, undo), never the switch.
            if (screen.OnKey(key, modifiers) || (modifiers & ShortcutModifiers) != 0)
            {
                return true;
            }

            if (const MCOptionalRef<Rml::ElementDocument> document = screen.Document(); document.has_value())
            {
                return _Kit.StepSubtab(document->get(), key == Rml::Input::KI_Z ? -1 : 1);
            }

            return false;
        }
        default:
            return screen.OnKey(key, modifiers);
    }
}

bool MCRmlLayer::Held(SDL_Keycode key)
{
    const std::optional<size_t> at = KeyAt(key);
    return at.has_value() && TheHeld[*at];
}

bool MCRmlLayer::HandleEvent(const SDL_Event& event)
{
    NoteHeld(event);

    if (!Showing())
    {
        return false;
    }

    const int modifiers = ModifiersOf(SDL_GetModState());

    switch (event.type)
    {
        // Port-only (hotfix 0.8.1): a finger on a touch screen scrolls what it drags (a list, the chat) and taps as a
        // click, RmlUi's touch; the mouse SDL makes of it goes no further.
        case SDL_EVENT_FINGER_DOWN:
        case SDL_EVENT_FINGER_MOTION:
        case SDL_EVENT_FINGER_UP:
        case SDL_EVENT_FINGER_CANCELED:
        {
            if (!OnTheScreen(event.tfinger.touchID))
            {
                return false;
            }

            const Rml::Touch touch = TouchOf(event.tfinger, _Context.GetDimensions());
            _Kit.MouseMoved(_Context);

            switch (event.type)
            {
                case SDL_EVENT_FINGER_DOWN:
                    _Context.ProcessTouchStart(Rml::TouchList{touch}, modifiers);
                    break;
                case SDL_EVENT_FINGER_MOTION:
                    _Context.ProcessTouchMove(Rml::TouchList{touch}, modifiers);
                    break;
                case SDL_EVENT_FINGER_UP:
                    _Context.ProcessTouchEnd(Rml::TouchList{touch}, modifiers);
                    break;
                default:
                    _Context.ProcessTouchCancel(Rml::TouchList{touch});
                    break;
            }

            return true;
        }
        case SDL_EVENT_MOUSE_MOTION:
        {
            if (event.motion.which == SDL_TOUCH_MOUSEID)
            {
                return true;
            }

            const float density = PixelsPerPoint(event.motion.windowID);
            _Kit.MouseMoved(_Context);
            _Context.ProcessMouseMove(Pixel(event.motion.x, density), Pixel(event.motion.y, density), modifiers);
            return true;
        }
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
        case SDL_EVENT_MOUSE_BUTTON_UP:
        {
            if (event.button.which == SDL_TOUCH_MOUSEID)
            {
                return true;
            }

            const float density = PixelsPerPoint(event.button.windowID);
            _Context.ProcessMouseMove(Pixel(event.button.x, density), Pixel(event.button.y, density), modifiers);

            if (const int button = ButtonOf(event.button.button); button >= 0)
            {
                if (event.type == SDL_EVENT_MOUSE_BUTTON_DOWN)
                {
                    _Context.ProcessMouseButtonDown(button, modifiers);
                }
                else
                {
                    _Context.ProcessMouseButtonUp(button, modifiers);
                }
            }

            return true;
        }
        case SDL_EVENT_MOUSE_WHEEL:
        {
            // SDL's wheel is away from the player (up) positive, RmlUi's down; flipped, SDL's turned round.
            const float flip = event.wheel.direction == SDL_MOUSEWHEEL_FLIPPED ? -1.0f : 1.0f;
            _Context.ProcessMouseWheel(Rml::Vector2f(event.wheel.x * flip, -event.wheel.y * flip), modifiers);
            return true;
        }
        case SDL_EVENT_WINDOW_MOUSE_LEAVE:
        {
            _Context.ProcessMouseLeave();
            return false;
        }
        case SDL_EVENT_KEY_DOWN:
        {
            if (SwitchesFullScreen(event.key))
            {
                TheGames.set(event.key.scancode);
                return false;
            }

            // A screen waiting for a key (CONTROLS' PRESS A KEY) has it first, whatever it is; then a screen reading what's
            // typed (the campaign screen's 1998 cheat codes) any key, those the menus don't use too.
            if (GiveRawKey(*this, event.key) || GiveTyped(event.key))
            {
                return true;
            }

            const Rml::Input::KeyIdentifier key = KeyOf(event.key.key);

            if (key == Rml::Input::KI_UNKNOWN)
            {
                return true;
            }

            const bool typing = Typing();
            const int pressed = ModifiersOf(event.key.mod);
            const int held = typing ? TextBoxModifiers(key, pressed) : pressed;

            // Port-only (the WIP 15 review): nothing copied or cut from a password's box, as the system's own password
            // fields refuse it: RmlUi's text box puts its value itself on the clipboard (WidgetTextInput's
            // CopySelection), with Control and with the Mac's Command (sent as Control, TextBoxModifiers).
            if (const Rml::Element* focus = _Context.GetFocusElement();
                typing && focus != nullptr && IsPasswordBox(*focus) && (held & Rml::Input::KM_CTRL) != 0 &&
                std::ranges::contains(CopyingKeys, key))
            {
                return true;
            }

            // A held Escape, Enter or Space goes back or presses once, not once a repeat (a held arrow keeps moving):
            // Space still held from Space + click never presses the OK of the notice it brought up. A group key too.
            if (event.key.repeat && (key == Rml::Input::KI_ESCAPE || key == Rml::Input::KI_RETURN ||
                                     key == Rml::Input::KI_NUMPADENTER || key == Rml::Input::KI_SPACE || GroupKey(key)))
            {
                return true;
            }

            // A key shows where the focus is: its ring from the first key on (the mouse's first move takes it away),
            // but a group key's, which may be the mouse's hold.
            if (Rml::Element* focus = _Context.GetFocusElement();
                focus != nullptr && focus != focus->GetOwnerDocument() && !GroupKey(key))
            {
                focus->SetPseudoClass(FocusVisible, true);
            }

            // Enter in a text box: done, on to the next control as Tab goes (what was typed is its value already); in
            // one whose data-enter names a button (SAVE GAME's NAME), that button pressed (port-only, stage 5); in one
            // marked data-line (a chat's), RmlUi's own: its change with the linebreak, which says the line.
            if (typing && (key == Rml::Input::KI_RETURN || key == Rml::Input::KI_NUMPADENTER))
            {
                Rml::Element* box = _Context.GetFocusElement();

                if (box != nullptr && box->HasAttribute(LineAttribute))
                {
                    _Context.ProcessKeyDown(key, held);
                    return true;
                }

                if (box != nullptr && box->HasAttribute(EnterAttribute))
                {
                    const std::string pressed = box->GetAttribute<Rml::String>(EnterAttribute, "");

                    if (Rml::Element* button = box->GetOwnerDocument()->GetElementById(pressed);
                        button != nullptr && !button->IsClassSet(OffClass))
                    {
                        button->Click();
                        return true;
                    }
                }

                _Context.ProcessKeyDown(Rml::Input::KI_TAB, NoModifiers);
                _Context.ProcessKeyUp(Rml::Input::KI_TAB, NoModifiers);
                return true;
            }

            // RmlUi's first (a text box's typing, the focus's moves, Enter's press, a control's Left and Right); what
            // it leaves, the layer's and the screen's: not a letter typed in a text box. Escape is always the layer's:
            // RmlUi does nothing with it, and its text box stops every key it doesn't move out of (SPEC-menus.md's
            // stage 3: Escape closes HOST GAME's window from its name).
            const bool left = _Context.ProcessKeyDown(key, held);

            if (key == Rml::Input::KI_ESCAPE || (left && !typing))
            {
                TakeKey(key, held);
            }

            return true;
        }
        case SDL_EVENT_KEY_UP:
        {
            if (event.key.scancode < SDL_SCANCODE_COUNT && TheGames.test(event.key.scancode))
            {
                TheGames.reset(event.key.scancode);
                return false;
            }

            // A modifier let go alone is a binding too (CONTROLS' ALT); not one SDL let go as the focus went (Alt+Tab).
            if (!MCInput::KeyUpAfterFocusLost(event) && GiveRawKey(*this, event.key))
            {
                return true;
            }

            if (const Rml::Input::KeyIdentifier key = KeyOf(event.key.key); key != Rml::Input::KI_UNKNOWN)
            {
                _Context.ProcessKeyUp(key, ModifiersOf(event.key.mod));
            }

            return true;
        }
        case SDL_EVENT_TEXT_INPUT:
        {
            if (event.text.text != nullptr)
            {
                _Context.ProcessTextInput(Rml::String(event.text.text));
            }

            return true;
        }
        case SDL_EVENT_TEXT_EDITING:
            return true;
        default:
            return false;
    }
}

bool MCRmlLayer::Typing() const
{
    const Rml::Element* focus = _Context.GetFocusElement();

    if (focus == nullptr || focus->GetTagName() != "input")
    {
        return false;
    }

    // A password's box is a text box too (MCO's locked room's): its Enter presses its data-enter, its letters typed.
    return IsPasswordBox(*focus) || focus->GetAttribute<Rml::String>("type", "text") == "text";
}

void MCRmlLayer::Update()
{
    _Kit.Update(_Context);
    _Context.Update();
    _Kit.Fit(_Context);
}

void MCRmlLayer::Tend()
{
    // Copies: a screen's frame may show or hide screens (a window over it, the next screen).
    const std::vector<MCGuiHandle<MCRmlScreen>> shown = _ShownOrder;

    for (const MCGuiHandle<MCRmlScreen>& handle : shown)
    {
        if (const std::shared_ptr<MCRmlScreen> screen = handle.Lock(); screen != nullptr && screen->Shown())
        {
            screen->OnFrame();
        }
    }
}

void MCRmlLayer::HideAll()
{
    const std::vector<MCGuiHandle<MCRmlScreen>> shown = _ShownOrder;

    for (auto at = shown.rbegin(); at != shown.rend(); ++at)
    {
        if (const std::shared_ptr<MCRmlScreen> screen = at->Lock(); screen != nullptr)
        {
            screen->Hide();
        }
    }
}
