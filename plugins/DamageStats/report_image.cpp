// SPDX-License-Identifier: AGPL-3.0-only
#include "report_image.hpp"
#include "report_icons.hpp"
#include "live_meter.hpp"
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <objidl.h>
#include <gdiplus.h>
#include <algorithm>
#include <cstdio>
#include <map>
#include <random>

namespace damage_stats {
namespace {
std::wstring Wide(const std::string& value) {
    const int length = MultiByteToWideChar(CP_UTF8, 0, value.c_str(), -1, nullptr, 0);
    std::wstring text(length, L'\0');
    if (length) MultiByteToWideChar(CP_UTF8, 0, value.c_str(), -1, text.data(), length);
    return text;
}
std::string Group(std::uint64_t value) {
    auto text = std::to_string(value);
    for (auto pos = text.size(); pos > 3; pos -= 3) text.insert(pos - 3, ",");
    return text;
}
std::string Decimal(double value) {
    char result[64]{};
    std::snprintf(result, sizeof(result), "%.1f", value);
    return result;
}
}

static std::unique_ptr<Gdiplus::Bitmap> SkillBitmap(const ReportIcons& icons, const std::string& id, int size) {
    using namespace Gdiplus;
        const auto bytes = icons.Skill(id);
        if (bytes.empty()) return nullptr;
        IStream* stream{};
        if (FAILED(CreateStreamOnHGlobal(nullptr, TRUE, &stream))) return nullptr;
        const std::unique_ptr<IStream, void(*)(IStream*)> owner(stream, [](IStream* s) { s->Release(); });
        if (FAILED(stream->Write(bytes.data(), static_cast<ULONG>(bytes.size()), nullptr)) ||
            FAILED(stream->Seek({}, STREAM_SEEK_SET, nullptr))) return nullptr;
        Bitmap original(stream);
        if (original.GetLastStatus() != Ok || original.GetWidth() > 2048 || original.GetHeight() > 2048) return nullptr;
        auto icon = std::make_unique<Bitmap>(size, size, PixelFormat32bppARGB);
        Graphics resize(icon.get());
        resize.SetInterpolationMode(InterpolationModeHighQualityBicubic);
        if (resize.DrawImage(&original, 0, 0, size, size) != Ok) return nullptr;
    return icon;
}

static TimelineArt PaintTimelinePixels(const Encounter& encounter, const Formation& formation, const nlohmann::json& names,
                          const ReportIcons& icons, std::span<const Timeline* const> events,
                          std::span<const BuffRange* const> ranges, double from, double to, int page, bool rgba) {
    using namespace Gdiplus;
    TimelineArt result;
    if (to <= from) return result;
    constexpr int width = TimelineArt::width, row = TimelineArt::buffHeight;
    constexpr std::array<ARGB, 7> colors{0xffbddbff, 0xffffdbad, 0xffa2e9ce, 0xffd5c8ff, 0xffffc1d4, 0xffc2ebb2, 0xffb0d9f8};
    FontFamily family(L"Microsoft YaHei UI");
    Font font(family.IsAvailable() ? &family : FontFamily::GenericSansSerif(), 14.f, FontStyleRegular, UnitPixel);
    StringFormat format;
    format.SetFormatFlags(StringFormatFlagsNoWrap);
    format.SetTrimming(StringTrimmingEllipsisCharacter);
    format.SetLineAlignment(StringAlignmentCenter);
    const auto x = [&](double t) {
        return static_cast<int>(std::clamp((t - from) / (to - from), 0., 1.) * (width - 1));
    };
    const auto paint = [&](std::vector<std::uint32_t>& pixels, int h, auto draw) {
        pixels.resize(width * h);
        Bitmap canvas(width, h, width * 4, PixelFormat32bppARGB, reinterpret_cast<BYTE*>(pixels.data()));
        {
            Graphics g(&canvas);
            g.SetTextRenderingHint(TextRenderingHintAntiAliasGridFit);
            g.SetInterpolationMode(InterpolationModeHighQualityBicubic);
            g.Clear(Color(0xfff4f6fb));
            Pen grid(Color(0xffdfe3ed));
            for (int col = 0; col < width; col += width / 8) g.DrawLine(&grid, col, 0, col, h);
            g.DrawLine(&grid, 0, h - 1, width, h - 1);
            draw(g);
        }
        if (rgba)
            for (auto& p : pixels) p = (p & 0xff00ff00u) | ((p & 255u) << 16) | ((p >> 16) & 255u);
    };
    const auto text = [&](Graphics& g, int px, int py, int w, int h, const std::string& label, ARGB color) {
        if (w < 10 || label.empty()) return;
        const auto value = Wide(label);
        SolidBrush ink(color);
        g.DrawString(value.c_str(), -1, &font, RectF(float(px), float(py), float(w), float(h)), &format, &ink);
    };
    std::map<std::string, std::unique_ptr<Bitmap>> decoded;
    const auto image = [&](const std::string& id) -> Bitmap* {
        if (id.empty()) return nullptr;
        auto [it, inserted] = decoded.try_emplace(id);
        if (!inserted) return it->second.get();
        auto icon=SkillBitmap(icons,id,24);
        it->second = std::move(icon);
        return it->second.get();
    };
    for (std::size_t i = 0; i < formation.units.size(); ++i) {
        const auto& unit = formation.units[i];
        if (unit.id.empty()) continue;
        auto& actions = result.actions[i];
        for (auto pos : unit.events) {
            const auto& event = encounter.timeline.at(pos);
            if (!event.seconds || *event.seconds < from || *event.seconds > to ||
                !std::binary_search(events.begin(), events.end(), &event)) continue;
            if (event.kind == "action" || event.kind == "release" || event.kind == "hit" || event.kind == "swap")
                actions.push_back(&event);
        }
        paint(result.lanes[i], TimelineArt::laneHeight, [&](Graphics& g) {
            SolidBrush tile(0xff374368), badge(0xff134d9c);
            Pen outline(Color(0xff637bac));
            for (std::size_t first = 0; first < actions.size();) {
                const auto* event = actions[first];
                const auto center = x(*event->seconds);
                const int left = std::clamp(center - 12, 0, width - 24);
                auto last = first + 1;
                while (last < actions.size() && std::clamp(x(*actions[last]->seconds) - 12, 0, width - 24) - left < 26) {
                    if (event->kind == "hit" && actions[last]->kind == "action") event = actions[last];
                    ++last;
                }
                g.FillRectangle(&tile, left, 4, 24, 24);
                if (auto* icon = image(event->skill_id)) g.DrawImage(icon, left, 4, 24, 24);
                else {
                    auto name = Wide(event->label);
                    if (name.empty() || !name.front()) name = Wide(event->skill_id);
                    if (!name.empty()) {
                        SolidBrush ink(0xfff2f6ff);
                        g.DrawString(name.c_str(), 1, &font, PointF(float(left+4), 7.f), &ink);
                    }
                }
                g.DrawRectangle(&outline, left, 4, 24, 24);
                if (last - first > 1) {
                    auto label = std::to_string(last - first);
                    const int w = 6 + 9 * static_cast<int>(label.size());
                    const int px = std::min(width - w, left + 15);
                    g.FillRectangle(&badge, px, 17, w, 17);
                    text(g, px, 17, w, 17, label, 0xffffffff);
                }
                first = last;
            }
        });
    }
    // Pack non-overlapping intervals on the same row, keeping each recipient together.
    struct Band { const BuffRange* data; int y; };
    std::vector<Band> bands;
    const int begin = page * TimelineArt::pageRows;
    for (const auto& unit : formation.units) {
        if (unit.id.empty()) continue;
        std::multimap<double, int> ends;
        for (auto pos : unit.buff_ranges) {
            const auto& buff = encounter.buff_ranges.at(pos);
            if (buff.from >= to || buff.to <= from || !std::binary_search(ranges.begin(), ranges.end(), &buff)) continue;
            int line{};
            if (!ends.empty() && ends.begin()->first <= buff.from) {
                line = ends.begin()->second;
                ends.erase(ends.begin());
            } else line = result.totalRows++;
            ends.emplace(buff.to, line);
            if (line >= begin && line < begin + TimelineArt::pageRows) bands.push_back({&buff, line - begin});
        }
    }
    result.rows = std::clamp(result.totalRows - begin, 0, TimelineArt::pageRows);
    if (result.rows) paint(result.bands, row * result.rows, [&](Graphics& g) {
        const auto lookup = [&](const char* key, const std::string& id) -> std::string {
            const auto group = names.find(key);
            if (group == names.end()) return {};
            const auto value = group->find(id);
            return value != group->end() && value->is_string() ? value->get<std::string>() : std::string{};
        };
        for (const auto& band : bands) {
            const auto& b = *band.data;
            const int px = x(b.from), py = band.y * row + 1, w = std::max(1, x(b.to) - px);
            SolidBrush fill(colors[b.group % colors.size()]);
            g.FillRectangle(&fill, px, py, w, row - 2);
            if (w < 15) continue;
            auto name = lookup("buffs", b.buff_id);
            auto label = b.target + "  /  " + (name.empty() ? b.buff_id : name);
            if (b.stacks > 1) label += " ×" + std::to_string(b.stacks);
            const auto effect = lookup("buff_descriptions", b.buff_id);
            if (!effect.empty()) label += " · " + effect;
            text(g, px + 2, py, w - 3, row - 2, label, 0xff0c1424);
        }
    });
    return result;
}

TimelineArt PaintTimeline(const Encounter& encounter, const Formation& formation, const nlohmann::json& names,
                          const ReportIcons& icons, std::span<const Timeline* const> events,
                          std::span<const BuffRange* const> ranges, double from, double to, int page) {
    Gdiplus::GdiplusStartupInput startup;
    ULONG_PTR token{};
    if (Gdiplus::GdiplusStartup(&token, &startup, nullptr) != Gdiplus::Ok) return {};
    struct Shutdown { ULONG_PTR token; ~Shutdown() { Gdiplus::GdiplusShutdown(token); } } shutdown{token};
    return PaintTimelinePixels(encounter, formation, names, icons, events, ranges, from, to, page, true);
}

namespace {
using namespace Gdiplus;
constexpr CLSID kPngCodec{0x557cf406,0x1a04,0x11d3,{0x9a,0x73,0x00,0x00,0xf8,0x1e,0xf3,0x2e}};
constexpr ARGB kPaper = 0xfff2f3f8, kAccent = 0xff0071e3, kViolet = 0xff6851d6, kRose = 0xffd92765;
constexpr ARGB kAmber = 0xffbf5e00, kInk = 0xff16171d, kMuted = 0xff626572;
constexpr ARGB kPalette[]{kAccent,kViolet,kRose,kAmber,0xff00866b};

void Panel(Graphics& g, int x, int y, int w, int h, int radius, ARGB surface=0xffffffff) {
    const auto shape = [](GraphicsPath& path, int x, int y, int w, int h, int r) {
        const int d = r*2;
        path.AddArc(x,y,d,d,180,90);
        path.AddArc(x+w-d,y,d,d,270,90);
        path.AddArc(x+w-d,y+h-d,d,d,0,90);
        path.AddArc(x,y+h-d,d,d,90,90);
        path.CloseFigure();
    };
    if (surface == 0xffffffff) {
        for (int pad : {4, 2, 1}) {
            GraphicsPath shadow;
            shape(shadow, x-pad, y+2-pad, w+2*pad, h+2*pad, radius+pad);
            SolidBrush shade(pad == 1 ? 0x071d2d50 : 0x031d2d50);
            g.FillPath(&shade, &shadow);
        }
    }
    GraphicsPath path;
    shape(path,x,y,w,h,radius);
    if (surface == kAccent && w > 200) {
        LinearGradientBrush fill(Rect(x,y,w,h), Color(0xff0755be), Color(0xff4872f5), 22.f);
        g.FillPath(&fill, &path);
        const auto state = g.Save();
        g.SetClip(&path);
        SolidBrush light(0x16ffffff);
        g.FillEllipse(&light, x+w-134, y-117, 204, 201);
        g.FillEllipse(&light, x+w-107, y-64, 169, 178);
        g.Restore(state);
    } else {
        SolidBrush fill(surface);
        g.FillPath(&fill,&path);
    }
}

ReportComposition Compose(const Encounter& e, const ReportLabels& labels) {
    ReportComposition composition;
    auto& slices = composition.slices;
    std::map<std::string, std::size_t> byKey;
    for (const auto& row : e.details) {
        const auto [it, added] = byKey.try_emplace(Detail::SkillKey(row.skill_id, row.skill), slices.size());
        if (added) slices.push_back({row.skill.empty() ? labels.other : row.skill, 0, 0, it->first});
        auto& item = slices[it->second];
        item.damage += row.damage;
        item.hits += row.hits;
    }
    std::stable_sort(slices.begin(), slices.end(), [](const auto& a, const auto& b) { return a.damage > b.damage; });
    composition.distinct = slices.size();
    if (slices.size() > 5) {
        for (std::size_t j = 5; j < slices.size(); ++j) {
            slices[4].damage += slices[j].damage;
            slices[4].hits += slices[j].hits;
        }
        slices.resize(5);
        slices.back().name = labels.other;
        slices.back().key.clear();
    }
    // Resolve links once on the worker. The aggregate slice has no individual key.
    for (auto& [key, index] : byKey) {
        const auto it = std::find_if(slices.begin(), slices.end(), [&](const auto& s) { return s.key == key; });
        index = it == slices.end() ? slices.size()-1 : static_cast<std::size_t>(it - slices.begin());
    }
    composition.detailSlices.reserve(e.details.size());
    for (const auto& row : e.details) {
        composition.detailSlices.push_back(byKey.at(Detail::SkillKey(row.skill_id, row.skill)));
    }
    return composition;
}

void Dashboard(Graphics& g, const Encounter& e, const HistoryLabel& meta, const ReportLabels& labels,
               const ReportIcons& icons, bool exporting = false, const Fight* live=nullptr,
               ReportComposition* output=nullptr, bool compact=false) {
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    g.SetTextRenderingHint(TextRenderingHintAntiAliasGridFit);
    g.Clear(Color(kPaper));
    FontFamily family(L"Microsoft YaHei UI");
    FontFamily numberFace(L"Segoe UI");
    const auto text = [&](int x, int y, int w, int h, int size, const std::string& s, ARGB color,
                          bool bold=false, StringAlignment align=StringAlignmentNear, bool numeric=false) {
        auto* face = numeric && numberFace.IsAvailable() ? &numberFace :
            family.IsAvailable() ? &family : FontFamily::GenericSansSerif();
        StringFormat format;
        format.SetAlignment(align);
        format.SetLineAlignment(StringAlignmentCenter);
        format.SetFormatFlags(StringFormatFlagsNoWrap);
        format.SetTrimming(StringTrimmingEllipsisCharacter);
        const auto value = Wide(s);
        SolidBrush brush(color);
        Font font(face, float(size), bold ? FontStyleBold : FontStyleRegular, UnitPixel);
        g.DrawString(value.c_str(),-1,&font,RectF(float(x),float(y),float(w),float(h)),&format,&brush);
    };
    const auto dot = [&](int x,int y,int r,ARGB color) {
        SolidBrush ink(color);
        g.FillEllipse(&ink,x-r,y-r,r*2,r*2);
    };
    const auto line = [&](int x,int y,int xx,int yy,ARGB color,float thick=1) {
        Pen pen(color,thick);
        pen.SetLineCap(LineCapRound,LineCapRound,DashCapRound);
        g.DrawLine(&pen,x,y,xx,yy);
    };
    const ReportLayout layout(e,exporting,compact);
    const auto glow=[&](int x,int y,int r,ARGB color) {
        GraphicsPath path;path.AddEllipse(x-r,y-r,r*2,r*2);
        PathGradientBrush b(&path); b.SetCenterColor(Color(color));
        Color edge(color&0xffffff);int one=1;b.SetSurroundColors(&edge,&one);
        g.FillPath(&b,&path);
    };
    const auto amount=[&](std::uint64_t n){
        return e.seconds && *e.seconds>0 ? Decimal(double(n)/ *e.seconds) : "-";
    };
    // Draw the section symbols here so the export doesn't depend on an icon font.
    const auto section = [&](int x, int y, int type, const std::string& title) {
        const auto ink = kPalette[type];
        Panel(g,x,y,30,30,10,(ink & 0xffffffu) | 0x19000000u);
        const int cx=x+15, cy=y+15;
        if (type == 0) {
            line(cx-8,cy+5,cx-3,cy-1,ink,2.5f);
            line(cx-3,cy-1,cx+1,cy+2,ink,2.5f);
            line(cx+1,cy+2,cx+8,cy-6,ink,2.5f);
            dot(cx+8,cy-6,2,ink);
        } else if (type == 1) {
            Pen arc(Color(ink),3.5f);
            g.DrawArc(&arc,cx-7,cy-7,14,14,8.f,254.f);
            g.DrawArc(&arc,cx-6,cy-8,14,14,-82.f,74.f);
        } else if (type == 2) {
            dot(cx-3,cy-4,4,ink);
            dot(cx+6,cy-2,3,ink);
            Panel(g,cx-10,cy+2,14,6,3,ink);
            Panel(g,cx+6,cy+3,5,5,2,ink);
        } else {
            for (int j : {-5,0,5}) {
                dot(cx-7,cy+j,1,ink);
                line(cx-2,cy+j,cx+7,cy+j,ink,2);
            }
        }
        text(x+38,y-3,270,35,20,title,kInk,true);
    };
    // Keep the title and the data visually separate at reduced display scales.
    glow(layout.Width()-190,5,470,0x20afc8ff);
    glow(180,0,360,0x1fc1adff);
    Panel(g,40,17,43,43,13,0xff0879ec);
    for (int i=0;i<4;++i) {
        constexpr int height[]{9,20,13,25};
        line(51+i*7,49,51+i*7,49-height[i],0xffffffff,4);
    }
    text(101,8,compact?300:500,60,32,labels.title,kInk,true);
    const int metaLeft=compact ? 401 : 670;
    text(metaLeft,17,layout.Width()-metaLeft-45,42,19,(meta.map.empty()?"":labels.map+" "+meta.map+"     ")+meta.date,kMuted,false,StringAlignmentFar);
    const std::array<std::string,4> captions{labels.damage,labels.dps,labels.hits,labels.time};
    const std::array<std::string,4> values{Group(e.damage),amount(e.damage),Group(e.hits),Decimal(e.duration)};
    const auto& bins=e.damage_curve;
    const auto peak=bins.empty()?0:*std::max_element(bins.begin(),bins.end());
    for(int i=0;i<4;++i) {
        const int x=40+304*i;
        if (compact) {
            g.ResetTransform();
            const float scale=706.f/592.f;
            g.TranslateTransform(40.f+304*(i%2)*scale,79.f+166*(i/2));
            g.ScaleTransform(scale,scale);
            g.TranslateTransform(-float(x),-79.f);
        }
        const ARGB color = i == 0 ? 0xffffffff : kPalette[i];
        Panel(g,x,79,288,126,24,i == 0 ? kAccent : 0xffffffff);
        const int cx=x+33,cy=111;
        dot(cx,cy,17,(color&0xffffffu)|0x19000000u);
        Pen pen(Color(color),2.2f);
        if(i==0) {
            line(cx-8,cy+6,cx-3,cy,color,2);line(cx-3,cy,cx+1,cy+2,color,2);
            line(cx+1,cy+2,cx+8,cy-7,color,2);line(cx+8,cy-7,cx+2,cy-7,color,2);line(cx+8,cy-7,cx+8,cy-1,color,2);
        } else if(i==1) {
            line(cx-10,cy,cx-6,cy,color,2);line(cx-6,cy,cx-2,cy-8,color,2);
            line(cx-2,cy-8,cx+2,cy+8,color,2);line(cx+2,cy+8,cx+6,cy,color,2);line(cx+6,cy,cx+10,cy,color,2);
        } else if(i==2) {
            g.DrawEllipse(&pen,cx-7,cy-7,14,14);
            dot(cx,cy,2,color);
            for(int d:{-1,1}) {line(cx+d*6,cy,cx+d*10,cy,color,2);line(cx,cy+d*6,cx,cy+d*10,color,2);}
        } else {
            g.DrawEllipse(&pen,cx-8,cy-8,16,16);
            line(cx,cy,cx,cy-5,color,2);line(cx,cy,cx+4,cy+2,color,2);
        }
        text(x+56,94,210,33,18,captions[i],i == 0 ? 0xfff5f8ff : 0xff555865);
        text(x+20,126,250,60,values[i].size()>9?27:39,values[i],i == 0 ? 0xffffffff : kInk,true,StringAlignmentNear,true);
        if(values[i].size()>6)continue;
        if(i<2 && peak) {
            std::array<double,12> series{};
            for(std::size_t j=0;j<bins.size();++j)series[j*series.size()/bins.size()]+=double(bins[j]);
            if(!i)for(std::size_t j=1;j<series.size();++j)series[j]+=series[j-1];
            const auto high=*std::max_element(series.begin(),series.end());
            int last=176;
            for(int k=0;k<12;++k){
                const int h=int(37*series[k]/high);
                const int px=x+173+k*8;
                if(i)line(px,175,px,174-h,k==11?color:0xc47b61ec,4.5f);
                else {
                    if(k)line(px-8,last,px,176-h,color,2.4f);
                    last=176-h;
                }
            }
            if(!i){dot(x+261,last,7,0x4cffffff);dot(x+261,last,3,0xffffffff);}
        } else if(i==2) {
            for(int j=0;j<24;++j)dot(x+181+(j%6)*15,139+(j/6)*13,4,
                j<static_cast<int>(std::min<std::uint64_t>(e.hits,24))?color:0xfff7e6ed);
        } else if(i==3){
            Pen base(Color(0xfff9ebdb),5.f),arc(Color(kAmber),5.f);
            arc.SetLineCap(LineCapRound,LineCapRound,DashCapRound);
            g.DrawEllipse(&base,x+208,112,57,57);
            g.DrawArc(&arc,x+208,112,57,57,-90.f,float(std::fmod(e.duration,60.)*6));
            const double angle=std::fmod(e.duration,60.)*.104719755;
            line(x+237,141,x+237+int(18*std::sin(angle)),141-int(18*std::cos(angle)),color,2);
            dot(x+237,141,3,color);
        }
    }
    auto composition = Compose(e, labels);
    const auto distinct = composition.distinct;
    const auto& skills = composition.slices;
    if (compact) g.ResetTransform();
    if(layout.charts) {
        if (compact) g.TranslateTransform(0,float(layout.trendY));
        Panel(g,40,223,706,263,24);
        section(62,237,0,labels.trend);
        if(peak) {
            constexpr int left=74,right=713,bottom=434;
            const auto col = [&](int i) { return left+i*(right-left)/static_cast<int>(bins.size()); };
            line(378,253,393,253,kAccent,2.5f);
            dot(386,253,4,kAccent);
            text(398,236,150,32,16,labels.cumulative,kMuted);
            Panel(g,533,246,8,14,3,kRose);
            text(548,236,179,32,16,labels.peak+"  "+Group(peak),kMuted);
            Pen guide(Color(0xffdfe3ea),1.f);
            guide.SetDashStyle(DashStyleDash);
            for(int i=0;i<=4;++i){
                g.DrawLine(&guide,left,bottom-35*i,right,bottom-35*i);
                const int x=left+i*(right-left)/4;
                text(x-34,440,68,33,16,Decimal(e.duration*i/4)+" s",kMuted,false,StringAlignmentCenter,true);
            }
            GraphicsPath curve;
            const int n=static_cast<int>(bins.size());
            std::uint64_t running=0;
            int prev=bottom;
            for(int i=0;i<n;++i) {
                const int h=std::max(2,static_cast<int>(122.0*double(bins[i])/double(peak)));
                int w=std::max(2,col(i+1)-col(i)-5);
                const int x=col(i)+2;
                if(bins[i]){
                    LinearGradientBrush bar(Rect(x,bottom-h,w,h+1),Color(0xfaff5480),Color(0x46ff8faa),90.f);
                    g.FillRectangle(&bar,x,bottom-h,w,h);
                    line(x,bottom-h,x+w-1,bottom-h,0xfffa5481,2);
                    if(bins[i]==peak){glow(x+w/2,bottom-h-9,17,0x50fc3b73);dot(x+w/2,bottom-h-9,3,kRose);}
                }
                running+=bins[i];
                const int y=bottom-static_cast<int>(140.0*double(running)/double(e.damage));
                const int mid=(col(i)+col(i+1))/2;
                curve.AddBezier(col(i),prev,mid,prev,mid,y,col(i+1),y);
                prev=y;
            }
            std::unique_ptr<GraphicsPath> area(curve.Clone());
            area->AddLine(right,prev,right,bottom);area->AddLine(right,bottom,left,bottom);
            area->CloseFigure();
            LinearGradientBrush gradient(Rect(left,292,right-left,147),Color(0x420080ff),Color(0x020080ff),90.f);
            g.FillPath(&gradient,area.get());
            Pen bloom(Color(0x0d007aff),8.f),trace(Color(kAccent),2.7f);
            g.DrawPath(&bloom,&curve);g.DrawPath(&trace,&curve);
            dot(right,prev,8,0xffffffff);dot(right,prev,5,kAccent);
        } else text(62,265,660,150,19,labels.noTiming,kMuted,false,StringAlignmentCenter);
        if (compact) {
            g.ResetTransform();
            g.TranslateTransform(float(layout.ringX),float(layout.ringY));
        }
        const int ringLeft=compact ? 40-layout.ringX : 762;
        Panel(g,ringLeft,223,compact?706:478,263,24);
        section(ringLeft+22,237,1,labels.composition);
        glow(868,375,91,0x160071e3);
        Pen base(Color(0xffedf1f8),18.f);
        g.DrawEllipse(&base,799,302,138,138);
        dot(868,371,53,0xffffffff);
        text(814,328,108,56,37,std::to_string(distinct),kInk,true,StringAlignmentCenter,true);
        text(809,381,118,31,16,labels.skill,kMuted,false,StringAlignmentCenter);
        double start=-90;
        const int step=composition.LegendStep();
        int y=composition.LegendTop();
        for(std::size_t i=0;i<skills.size();++i,y+=step) {
            const double share=double(skills[i].damage)/e.damage;
            const double degrees=share*360;
            Pen arc(Color(kPalette[i]),18.f);
            if (degrees > 0) {
                const bool rounded = degrees > 20 && distinct > 1;
                const auto gap = rounded ? 17.f : degrees > 4 && distinct > 1 ? 2.f : 0.f;
                if (rounded) arc.SetLineCap(LineCapRound,LineCapRound,DashCapRound);
                g.DrawArc(&arc,799,302,138,138,float(start)+gap/2,float(degrees)-gap);
            }
            start+=degrees;
            Panel(g,967,y+step/2-8,8,16,4,kPalette[i]);
            if(i+1<skills.size())line(985,y+step-1,1214,y+step-1,0xffebedf3);
            const auto& skill=skills[i];
            // Reserve the distinguishing digits instead of truncating two variants to the same prefix.
            const bool variant=skill.key.starts_with('#') && skill.name.ends_with(" "+skill.key);
            const auto title=variant ? skill.name.substr(0,skill.name.size()-skill.key.size()-1) : skill.name;
            if (variant && step==34) {
                text(985,y,60,32,15,title,kInk);
                text(1044,y,100,32,15,skill.key,kMuted,false,StringAlignmentNear,true);
            } else {
                text(985,y,150,32,17,title,kInk,step>34);
            }
            if(step>34) {
                const auto stats=Group(skill.damage)+"  ·  "+Group(skill.hits)+" "+labels.hits;
                text(985,y+26,variant ? 130 : 230,24,15,stats,kMuted);
                if (variant) text(1115,y+26,104,24,15,skill.key,kMuted,false,StringAlignmentFar,true);
            }
            text(1137,y,82,variant ? 32 : step,18,Decimal(share*100)+"%",kPalette[i],true,StringAlignmentFar,true);
        }
    }
    if (compact) g.ResetTransform();
    if(!layout.players && !layout.skills)return;
    int top=layout.top;
    const auto shown=[](int count,std::size_t total){
        return std::to_string(count)+(total>std::size_t(count)?" / "+std::to_string(total):"");
    };
    const auto heading=[&](int x,int w,int type,const std::string& title,const std::string& count) {
        Panel(g,x,top,w,type==2 ? layout.teamSize : layout.detailSize,24);
        section(x+22,top+12,type,title);
        const int badge=std::max(32,18+10*static_cast<int>(count.size()));
        Panel(g,x+w-22-badge,top+14,badge,26,13,0xfff1f3f8);
        text(x+w-22-badge,top+13,badge,27,16,count,kMuted,true,StringAlignmentCenter,true);
        line(x+22,top+51,x+w-22,top+51,0xffe4e5ea);
    };
    const int split=compact ? 706 : layout.players&&layout.skills?480:1200;
    if(layout.players)heading(40,split,2,labels.team,shown(layout.players,e.players.size()));
    std::map<std::string,std::array<std::uint64_t,2>> parts;
    if (live) for (const auto& row:live->rows)
        parts[std::to_string(row.player)]={static_cast<std::uint64_t>(std::round(row.hero)),
            static_cast<std::uint64_t>(std::round(row.pet))};
    for (const auto& hit:e.timeline)
        if (hit.kind=="hit" && hit.amount && !hit.player.empty() &&
            (hit.actor_kind=="hero" || hit.actor_kind=="pet"))
            parts[hit.player][hit.actor_kind=="pet"]+=*hit.amount;
    for(int i=0;i<layout.players;++i) {
        const int row=(layout.teamSize-68)/layout.players;
        const int y=top+59+i*row;
        const auto& player=e.players[i];
        const auto name=player.name==player.id || player.name.empty()?labels.player+" "+std::to_string(i+1):player.name;
        const double share=e.damage?double(player.damage)/double(e.damage):0;
        const auto c=kPalette[i%5];
        Panel(g,63,y+5,27,27,9,(c&0xffffffu)|0x1b000000u);
        text(63,y+4,27,28,15,std::to_string(i+1),c,true,StringAlignmentCenter,true);
        text(96,y,split-318,37,19,name,kInk,true);
        text(40+split-278,y,161,37,22,Group(player.damage),kInk,true,StringAlignmentFar,true);
        text(40+split-114,y,93,37,18,Decimal(share*100)+"%",c,true,StringAlignmentFar,true);
        const int track=split-52;
        line(66,y+43,66+track,y+43,0xffe9ecf2,6);
        if(share>0)line(66,y+43,66+int(track*share),y+43,c,6);
        const auto it=parts.find(player.id);
        const bool full=player.attributed && it!=parts.end() && it->second[0]+it->second[1]==player.damage;
        const std::string fields[]{labels.hero,labels.pet,labels.dps};
        for(int k=0;k<3;++k){
            const int cell=(split-35)/3,x=60+k*cell;
            const auto value=k==2?amount(player.damage):full?amount(it->second[k]):"-";
            if(row>=140){
                const int h=std::min(92,row-73);
                Panel(g,x,y+65,cell-7,h,15,(kPalette[k]&0xffffffu)|0x0f000000u);
                dot(x+15,y+87,4,kPalette[k]);
                text(x+23,y+72,cell-30,28,16,fields[k],kMuted);
                text(x+10,y+98,cell-18,h-36,value.size()>7?19:26,value,kPalette[k],true,StringAlignmentNear,true);
            } else {
                Panel(g,x,y+54,cell-7,28,9,(kPalette[k]&0xffffffu)|0x10000000u);
                text(x,y+52,cell-7,31,15,fields[k]+" "+value,kPalette[k],false,StringAlignmentCenter);
            }
        }
        if(i+1<layout.players)line(62,y+row-3,split+16,y+row-3,0xffe7e8ed);
    }
    if(layout.skills) {
        top=layout.detailTop;
        if (compact) g.TranslateTransform(float(layout.detailX),0);
        const int x=compact || layout.players ? 536 : 40;
        heading(x,1240-x,3,labels.breakdown,shown(layout.skills,e.details.size()));
        std::map<std::string,std::unique_ptr<Bitmap>> cache;
        const int row=(layout.detailSize-68)/layout.skills;
        for(int i=0;i<layout.skills;++i) {
            const auto& d=e.details[i];
            const int y=top+59+i*row+(row-64)/2;
            const auto name=d.skill.empty()?labels.other:d.skill;
            const ARGB color=kPalette[composition.detailSlices[i]];
            Bitmap* image{};
            if(!d.skill_id.empty()) {
                auto [entry,fresh]=cache.try_emplace(d.skill_id);
                if(fresh)entry->second=SkillBitmap(icons,d.skill_id,38);
                image=entry->second.get();
            }
            Panel(g,x+21,y+9,46,46,13,image ? 0xff30394f : (color&0xffffffu)|0x19000000u);
            if(image)g.DrawImage(image,x+25,y+13,38,38);
            else text(x+21,y+9,46,46,19,std::to_string(i+1),color,true,StringAlignmentCenter,true);
            text(x+78,y+1,871-x,30,18,name,kInk,true);
            auto source=d.source;
            if(layout.players>1 && !d.player_name.empty() && d.player_name!=d.player)
                source=d.player_name+" / "+source;
            text(x+78,y+30,871-x,26,15,source+"  →  "+d.target,kMuted);
            text(952,y+2,108,28,15,Group(d.hits)+" "+labels.hits,kMuted,false,StringAlignmentFar);
            text(1066,y+1,151,30,21,Group(d.damage),color,true,StringAlignmentFar,true);
            line(981,y+43,1210,y+43,0xffebedf3,5);
            if(e.damage && d.damage)line(981,y+43,981+int(229.*d.damage/e.damage),y+43,color,5);
            if(i+1<layout.skills)line(x+22,y+32+row/2,1217,y+32+row/2,0xffe7e8ed);
        }
    }
    if (output) *output = std::move(composition);
}
} // namespace

std::vector<std::uint8_t> OverviewPng(const Encounter& e, const HistoryLabel& meta, const ReportLabels& labels, const ReportIcons& icons, const Fight* live, ReportComposition* composition, bool compact) {
    using namespace Gdiplus;
    GdiplusStartupInput startup;
    ULONG_PTR token{};
    if(GdiplusStartup(&token,&startup,nullptr)!=Ok) return {};
    struct Shutdown { ULONG_PTR token; ~Shutdown(){GdiplusShutdown(token);} } shutdown{token};
    const ReportLayout layout(e,false,compact);
    Bitmap bitmap(layout.Width(),layout.Height(),PixelFormat32bppARGB);
    {Graphics g(&bitmap); Dashboard(g,e,meta,labels,icons,false,live,composition,compact);}
    IStream* stream{};
    if(FAILED(CreateStreamOnHGlobal(nullptr,TRUE,&stream))) return {};
    const std::unique_ptr<IStream,void(*)(IStream*)> owner(stream,[](IStream* s){s->Release();});
    STATSTG info{};
    if(bitmap.Save(stream,&kPngCodec,nullptr)!=Ok || FAILED(stream->Stat(&info,STATFLAG_NONAME)) ||
        info.cbSize.HighPart || FAILED(stream->Seek({},STREAM_SEEK_SET,nullptr))) return {};
    std::vector<std::uint8_t> bytes(info.cbSize.LowPart);
    ULONG read{};
    if(FAILED(stream->Read(bytes.data(),info.cbSize.LowPart,&read)) || read!=bytes.size())return {};
    return bytes;
}

Error SavePng(const Encounter& e, const HistoryLabel& meta, const ReportLabels& labels,
              const std::filesystem::path& output, const nlohmann::json& names, const ReportIcons& icons) {
    using namespace Gdiplus;
    if (output.extension() != L".png") return Error::Invalid;
    GdiplusStartupInput startup;
    ULONG_PTR token{};
    if (GdiplusStartup(&token, &startup, nullptr) != Ok) return Error::File;
    struct Shutdown { ULONG_PTR token; ~Shutdown() { GdiplusShutdown(token); } } shutdown{token};
    const ReportLayout layout(e,true);
    int height=layout.Height()+64;
    std::vector<TimelineArt> charts;
    if (e.duration > 0 && !e.formations.empty()) {
        std::vector<const Timeline*> events;
        std::vector<const BuffRange*> buffs;
        for (const auto& event : e.timeline) events.push_back(&event);
        for (const auto& buff : e.buff_ranges) buffs.push_back(&buff);
        for (const auto& team : e.formations) {
            if (charts.size() == 3) break;
            auto& chart = charts.emplace_back(PaintTimelinePixels(e, team, names, icons, events, buffs, 0, e.duration, 0, false));
            height += 66 + chart.rows * chart.buffHeight;
            for (const auto& lane : chart.lanes) if (!lane.empty()) height += chart.laneHeight;
        }
    }
    Bitmap canvas(1280, height, PixelFormat32bppARGB);
    if (canvas.GetLastStatus() != Ok) return Error::File;
    Graphics g(&canvas);
    g.SetTextRenderingHint(TextRenderingHintAntiAliasGridFit);
    Dashboard(g,e,meta,labels,icons,true);
    FontFamily family(L"Microsoft YaHei UI");
    auto* face = family.IsAvailable() ? &family : FontFamily::GenericSansSerif();
    constexpr ARGB ink=kInk, gray=kMuted, blue=kAccent;
    const auto box = [&](int x, int y, int w, int h, ARGB color) {
        SolidBrush brush(color);
        g.FillRectangle(&brush, x, y, w, h);
    };
    const auto text = [&](int x, int y, int w, int size, const std::string& s, ARGB color, bool right=false) {
        const auto value = Wide(s);
        Font font(face, static_cast<float>(size), size >= 28 ? FontStyleBold : FontStyleRegular, UnitPixel);
        StringFormat format;
        format.SetFormatFlags(StringFormatFlagsNoWrap);
        format.SetTrimming(StringTrimmingEllipsisCharacter);
        format.SetAlignment(right ? StringAlignmentFar : StringAlignmentNear);
        SolidBrush brush(color);
        g.DrawString(value.c_str(), -1, &font, RectF(float(x), float(y), float(w), float(size*2)), &format, &brush);
    };
    int y=layout.Height();
    for (std::size_t i = 0; i < charts.size(); ++i) {
        auto& chart = charts[i];
        const auto& team = e.formations[i];
        int panelHeight=56+chart.rows*chart.buffHeight;
        for (const auto& lane:chart.lanes) if (!lane.empty())panelHeight+=chart.laneHeight;
        Panel(g,40,y,1200,panelHeight,23);
        y += 10;
        auto player = team.name;
        if (player.empty() || player == team.player_id) {
            const auto found = std::find_if(e.players.begin(), e.players.end(),
                [&](const Player& p) { return p.id == team.player_id; });
            player = found == e.players.end() ? "" : "#" + std::to_string(1 + (found - e.players.begin()));
        }
        text(60, y, 210, 18, player.empty() ? labels.timeline : labels.timeline + "  /  " + player, blue);
        for (int n = 0; n <= 4; ++n) {
            const int x = 278 + n * 236;
            text(n == 4 ? x - 125 : x, y, 125, 17, Decimal(e.duration * n / 4) + " s", gray, n == 4);
        }
        y += 34;
        const auto strip = [&](std::vector<std::uint32_t>& pixels, int h, const std::string& label) {
            if (pixels.empty()) return;
            box(56, y, 222, h, 0xfff4f6fb);
            text(62, y + (h - 22) / 2, 220, 16, label, ink);
            Bitmap image(chart.width, h, chart.width * 4, PixelFormat32bppARGB, reinterpret_cast<BYTE*>(pixels.data()));
            g.DrawImage(&image, 278, y, 944, h);
            y += h;
        };
        for (std::size_t slot = 0; slot < team.units.size(); ++slot)
            strip(chart.lanes[slot], chart.laneHeight, team.units[slot].name);
        strip(chart.bands, chart.rows * chart.buffHeight, labels.buffs);
        y += 22;
    }
    text(42,height-49,590,16,"Cabbird   /   DamageStats",gray);
    if(e.partial) text(661,height-49,577,18,labels.partial,gray,true);
    g.Flush(FlushIntentionSync);
    std::filesystem::create_directories(output.parent_path());
    auto tmp=output;
    tmp+=L"."+std::to_wstring(std::random_device{}())+L".tmp";
    if (canvas.Save(tmp.c_str(),&kPngCodec,nullptr)==Ok && MoveFileW(tmp.c_str(),output.c_str())) return Error::None;
    DeleteFileW(tmp.c_str());
    return std::filesystem::exists(output)?Error::Exists:Error::File;
}
}
