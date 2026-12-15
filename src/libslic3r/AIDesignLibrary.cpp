#include "AIDesignLibrary.hpp"

#include <algorithm>
#include <cctype>
#include <initializer_list>
#include <set>
#include <stdexcept>
#include <string_view>
#include <utility>
#include <vector>

namespace Slic3r::AIPrintAssistant {
namespace {
using json = nlohmann::json;

// Only definitions, no top-level geometry or assignments. Append after the user's code to keep
// OpenSCAD diagnostic line numbers stable. Every call uses millimetres and explicit tessellation.
constexpr char COMPONENTS[] = R"scad(

module orca__rect(x,y,r) {
    if (r == 0) square([x,y],center=true);
    else hull() for (i=[-1,1],j=[-1,1]) translate([i*(x/2-r),j*(y/2-r)]) circle(r=r,$fn=32);
}

module orca_rounded_box(size=[60,40,20],radius=4,wall=0) {
    assert(is_list(size) && len(size)==3 && min(size)>0,"size must be [x,y,z] in mm");
    assert(radius>=0 && 2*radius<min(size.x,size.y),"radius must be less than half the smaller XY dimension");
    assert(wall>=0 && 2*wall<min(size.x,size.y) && wall<size.z,"wall must leave space for the cavity");
    difference() {
        linear_extrude(size.z) orca__rect(size.x,size.y,radius);
        if (wall>0) translate([0,0,wall]) linear_extrude(size.z-wall+0.1)
            orca__rect(size.x-2*wall,size.y-2*wall,max(0,radius-wall));
    }
}

// Short opposed detents on the long sides. In YZ each has a 45 degree lead-in on both faces.
// The extra 0.1 at its root embeds it in the parent wall.
module orca__tabs(w,y,z,lip,inward) {
    for (a=[0,180]) rotate([0,0,a]) translate([0,y,z]) scale([1,inward?-1:1,1])
        rotate([0,90,0]) linear_extrude(w,center=true)
            polygon([[-lip-0.1,-0.1],[lip+0.1,-0.1],[0,lip]]);
}

module orca_snap_box(size=[80,50,24],radius=5,wall=2,lip=0.6) {
    assert(wall>0.1 && lip>0 && size.z>wall+4*lip+2,"allow room above the base for the lid skirt");
    orca_rounded_box(size,radius,wall);
    orca__tabs(min(14,(size.x-2*radius)/2),size.y/2,size.z-lip-0.4,lip,false);
}

// The skirt clears the box lugs by gap. At full insertion the lid ribs lie below the lugs,
// leaving gap to the body and lip-gap of nominal engagement during removal.
module orca_snap_lid(size=[80,50,24],radius=5,wall=2,lip=0.6,gap=0.25) {
    assert(is_list(size) && len(size)==3 && min(size)>0 && wall>0.1 && 2*wall<min(size.x,size.y));
    assert(radius>=0 && 2*radius<min(size.x,size.y) && size.z>wall+4*lip+2);
    assert(gap>0 && lip>gap,"use 0 < gap < lip for nominal engagement");
    grow=wall+lip+gap;
    orca_rounded_box([size.x+2*grow,size.y+2*grow,wall+4*lip+2],radius+grow,wall);
    orca__tabs(min(14,(size.x-2*radius)/2),size.y/2+lip+gap,wall+3*lip+0.8,lip,true);
}

module orca_screw_boss(outer=9,bore=3.4,height=8) {
    assert(bore>0 && outer*cos(180/48)>bore && height>0,"leave material around the bore");
    difference() {
        cylinder(d=outer,h=height,$fn=48);
        translate([0,0,-0.1]) cylinder(d=bore/cos(180/48),h=height+0.2,$fn=48);
    }
}

// The bushing and the teardrop both circumscribe their nominal round passage.
module orca_teardrop_hole(d=4.5,length=10) {
    assert(d>0 && length>0);
    rotate([90,0,0]) linear_extrude(length,center=true) hull() {
        rotate(180/48) circle(d=d/cos(180/48),$fn=48);
        polygon([[-d/4,0],[d/4,0],[0,d/sqrt(2)]]);
    }
}

module orca_dovetail_joint(neck=8,depth=5,length=25,clearance=0) {
    assert(neck>0 && depth>0 && length>0 && clearance>=0);
    linear_extrude(length) offset(delta=clearance)
        polygon([[-neck/2,0],[neck/2,0],[(neck+depth)/2,depth],[-(neck+depth)/2,depth]]);
}

module orca_threaded_insert(d,depth,lead=0.4) {
    assert(d>0 && depth>0 && lead>=0 && lead<depth,"use insert maker's bore diameter and depth");
    translate([0,0,-depth]) cylinder(d=d/cos(180/48),h=depth+0.1,$fn=48);
    if (lead>0) translate([0,0,-lead])
        cylinder(d1=d/cos(180/48),d2=(d+2*lead+0.2)/cos(180/48),h=lead+0.1,$fn=48);
}

module orca_honeycomb_panel(size=[60,40,2],cell=8,web=1.6,rim=3) {
    assert(is_list(size) && len(size)==3 && min(size)>0 && cell>0 && web>0 && rim>0);
    pitch=cell+web;
    reach=cell/sqrt(3);
    dx=size.x/2-rim-cell/2;
    dy=size.y/2-rim-reach;
    assert(dx>=0 && dy>=0,"at least one whole hexagon must fit inside the rim");
    nx=ceil(dx/pitch);
    ny=floor(dy/(pitch*sqrt(3)/2));
    assert((2*nx+1)*(2*ny+1)<=1024,"use a larger cell to keep the panel below 1024 grid positions");
    linear_extrude(size.z,convexity=6) difference() {
        square([size.x,size.y],center=true);
        for (j=[-ny:ny],i=[-nx:nx]) {
            x=(i+(abs(j)%2)/2)*pitch;
            if (abs(x)<=dx) translate([x,j*pitch*sqrt(3)/2]) rotate(30) circle(r=reach,$fn=6);
        }
    }
}

module orca_cable_clip(d=6,wall=1.8,width=10,gap=4) {
    assert(d>0 && wall>0 && width>0 && gap>0 && gap<d,"opening must be smaller than the cable bore");
    r=d/2+wall;
    linear_extrude(width) difference() {
        union() {
            circle(r=r,$fn=64);
            translate([-r,-r-wall/2]) square([2*r,wall]);
        }
        circle(d=d/cos(180/64),$fn=64);
        translate([-gap/2,0]) square([gap,r+0.1]);
    }
}

module orca_gusset(run=24,rise=16,width=4) {
    assert(run>0 && rise>0 && width>0);
    translate([0,width,0]) rotate([90,0,0]) linear_extrude(width) polygon([[0,0],[run,0],[0,rise]]);
}

// Extrude a single XZ profile so cuts in the ramp do not depend on hand-wound faces.
module orca_linear_ramp(length=50,width=24,start_h=3,end_h=15,flat=0) {
    assert(is_num(length) && is_num(width) && length>0 && width>0,"length and width must be positive");
    assert(is_num(start_h) && is_num(end_h) && min(start_h,end_h)>=0 && max(start_h,end_h)>0,
           "use nonnegative end thicknesses with at least one positive end");
    assert(is_num(flat) && flat>=0 && flat<length && (flat==0 || end_h>0),"a plateau needs positive end height and flat < length");
    translate([0,width,0]) rotate([90,0,0]) linear_extrude(width)
        polygon(concat([[0,0],[length,0]],end_h>0 ? [[length,end_h]] : [],
                       flat>0 ? [[length-flat,end_h]] : [],start_h>0 ? [[0,start_h]] : []));
}

module orca_bolt_flange(outer=56,thickness=6,bore=20,pcd=40,holes=4,hole_d=4.5,angle=0) {
    assert(is_num(outer) && is_num(thickness) && is_num(bore) && outer>0 && thickness>0 && bore>=0,
           "use a positive outside diameter and thickness, and a nonnegative center bore");
    assert(is_num(pcd) && is_num(hole_d) && is_num(angle) && pcd>0 && hole_d>0,"supply pitch circle diameter and bolt hole diameter");
    assert(is_num(holes) && holes>=2 && holes<=32 && floor(holes)==holes,"use 2 to 32 equally spaced holes");
    // Circumscribe the passages and bound the rim and webs using the actual facets.
    c=cos(180/96);
    assert(pcd+hole_d/c<outer*c && pcd>(bore+hole_d)/c,"bolt holes must clear the rim and center bore");
    assert(pcd*sin(180/holes)>hole_d/c,"leave material between adjacent bolt holes");
    linear_extrude(thickness,convexity=8) difference() {
        circle(d=outer,$fn=96);
        if (bore>0) rotate(180/96) circle(d=bore/c,$fn=96);
        for (i=[0:holes-1]) rotate(angle+i*360/holes) translate([pcd/2,0])
            rotate(180/96) circle(d=hole_d/c,$fn=96);
    }
}

// Sum the selected dimensions of the preceding stages. Input length is bounded
// before evaluating a profile so recursion and tessellation stay predictable.
function orca__prefix(rows,col,n) = n<=0 ? 0 : rows[n-1][col]+orca__prefix(rows,col,n-1);

module orca__bands(rows) {
    assert(is_list(rows) && len(rows)>=2 && len(rows)<=12,"supply 2 to 12 pairs");
    for (row=rows)
        assert(is_list(row) && len(row)==2 && is_num(row[0]) && is_num(row[1]) && min(row)>0,
               "each pair must have two positive dimensions");
    children();
}

module orca_step_block(steps=[[20,8],[12,16]],width=16) {
    assert(is_num(width) && width>0,"width must be positive");
    orca__bands(steps) translate([0,width,0]) rotate([90,0,0]) linear_extrude(width,convexity=8)
        union() for (i=[0:len(steps)-1])
            translate([orca__prefix(steps,0,i),0]) square(steps[i]);
}

module orca_stepped_shaft(stages=[[26,4],[14,14]],bore=0) {
    assert(is_num(bore) && bore>=0,"bore must be a nonnegative diameter");
    inner=bore/(2*cos(180/96));
    orca__bands(stages) rotate_extrude($fn=96,convexity=8)
        union() for (i=[0:len(stages)-1]) {
            assert(stages[i][0]>2*inner,"bore must leave a wall at every stage");
            translate([inner,orca__prefix(stages,1,i)]) square([stages[i][0]/2-inner,stages[i][1]]);
        }
}

module orca_obround_slot(length=20,width=6,height=8) {
    assert(is_num(length) && is_num(width) && is_num(height) && length>width && width>0 && height>0,
           "use total length > width and positive height");
    linear_extrude(height,center=true) hull() for (i=[-1,1])
        translate([i*(length-width)/2,0]) rotate(180/64) circle(d=width/cos(180/64),$fn=64);
}

module orca_slotted_bar(size=[80,20,5],pitch=46,length=20,width=6) {
    assert(is_list(size) && len(size)==3 && is_num(size.x) && is_num(size.y) && is_num(size.z) && min(size)>0,
           "size must be [x,y,z] in mm");
    assert(is_num(length) && is_num(width) && length>width && width>0,"use total slot length > width > 0");
    assert(is_num(pitch) && (pitch==0 || pitch>length),"use pitch=0 for one slot or pitch>length for two");
    assert(size.x>pitch+length && size.y>width,"leave a rim around each slot");
    difference() {
        translate([-size.x/2,-size.y/2,0]) cube(size);
        for (x=(pitch==0 ? [0] : [-pitch/2,pitch/2]))
            translate([x,0,size.z/2]) orca_obround_slot(length,width,size.z+0.2);
    }
}

module orca_counterbore(d=4.5,depth=8,head_d=8,head_depth=3) {
    assert(is_num(d) && is_num(head_d) && head_d>d && d>0,"head_d must exceed the through diameter");
    assert(is_num(depth) && is_num(head_depth) && depth>head_depth && head_depth>0,"head_depth must be less than depth");
    translate([0,0,-depth-0.1]) cylinder(d=d/cos(180/64),h=depth+0.2,$fn=64);
    translate([0,0,-head_depth]) cylinder(d=head_d/cos(180/64),h=head_depth+0.1,$fn=64);
}

module orca_wall_hook(size=[63,32,16],back=6,arm=7,bore=4.5,pitch=43) {
    assert(is_list(size) && len(size)==3 && min(size)>0,"size must be [installed height,projection,side thickness]");
    assert(back>0 && arm>0 && size.y>back+2*arm,"leave room between the hook and backplate");
    assert(bore>0 && size.z>bore*sqrt(2) && size.x>pitch+bore,"keep the roofed hole inside the plate");
    assert(pitch>3*arm+bore,"leave screw access on both sides of the hook");
    stem=(size.x-3*arm)/2;
    difference() {
        linear_extrude(size.z) polygon([[0,0],[size.x,0],[size.x,back],[stem+2*arm,back],[stem+arm,back+arm],
            [stem+arm,size.y-arm],[stem+3*arm,size.y-arm],[stem+3*arm,size.y],[stem,size.y],[stem,back],[0,back]]);
        for (i=[-1,1]) translate([(size.x+i*pitch)/2,back/2,size.z/2]) orca_teardrop_hole(bore,back+0.2);
    }
}

module orca_phone_stand(width=76,depth=68,height=78,gap=16,cradle=13,wall=6,stop=8) {
    assert(width>gap && gap>0,"cable gap must leave two rails");
    assert(wall>0 && stop>0 && height>wall+stop,"the back must be taller than the front stops");
    assert(cradle>0 && depth>4*wall+cradle,"leave depth for the cradle, sloped back and rear bridge");
    rail=(width-gap)/2;
    seat=wall+cradle;
    top=seat+min((height-wall)/4.5,(depth-3*wall-seat)/2);
    for (x=[0,rail+gap]) translate([x,0,0]) rotate([90,0,90]) linear_extrude(rail)
        polygon([[0,0],[depth,0],[depth,wall],[depth-2*wall,wall],[top+wall,height],
                 [top,height],[seat,wall],[wall,wall],[wall,wall+stop],[0,wall+stop]]);
    translate([rail/2,depth-wall,0]) cube([rail+gap,wall,wall]);
}
)scad";

struct Component
{
    const char* signature;
    const char* description;
    const char* example;
    const char* keywords;
};

constexpr Component CATALOG[] = {
    {"orca_rounded_box(size=[60,40,20],radius=4,wall=0)",
     "XY centered, base Z=0. Solid if wall=0. Positive wall makes an open tray with equally thick floor. "
     "Radius and wall each below half of X and Y, wall below height.",
     "orca_rounded_box([60,40,20],4,2);", "box enclosure container tray case shell solid fillet"},
    {"orca_snap_box(size=[80,50,24],radius=5,wall=2,lip=0.6)",
     "XY centered open body with detents on +/-Y. Check finished size_mm=[size.x,size.y+2*lip,size.z]. Size excludes lip. "
     "Same limits as rounded box, wall>0.1, "
     "height>wall+4*lip+2. Pair with orca_snap_lid using identical parameters.",
     "orca_snap_box([80,50,24],5,2,0.6);", "box enclosure container case snap fit lid cover latch"},
    {"orca_snap_lid(size=[80,50,24],radius=5,wall=2,lip=0.6,gap=0.25)",
     "For orca_snap_box, printed top down. Supply body size. With g=wall+lip+gap check lid size_mm=[size.x+2*g,size.y+2*g,wall+4*lip+2]. "
     "At +/-Y detent tips clearance=gap, plain walls clear by lip+gap. Use 0<gap<lip. Engagement=lip-gap. "
     "Assemble with translate([0,0,size.z+wall]) rotate([180,0,0]). Test fit physically.",
     "orca_snap_lid([80,50,24],5,2,0.6,0.25);", "box enclosure container case snap fit lid cover latch"},
    {"orca_screw_boss(outer=9,bore=3.4,height=8)",
     "Vertical hollow post at XY origin, base Z=0, outer and bore are diameters. Leave enough wall around the through bore.",
     "orca_screw_boss(9,3.4,8);", "screw boss post standoff mount fastener hole"},
    {"orca_teardrop_hole(d=4.5,length=10)",
     "Subtract centered cutter along Y with roof toward +Z. d is round passage diameter including clearance. Extend through both faces.",
     "difference(){translate([-10,-3,0]) cube([20,6,14]); translate([0,0,6]) orca_teardrop_hole(4.5,8);}",
     "hole teardrop roof horizontal screw bore bolt shaft"},
    {"orca_dovetail_joint(neck=8,depth=5,length=25,clearance=0)",
     "Neck centered at Y=0, widens toward +Y, slides along Z from 0 to length. Overlap root into support. "
     "Subtract a second copy with positive XY clearance for a socket.",
     "orca_dovetail_joint(8,5,25);", "dovetail joint slide rail slot groove socket"},
    {"orca_threaded_insert(d,depth,lead=0.4)",
     "Subtract a blind pocket down from the opening at XYZ origin. Use insert maker's bore d and depth. "
     "Chamfer 0<=lead<depth. Does not cut helical threads.",
     "difference(){cylinder(d=10,h=8,$fn=48); translate([0,0,8]) orca_threaded_insert(4.6,6);}",
     "thread threaded insert heat set brass pocket boss"},
    {"orca_honeycomb_panel(size=[60,40,2],cell=8,web=1.6,rim=3)",
     "XY centered, base Z=0. Cell across flats, web between cells, rim minimum solid edge. Fit at least one full hexagon. "
     "At most 1024 grid positions.",
     "orca_honeycomb_panel([60,40,2],8,1.6,3);", "honeycomb panel grid vent hexagon hex ventilation grille"},
    {"orca_cable_clip(d=6,wall=1.8,width=10,gap=4)",
     "C profile with integrated flat foot. Bore d along Z at XY origin. Gap opens toward +Y. Flat back at Y=-(d/2+1.5*wall). "
     "Width along +Z. Use 0<gap<d and test flex physically.",
     "orca_cable_clip(6,1.8,10,4);", "cable wire cord clip clamp holder"},
    {"orca_gusset(run=24,rise=16,width=4)",
     "Right triangular rib with right angle at the origin. Run along +X, width along +Y, rise along +Z. Overlap both joined walls.",
     "orca_gusset(24,16,4);", "gusset rib brace bracket corner reinforcement"},
    {"orca_linear_ramp(length=50,width=24,start_h=3,end_h=15,flat=0)",
     "From XYZ=0, width along +Y. Thickness above Z=0 varies linearly from start_h at X=0 to end_h at X=length-flat. "
     "Optional final flat mm at end_h. One end may be zero. Use 0<=flat<length and end_h>0 for a plateau.",
     "orca_linear_ramp(50,24,3,15,8);", "ramp wedge taper tapered sloped shim incline prism plateau"},
    {"orca_bolt_flange(outer=56,thickness=6,bore=20,pcd=40,holes=4,hole_d=4.5,angle=0)",
     "XY centered disk from Z=0 to thickness. Outer, center bore (0 for solid), bolt circle pcd and hole_d are diameters. "
     "2–32 equally spaced through holes, first at angle degrees CCW from +X. Leave material around all holes.",
     "orca_bolt_flange(56,6,20,40,4,4.5,45);", "bolt circle pitch flange disk disc ring pattern pcd"},
    {"orca_step_block(steps=[[20,8],[12,16]],width=16)",
     "From XYZ=0 along +X. Each of 2–12 pairs is [run,absolute Z height]. Width extrudes along +Y. Runs add to total X.",
     "orca_step_block([[20,8],[12,16]],16);", "step steps stepped stair stairs staircase block wedge gauge"},
    {"orca_stepped_shaft(stages=[[26,4],[14,14]],bore=0)",
     "XY centered, base Z=0. Stack 2–12 [outside diameter,axial length] pairs along +Z. Bore is a through diameter, 0 for solid.",
     "orca_stepped_shaft([[26,4],[14,14]],8.5);", "step stepped shaft cylinder flange flanged bushing bush sleeve roller spindle axle"},
    {"orca_obround_slot(length=20,width=6,height=8)",
     "Subtract an XYZ-centered cutter. Total X length includes both round ends and must exceed Y width. Extend Z through both faces.",
     "difference(){translate([-15,-7,0]) cube([30,14,4]); translate([0,0,2]) orca_obround_slot(20,6,6);}",
     "obround slot slots slotted racetrack elongated oval capsule"},
    {"orca_slotted_bar(size=[80,20,5],pitch=46,length=20,width=6)",
     "XY centered rectangular bar, Z=0 to size.z. Obround through slots along X, centers at (+/-pitch/2,0) or one at (0,0) "
     "if pitch=0. Total length includes ends. Use length>width, pitch=0 or pitch>length, size.x>pitch+length, size.y>width.",
     "orca_slotted_bar([80,20,5],46,20,6);", "slotted bar strip rail strap obround mounting"},
    {"orca_counterbore(d=4.5,depth=8,head_d=8,head_depth=3)",
     "Subtract at the top face, pointing down in -Z. Through diameter d, full stock depth, flat-bottom head recess. "
     "Use head_d>d and 0<head_depth<depth. Cutter overruns both faces by 0.1.",
     "difference(){cube([24,16,8]); translate([12,8,8]) orca_counterbore(4.5,8,8,3);}",
     "counterbore counterbored counterboring stepped recess head screw bore"},
    {"orca_wall_hook(size=[63,32,16],back=6,arm=7,bore=4.5,pitch=43)",
     "From XYZ=0, X up in use, Y projection, Z print thickness. Two Y-axis teardrop passages at X=(size.x±pitch)/2, Z=size.z/2. "
     "Use 3*arm+bore<pitch<size.x-bore, size.y>back+2*arm and size.z>bore*sqrt(2).",
     "orca_wall_hook([63,32,16],6,7,4.5,43);", "wall hook hooks hanger coat side printed"},
    {"orca_phone_stand(width=76,depth=68,height=78,gap=16,cradle=13,wall=6,stop=8)",
     "From XYZ=0, front Y=0. Centered cable gap along Y between two rails. Cradle is clear Y depth, stop rises above the seat. "
     "Use gap<width, depth>4*wall+cradle, height>wall+stop.",
     "orca_phone_stand(76,68,78,16,13,6,8);", "phone smartphone mobile stand dock cradle holder charging support"}};

constexpr size_t MAX_QUERY_BYTES = 160;

std::set<std::string> terms(const std::string& text)
{
    std::set<std::string> result;
    std::string           word;
    for (unsigned char ch : text) {
        if (ch < 128 && std::isalnum(ch))
            word += char(std::tolower(ch));
        else if (!word.empty()) {
            result.insert(word);
            word.clear();
        }
    }
    if (!word.empty())
        result.insert(word);
    return result;
}

// Automatic hints require both design intent and a recognizable shape. A tool
// query is deliberate, so it can also match a single broad catalog keyword.
struct ComponentQuery
{
    explicit ComponentQuery(const std::string& value) : text(value), words(terms(value)) {}

    bool word(std::initializer_list<const char*> names) const
    {
        return std::any_of(names.begin(), names.end(), [&](const char* name) { return words.count(name) != 0; });
    }

    bool phrase(std::initializer_list<const char*> names) const
    {
        return std::any_of(names.begin(), names.end(), [&](const char* name) { return text.find(name) != std::string::npos; });
    }

    bool design_intent() const
    {
        if (word({"slice", "reslice", "slicing", "troubleshoot", "settings", "profile", "orient", "paint", "infill", "estimate",
                  "speed", "faster", "temperature", "why", "failed", "gcode"}) ||
            phrase({"切片", "打印时间", "打印速度", "参数设置", "参数调整", "为什么", "為什麼", "耗材用量"}))
            return false;
        return word({"make", "create", "design", "draw", "generate", "build", "construct", "openscad", "modeling", "modelling",
                     "dessine", "fabrique", "erstelle", "entwirf", "konstruiere"}) ||
               phrase({"model a ", "Model a ", "model an ", "Model an ", "设计", "設計", "制作", "製作", "创建", "創建", "生成",
                       "建模", "做一个", "做一個", "做个", "画一个", "畫一個", "打印一个", "crée", "conçois", "diseña"});
    }

    int rank(std::string_view name) const
    {
        if (text.find(name) != std::string::npos)
            return 5;
        if (name == "orca_snap_box" || name == "orca_snap_lid") {
            const bool snap = word({"snap", "snapfit", "detent", "detents", "latch"}) &&
                              word({"box", "lid", "case", "enclosure", "container", "cover"});
            return snap || phrase({"卡扣盒", "卡扣盖", "卡扣蓋", "扣合盒", "卡扣式盒", "卡扣外壳", "卡扣外殼"}) ? 4 : 0;
        }
        if (name == "orca_rounded_box")
            return word({"tray"}) || (word({"rounded", "filleted"}) && word({"box", "case", "enclosure"})) ||
                   phrase({"托盘", "托盤", "圆角盒", "圓角盒"}) ? 2 : 0;
        if (name == "orca_linear_ramp") {
            if (word({"stepped", "stairs", "steps", "step", "curved", "spiral", "helical"}) || phrase({"阶梯", "階梯", "螺旋", "弧形"}))
                return 0;
            return word({"wedge", "ramp"}) || (word({"shim", "spacer", "block"}) && word({"inclined", "sloped", "tapered"})) ||
                   phrase({"楔形", "楔块", "楔塊", "楔子", "斜坡", "斜垫块", "斜墊塊", "斜垫片", "斜墊片"}) ? 3 : 0;
        }
        if (name == "orca_bolt_flange") {
            if (word({"shaft", "bushing", "bush", "sleeve", "roller", "spindle"}) || phrase({"衬套", "襯套", "轴套", "軸套"}))
                return 0;
            return (word({"flange"}) && word({"round", "circular", "bolt", "bolts", "pcd", "holes", "disc", "disk", "ring"})) ||
                   (word({"disc", "disk", "ring"}) && (word({"pcd"}) || (word({"bolt"}) && word({"circle"})))) ||
                   phrase({"法兰盘", "法蘭盤", "圆法兰", "圓法蘭", "圆形法兰", "圓形法蘭"}) ? 3 : 0;
        }
        if (name == "orca_step_block")
            return word({"stair", "stairs", "staircase"}) ||
                   (word({"step", "steps", "stepped"}) && word({"block", "gauge", "wedge", "profile", "treads"})) ||
                   phrase({"阶梯块", "階梯塊", "台阶块", "台階塊", "阶梯状", "阶梯形", "楼梯", "樓梯", "Stufenblock"}) ? 3 : 0;
        if (name == "orca_stepped_shaft")
            return (word({"step", "steps", "stepped", "shouldered", "shoulder", "flange", "flanged"}) &&
                    word({"shaft", "roller", "bushing", "bush", "cylinder", "axle", "sleeve", "spindle"})) ||
                   phrase({"阶梯轴", "階梯軸", "台阶轴", "台階軸", "阶梯圆柱", "法兰衬套", "法兰轴套", "法蘭襯套",
                           "带法兰的衬套", "Bundbuchse", "Stufenwelle"}) ? 3 : 0;
        if (name == "orca_obround_slot")
            return word({"obround", "racetrack"}) || (word({"slot", "slots"}) && word({"round", "rounded", "elongated", "oval"})) ||
                   (word({"hole", "holes"}) && word({"elongated", "oval"})) ||
                   phrase({"长圆孔", "長圓孔", "腰形孔", "腰型孔", "圆头槽", "胶囊槽", "Langloch"}) ? 2 : 0;
        if (name == "orca_slotted_bar")
            return (word({"bar", "strip", "strap", "rail"}) && (word({"slotted", "obround", "racetrack"}) ||
                    (word({"slot", "slots"}) && word({"rounded", "elongated", "oval"})))) ||
                   (phrase({"安装条", "安裝條", "条形安装板", "條形安裝板", "连接条", "連接條"}) &&
                    phrase({"长圆孔", "長圓孔", "腰形孔", "腰型孔", "圆头槽", "圓頭槽"})) ? 3 : 0;
        if (name == "orca_counterbore")
            return word({"counterbore", "counterbores", "counterbored", "counterboring"}) ||
                   (word({"stepped"}) && word({"bore", "hole"}) && !word({"shaft", "bushing", "roller", "block"})) ||
                   phrase({"沉台孔", "圆柱沉头孔", "柱形沉孔", "阶梯孔", "台阶孔", "平底沉孔", "Zylindersenkung"}) ? 2 : 0;
        if (name == "orca_cable_clip")
            return (word({"clip", "clips", "clamp"}) && word({"cable", "cables", "wire", "wires", "cord"})) ||
                   phrase({"线夹", "線夾", "线缆卡扣", "理线扣", "线卡", "Kabelclip", "serre-câble"}) ? 3 : 0;
        if (name == "orca_phone_stand")
            return (word({"phone", "smartphone", "mobile"}) && word({"stand", "holder", "dock", "cradle"})) ||
                   phrase({"手机支架", "手機支架", "手机座", "手機座", "Handyständer", "support téléphone", "support de téléphone"}) ? 3 : 0;
        if (name == "orca_wall_hook")
            return (word({"hook", "hooks"}) && word({"wall", "mount", "mounted", "coat", "side"})) ||
                   phrase({"挂钩", "掛鉤", "壁钩", "衣钩", "Wandhaken", "crochet mural"}) ? 3 : 0;
        if (name == "orca_threaded_insert")
            return (word({"insert", "inserts"}) && word({"heat", "heatset", "threaded", "brass"})) ||
                   phrase({"热熔螺母", "熱熔螺母", "螺纹嵌件", "铜螺母"}) ? 2 : 0;
        if (name == "orca_teardrop_hole")
            return word({"teardrop"}) || phrase({"水滴孔", "泪滴孔", "水滴形孔", "淚滴孔"}) ? 2 : 0;
        if (name == "orca_screw_boss")
            return word({"standoff"}) || (word({"screw", "mounting"}) && word({"boss", "post"})) ||
                   phrase({"螺丝柱", "螺絲柱", "螺钉柱", "支撑柱"}) ? 2 : 0;
        if (name == "orca_gusset")
            return word({"gusset", "gussets"}) || phrase({"三角筋", "加强筋", "加強筋", "三角肋"}) ? 2 : 0;
        if (name == "orca_honeycomb_panel")
            return (word({"honeycomb", "hex", "hexagonal"}) && word({"panel", "vent", "grille", "grid", "plate"})) ||
                   phrase({"蜂窝板", "蜂巢板", "蜂窝通风", "蜂窝网", "蜂巢網"}) ? 3 : 0;
        if (name == "orca_dovetail_joint")
            return word({"dovetail"}) || phrase({"燕尾", "Schwalbenschwanz"}) ? 3 : 0;
        return 0;
    }

    const std::string&          text;
    const std::set<std::string> words;
};

json components_for(const std::string& text, bool hints)
{
    const ComponentQuery query(text);
    json                 matches = json::array();
    if (hints && !query.design_intent())
        return matches;

    const bool index = text.find_first_not_of(" \t\r\n") == std::string::npos;
    std::vector<std::pair<int, const Component*>> ranked;
    for (const auto& component : CATALOG) {
        const std::string_view signature(component.signature);
        const auto             name = signature.substr(0, signature.find('('));
        if (index) {
            matches.push_back({{"name", std::string(name)}, {"signature", component.signature}});
            continue;
        }
        if (!hints && text.rfind("orca_", 0) == 0 && text != name)
            continue;
        int rank = query.rank(name);
        if (!hints && !rank) {
            const auto keys = terms(component.keywords);
            if (std::any_of(query.words.begin(), query.words.end(), [&](const auto& term) { return keys.count(term); }))
                rank = 1;
        }
        if (rank)
            ranked.emplace_back(rank, &component);
    }
    std::stable_sort(ranked.begin(), ranked.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    for (const auto& [rank, component] : ranked) {
        if ((hints && matches.size() == 2) || (rank == 1 && ranked.front().first > 1))
            break;
        const std::string signature(component->signature);
        matches.push_back({{"name", signature.substr(0, signature.find('('))}, {"signature", signature},
                           {"description", component->description}, {"example", component->example}});
    }
    return matches;
}

std::string read_query(const json& arguments)
{
    if (!arguments.is_object() || (arguments.contains("query") && !arguments["query"].is_string()))
        throw std::runtime_error("Provide a short keyword query.");
    const auto query = arguments.value("query", std::string());
    if (query.size() > MAX_QUERY_BYTES)
        throw std::runtime_error("Use at most 160 UTF-8 bytes for the query.");
    return query;
}
} // namespace

const std::string& design_component_guide()
{
    static const std::string guide =
        "Call list_design_components for built-in orca_ modules including boxes, snap lids, bosses, teardrop holes, "
        "dovetails, insert pockets, vents, cable clips, gussets, step blocks, stepped shafts, obround slots, counterbores, "
        "ramps, bolt flanges, slotted bars, wall hooks and phone stands. Call directly without include or use.";
    return guide;
}

json design_component_schema()
{
    return {{"type", "object"},
            {"properties", {{"query", {{"type", "string"}, {"maxLength", MAX_QUERY_BYTES},
                                       {"description", "Module name or English/Chinese keywords for examples and placement. "
                                                       "Omit for a compact signature index."}}}}},
            {"additionalProperties", false}};
}

json list_design_components(const json& arguments)
{
    const auto query = read_query(arguments);
    if (arguments.size() > arguments.count("query"))
        throw std::runtime_error("list_design_components takes only an optional query.");
    return {{"units", "mm. Built in, no imports needed. Query a module name for placement, limits and an example."},
            {"components", components_for(query, false)}};
}

json design_component_hints(const std::string& prompt) { return components_for(prompt, true); }

std::string with_design_components(const std::string& code)
{
    if (code.find("orca_") == std::string::npos)
        return code;
    return code + COMPONENTS;
}

namespace {
struct Reference
{
    std::string              id, keywords, preview;
    std::vector<std::string> aliases;
    json                     generate;
};

// Complete generate_model arguments. All geometry is local, with no external assets, private
// conversations or downloaded examples. The design fields describe the examples as written.
const std::vector<Reference>& references()
{
    static const std::vector<Reference> designs = [] {
        std::vector<Reference> out;
        const json holes = json::array({{{"axis", "y"}, {"center_mm", {10, 3, 8}}, {"diameter_mm", 4.5}, {"nominal_mm", 4}},
                                        {{"axis", "y"}, {"center_mm", {53, 3, 8}}, {"diameter_mm", 4.5}, {"nominal_mm", 4}}});
        const json hook = {{"part", ""}, {"size_mm", {63, 32, 16}}, {"holes", holes}};
        out.push_back({"wall_hook", "wall hook hooks coat hanger rack screw screws hanging teardrop mount bracket",
                       "Side-printed hook. +X points up in use. Two 4.5 mm openings for nominal 4 mm screws, 43 mm apart. "
                       "Confirm fasteners and spacing. Load capacity is untested.",
                       {"挂钩", "衣钩", "壁钩", "掛鉤", "壁鉤"},
                       {{"name", "Wall hook"}, {"object_id", ""},
                        {"code", R"scad(pitch=43; edge=10; width=16; bore=4.5;
h=pitch+2*edge;
difference(){
  linear_extrude(width) polygon([[0,0],[h,0],[h,6],[33,6],[27,12],[27,25],[40,25],[40,32],[20,32],[20,6],[0,6]]);
  for(x=[edge,edge+pitch]) translate([x,3,width/2]) orca_teardrop_hole(bore,8);
})scad"},
                        {"design", {{"assumptions", {"4 mm screws, 4.5 mm passages, 43 mm spacing"}}, {"parts", json::array({hook})}}}}});

        const json box = {{"part", "box"}, {"size_mm", {80, 51.2, 24}}};
        const json lid = {{"part", "lid"}, {"size_mm", {85.7, 55.7, 6.4}}};
        // The rim touches the lid at Z=24. The running gap applies to the sides only.
        // Sample 0.8 mm increments so the detents meet at a 1.6 mm offset.
        const json assembly = {
            {"placements", json::array({{{"part", "box"}},
                                        {{"part", "lid"}, {"rotate_deg", {180, 0, 0}}, {"translate_mm", {0, 0, 26}}}})},
            {"pairs", json::array({{{"a", "lid"}, {"b", "box"}, {"min_clearance_mm", 0}, {"insert_from_mm", {0, 0, 8}},
                                   {"samples", 10}, {"allow_engagement", true}}})}};
        out.push_back({"snap_box", "snap box boxes lid cover latch container enclosure case storage electronics tray snapfit",
                       "Separate body and inverted lid. Body size excludes detents. Gap is at detent tips. Test fit and flex physically.",
                       {"盒", "箱", "卡扣", "盖子", "蓋子", "外壳", "外殼"},
                       {{"name", "Snap box"}, {"object_id", ""}, {"parts", {"box", "lid"}},
                        {"code", R"scad(part="all";
size=[80,50,24]; radius=5; wall=2; lip=0.6; gap=0.25;
if(part=="box" || part=="all") orca_snap_box(size,radius,wall,lip);
module lid(){orca_snap_lid(size,radius,wall,lip,gap);}
if(part=="lid") lid();
if(part=="all") translate([0,0,size.z+wall]) rotate([180,0,0]) lid();)scad"},
                        {"design", {{"assumptions", {"0.25 mm clearance at the two detent tips"}},
                                    {"derived", {"0.85 mm plain wall clearance", "0.35 mm nominal detent engagement"}},
                                    {"parts", json::array({box, lid})}, {"assembly", assembly}}}}});

        const json stand = {{"part", ""}, {"size_mm", {76, 68, 78}}};
        out.push_back({"phone_stand", "phone smartphone mobile stand holder cradle dock charging charger cable cord slot cutout desktop",
                       "Two sloped rails joined at the rear. Check the 13 mm cradle depth and 16 mm center opening against case and plug.",
                       {"手机", "手機", "支架", "充电", "充電", "线槽", "線槽"},
                       {{"name", "Phone stand"}, {"object_id", ""},
                        {"code", R"scad(width=76; gap=16; slot=13;
rail=(width-gap)/2;
assert(rail>2 && gap>0 && slot>0 && slot<20);
module side(){
  rotate([90,0,90]) linear_extrude(rail)
    polygon([[0,0],[68,0],[68,6],[56,6],[42,78],[35,78],[6+slot,6],[6,6],[6,14],[0,14]]);
}
side();
translate([rail+gap,0,0]) side();
translate([rail-1,58,0]) cube([gap+2,10,6]);)scad"},
                        {"design", {{"assumptions", {"13 mm cradle, 16 mm cable cutout"}}, {"parts", json::array({stand})}}}}});
        return out;
    }();
    return designs;
}
} // namespace

json design_reference_schema()
{
    return {{"type", "object"},
            {"properties", {{"query", {{"type", "string"}, {"minLength", 1}, {"maxLength", MAX_QUERY_BYTES},
                                       {"description", "Short English keywords or Chinese terms for a hook, snap box or phone stand."}}},
                            {"limit", {{"type", "integer"}, {"minimum", 1}, {"maximum", 3}, {"default", 2}}}}},
            {"required", {"query"}}, {"additionalProperties", false}};
}

json search_design_references(const json& arguments)
{
    const auto query = read_query(arguments);
    if (query.find_first_not_of(" \t\r\n") == std::string::npos || arguments.size() > 1 + arguments.count("limit"))
        throw std::runtime_error("search_design_references takes a query and an optional limit.");
    if (const auto it = arguments.find("limit"); it != arguments.end() && (!it->is_number_integer() || *it < 1 || *it > 3))
        throw std::runtime_error("Use an integer limit between 1 and 3.");
    const auto limit = arguments.value("limit", size_t(2));
    const auto words = terms(query);
    json       matches = json::array();
    for (const auto& design : references()) {
        const auto keys = terms(design.keywords);
        json       hits = json::array();
        for (const auto& word : words)
            if (keys.count(word))
                hits.push_back(word);
        for (const auto& alias : design.aliases)
            if (query.find(alias) != std::string::npos)
                hits.push_back(alias);
        if (!hits.empty())
            matches.push_back({{"id", design.id}, {"matched_terms", std::move(hits)}, {"preview", design.preview},
                               {"generate_model", design.generate}});
    }
    std::stable_sort(matches.begin(), matches.end(), [](const json& a, const json& b) {
        return a.at("matched_terms").size() > b.at("matched_terms").size();
    });
    const auto count = matches.size();
    if (count > limit)
        matches.erase(matches.begin() + limit, matches.end());
    return {{"matches", count}, {"results", std::move(matches)},
            {"note", count ? "Examples only. Adapt dimensions and design checks together. Localize user-facing names and notes to "
                             "reply_language. Keep module names and part selectors unchanged. Physical fit is unverified." :
                             "No local match. Try short English keywords or write the design directly."}};
}

} // namespace Slic3r::AIPrintAssistant
