#define NOMINMAX
#include <windows.h>
#include "performance.h"
#include "frame_transport.h"
#include <Eigen/Geometry>
#include <numbers>
namespace {
std::vector<uint8_t> SharedBytes(std::filesystem::path const&p,size_t offset=0){HANDLE h=CreateFileW(p.c_str(),GENERIC_READ,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr);if(h==INVALID_HANDLE_VALUE)throw std::runtime_error("Analysis source unavailable");LARGE_INTEGER n{};if(!GetFileSizeEx(h,&n)||n.QuadPart<0||n.QuadPart>128*1024*1024){CloseHandle(h);throw std::runtime_error("Analysis source size limit");}if(offset>size_t(n.QuadPart)){CloseHandle(h);throw std::runtime_error("Analysis source offset out of range");}LARGE_INTEGER at{};at.QuadPart=offset;if(!SetFilePointerEx(h,at,nullptr,FILE_BEGIN)){CloseHandle(h);throw std::runtime_error("Analysis source seek failed");}std::vector<uint8_t>b(size_t(n.QuadPart)-offset);DWORD read=0;bool ok=ReadFile(h,b.data(),DWORD(b.size()),&read,nullptr)!=FALSE;CloseHandle(h);if(!ok||read!=b.size())throw std::runtime_error("Analysis source short read");return b;}
Json Values(Eigen::VectorXd const&v){Json a=Json::array();for(auto x:v)a.push_back(x);return a;}
Json Quat(Eigen::Matrix3d const&r){Eigen::Quaterniond q(r);q.normalize();return Json::array({q.x(),q.y(),q.z(),q.w()});}
struct Solver {
 Mat h;Json info;Eigen::VectorXd prev;std::vector<int>mask,ids;
 Solver(Mat H,Json i):h(std::move(H)),info(std::move(i)),prev(Eigen::VectorXd::Zero(h.rows())),mask(info.at("mask").get<std::vector<int>>()),ids(info.at("ids").get<std::vector<int>>()){}
 Eigen::VectorXd bounded(Eigen::VectorXd const&rhs,Eigen::VectorXd const&upper){
  int n=int(h.rows());Eigen::VectorXd x=prev.cwiseMax(0).cwiseMin(upper);std::vector<int>bound(n);for(int i=0;i<n;i++)bound[i]=x[i]<=1e-12?-1:x[i]>=upper[i]-1e-12?1:0;
  for(int iter=0;iter<1024;iter++){
   std::vector<int>free;for(int i=0;i<n;i++)if(!bound[i])free.push_back(i);
   Eigen::VectorXd gradient=h*x-rhs;
   if(!free.empty()){
    Mat H(free.size(),free.size());Eigen::VectorXd g(free.size());for(size_t i=0;i<free.size();i++){g[i]=-gradient[free[i]];for(size_t j=0;j<free.size();j++)H(i,j)=h(free[i],free[j]);}
    Eigen::VectorXd p=H.llt().solve(g);double alpha=1;int hit=-1,side=0;
    for(size_t j=0;j<free.size();j++){int i=free[j];double a=p[j]>0?(upper[i]-x[i])/p[j]:p[j]<0?-x[i]/p[j]:2;if(a<alpha){alpha=std::max(0.,a);hit=i;side=p[j]>0?1:-1;}}
    for(size_t j=0;j<free.size();j++)x[free[j]]+=alpha*p[j];
    if(hit>=0){bound[hit]=side;x[hit]=side>0?upper[hit]:0;continue;}
   }
   gradient=h*x-rhs;double worst=1e-8;int release=-1;
   for(int i=0;i<n;i++){double violation=bound[i]<0?-gradient[i]:bound[i]>0?gradient[i]:0;if(violation>worst){worst=violation;release=i;}}
   if(release<0)return x.cwiseMax(0).cwiseMin(upper);bound[release]=0;
  }throw std::runtime_error("Blendshape bounded solve did not converge");
 }
 Eigen::VectorXd solve(Eigen::VectorXd const&projected){Eigen::VectorXd rhs=projected+double(info.at("temporal"))*prev,upper=Eigen::VectorXd::Ones(h.rows());auto x=bounded(rhs,upper);for(auto const&pair:info.at("cancel")){int i=pair[0],j=pair[1];upper[x[i]>=x[j]?j:i]=1e-10;}if(!info.at("cancel").empty())x=bounded(rhs,upper);prev=x;Eigen::VectorXd out=Eigen::VectorXd::Zero(info.at("names").size());for(size_t i=0;i<ids.size();i++)out[ids[i]]=x[i];return out;}

};
}
struct InferenceEngine::Impl {
 std::filesystem::path assets;DirectMLMonitor gpu;Ort::Session session;Json meta;std::map<std::string,Mat>matrices;std::vector<float> silentLatents;
 Impl(std::filesystem::path const&p):assets(p),session(CreateDirectMLSession(p/"network.onnx",&gpu)),silentLatents(1024){
  auto b=ReadBytes(p/"inference-data.bin");if(b.size()<12||memcmp(b.data(),"MLA2FI01",8))throw std::runtime_error("Inference data header");uint32_t n;memcpy(&n,b.data()+8,4);if(n>b.size()-12)throw std::runtime_error("Inference header length");meta=Json::parse(b.begin()+12,b.begin()+12+n);if(meta.value("format",std::string())!="ml-a2f-projected-v1")throw std::runtime_error("Projected inference asset version mismatch");size_t at=12+n;
  for(auto const&entry:meta.at("arrays").items()){int r=entry.value()[0],c=entry.value()[1];if(r<1||c<1||uint64_t(r)*c>10000000||size_t(r)*c*8>b.size()-at)throw std::runtime_error("Inference matrix dimensions");Mat m(r,c);memcpy(m.data(),b.data()+at,r*c*8);at+=r*c*8;matrices[entry.key()]=std::move(m);}if(at!=b.size())throw std::runtime_error("Inference trailing bytes");

  // The leading window produces no frames. Its all-zero input only seeds
  // the recurrent state, so reuse the same model output for each utterance.
  std::vector<float> silence(16000);
  window(silence,silentLatents);
 }
 std::vector<Ort::Value> window(std::vector<float>&audio,std::vector<float>&latents, std::span<const FacialCondition> conditioning={}, int first=0){
  std::array<float,3>identity={1,0,0};std::array<float,300>emotion{};
  if(!conditioning.empty()){
   for(int k=0;k<30;k++){
    const int index=std::clamp(first+k,0,int(conditioning.size())-1);
    std::copy_n(conditioning[index].begin(),10,emotion.begin()+10*k);
   }
  }
  std::array<int64_t,2>as={1,16000},is={1,3};std::array<int64_t,3>es={1,30,10};std::array<int64_t,4>ls={2,2,1,256};auto mem=Ort::MemoryInfo::CreateCpu(OrtArenaAllocator,OrtMemTypeDefault);std::vector<Ort::Value>v;
  v.push_back(Ort::Value::CreateTensor<float>(mem,audio.data(),audio.size(),as.data(),as.size()));v.push_back(Ort::Value::CreateTensor<float>(mem,identity.data(),identity.size(),is.data(),is.size()));v.push_back(Ort::Value::CreateTensor<float>(mem,emotion.data(),emotion.size(),es.data(),es.size()));v.push_back(Ort::Value::CreateTensor<float>(mem,latents.data(),latents.size(),ls.data(),ls.size()));char const*in[]={"window","identity","emotion","input_latents"};char const*out[]={"skin_latent","tongue_latent","jaw_eyes","output_latents"};auto result=[&] {
   try { return session.Run(Ort::RunOptions{nullptr},in,v.data(),4,out,4); }
   catch (std::exception const& e) { RaiseDirectMLFailure(*gpu,false,e.what()); }
  }();
  size_t expected[]={30*512,30*512,30*19,1024};for(int i=0;i<4;i++)if(result[i].GetTensorTypeAndShapeInfo().GetElementCount()!=expected[i]||result[i].GetTensorTypeAndShapeInfo().GetElementType()!=ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT)throw std::runtime_error("Projected network output shape/type changed");std::copy_n(result[3].GetTensorData<float>(),1024,latents.begin());return result;
 }
};
InferenceEngine::InferenceEngine(std::filesystem::path const&p):impl(std::make_unique<Impl>(p)){}
InferenceEngine::~InferenceEngine()=default;
Json InferenceEngine::infer(std::vector<float>pcm,std::function<bool()>const&cancelled,std::function<void(Json)>const&publish,std::function<bool(std::vector<float>&)>const&refill,std::span<const FacialCondition> conditioning){
 if((pcm.empty()&&!refill)||pcm.size()>16000*600)throw std::runtime_error("Speech duration must be at most ten minutes");auto started=Clock::now();auto&I=*impl;auto cfg=I.meta.at("config");Solver skin(I.matrices.at("skin_h"),I.meta.at("solvers").at("skin")),tongue(I.matrices.at("tongue_h"),I.meta.at("solvers").at("tongue"));
 Eigen::Matrix3d basis;Vec offset;auto tr=I.meta.at("source_to_game");for(int i=0;i<3;i++){offset[i]=tr.at("translation")[i];for(int j=0;j<3;j++)basis(i,j)=tr.at("basis")[i][j];}double scale=tr.at("scale");Mat const&jn=I.matrices.at("jaw");Vec ca=jn.colwise().mean().transpose();Mat centered=jn.rowwise()-ca.transpose();double la=1-std::pow(.5,(1./60)/double(cfg.at("lower_face_smoothing"))),ua=1-std::pow(.5,(1./60)/double(cfg.at("upper_face_smoothing")));Eigen::VectorXd lo1,lo2,up1,up2;
 Json names=Json::array();for(auto const&name:skin.info.at("names"))if(name!="tongueOut")names.push_back(name);for(auto const&name:tongue.info.at("names"))names.push_back(name);Json frames=Json::array();std::vector<float> latents=I.silentLatents,window(16000);int frameIndex=0;
 bool done=!refill;size_t published=0;auto waiting=Clock::now();
 for(int start=-8000;;start+=8000){
  while(refill&&!done&&int(pcm.size())<std::max(1,start+16000)){if(cancelled&&cancelled())throw std::runtime_error("Inference cancelled");auto before=pcm.size();done=refill(pcm);if(pcm.size()>16000*600)throw std::runtime_error("Streaming duration exceeds ten minutes");if(pcm.size()!=before)waiting=Clock::now();if(Millis(waiting)>30000)throw std::runtime_error("Inference PCM stream stalled");if(!done&&int(pcm.size())<std::max(1,start+16000))std::this_thread::sleep_for(std::chrono::milliseconds(10));}
  if(done&&(pcm.empty()||start+4000>=int(pcm.size())))break;if(cancelled&&cancelled())throw std::runtime_error("Inference cancelled");std::fill(window.begin(),window.end(),0);for(int i=std::max(start,0);i<std::min(start+16000,int(pcm.size()));i++)window[i-start]=pcm[i];// The 30 model rows cover the middle half-second of this window.
  auto result=I.window(window,latents,conditioning,(start+4000)*60/16000);auto skinLatent=result[0].GetTensorData<float>();auto tongueLatent=result[1].GetTensorData<float>();auto jawEyes=result[2].GetTensorData<float>();
  for(int k=0;k<30;k++){int sample=start+4000+k*16000/60;if(sample<0||sample>=int(pcm.size()))continue;auto p=jawEyes+k*19;Eigen::VectorXd sk=Eigen::Map<Eigen::VectorXf const>(skinLatent+k*512,512).cast<double>();
   // Project each region before its linear temporal filter; the bounded solver is unchanged.
   Eigen::VectorXd low=I.matrices.at("lower_projection")*sk+I.matrices.at("lower_offset").col(0),up=I.matrices.at("upper_projection")*sk+I.matrices.at("upper_offset").col(0);
   if(lo1.size()==0){lo1=lo2=low;up1=up2=up;}else{lo1+=(low-lo1)*la;lo2+=(lo1-lo2)*la;up1+=(up-up1)*ua;up2+=(up1-up2)*ua;}auto sw=skin.solve(lo2+up2);
   Eigen::VectorXd tk=Eigen::Map<Eigen::VectorXf const>(tongueLatent+k*512,512).cast<double>();auto tw=tongue.solve(I.matrices.at("tongue_projection")*tk+I.matrices.at("tongue_offset").col(0));
   Mat target=jn+Eigen::Map<FMat const>(p,5,3).cast<double>();Vec cb=target.colwise().mean().transpose();Eigen::Matrix3d h=centered.transpose()*(target.rowwise()-cb.transpose());Eigen::JacobiSVD<Eigen::Matrix3d>svd(h,Eigen::ComputeFullU|Eigen::ComputeFullV);Eigen::Matrix3d v=svd.matrixV(),r=v*svd.matrixU().transpose();if(r.determinant()<0){v.col(2)*=-1;r=v*svd.matrixU().transpose();}Vec t=cb-r*ca;Eigen::Matrix3d gr=basis*r*basis.transpose();Vec gt=scale*basis*t+offset-gr*offset;Json eyes;
   for(int side=0;side<2;side++){auto sac=I.matrices.at("saccade").row((frameIndex/2)%5000);double x=(p[15+side*2]+double(cfg.at("saccade_strength"))*sac[0])*std::numbers::pi/180,y=(p[16+side*2]+double(cfg.at("saccade_strength"))*sac[1])*std::numbers::pi/180;Eigen::Matrix3d er=(Eigen::AngleAxisd(y,Vec::UnitY())*Eigen::AngleAxisd(x,Vec::UnitX())).toRotationMatrix();eyes[side?"left":"right"]=Quat(basis*er*basis.transpose());}
   Json weights=Json::array();for(int i=0;i<sw.size();i++)if(skin.info.at("names")[i]!="tongueOut")weights.push_back(sw[i]);for(auto x:tw)weights.push_back(x);frames.push_back({{"time_ms",sample/16.},{"weights",weights},{"jaw",{{"q",Quat(gr)},{"t",Values(gt)}}},{"eyes",eyes}});frameIndex++;
  }
  if(publish&&frames.size()>published){Json chunk=Json::array();for(size_t i=published;i<frames.size();i++)chunk.push_back(std::move(frames[i]));published=frames.size();publish({{"format","ml-audio2face-v1"},{"profile",I.meta.at("profile")},{"channels",names},{"frames",std::move(chunk)},{"sample_rate",16000},{"sample_count",done?pcm.size():size_t(16000*600)},{"duration_ms",done?pcm.size()/16.:600000.},{"audio_sha256",std::string(64,'0')},{"partial",true}});frames.clear();published=0;}
 }
 Json timeline={{"format","ml-audio2face-v1"},{"profile",I.meta.at("profile")},{"channels",names},{"frames",std::move(frames)},{"sample_rate",16000},{"sample_count",pcm.size()},{"duration_ms",pcm.size()/16.},{"audio_sha256",Sha256({reinterpret_cast<uint8_t const*>(pcm.data()),pcm.size()*4})},{"source",{{"backend","native-onnx-directml"},{"model","Audio2Face-3D-v3.2-Claire"}}}};
 return {{"timeline",std::move(timeline)},{"inference_ms",Millis(started)}};
}
void InferenceService::start(){std::thread([this]{run();}).detach();}
void InferenceService::run(){try{auto begin=Clock::now();InferenceEngine engine(assets);engine.infer(std::vector<float>(1600));{std::lock_guard l(mutex);state="ready";warmupMs=Millis(begin);}for(;;){Job job;{std::unique_lock l(mutex);cv.wait(l,[&]{return !queue.empty();});job=std::move(queue.front());queue.pop_front();}Json result;try{std::vector<uint8_t>b;if(!job.bytes.empty())b.assign(job.bytes.begin(),job.bytes.end());else if(!job.source.value("stream",false))b=ReadBytes(std::filesystem::u8path(job.source.at("path").get<std::string>())); auto publish=[&](Json chunk){std::vector<std::string> encoded;encoded.reserve(chunk["frames"].size());for(auto const&frame:chunk["frames"])encoded.push_back(FrameTransport::Pack(frame));chunk["frames"]=Json::array();std::lock_guard l(mutex);if(!results.contains(job.id))return;auto&pending=pendingFrames[job.id];for(auto&frame:encoded)pending.push_back(std::move(frame));results[job.id]={{"id",job.id},{"state","streaming"},{"timeline",std::move(chunk)}};};
 if(job.source.value("stream",false)){
 auto path=std::filesystem::u8path(job.source.at("path").get<std::string>());auto statusPath=path;statusPath+=".json";std::string identity=job.source.at("identity");size_t committedCount=0;
 auto refill=[&](std::vector<float>&out)->bool{auto header=Json::parse(SharedBytes(statusPath));if(header.at("identity")!=identity)throw std::runtime_error("PCM stream identity changed");size_t count=header.at("samples");bool done=header.at("finished");if(count>48000*600)throw std::runtime_error("PCM stream exceeds duration limit");if(count==committedCount&&!done)return false;if(count<committedCount)throw std::runtime_error("PCM stream moved backwards");committedCount=count;size_t end=done?(count+2)/3:count>72?(count-72)/3:0;if(end<out.size())throw std::runtime_error("PCM stream moved backwards");size_t first=out.size()*3;size_t base=first>96?first-96:0;base-=base%3;auto bytes=SharedBytes(path,base*2);if((count-base)*2>bytes.size())throw std::runtime_error("PCM stream shorter than committed count");AudioData a;a.rate=48000;a.samples.resize(count-base);for(size_t i=base;i<count;i++){int16_t v;memcpy(&v,bytes.data()+(i-base)*2,2);a.samples[i-base]=v/32768.f;}auto converted=Resample16k(a);for(size_t i=out.size();i<end;i++)out.push_back(converted.at(i-base/3));return done;};

 result=engine.infer({},[&]{return job.cancelled->load();},publish,refill);result["timeline"]["partial"]=false;
 }else{auto audio=DecodeAudio(b,assets);result=engine.infer(Resample16k(audio),[&]{return job.cancelled->load();},publish);result["timeline"]["partial"]=false;}result["state"]="ready";}catch(std::exception const&e){
    if (!job.cancelled->load()) RecordInferenceFailure(e,assets,false);
    result={{"state","failed"},{"detail",e.what()}};}std::lock_guard l(mutex);if(results.contains(job.id)){result["id"]=job.id;results[job.id]=std::move(result);}}}catch(std::exception const&e){
    RecordInferenceFailure(e,assets,true);
    std::lock_guard l(mutex);state="failed";error=e.what();for(auto&[id,r]:results)r={{"id",id},{"state","failed"},{"detail",error}};queue.clear();}}
uint64_t InferenceService::prepare(std::string_view bytes,Json source){if(bytes.size()>32*1024*1024)throw std::runtime_error("Audio size exceeds 32 MiB");if(bytes.empty()&&(!source.contains("path")||!source["path"].is_string()))throw std::runtime_error("Audio bytes or path required");std::lock_guard l(mutex);if(state=="failed")throw std::runtime_error(error);if(results.size()>=4)throw std::runtime_error("Inference queue full");auto id=++nextId;auto token=std::make_shared<std::atomic_bool>(false);tokens[id]=token;pendingFrames.try_emplace(id);results[id]={{"id",id},{"state","preparing"}};queue.push_back({id,std::string(bytes),source,token});cv.notify_one();return id;}
Json InferenceService::poll(uint64_t id){return Json::parse(pollText(id,false));}
std::string InferenceService::pollText(uint64_t id,bool compact){
 Json result;std::vector<std::string> frames;
 {
  std::lock_guard l(mutex);auto it=results.find(id);
  if(it==results.end())result={{"id",id},{"state","missing"}};
  else if(it->second.at("state")=="preparing")result=it->second;
  else {
   auto pending=pendingFrames.find(id);
   if(pending!=pendingFrames.end()&&it->second.contains("timeline")){
    result=it->second;auto&q=pending->second;frames.reserve(std::min(size_t(32),q.size()));
    for(size_t i=0;i<32&&!q.empty();++i){frames.push_back(std::move(q.front()));q.pop_front();}
    if(!q.empty()||it->second.at("state")=="streaming"){
     result["state"]="streaming";result["timeline"]["partial"]=true;
     if(frames.empty())result.erase("timeline");
    }else {pendingFrames.erase(pending);results.erase(it);tokens.erase(id);}
   }else {result=std::move(it->second);results.erase(it);pendingFrames.erase(id);tokens.erase(id);}
  }
 }
 // Serialization/concatenation stays outside the producer lock. Numeric frame
 // serialization already ran on the inference worker, never on the game thread.
 return FrameTransport::Reply(std::move(result),frames,compact);
}
void InferenceService::cancel(uint64_t id){std::lock_guard l(mutex);if(tokens.contains(id))tokens.at(id)->store(true);tokens.erase(id);results.erase(id);pendingFrames.erase(id);std::erase_if(queue,[&](Job const&j){return j.id==id;});}
void InferenceService::reset(){std::lock_guard l(mutex);for(auto&[id,t]:tokens)t->store(true);tokens.clear();results.clear();pendingFrames.clear();queue.clear();}
Json InferenceService::status(){std::lock_guard l(mutex);return {{"state",state},{"detail",error},{"warmup_ms",warmupMs},{"outstanding",results.size()},{"queued",queue.size()}};}
