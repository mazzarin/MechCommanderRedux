#include "stdafx.h"
#include "ui/MCRmlPictureSlot.h"
#include "ui/MCRmlArt.h"
#include "ui/MCRmlMenus.h"
#include "ui/MCRmlScreen.h"

#include <RmlUi/Core/ElementDocument.h>

namespace
{
    /// <summary>
    /// The frames a picture read ahead is kept once drawn, for the draw to take what it made (its decorator's picture
    /// loads as the frame renders, after the screen's frame), then let go.
    /// </summary>
    constexpr int32_t HeldFrames = 2;
    constexpr const char* DecoratorProperty = "decorator";
}

MCRmlPictureSlot::MCRmlPictureSlot(std::string id, std::string fit) : _Id(std::move(id)), _Fit(std::move(fit))
{
}

MCRmlPictureSlot::~MCRmlPictureSlot() = default;

void MCRmlPictureSlot::Want(const MCRmlScreen& screen, std::string source)
{
    _Wanted = std::move(source);
    const MCOptionalRef<MCRmlMenus> menus = MCRmlMenus::Running();

    // The screen's first is read ahead with its other pictures, off the game's thread, as it's prepared.
    if (!screen.Shown() || _Wanted.empty() || !menus.has_value())
    {
        _Ahead.reset();
        Draw(screen, _Wanted);
        return;
    }

    if (_Wanted == _Drawn)
    {
        return;
    }

    // Being read already, for a pick before (another of the same picture, not yet in): that read kept, drawn once made
    // (Frame). A read asked again would skip the picture being read, the old read dropped with it.
    if (_Ahead != nullptr && _Reading == _Wanted)
    {
        return;
    }

    Draw(screen, {});
    const std::array sources{_Wanted};
    _Ahead = MCRmlArt::ReadAhead(sources, menus->get().Hd(), menus->get().Files());
    _Reading = _Wanted;

    // One drawn before is made already.
    if (_Ahead->Advance())
    {
        Draw(screen, _Wanted);
        _Held = HeldFrames;
    }
}

void MCRmlPictureSlot::Frame(const MCRmlScreen& screen)
{
    if (_Ahead != nullptr && _Drawn != _Wanted && _Ahead->Advance())
    {
        Draw(screen, _Wanted);
        _Held = HeldFrames;
    }
    else if (_Ahead != nullptr && _Drawn == _Wanted && --_Held <= 0)
    {
        _Ahead.reset();
    }
}

void MCRmlPictureSlot::Drop()
{
    _Ahead.reset();
}

void MCRmlPictureSlot::Draw(const MCRmlScreen& screen, const std::string& source)
{
    _Drawn = source;
    const MCOptionalRef<Rml::ElementDocument> document = screen.Document();
    Rml::Element* element = document.has_value() ? document->get().GetElementById(_Id) : nullptr;

    if (element == nullptr)
    {
        return;
    }

    if (source.empty())
    {
        element->RemoveProperty(DecoratorProperty);
    }
    else
    {
        element->SetProperty(DecoratorProperty, std::format("image({} {})", source, _Fit));
    }
}
