#pragma once
#include <json.hpp>
#include <string>
#include <vector>
namespace FrameTransport {
using Json=nlohmann::ordered_json;
inline std::string Pack(Json const& frame) {
 Json values=Json::array();values.get_ref<Json::array_t&>().reserve(83);
 values.push_back(frame.at("time_ms"));
 for(auto const& v:frame.at("weights"))values.push_back(v);
 for(auto const& v:frame.at("jaw").at("q"))values.push_back(v);
 for(auto const& v:frame.at("jaw").at("t"))values.push_back(v);
 for(auto const& v:frame.at("eyes").at("left"))values.push_back(v);
 for(auto const& v:frame.at("eyes").at("right"))values.push_back(v);
 if(values.size()!=83)throw std::runtime_error("Unexpected facial frame width");
 return values.dump();
}
inline Json Expand(std::string const& text) {
 auto v=Json::parse(text);if(v.size()!=83)throw std::runtime_error("Invalid packed frame");
 auto range=[&](size_t a,size_t b){Json out=Json::array();for(size_t i=a;i<b;i++)out.push_back(v[i]);return out;};
 return {{"time_ms",v[0]},{"weights",range(1,68)},{"jaw",{{"q",range(68,72)},{"t",range(72,75)}}},{"eyes",{{"left",range(75,79)},{"right",range(79,83)}}}};
}
inline std::string Reply(Json result,std::vector<std::string> const& frames,bool compact) {
 if(!result.contains("timeline"))return result.dump();
 auto timeline=std::move(result["timeline"]);result.erase("timeline");timeline.erase("frames");
 if(compact)timeline["packed"]=true;
 auto body=timeline.dump();body.pop_back();body+=",\"frames\":[";
 for(size_t i=0;i<frames.size();i++){if(i)body+=',';body+=compact?frames[i]:Expand(frames[i]).dump();}
 body+="]}";auto out=result.dump();out.pop_back();out+=",\"timeline\":";out+=body;out+='}';return out;
}
}
