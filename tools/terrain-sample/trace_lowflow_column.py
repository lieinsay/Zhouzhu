"""从当前 C++ 成形器生成一份只读的单柱观测源，用独立的目标文件链接验证程序。"""
import argparse
import hashlib
import math
from pathlib import Path
import shutil
import subprocess

from prepare import GEN,ROOT


def write_probe(output,x,z):
    source=GEN/"core/src/island/watershed_direct.cpp"
    code=source.read_text("utf8")
    digest=hashlib.sha256(source.read_bytes()).hexdigest()
    observer=r'''
#include <cstdio>
#include <cstdlib>
#include <map>
#include <string>
namespace {
int trace_run=0, trace_node=-1;
std::map<std::string,int> trace_counts;
std::string observation_path(int refinement,int epoch,const char* stage,const char* extension) {
    const std::string stem=std::string(std::getenv("ZHOUZHU_COLUMN_TRACE"))+"/"+std::to_string(trace_run)+"-"+
        std::to_string(refinement)+"-"+std::to_string(epoch)+"-"+stage;
    const int sequence=++trace_counts[stem+extension];
    return stem+(sequence>1?"-"+std::to_string(sequence):"")+extension;
}
void start_column_trace(const skyisle::island::LocalMesh& mesh) {
    ++trace_run; trace_node=-1;
    const char* root=std::getenv("ZHOUZHU_COLUMN_TRACE");
    if(!root)return;
    for(size_t i=0;i<mesh.nodes.size();++i) {
        const auto& v=mesh.nodes[i];
        if(std::abs(v.x-(@X@))<1e-7 && std::abs(v.z-(@Z@))<1e-7) {
            if(trace_node>=0)throw std::runtime_error("ambiguous trace point");
            trace_node=int(i);
        }
    }
    const std::string meta=std::string(root)+"/format.json";
    auto* file=std::fopen(meta.c_str(),"wb");
    if(!file)throw std::runtime_error("cannot open column format");
    std::fputs("{\"format\":\"rock-soil-alluvium-proposal-v1\",\"source_sha256\":\"@SHA@\"}",file);
    std::fclose(file);
}
void trace_column(const skyisle::island::LocalMesh& mesh,const skyisle::island::LocalSolidLedger& ledger,
                  const char* stage,const std::vector<double>* proposal=nullptr) {
    if(trace_node<0)return;
    const auto& v=mesh.nodes.at(size_t(trace_node));
    const std::string path=observation_path(mesh.refinement,ledger.steps,stage,".bin");
    const double row[]={double(trace_node),v.x,v.z,v.rock,v.soil,ledger.direct_alluvium_m.at(trace_node),
                        proposal?proposal->at(trace_node):std::numeric_limits<double>::quiet_NaN()};
    auto* file=std::fopen(path.c_str(),"wb");
    if(!file)throw std::runtime_error("cannot open column record");
    const auto count=std::fwrite(row,sizeof(double),7,file);
    const int closed=std::fclose(file);
    if(count!=7 || closed!=0)throw std::runtime_error("incomplete column record");
}
}
'''.replace("@X@",repr(x)).replace("@Z@",repr(z)).replace("@SHA@",digest)
    def replace(needle,new):
        nonlocal code
        if code.count(needle)!=1:raise ValueError(f"生成阶段的位置已变化，需核对原核再取样 {needle}")
        code=code.replace(needle,new)
    replace("namespace skyisle::island {",observer+"\nnamespace skyisle::island {")
    start="    LocalSolidLedger ledger; ledger.direct_alluvium_m.resize(m.nodes.size());"
    replace(start,start+'\n    start_column_trace(m); trace_column(m,ledger,"registered");')
    def before(needle,tag,proposed=False):
        extra=",&distribution.thickness" if proposed else ""
        replace(needle,f'    trace_column(m,ledger,"{tag}"{extra});\n'+needle)
    before("    const bool creep=","initial")
    before('    if (c.get("watershed.shore_weathering",0)!=0 || c.get("watershed.recharge_weathering",0)!=0)',"earlycreep")
    before("    // n=1 stream power","weather")
    incision='        if (v.soil>0) {'
    replace(incision,r'''        if(k==trace_node) {
            double starting_base=0.;
            route.receivers(k,[&](int j,double fraction) {
                const bool pond=route.filled[j]-initial[j]>tolerance;
                starting_base+=fraction*(pond?route.filled[j]:initial[j]);
            });
            const double values[]={ground[k],starting_base,base,route.length[k],water.surface_m3yr[k],water.area_power[k],
                                   loose_rate,p.k[lith[k]]*power,years};
            const std::string path=observation_path(m.refinement,ledger.steps,"incision",".request");
            auto* file=std::fopen(path.c_str(),"wb");
            if(!file)throw std::runtime_error("cannot open incision observation");
            const auto count=std::fwrite(values,sizeof(double),9,file);const int closed=std::fclose(file);
            if(count!=9 || closed!=0)throw std::runtime_error("incomplete incision observation");
        }
'''+incision)
    before("    // Cutting a divide","incision")
    before("    const auto tubes=submerged_stream_tubes","bankwork")
    before("    auto distribution=lake.bed_increment","dryload")
    calculated="    auto distribution=lake.bed_increment(zero,fill);"
    replace(calculated,calculated+r'''
    if(trace_node>=0) {
        const int k=trace_node;
        const std::string file=observation_path(m.refinement,ledger.steps,"sediment",".supply");
        const double values[]={m.nodes[k].area,p.solid,years,ground[k],sill[k],lake.depth(k),source[k],fill[k],
            distribution.thickness[k],distribution.net_bulk_m3[k],receivers.length[k],tubes[k].width,water.surface_m3yr[k]};
        auto* stream=std::fopen(file.c_str(),"wb");
        if(!stream)throw std::runtime_error("cannot open submerged sediment witness");
        const auto count=std::fwrite(values,sizeof(double),13,stream);
        const int closed=std::fclose(stream);
        if(count!=13 || closed!=0)throw std::runtime_error("incomplete submerged sediment witness");
    }''')
    before('    if(deltas) {\n        // Probability of retention',"basin_candidate",True)
    before("    for (size_t k=0;k<count;++k) {\n        m.nodes[k].soil+=distribution.thickness[k];","basin_routed",True)
    before("    if(river_banks) {\n        for(const auto& bar:lateral.inner_banks)","basin_fill")
    before('    if(c.get("watershed.lake_banks",0)!=0.)rework_lake_shores',"point_bar")
    before('    if (creep) transport_hillslope_soil(m,c,years*.5,ledger);\n    if (c.get("local.loose_repose"',"lakefill")
    before('    if (c.get("local.loose_repose",0)!=0) local_relax_loose',"latecreep")
    last_relax='    if (c.get("local.loose_repose",0)!=0) local_relax_loose(m,c,ledger);'
    replace(last_relax,last_relax+'\n    trace_column(m,ledger,"repose");')
    output.parent.mkdir(parents=True,exist_ok=True)
    output.write_text(code,encoding="utf8")


def build_probe(source):
    build=ROOT/"cmake-build-debug"
    entries=(build/"CMakeCache.txt").read_text("utf8").splitlines()
    def cache(key):return next(line.split("=",1)[1] for line in entries if line.startswith(key+"="))
    compiler=Path(cache("CMAKE_CXX_COMPILER:FILEPATH"))
    active=shutil.which("cl.exe")
    if (cache("CMAKE_GENERATOR:INTERNAL")!="Ninja" or cache("CMAKE_BUILD_TYPE:STRING")!="Debug" or
            not active or not compiler.samefile(active)):
        raise ValueError("请按 docs/BUILD-RIDER.md 载入项目的 MSVC x64 环境，再构建观测副本")
    objects=[build/"CMakeFiles/zhouzhu_gen_cli.dir/tools/zhouzhu_gen.cpp.obj",build/"cmake/zhouzhu_gen/zhouzhu_gen.lib",
             build/"extern/skyisle-gen/core/skyisle_core.lib",build/"zhouzhu_zlib.lib"]
    if not all(p.is_file() for p in objects):raise ValueError("需要先在当前 Rider 配置构建 zhouzhu_gen_cli")
    obj=source.with_suffix(".obj")
    subprocess.run([str(compiler),"/nologo","/c","/std:c++17","/EHsc","/MD","/O2","/Ob2","/Zi","/FS","/permissive-","/utf-8",
                    "/I"+str(GEN/"core/include"),"/I"+str(GEN/"core/src/island"),"/Fd"+str(source.with_suffix(".pdb")),
                    "/Fo"+str(obj),str(source)],cwd=ROOT,check=True)
    libraries="kernel32.lib user32.lib gdi32.lib winspool.lib shell32.lib ole32.lib oleaut32.lib uuid.lib comdlg32.lib advapi32.lib".split()
    subprocess.run([str(compiler.with_name("link.exe")),"/nologo","/machine:x64","/subsystem:console","/incremental:no",
                    "/out:"+str(source.with_suffix(".exe")),str(obj),*map(str,objects),*libraries],cwd=ROOT,check=True)


if __name__=="__main__":
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output",type=Path,required=True)
    parser.add_argument("--x",type=float,default=23900.)
    parser.add_argument("--z",type=float,default=-32312.5)
    parser.add_argument("--build",action="store_true",help="在已载入的 Rider MSVC 环境中链接独立观测程序")
    opt=parser.parse_args()
    if not math.isfinite(opt.x) or not math.isfinite(opt.z):parser.error("观测坐标需要是有限数值")
    if opt.output.resolve().is_relative_to(GEN.resolve()):
        parser.error("观测副本应写到独立开发目录")
    write_probe(opt.output,opt.x,opt.z)
    if opt.build:build_probe(opt.output.resolve())
