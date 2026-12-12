#include "common.hpp"
#include <minizip/unzip.h>
#include <minizip/zip.h>

namespace sv {
namespace {

void pathCheck(const string& s) {
    require(!s.empty() && s.size()<=620 && std::count(s.begin(),s.end(),'/')<24 &&
            s.find_first_of("\\:*?\"<>|")==string::npos && s.back()!='/',"文件路径不安全");
    for (unsigned char c:s) require(c>=32 && c!=127,"存档路径含控制符");
    // dump 严格检查 UTF-8，拒绝损坏的编码。
    auto utf8 = Json(s).dump();
    for (size_t start=0; start<s.size();) {
        auto end=s.find('/',start);
        if (end==string::npos) end=s.size();
        require(start<end && end-start<=240 && s[end-1]!='.' && s[end-1]!=' ',"路径包含无效分量");
        start=end+1;
    }
}
string child(const string& root,const string& path) {
    return root+(root.back()=='/'?"":"/")+path;
}
struct Inventory {
    Tree tree;
    std::set<string> keys;
    void add(const string& path,const Entry& entry,bool implicit=false) {
        pathCheck(path);
        if (implicit || (tree.nodes.count(path) && entry.folder())) {
            auto it=tree.nodes.find(path);
            if (it!=tree.nodes.end()) {
                require(it->second.folder(),"目录和文件同名");
                return;
            }
        }
        require(tree.nodes.size()<maxFiles && keys.insert(lower(path)).second,"条目过多或存在重复路径");
        require(entry.size<=maxArchive-tree.bytes,"存档解压后超过 1 GiB");
        tree.nodes[path]=entry;
        tree.bytes+=entry.size;
    }
    void scanFolder(const string& root,const string& relative) {
        for (const auto& item:list(child(root,relative))) {
            string path=relative.empty()?item.name:relative+"/"+item.name;
            pathCheck(path);
            if (item.dir) {
                add(path,{});
                scanFolder(root,path);
            } else {
                auto name=child(root,path);
                Count n=length(name);
                require(n<=maxArchive,"文件过大");
                add(path,{n,fileHash(name)});
            }
        }
    }
};
void beginFile(zipFile z,const string& name,bool folder) {
    zip_fileinfo info{};
    info.tmz_date.tm_year=1980;
    info.tmz_date.tm_mday=1;
    info.external_fa=folder?16:0;
    require(zipOpenNewFileInZip4_64(z,name.c_str(),&info,nullptr,0,nullptr,0,nullptr,
            folder ? 0 : Z_DEFLATED,folder?0:1,0,-MAX_WBITS,8,Z_DEFAULT_STRATEGY,
            nullptr,0,0,1<<11,0)==ZIP_OK,"创建存档 ZIP 失败");
}
struct Writer {
    zipFile file;
    explicit Writer(const string& name):file(zipOpen(name.c_str(),APPEND_STATUS_CREATE)) {
        require(file!=nullptr,"无法创建备份，请检查 SD 卡");
    }
    ~Writer(){ if (file) zipClose(file,nullptr); }
    void finish(){
        auto z=file;
        file=nullptr;
        require(zipClose(z,nullptr)==ZIP_OK,"写入 ZIP 目录失败");
    }
};
struct Reader {
    unzFile file;
    explicit Reader(const string& name):file(unzOpen(name.c_str())) {
        require(file!=nullptr,"无法打开存档 ZIP");
    }
    ~Reader(){ unzClose(file); }
};

Tree readArchive(const string& name,const string& titleId,const string& destination="") {
    require(length(name)<=maxZip,"存档 ZIP 超过 512 MiB");
    Reader archive(name);
    unzFile z=archive.file;
    unz_global_info64 total{};
    require(unzGetGlobalInfo64(z,&total)==UNZ_OK && total.number_entry<=maxFiles+2 &&
            unzGoToFirstFile(z)==UNZ_OK,"ZIP 目录不可用或条目过多");
    std::set<string> explicitKeys;
    string data;
    Inventory result;
    Bytes block(64*1024);
    for (Count i=0;i<total.number_entry;i++) {
        if (i) require(unzGoToNextFile(z)==UNZ_OK,"ZIP 目录截断");
        unz_file_info64 info{};
        char fname[768]{};
        require(unzGetCurrentFileInfo64(z,&info,fname,sizeof fname,nullptr,0,nullptr,0)==UNZ_OK &&
                info.size_filename && info.size_filename<sizeof fname && info.size_filename==std::strlen(fname),
                "ZIP 文件名无效");
        string path=fname;
        bool folder=path.back()=='/';
        auto type=(info.external_fa>>16)&0170000;
        require((type==0 || type==(folder?0040000:0100000)) && !(info.flag&1) &&
                (info.compression_method==0 || info.compression_method==8),"拒绝链接、特殊文件、加密包或不支持的压缩格式");
        require(explicitKeys.insert(lower(path)).second,"ZIP 中存在重复路径");
        if (folder) require(info.uncompressed_size==0,"目录含有文件内容");
        if (path=="save/") continue;
        bool manifest=path=="manifest.json";
        std::unique_ptr<File> target;
        if (manifest) {
            require(info.uncompressed_size<=2*MiB,"清单超限");
        } else {
            require(path.rfind("save/",0)==0,"发现清单以外的内容");
            path.erase(0,5);
            if (folder) path.pop_back();
            pathCheck(path);
            for (auto j=path.find('/');j!=string::npos;j=path.find('/',j+1)) {
                auto prefix=path.substr(0,j);
                result.add(prefix,{},true);
                if (!destination.empty()) dir(child(destination,prefix));
            }
            if (folder) {
                result.add(path,{});
                if (!destination.empty()) dir(child(destination,path));
                continue;
            }
            require(info.uncompressed_size<=maxArchive-result.tree.bytes,"存档解压后超过 1 GiB");
            if (!destination.empty()) target=std::make_unique<File>(child(destination,path),"wb");
        }
        require(unzOpenCurrentFile(z)==UNZ_OK,"无法读取 ZIP 条目");
        Sha h;
        Count n=0;
        for (;;) {
            int got=unzReadCurrentFile(z,block.data(),static_cast<unsigned>(block.size()));
            require(got>=0 && n+got<=info.uncompressed_size,"文件解压失败或长度异常");
            if (!got) break;
            n+=got;
            h.update(block.data(),got);
            if (manifest) data.append((const char*)block.data(),got);
            if (target) target->write(block.data(),got);
        }
        if (target) target->close();
        require(unzCloseCurrentFile(z)==UNZ_OK && n==info.uncompressed_size,"存档长度或 CRC 校验失败");
        if (!manifest) result.add(path,{n,h.finish()});
    }
    require(!data.empty(),"缺少 Switch Vault 清单");
    Json m=Json::parse(data,[](int depth,Json::parse_event_t,Json&){
        require(depth<8,"清单嵌套过深");return true;
    });
    require(m.at("format")=="switch-vault-save" && m.at("formatVersion")==1 &&
            m.at("titleId")==titleId && m.at("saveType")=="account","游戏、存档类型或格式不匹配");
    auto expected=result.tree.manifest(titleId,"","");
    require(m.at("files").is_array() && !m.at("files").empty() && m.at("files").size()==expected.at("files").size(),
            "清单中的文件数不符或存档为空");
    std::set<string> checked;
    for (const auto& row:m.at("files")) {
        auto path=field(row,"path");
        auto it=result.tree.nodes.find(path);
        require(checked.insert(path).second && it!=result.tree.nodes.end() && !it->second.folder() &&
                row.at("size").is_number_unsigned() && row.at("size")==it->second.size &&
                lower(field(row,"sha256"))==it->second.sha,"逐文件摘要或大小不符");
    }
    auto empty=m.value("emptyDirs",Json::array());
    require(empty.is_array(),"空目录清单格式错误");
    std::sort(empty.begin(),empty.end());
    require(empty==expected.at("emptyDirs"),"空目录不符合清单");
    return result.tree;
}
}

Json Tree::manifest(const string& id,const string& version,const string& note) const {
    Json files=Json::array(),dirs=Json::array();
    for (const auto& [path,e]:nodes) {
        if (!e.folder()) files.push_back({{"path",path},{"size",e.size},{"sha256",e.sha}});
        else {
            auto it=nodes.lower_bound(path+"/");
            if (it==nodes.end() || it->first.rfind(path+"/",0)!=0) dirs.push_back(path);
        }
    }
    return {{"format","switch-vault-save"},{"formatVersion",1},{"titleId",id},{"saveType","account"},
            {"gameVersion",version.empty()?Json(nullptr):Json(version)},{"note",note},{"files",files},{"emptyDirs",dirs}};
}
string Tree::identity() const {return hash(manifest("","","").dump());}
Tree scan(const string& root) {
    Inventory c;
    c.scanFolder(root,"");
    return std::move(c.tree);
}
Tree inspect(const string& archive,const string& id) {return readArchive(archive,id);}
void pack(const string& root,const string& name,const Tree& tree,const Json& m) {
    require(!m.at("files").empty(),"目标用户还没有可备份进度，请先在游戏内保存");
    require(!exists(name),"备份文件已存在，已停止覆盖");
    Writer out(name);
    Bytes block(64*1024);
    beginFile(out.file,"manifest.json",false);
    auto manifest=m.dump();
    require(zipWriteInFileInZip(out.file,manifest.data(),unsigned(manifest.size()))==ZIP_OK &&
            zipCloseFileInZip(out.file)==ZIP_OK,"写入 ZIP 清单失败");
    for (const auto& [p,e]:tree.nodes) {
        beginFile(out.file,"save/"+p+(e.folder()?"/":""),e.folder());
        if (!e.folder()) {
            File f(child(root,p),"rb");
            while (size_t n=f.read(block.data(),block.size())) {
                require(zipWriteInFileInZip(out.file,block.data(),unsigned(n))==ZIP_OK,"备份写入失败");
            }
        }
        require(zipCloseFileInZip(out.file)==ZIP_OK,"备份条目不完整");
    }
    out.finish();
    File sync(name,"ab");
    sync.flush();
    sync.close();
    require(inspect(name,m.at("titleId")).nodes==tree.nodes,"重新读取备份时发现差异，原档未更改");
}
void replace(const string& root,const string& archive,const Tree& current,const Tree& next,const string& titleId) {
#ifdef __SWITCH__
    require(root=="svsave:/","目标挂载点不允许写入");
#endif
    require(inspect(archive,titleId).nodes==next.nodes && scan(root).nodes==current.nodes,"包内容或目标已变化");
    // 严格按核对过的快照移除文件，禁止递归删除根目录。
    for (auto i=current.nodes.rbegin();i!=current.nodes.rend();++i) {
        pathCheck(i->first);
        erase(child(root,i->first),i->second.folder());
    }
    require(readArchive(archive,titleId,root).nodes==next.nodes,"写入过程中包内容已变化");
}
}
