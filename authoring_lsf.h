#pragma once
#include "authoring.h"
#include "vendor/pugixml/pugixml.hpp"

namespace FacialBake {
string compileLsf(const pugi::xml_document& doc);
void loadLsf(const string& bytes, pugi::xml_document& doc);
bool sameResources(const pugi::xml_document& a, const pugi::xml_document& b);
}
