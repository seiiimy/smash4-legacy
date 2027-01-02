// SPDX-License-Identifier: GPL-3.0-or-later
// Match real exports to a synthetic look. No rendering or fighter simulation.
#include "../../game/modes/stage_restore.h"
#include "../../game/presentation/stage_files.h"
#include <bit>
#include <cmath>
#include <iostream>
#include <map>
#include <source_location>
#include <stdexcept>
namespace {
using namespace presentation;
using namespace modes;
using std::string;
using std::to_string;
using Trace = std::vector<double>;
void check(bool ok, std::source_location loc = std::source_location::current()) {
    if (!ok) throw std::runtime_error("failure at line " + to_string(loc.line()));
}
struct Counts {
    unsigned stages{}, forms{}, points{}, ledges{}, edges{}, slopes{}, vertical{}, degenerate{}, sides{}, camera_sides{}, blast_sides{};
};
struct Fields {
    std::map<string,uint32_t> values;
    explicit Fields(const std::vector<Field>& src) {
        for (const auto& f : src) check(values.emplace(f.name,f.bits).second);
    }
    unsigned count(const string& key) const {
        auto n = values.at(key);
        check(n<=65536);
        return n;
    }
    double number(const string& key) const {
        auto n = std::bit_cast<float>(values.at(key));
        check(std::isfinite(n));
        return n;
    }
};
struct Point {
    double x,y;
    Point operator-(Point p) const { return {x-p.x,y-p.y}; }
    Point operator+(Point p) const { return {x+p.x,y+p.y}; }
    Point operator*(double s) const { return {x*s,y*s}; }
    double dot(Point p) const { return x*p.x+y*p.y; }
};
// A segment intersection fixture, independent of surface material and motion.
void crossing(Point a, Point b, Trace& out, Counts& counts) {
    auto d=b-a;
    double length2=d.dot(d);
    if (!length2) { ++counts.degenerate; return; }
    ++counts.edges;
    if (!d.x) ++counts.vertical;
    else if (d.y) ++counts.slopes;
    Point normal{-d.y,d.x};
    auto inside=[&](Point p) { auto n=(p-a).dot(d); return n>=0 && n<=length2; };
    check(inside(a) && inside(b) && !inside(a-d) && !inside(b+d));
    const auto middle=a+d*.5, above=middle+normal, below=middle-normal;
    const auto before=(above-a).dot(normal), after=(below-a).dot(normal);
    check(before>0 && after<0);
    const double t=before/(before-after);
    const auto contact=above+(below-above)*t;
    check(inside(contact) && std::abs(t-.5)<.000001);
    out.insert(out.end(), {contact.x, contact.y, t});
}
// Static clamp and strict crossing policies. Seven synthetic samples include
// the exact boundary and first outside position. Not the title's KO timing.
void limits(const Fields& bounds, const string& key, bool blast, Trace& out) {
    for (auto [low,high] : {std::pair{"left","right"},std::pair{"bottom","top"}}) {
        auto lo=bounds.number(key+low), hi=bounds.number(key+high);
        check(lo<hi);
        for (int direction : {-1,1}) {
            int first=-1;
            auto edge=direction>0 ? hi : lo;
            for (int i=0; i<7; ++i) {
                auto x=edge+direction*(i-3)*((hi-lo)/8);
                auto clamped=std::clamp(x,lo,hi);
                if (x!=clamped && first<0) first=i;
                if (i>=3) check(clamped==edge);
                out.push_back(blast ? (x<lo || x>hi) : clamped);
            }
            check(first==4);
        }
    }
}
// Consume the exported order exactly. A missing zone, skipped index or
// leftover side cannot disappear by virtue of being outside rectangle zero.
void zones(const std::vector<Field>& rows, size_t& cursor, const Fields& values,
           const string& prefix, bool required, bool blast, Trace& out, unsigned& sides) {
    unsigned n=0;
    while (cursor<rows.size() && rows[cursor].name.starts_with(prefix)) {
        const auto key=prefix+to_string(n++)+" ";
        for (const char* side : {"left","right","top","bottom"}) {
            check(cursor<rows.size() && rows[cursor].name==key+side);
            ++cursor;
        }
        limits(values,key,blast,out);
        sides+=4;
    }
    check(!required || n);
}
Trace simulate(const Geometry& g, Counts& counts) {
    Fields c(g.collision), ledges(g.ledges), spawns(g.spawns), camera(g.camera), blast(g.blast);
    Trace out;
    size_t camera_at=0, blast_at=0;
    const auto previous=counts.forms;
    for (unsigned form=0; ; ++form) {
        auto prefix=to_string(form)+" ";
        if (!c.values.contains(prefix+"pieces 0")) break;
        auto pieces=c.count(prefix+"pieces 0");
        zones(g.camera,camera_at,camera,prefix,pieces!=0,false,out,counts.camera_sides);
        zones(g.blast,blast_at,blast,prefix,pieces!=0,true,out,counts.blast_sides);
        if (!pieces) continue;
        ++counts.forms;
        for (auto name : {"starts ", "respawns "}) for (int port=0; port<PORTS; ++port) {
            auto key=prefix+name+to_string(port)+" ";
            int n=0;
            while (spawns.values.contains(key+to_string(n))) ++n;
            check(n>=2 && n<=32);
            out.push_back(spawns.number(key+to_string(n-2)));
            out.push_back(spawns.number(key+to_string(n-1)));
            ++counts.points;
        }
        counts.sides+=4;  // historical coverage per collision form
        unsigned cliffs=0;
        for (unsigned i=0; i<pieces; ++i) {
            auto piece=prefix+"piece "+to_string(i)+" ";
            auto vertices=c.count(piece+"vertices count");
            Point prev{};
            for (unsigned j=0; j<vertices; ++j) {
                auto key=piece+"vertices "+to_string(j)+" ";
                Point point{c.number(key+"0"),c.number(key+"1")};
                if (j) crossing(prev,point,out,counts);
                prev=point;
            }
            auto n=ledges.count(piece+"ledges count");
            for (unsigned j=0; j<n; ++j) {
                auto key=piece+"ledges "+to_string(j)+" ";
                Point p{ledges.number(key+"0"),ledges.number(key+"1")};
                auto in_range=[&](Point q){ return (p-q).dot(p-q)<=1; };
                check(in_range(p) && in_range(p+Point{0,-.5}) && !in_range(p+Point{0,-2}));
                out.insert(out.end(),{p.x,p.y});
                ++cliffs;
            }
        }
        check(cliffs==ledges.count(prefix+"count 0"));
        counts.ledges+=cliffs;
    }
    check(counts.forms>previous && camera_at==g.camera.size() && blast_at==g.blast.size());
    return out;
}
struct Catalog final : StageCatalog {
    Stage item;
    std::vector<Stage> stages() override { return {item}; }
};
void exercise(const std::filesystem::path& folder, Counts& counts) {
    auto legal=read_geometry(folder/"legal"), look=read_geometry(folder/"control");
    check(legal && look && missing(*legal).empty() && difference(*legal,*look).empty());
    Catalog catalog;
    catalog.item={"stage","base",*legal,{{"control","other",*look}}};
    auto& variants=catalog.item.alternates;
    for (auto [name,part] : geometry_parts) {
        auto changed=*look;
        auto& fields=changed.*part;
        fields[fields.size()/2].bits^=1;
        check(difference(*legal,changed).starts_with(name));
        variants.push_back({name,"wrong",std::move(changed)});
    }
    StageRun live;
    StageSession session{Profile::Legacy,"fixture","geometry",Alternates::On,71};
    check(live.open(catalog,session) && live.selection().refused().size()==5);
    check(live.confirm("stage","legal"));
    auto snapshot=live.checkpoint();
    auto baseline=simulate(*legal,counts);
    check(live.confirm("stage","control"));
    auto committed=live.selection().pick();
    check((committed==StagePick{"stage","control","other"}));
    std::reverse(variants.begin(),variants.end());
    StageRun resumed;
    check(resumed.open(catalog,session,&snapshot));
    for (auto [name,part] : geometry_parts) {
        check(!resumed.confirm("stage",name) && resumed.checkpoint().history.size()==1);
        auto& loaded=variants.back().geometry;
        (loaded.*part).back().bits^=1;
        check(!resumed.open(catalog,session,&snapshot));
        (loaded.*part).back().bits^=1;
        check(resumed.selection().pick()==snapshot.history.back().result);
    }
    check(resumed.confirm("stage","control") && resumed.selection().pick()==committed);
    const auto& loaded=variants.back();
    check(loaded.id==committed.variant && difference(*legal,loaded.geometry).empty());
    Counts other;
    check(simulate(loaded.geometry,other)==baseline);
    ++counts.stages;
}
} // namespace
int main(int argc,char** argv) {
    unsigned size=0;
    if (argc!=2 || !(std::cin>>size) || !size || size>512) return 2;
    Counts n;
    try {
        for (unsigned i=0;i<size;++i) exercise(std::filesystem::path(argv[1])/to_string(i),n);
    } catch (const std::exception& error) {
        std::cerr << "stage ordinal " << n.stages << ": " << error.what() << '\n';
        return 1;
    }
    std::cout << n.stages << ' ' << n.forms << ' ' << n.points << ' ' << n.ledges << ' ' << n.edges
              << ' ' << n.slopes << ' ' << n.vertical << ' ' << n.degenerate << ' ' << n.sides
              << ' ' << n.camera_sides << ' ' << n.blast_sides << '\n';
}
