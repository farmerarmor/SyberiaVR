#pragma once
namespace desktoprender {
struct State {
    bool requested{},freshHeadsetFrame{},originalSource{},onscreen{},uiReady{},markersInEyes{},mirrorReady{},warmingUp{};
    bool CanOmitWorld() const {return requested&&freshHeadsetFrame&&originalSource&&onscreen&&uiReady&&markersInEyes&&mirrorReady&&!warmingUp;}
};
inline bool KeepAfterRender(bool omitted,unsigned eyeMask){return !omitted||eyeMask==3;}
}
