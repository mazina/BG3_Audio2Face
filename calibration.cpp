#include "calibration.h"
#include <numeric>
#include <set>
#include <array>
#include "dragonborn_mapping.h"
namespace {
struct ByteReader {std::span<uint8_t const> data;bool read(char*out,size_t n){if(n>data.size())return false;memcpy(out,data.data(),n);data=data.subspan(n);return true;}int peek()const{return data.empty()?EOF:int(data[0]);}};
template<class M>void ReadMatrix(ByteReader&f,M&m,int rows,int cols){m.resize(rows,cols);if(!f.read(reinterpret_cast<char*>(m.data()),std::streamsize(rows)*cols*sizeof(typename M::Scalar)))throw std::runtime_error("Short canonical data");}
struct KD {
 struct Node{int point,left=-1,right=-1,axis=0;};Mat const&p;std::vector<Node>nodes;std::vector<int>ids;
 KD(Mat const&points,std::vector<int> pool):p(points),ids(std::move(pool)){nodes.reserve(ids.size());if(ids.size()<8)throw std::runtime_error("Insufficient correspondence points");build(0,int(ids.size()),0);}
 int build(int begin,int end,int axis){if(begin==end)return -1;int mid=(begin+end)/2;std::nth_element(ids.begin()+begin,ids.begin()+mid,ids.begin()+end,[&](int a,int b){return p(a,axis)<p(b,axis);});int n=int(nodes.size());nodes.push_back({ids[mid],-1,-1,axis});int l=build(begin,mid,(axis+1)%3),r=build(mid+1,end,(axis+1)%3);nodes[n].left=l;nodes[n].right=r;return n;}
 using Nearest=std::array<std::pair<double,int>,8>;
 void visit(int n,Vec const&q,Nearest&best)const{if(n<0)return;auto const&node=nodes[n];double d=(p.row(node.point).transpose()-q).squaredNorm();auto value=std::make_pair(d,node.point);if(value<best.back()){best.back()=value;std::sort(best.begin(),best.end());}double dx=q[node.axis]-p(node.point,node.axis);int near=dx<0?node.left:node.right,far=dx<0?node.right:node.left;visit(near,q,best);if(dx*dx<=best.back().first)visit(far,q,best);}
 Nearest query(Vec const&q)const{Nearest a;for(auto&v:a)v={std::numeric_limits<double>::infinity(),-1};visit(0,q,a);return a;}
};
std::vector<int> Labels(Mat const&w,std::vector<std::string>const&names){std::array<std::string,6>prefix={"upperlip_","lowerlip_","eye_l_upperlid","eye_l_lowerlid","eye_r_upperlid","eye_r_lowerlid"};std::vector<int>labels(w.rows(),-1);for(int v=0;v<w.rows();v++){double maximum=.2;for(int g=0;g<6;g++){double total=0;for(int b=0;b<w.cols();b++)if(names[b].starts_with(prefix[g]))total+=w(v,b);if(total>maximum){maximum=total;labels[v]=g;}}}return labels;}
Json Vector(Eigen::Ref<Eigen::VectorXd const>v){Json j=Json::array();for(int i=0;i<v.size();i++)j.push_back(v[i]);return j;}
Json Rows(Mat const&m){Json j=Json::array();for(int i=0;i<m.rows();i++)j.push_back(Vector(m.row(i).transpose()));return j;}
Eigen::Matrix3d Cross(Vec const&v){Eigen::Matrix3d a;a<<0,-v.z(),v.y(),v.z(),0,-v.x(),-v.y(),v.x(),0;return a;}
Eigen::Matrix3d Rotation(Vec const&v){double a=v.norm();return a<1e-12?Eigen::Matrix3d::Identity():Eigen::AngleAxisd(a,v/a).toRotationMatrix();}
// Model-space exponential coordinates. The right Jacobian keeps the least-squares
// derivative exact away from zero rather than fitting a small-angle surrogate.
Eigen::Matrix3d RightJacobian(Vec const&v){double a=v.norm();auto c=Cross(v);if(a<1e-6)return Eigen::Matrix3d::Identity()-.5*c+(1./6)*c*c;return Eigen::Matrix3d::Identity()-((1-std::cos(a))/(a*a))*c+((a-std::sin(a))/(a*a*a))*c*c;}
void FitTongue(Canonical const&s,Rig const&r,Json&out){
 const std::array<std::string,4> names={"tongue_l_01","tongue_l_02","tongue_r_01","tongue_r_02"};
 std::array<int,4> ids;std::array<Vec,4> pivots;
 for(int b=0;b<4;b++){
  ids[b]=r.index.at(names[b]);pivots[b]=r.rest.at(ids[b]).topRightCorner<3,1>();
  if(r.parents.at(ids[b])!=r.index.at("jaw"))throw std::runtime_error("Unsupported tongue hierarchy: expected jaw children");
 }
 size_t meshIndex=0;double maximum=-1;
 for(size_t i=0;i<r.meshes.size();i++){double total=0;for(int b:ids)total+=r.meshes[i].w.col(b).sum();if(total>maximum){maximum=total;meshIndex=i;}}
 auto const&mesh=r.meshes[meshIndex];std::vector<int> selected;
 for(int i=0;i<mesh.p.rows();i++){double w=0;for(int b:ids)w+=mesh.w(i,b);if(w>.2)selected.push_back(i);}
 if(selected.empty())throw std::runtime_error("No native tongue surface");
 Mat points(selected.size(),3),weights(selected.size(),4);
 for(size_t i=0;i<selected.size();i++){points.row(i)=mesh.p.row(selected[i]);for(int b=0;b<4;b++)weights(i,b)=mesh.w(selected[i],ids[b]);}
 Vec ratio;for(int a=0;a<3;a++)ratio[a]=std::clamp((points.col(a).maxCoeff()-points.col(a).minCoeff())/std::max(s.tongue.col(a).maxCoeff()-s.tongue.col(a).minCoeff(),1e-5),.25,4.);
 // Vertex centroids depend on tessellation density, not anatomical location.
 // Match the tongue extents so the active source tip maps to the target tip.
 Mat mapped=s.tongue.rowwise()-s.tongue.colwise().minCoeff();mapped.array().rowwise()*=ratio.transpose().array();mapped.rowwise()+=points.colwise().minCoeff();
 std::vector<int>pool(mapped.rows());std::iota(pool.begin(),pool.end(),0);KD tree(mapped,std::move(pool));
 std::vector<KD::Nearest>nearest(points.rows());Mat nearWeights(points.rows(),8);
 for(int i=0;i<points.rows();i++){nearest[i]=tree.query(points.row(i).transpose());for(int k=0;k<8;k++)nearWeights(i,k)=1/std::max(nearest[i][k].first,1e-8);nearWeights.row(i)/=nearWeights.row(i).sum();}
 // Scale translation parameters by tongue length, keeping the regularizer and
 // numerical conditioning independent of the target head's absolute size.
 const double unit=(points.colwise().maxCoeff()-points.colwise().minCoeff()).norm()/6.;
 const double ridge=.1*unit*unit;
 auto predict=[&](Eigen::VectorXd const&x,Mat*jacobian)->Mat{
  std::array<Eigen::Matrix3d,4> rotations,jr;
  for(int b=0;b<4;b++){Vec v=x.segment<3>(b*6+3);rotations[b]=Rotation(v);jr[b]=RightJacobian(v);}
  Mat result=Mat::Zero(points.rows(),3);
  if(jacobian)jacobian->setZero(points.rows()*3,24);
  for(int i=0;i<points.rows();i++)for(int b=0;b<4;b++){
   Vec lever=points.row(i).transpose()-pivots[b];double w=weights(i,b);
   result.row(i)+=(w*((rotations[b]-Eigen::Matrix3d::Identity())*lever+unit*x.segment<3>(b*6))).transpose();
   if(jacobian){jacobian->block<3,3>(i*3,b*6)=w*unit*Eigen::Matrix3d::Identity();jacobian->block<3,3>(i*3,b*6+3)=-w*rotations[b]*Cross(lever)*jr[b];}
  }
  return result;
 };
 Mat normal=weights.transpose()*weights;normal.diagonal().array()+=.1;Eigen::LLT<Mat>initial(normal);
 for(size_t c=0;c<s.tongueDelta.size();c++){
  Mat target=Mat::Zero(points.rows(),3);
  for(int i=0;i<points.rows();i++)for(int k=0;k<8;k++)for(int a=0;a<3;a++)target(i,a)+=nearWeights(i,k)*s.tongueDelta[c](nearest[i][k].second,a)*ratio[a];
  Mat translations=initial.solve(weights.transpose()*target);Eigen::VectorXd x=Eigen::VectorXd::Zero(24);
  for(int b=0;b<4;b++)x.segment<3>(b*6)=translations.row(b).transpose()/unit;
  for(int iteration=0;iteration<32;iteration++){
   Mat jacobian;Mat residual=predict(x,&jacobian)-target;
   Eigen::Map<Eigen::VectorXd const> error(residual.data(),residual.size());
   Mat h=jacobian.transpose()*jacobian;h.diagonal().array()+=ridge;
   Eigen::VectorXd gradient=jacobian.transpose()*error+ridge*x;
   Eigen::VectorXd step=-h.llt().solve(gradient);
   if(!step.allFinite())throw std::runtime_error("Non-finite tongue fit");
   if(step.norm()<1e-7)break;
   double objective=residual.squaredNorm()+ridge*x.squaredNorm();bool improved=false;
   for(double alpha=1;alpha>=1./128;alpha*=.5){Eigen::VectorXd trial=x+alpha*step;double value=(predict(trial,nullptr)-target).squaredNorm()+ridge*trial.squaredNorm();if(value<objective){x=trial;improved=true;break;}}
   if(!improved)break;
  }
  if(!x.allFinite())throw std::runtime_error("Non-finite tongue recipe");
  std::string name=s.meta.at("tongue_names")[c];
  for(int b=0;b<4;b++){out["tongue_controls"][name][names[b]]=Vector(unit*x.segment<3>(b*6));out["tongue_rotations"][name][names[b]]=Vector(x.segment<3>(b*6+3));}
 }
}

}
Canonical::Canonical(std::span<uint8_t const> bytes){ByteReader f{bytes};char magic[8];uint32_t length;if(!f.read(magic,8)||memcmp(magic,"MLA2FC01",8)||!f.read(reinterpret_cast<char*>(&length),4)||length>1024*1024)throw std::runtime_error("Invalid canonical asset");std::string text(length,'\0');if(!f.read(text.data(),length))throw std::runtime_error("Short canonical header");meta=Json::parse(text);int nv=meta.at("vertices"),na=meta.at("anchor_count");if(nv<=0||nv>100000||na<=0||na>256)throw std::runtime_error("Canonical dimensions");ReadMatrix(f,neutral,nv,na);for(size_t k=0;k<meta.at("channels").size();k++){FMat m;ReadMatrix(f,m,nv,na);motion.push_back(std::move(m));}labels.resize(nv);if(!f.read(reinterpret_cast<char*>(labels.data()),nv*4))throw std::runtime_error("Canonical labels");ReadMatrix(f,tongue,meta.at("tongue_vertices"),3);for(size_t k=0;k<meta.at("tongue_names").size();k++){Mat m;ReadMatrix(f,m,tongue.rows(),3);tongueDelta.push_back(std::move(m));}if(f.peek()!=EOF)throw std::runtime_error("Canonical trailing data");}
Json Fit(Canonical const&s,Rig const&original,std::string const&hash){
 const bool dragonborn=!original.index.contains("jaw")&&original.index.contains("jaw_m");
 std::map<std::string,int> mappedIndex;
 if(dragonborn){
  mappedIndex=original.index;
  for(auto const&[alias,target]:DragonbornAliases()){
   auto it=original.index.find(target);
   if(it==original.index.end())throw std::runtime_error("Dragonborn mapping target missing: "+target);
   mappedIndex[alias]=it->second;
  }
 }
 auto const&r=original;
 auto const& index=dragonborn?mappedIndex:original.index;
 auto const&m=r.meshes[r.head];auto bones=s.meta.at("bones").get<std::vector<std::string>>();auto anchors=s.meta.at("anchors").get<std::vector<std::string>>();auto channels=s.meta.at("channels").get<std::vector<std::string>>();auto ids=s.meta.at("ids").get<std::vector<int>>();if(dragonborn){std::set<int>seen;std::erase_if(bones,[&](auto const&n){return !seen.insert(index.at(n)).second;});}
 int nb=int(bones.size()),nv=int(m.p.rows());
 Mat target(ids.size(),3);for(size_t i=0;i<ids.size();i++)target.row(i)=r.rest.at(index.at(anchors.at(ids[i]))).topRightCorner<3,1>().transpose();Vec centre=target.colwise().mean().transpose();target.rowwise()-=centre.transpose();Mat warped=s.neutral*target;warped.rowwise()+=centre.transpose();FMat target32=target.cast<float>();
 auto labels=Labels(m.w,r.names);std::vector<KD::Nearest>neighbors(nv);Mat nearweights(nv,8);
 for(int group=-1;group<6;group++){if(std::find(labels.begin(),labels.end(),group)==labels.end())continue;std::vector<int>pool;for(int i=0;i<warped.rows();i++)if(group<0||s.labels[i]==group)pool.push_back(i);KD tree(warped,std::move(pool));for(int i=0;i<nv;i++)if(labels[i]==group){neighbors[i]=tree.query(m.p.row(i).transpose());for(int k=0;k<8;k++)nearweights(i,k)=1/std::max(neighbors[i][k].first,1e-8);nearweights.row(i)/=nearweights.row(i).sum();}}
 Mat Y=Mat::Zero(nv,channels.size()*3);
 for(size_t c=0;c<channels.size();c++){FMat moved=s.motion[c]*target32;for(int i=0;i<nv;i++)for(int k=0;k<8;k++)for(int a=0;a<3;a++)Y(i,c*3+a)+=nearweights(i,k)*double(moved(neighbors[i][k].second,a));}
 Mat D(r.names.size(),nb);for(int j=0;j<nb;j++)D.col(j)=r.descendants(index.at(bones[j]));Mat B=m.w*D;
 std::set<std::pair<int,int>>edges;for(auto const&t:m.tri)for(int j=0;j<3;j++){int a=t[j],b=t[(j+1)%3];if(a>b)std::swap(a,b);edges.emplace(a,b);}std::vector<Eigen::Triplet<double>>trip;for(auto[a,b]:edges){trip.emplace_back(a,a,1);trip.emplace_back(b,b,1);trip.emplace_back(a,b,-1);trip.emplace_back(b,a,-1);}Eigen::SparseMatrix<double>L(nv,nv);L.setFromTriplets(trip.begin(),trip.end());Mat SB=B+2*(L*B);Mat H=B.transpose()*SB;H.diagonal().array()+=.1;Eigen::LLT<Mat>llt(H);if(llt.info()!=Eigen::Success)throw std::runtime_error("Calibration factorization failed");auto project=[&](Mat const&y)->Mat{Mat right=B.transpose()*(y+2*(L*y));return llt.solve(right);};Mat X=project(Y);
 Json out;out["format"]="ml-native-head-adapter-v1";out["algorithm"]="native-head-auto-v3";out["model_sha256"]=hash;out["head_mesh"]=m.name;out["source_profile"]=s.meta.at("source_profile");out["bones"]=bones;
 if(dragonborn){out["algorithm"]="native-head-dragonborn-v1";out["tongue_enabled"]=false;
  for(auto const&n:bones)out["bone_targets"][n]=original.names.at(index.at(n));
  for(auto n:{"eye_l","eye_r"})out["bone_targets"][n]=n;
 }
 auto bindNames=bones;for(auto n:{"eye_l","eye_r"})bindNames.push_back(n);
 if(!dragonborn)for(auto n:{"lower_teeth","tongue_l_01","tongue_l_02","tongue_r_01","tongue_r_02"})bindNames.push_back(n);auto jawDesc=r.descendants(index.at("jaw"));for(auto const&n:bindNames){int i=index.at(n);auto const&w=r.rest[i];Eigen::Quaterniond q(w.topLeftCorner<3,3>());q.normalize();out["binds"][n]={{"p",Vector(w.topRightCorner<3,1>())},{"q",{q.x(),q.y(),q.z(),q.w()}},{"jaw_child",jawDesc[i]!=0}};}
 for(size_t c=0;c<channels.size();c++)for(int b=0;b<nb;b++)out["controls"][channels[c]][bones[b]]=Vector(X.block(b,c*3,1,3).transpose());
 for(auto n:{"jaw","eye_l","eye_r"}){Eigen::VectorXd w=m.w*r.descendants(index.at(n));Vec pivot=r.rest[index.at(n)].topRightCorner<3,1>();Mat y=m.p.rowwise()-pivot.transpose();y.array().colwise()*=w.array();out["rigid"][n]={{"vectors",Rows(project(y))},{"weights",Vector(project(w).col(0))}};}
 double eyeDistance=(r.rest[index.at("eye_l")].topRightCorner<3,1>()-r.rest[index.at("eye_r")].topRightCorner<3,1>()).norm();out["scale"]=eyeDistance/s.meta.at("source_eye_distance").get<double>();
 if(dragonborn)out["tongue_controls"]=Json::object();else FitTongue(s,r,out);
 out["source_jaw_pivot"]=s.meta.at("source_jaw_pivot");if(!X.allFinite())throw std::runtime_error("Non-finite calibration solution");return out;
}
