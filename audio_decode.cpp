#define NOMINMAX
#include "performance.h"
#include "vendor/ww2ogg/wwriff.h"
#define STB_VORBIS_NO_STDIO
#include "vendor/stb_vorbis.c"
#include <numbers>
#include <array>
#include <sstream>
namespace {
uint16_t U16(std::span<uint8_t const>b,size_t i){if(i+2>b.size())throw std::runtime_error("Short audio header");return b[i]|uint16_t(b[i+1])<<8;}
uint32_t U32(std::span<uint8_t const>b,size_t i){return U16(b,i)|uint32_t(U16(b,i+2))<<16;}
AudioData Vorbis(std::span<uint8_t const>b){int error=0;stb_vorbis*v=stb_vorbis_open_memory(b.data(),int(b.size()),&error,nullptr);if(!v)throw std::runtime_error("Vorbis decode error "+std::to_string(error));auto info=stb_vorbis_get_info(v);AudioData a;a.rate=info.sample_rate;try{if(info.channels<1||info.channels>8||a.rate<8000||a.rate>192000)throw std::runtime_error("Unsupported audio layout");std::vector<float>buffer(4096*info.channels);for(;;){int n=stb_vorbis_get_samples_float_interleaved(v,info.channels,buffer.data(),int(buffer.size()));if(!n)break;if(a.samples.size()+n>size_t(a.rate)*600)throw std::runtime_error("Audio duration exceeds ten minutes");for(int i=0;i<n;i++){double x=0;for(int c=0;c<info.channels;c++)x+=buffer[i*info.channels+c];a.samples.push_back(float(x/info.channels));}}}catch(...){stb_vorbis_close(v);throw;}stb_vorbis_close(v);return a;}
}
AudioData DecodeAudio(std::span<uint8_t const>b,std::filesystem::path const&assets){
 if(b.size()<12||b.size()>128*1024*1024)throw std::runtime_error("Invalid audio length");if(!memcmp(b.data(),"OggS",4))return Vorbis(b);
 if(memcmp(b.data(),"RIFF",4)||memcmp(b.data()+8,"WAVE",4)||uint64_t(U32(b,4))+8>b.size())throw std::runtime_error("Expected WAV or Wwise WEM");size_t fmt=0,data=0,size=0;for(size_t i=12;i+8<=b.size();){uint32_t n=U32(b,i+4);if(n>b.size()-i-8)throw std::runtime_error("Audio chunk length");if(!memcmp(b.data()+i,"fmt ",4)){if(n<16)throw std::runtime_error("Short fmt chunk");fmt=i+8;}if(!memcmp(b.data()+i,"data",4)){data=i+8;size=n;}i+=8+size_t(n)+(n&1);}if(!fmt||!data)throw std::runtime_error("Missing audio chunks");auto format=U16(b,fmt),channels=U16(b,fmt+2),bits=U16(b,fmt+14);int rate=U32(b,fmt+4);
 if(format==0xffff){try{std::string bytes(reinterpret_cast<char const*>(b.data()),b.size());Wwise_RIFF_Vorbis decoder(bytes,(assets/"packed_codebooks.bin").string(),false,false,kNoForcePacketFormat);std::ostringstream ogg(std::ios::binary|std::ios::out);decoder.generate_ogg(ogg);auto s=ogg.str();return Vorbis({reinterpret_cast<uint8_t const*>(s.data()),s.size()});}catch(Parse_error const&e){std::ostringstream s;s<<e;throw std::runtime_error(s.str());}catch(File_open_error const&e){std::ostringstream s;s<<e;throw std::runtime_error(s.str());}}
 if(channels<1||channels>8||rate<8000||rate>192000||!((format==1&&bits==16)||(format==3&&bits==32)))throw std::runtime_error("Expected PCM16 or float32 WAV");size_t stride=channels*(bits/8);if(size%stride||size/stride>size_t(rate)*600)throw std::runtime_error("Invalid PCM duration");AudioData a;a.rate=rate;a.samples.reserve(size/stride);for(size_t i=data;i<data+size;i+=stride){double x=0;for(int c=0;c<channels;c++){if(format==1)x+=int16_t(U16(b,i+c*2))/32768.;else{float v;memcpy(&v,b.data()+i+c*4,4);if(!std::isfinite(v))throw std::runtime_error("Nonfinite PCM sample");x+=v;}}a.samples.push_back(float(x/channels));}return a;
}
namespace {
struct Filter48k {
    static constexpr int radius = 72;
    std::array<double, 2 * radius + 1> weights{};
    double total = 0;

    Filter48k() {
        constexpr double cutoff = 1.0 / 3.0;
        for (int tap = -radius; tap <= radius; ++tap) {
            double x = tap * cutoff;
            double sinc = tap == 0 ? 1.0 : std::sin(std::numbers::pi * x) / (std::numbers::pi * x);
            double w = sinc * (.5 + .5 * std::cos(std::numbers::pi * tap / radius));
            weights[tap + radius] = w;
            total += w;
        }
    }
};

std::vector<float> Resample48k(std::vector<float> const& samples) {
    // A 48 kHz input advances exactly three samples per output. Every output
    // uses the same filter phase, including the zero-padded ends of the clip.
    static const Filter48k filter;
    const int count = static_cast<int>(samples.size());
    std::vector<float> out((samples.size() + 2) / 3);
    for (size_t i = 0; i < out.size(); ++i) {
        int center = static_cast<int>(i * 3);
        int first = std::max(-Filter48k::radius, -center);
        int last = std::min(Filter48k::radius, count - 1 - center);
        double sum = 0;
        for (int tap = first; tap <= last; ++tap) {
            sum += filter.weights[tap + Filter48k::radius] * samples[center + tap];
        }
        out[i] = static_cast<float>(sum / filter.total);
    }
    return out;
}
}

std::vector<float> Resample16k(AudioData const&a){
 if(a.rate==16000)return a.samples;
 if(a.rate==48000)return Resample48k(a.samples);
 size_t n=(a.samples.size()*16000+a.rate-1)/a.rate;std::vector<float>out(n);double ratio=a.rate/16000.,cutoff=std::min(1.,1/ratio),radius=24/cutoff;for(size_t i=0;i<n;i++){double center=i*ratio,sum=0,total=0;int lo=int(std::ceil(center-radius)),hi=int(std::floor(center+radius));for(int j=lo;j<=hi;j++){double x=(j-center)*cutoff;double sinc=std::abs(x)<1e-12?1:std::sin(std::numbers::pi*x)/(std::numbers::pi*x);double w=sinc*(.5+.5*std::cos(std::numbers::pi*(j-center)/radius));total+=w;if(j>=0&&j<int(a.samples.size()))sum+=w*a.samples[j];}out[i]=float(sum/total);}return out;}
