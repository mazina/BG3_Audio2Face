#pragma once
#include "authoring.h"
namespace FacialBake {
Json headRig(const Path& model);
Json bindings(const string& bytes);
string makeClip(const string& clip,const Json& data);
void checkClip(const string& bytes,const Json& data);
}
