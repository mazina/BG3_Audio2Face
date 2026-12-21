#pragma once
#include "authoring.h"
#include <map>
namespace FacialBake {
struct Catalog : Project {
    Path home,bank;
    Json lines=Json::object(), people=Json::object(),settings=Json::object();
    std::map<string,Path> timelinePaths;
    std::map<string,std::vector<Path>> timelineInputs;
    std::map<Path,Json> inputs;
    std::map<Path,string> staged;
    Json watch(const Path& f);
    void stage(const Path& f,const string& bytes);
    size_t publish(Session& s,const Json& facial,const Json& verified);
    size_t undo(Session& s);
};
void batch(Session& s,Catalog& p);
}
