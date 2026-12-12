#include "engine.hpp"
#ifdef VAULT_TEST_HTTPS
#include "api.hpp"
#endif
#include <filesystem>
#include <iostream>
#include <fstream>

using namespace sv;
namespace fs=std::filesystem;
constexpr Count total=4*GiB+3;
constexpr Count chunk=Segments::requestSize;
constexpr Count cutoff=2*GiB+3*chunk;
static_assert(chunk==4*MiB && Segments::partSize==256*MiB);

template<class F>
void reject(F action,const char* why) {
    try { action(); }
    catch(const std::runtime_error&) { return; }
    throw std::runtime_error(why);
}

int main() try {
    string phase,expected,marker,pin,token;
    int port=0;
    require(bool(std::cin>>phase>>expected>>marker>>port>>pin>>token) && hexId(expected) &&
            hexId(marker,32) && fs::current_path().filename().string()==marker,
            "refuse non-isolated directory");
    string proof;
    std::ifstream("sentinel")>>proof;
    require(proof==marker && fs::is_directory("segments") && !fs::is_symlink("segments"),
            "missing local isolation marker");
    Segments data{"segments",total,expected};
    const Count from=data.offset();
    if(phase=="first" || phase=="resume") {
        const Count stop=phase=="first"?cutoff:total;
        require(from==(phase=="first"?0:cutoff),"wrong process restart offset");
        if(from) {
            reject([&]{data.append(from-chunk,"x");},"duplicate range accepted");
            reject([&]{data.append(from+1,"x");},"gap accepted");
            require(data.offset()==from,"failed append changed progress");
        }
#ifdef VAULT_TEST_HTTPS
        Api api{"127.0.0.1",port,pin,token};
        Json game={{"id",string(32,'1')},{"sha256",expected},{"size",total}};
#endif
        Count requests=0;
        for(Count pos=from;pos<stop;) {
            const Count n=std::min(chunk,stop-pos);
#ifdef VAULT_TEST_HTTPS
            auto block=api.range(game,pos,n);
#else
            string block(n,'\0');
            for(Count i=0;i<std::min<Count>(8,n);++i)block[i]=char((pos/chunk)>>(8*i));
#endif
            require(block.size()==n,"short body");
            data.append(pos,block);
            pos+=n;
            ++requests;
            if(!(pos%GiB))std::cout<<"written="<<pos<<std::endl;
        }
        require(data.offset()==stop,"wrong stop offset");
        if(phase=="first")reject([&]{data.verify([](Count){});},"accepted partial content");
        std::cout<<phase<<" offset="<<from<<" end="<<stop<<" requests="<<requests<<std::endl;
    } else if(phase=="check") {
        require(from==total && fs::exists("segments/other.part"),"restart lost complete object");
        for(Count i=0;i<17;++i)
            require(length(data.part(i))==(i<16?Segments::partSize:3),"segment size mismatch");
        Count verified=0;
        data.verify([&](Count n){require(n>verified && n<=total,"progress regressed");verified=n;});
        require(verified==total,"verification incomplete");
        std::cout<<"verified="<<verified<<" sha256="<<expected<<std::endl;
        File damaged(data.part(16),"r+b");
        damaged.write("!",1);
        damaged.flush();
        damaged.close();
        Count reread=0;
        reject([&]{data.verify([&](Count n){reread=n;});},"same-size corruption accepted");
        require(reread==total,"did not rehash all bytes");
        data.cancel();
        for(Count i=0;i<17;++i)require(!exists(data.part(i)),"segment cleanup failed");
        require(exists("segments/other.part") && data.offset()==0,"cleanup touched another task");
        std::cout<<"PASS full digest, one-byte corruption rejected, scoped cancel"<<std::endl;
    } else throw std::runtime_error("unknown phase");
    return 0;
} catch(const std::exception& e) {
    std::cerr<<e.what()<<std::endl;
    return 1;
}
