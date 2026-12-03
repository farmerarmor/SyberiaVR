#pragma once
#include <cmath>
namespace uisizing {
struct Size {int width{},height{};bool operator==(const Size&)const=default;};
struct Rect {float x{},y{},width{},height{};bool operator==(const Rect&)const=default;};
inline bool Valid(Size size){return size.width>=320&&size.height>=200&&size.width<=7680&&size.height<=4320;}
inline Size Resolve(Size screen,Rect camera){
    bool validCamera=std::isfinite(camera.x)&&std::isfinite(camera.y)&&std::isfinite(camera.width)&&std::isfinite(camera.height)&&camera.x>=0&&camera.y>=0&&camera.width>0&&camera.height>0;
    if(Valid(screen)&&(!validCamera||(camera.x+camera.width<=screen.width+.5f&&camera.y+camera.height<=screen.height+.5f)))return screen;
    if(!validCamera||camera.x+camera.width>7680||camera.y+camera.height>4320)return {};
    Size extent{(int)std::ceil(camera.x+camera.width),(int)std::ceil(camera.y+camera.height)};return Valid(extent)?extent:Size{};
}
}
