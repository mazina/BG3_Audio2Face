#pragma once
#include <Eigen/Dense>
#include <Eigen/Sparse>
#include <json.hpp>
#include <vector>
#include <string>
#include <map>
#include <filesystem>
#include <fstream>
#include <span>
#include <chrono>
using Json=nlohmann::ordered_json;
using Mat=Eigen::Matrix<double,Eigen::Dynamic,Eigen::Dynamic,Eigen::RowMajor>;
using FMat=Eigen::Matrix<float,Eigen::Dynamic,Eigen::Dynamic,Eigen::RowMajor>;
using Vec=Eigen::Vector3d;
using Clock=std::chrono::steady_clock;
inline double Millis(Clock::time_point start){return std::chrono::duration<double,std::milli>(Clock::now()-start).count();}
inline std::vector<uint8_t> ReadBytes(std::filesystem::path const& p){std::ifstream f(p,std::ios::binary|std::ios::ate);if(!f)throw std::runtime_error("Cannot read "+p.string());auto n=f.tellg();if(n<0||n>1024ll*1024*1024)throw std::runtime_error("Invalid file length");std::vector<uint8_t>b(static_cast<size_t>(n));f.seekg(0);if(!f.read(reinterpret_cast<char*>(b.data()),n))throw std::runtime_error("Short file read");return b;}
struct Mesh {std::string name;Mat p,w;std::vector<Eigen::Vector3i> tri;};
struct Rig {std::vector<std::string> names;std::vector<int> parents;std::vector<Eigen::Matrix4d> local,rest;std::map<std::string,int> index;std::vector<Mesh> meshes;size_t head=0;
Eigen::VectorXd descendants(std::string const& name)const{return descendants(index.at(name));}
Eigen::VectorXd descendants(int target)const{Eigen::VectorXd d=Eigen::VectorXd::Zero(names.size());for(size_t i=0;i<names.size();i++){int j=int(i);for(size_t limit=0;j>=0&&limit<names.size();limit++){if(j==target){d[i]=1;break;}j=parents.at(j);}}return d;}
};
Rig ReadGr2(std::span<uint8_t const> bytes);
Rig ReadRegisteredHead(std::span<uint8_t const> model, std::span<uint8_t const> skeleton);
Json RigJson(Rig const& rig);
std::string Sha256(std::span<uint8_t const> bytes);
struct Canonical {Json meta;Mat neutral;std::vector<FMat> motion;std::vector<int> labels;Mat tongue;std::vector<Mat> tongueDelta;explicit Canonical(std::span<uint8_t const> bytes);};
Json Fit(Canonical const& src,Rig const& rig,std::string const& hash);
