#include "creature_lab.hpp"
#include "creature_view.hpp"
#include "../ui/editor_ui.hpp"

#include <glm/common.hpp>
#include <glm/geometric.hpp>
#include <glm/gtc/quaternion.hpp>
#include <glm/trigonometric.hpp>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <cstring>
#ifdef _WIN32
#include "../platform/windows_api.hpp"
#else
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace venn {
using glm::vec3;
using ui::px;

namespace {
constexpr float opening = .32f;  // Tangente de meia abertura vertical.
constexpr float upright = 1.5707f;
constexpr float cell = 2;        // Pixels por casa da máscara do contorno.
constexpr ImU32 background = IM_COL32(23,28,32,255), gridInk = IM_COL32(38,50,53,255), axisInk = IM_COL32(58,75,78,255);
constexpr ImU32 accentInk = IM_COL32(120,245,203,255), lethalInk = IM_COL32(232,88,76,255);
constexpr ImU32 bloodInk = IM_COL32(112,16,12,255); // Ferida na sala de teste.

ImU32 shade(ImU32 color, float light, CreatureView::Tone tone) {
    using Tone = CreatureView::Tone;
    float c[3];
    for (int i = 0; i < 3; ++i) c[i] = float((color >> (8*i)) & 0xff);
    if (tone == Tone::Marked || tone == Tone::Lethal) {
        const ImU32 ink = tone == Tone::Lethal ? lethalInk : accentInk;
        for (int i = 0; i < 3; ++i) c[i] += (float((ink >> (8*i)) & 0xff)-c[i])*.34f;
        light *= 1.12f;
    } else if (tone == Tone::Faded) {
        const float grey = (c[0]+c[1]+c[2])/3;
        for (float& v : c) v = grey+(v-grey)*.5f;
        light *= .62f;
    }
    ImU32 out = 0xff000000u;
    for (int i = 0; i < 3; ++i) out |= ImU32(std::clamp(c[i]*light,0.f,255.f)) << (8*i);
#ifdef IMGUI_USE_BGRA_PACKED_COLOR
    out = (out & 0xff00ff00u) | ((out & 0xffu) << 16) | ((out >> 16) & 0xffu);
#endif
    return out;
}

// Lado do quadrado do chão: 1, 2 ou 5 vezes uma potência de dez, em metros.
float spacing(float extent) {
    const float power = std::pow(10.f,std::floor(std::log10(extent/8)));
    const float times = extent/8/power;
    return power*(times <= 1 ? 1 : times <= 2 ? 2 : times <= 5 ? 5 : 10);
}

// Luz presa à câmera: o lado visto fica sempre claro. Membrana e folha têm uma face só e são vistas pelos dois lados.
float lighting(const Orbit::Lens& view, vec3 normal) {
    static const vec3 light = glm::normalize(vec3(-.4f,.6f,.7f));
    vec3 n(glm::dot(normal,view.right),glm::dot(normal,view.up),glm::dot(normal,view.back));
    if (n.z < 0) n = -n;
    return .42f+.72f*std::max(0.f,glm::dot(n,light));
}

// `total` vértices de triângulos soltos, em lotes pequenos: a lista troca a base dos índices de 16 bits entre um e outro.
void pour(ImDrawList& list, std::size_t total, auto&& write) {
    constexpr std::size_t batch = 3*4096;
    for (std::size_t from = 0; from < total; from += batch) {
        const auto count = std::min(batch,total-from);
        list.PrimReserve(int(count),int(count));
        write(from,count,list._VtxWritePtr);
        for (std::size_t k = 0; k < count; ++k) list._IdxWritePtr[k] = ImDrawIdx(list._VtxCurrentIdx+k);
        list._VtxWritePtr += count;
        list._IdxWritePtr += count;
        list._VtxCurrentIdx += unsigned(count);
    }
}

void cylinder(ImDrawList& list, const Orbit::Lens& view, vec3 feet, const glm::quat& turn, CreatureView::Volume volume,
              ImU32 ink, float width) {
    constexpr int sides = 40;
    const auto rim = [&](int k, float y) {
        const float a = 6.2831853f*float(k)/float(sides);
        return feet+turn*vec3(volume.radius*std::cos(a),y,volume.radius*std::sin(a));
    };
    for (int k = 0; k < sides; ++k) {
        for (const float y : {0.f,volume.height}) view.line(list,rim(k,y),rim(k+1,y),ink,width);
        if (k%10 == 0) view.line(list,rim(k,0),rim(k,volume.height),ink,width);
    }
}
} // namespace

vec3 Orbit::Lens::local(vec3 p) const {
    const vec3 d = p-eye;
    return {glm::dot(d,right),glm::dot(d,up),-glm::dot(d,back)};
}
vec3 Orbit::Lens::ray(ImVec2 mouse) const { return -back+(right*(mouse.x-middle.x)-up*(mouse.y-middle.y))/focal; }

void Orbit::Lens::line(ImDrawList& list, vec3 from, vec3 to, ImU32 color, float width) const {
    vec3 a = local(from), b = local(to);
    if (a.z < near && b.z < near) return;
    if (a.z < near) a += (b-a)*((near-a.z)/(b.z-a.z));
    if (b.z < near) b += (a-b)*((near-b.z)/(a.z-b.z));
    list.AddLine(screen(a),screen(b),color,width);
}

void Orbit::Lens::face(ImDrawList& list, std::span<const vec3> corners, ImU32 color) const {
    ImVec2 points[8];
    int count = 0;
    vec3 a = local(corners.back());
    for (const auto& corner : corners) {
        const vec3 b = local(corner);
        if ((a.z < near) != (b.z < near)) points[count++] = screen(a+(b-a)*((near-a.z)/(b.z-a.z)));
        if (b.z >= near) points[count++] = screen(b);
        a = b;
    }
    if (count > 2) list.AddConvexPolyFilled(points,count,color);
}

Orbit::Lens Orbit::lens() const {
    const float sy = std::sin(yaw), cy = std::cos(yaw), sp = std::sin(pitch), cp = std::cos(pitch);
    const vec3 back(sy*cp,sp,cy*cp), right(cy,0,-sy);
    return {target+back*distance,right,glm::cross(back,right),back,{at.x+size.x*.5f,at.y+size.y*.5f},size.y*.5f/opening,distance*.02f};
}

void Orbit::fit(vec3 low, vec3 high, ImVec2 margin) {
    target = (low+high)*.5f;
    distance = 0;
    const auto view = lens();
    const float width = std::max(1.f,size.x*.5f-margin.x), height = std::max(1.f,size.y*.5f-margin.y);
    for (int k = 0; k < 8; ++k) {
        // A distância zero põe o olho no alvo: `p.z` é o quanto o canto avança para a câmera.
        const vec3 p = view.local({k & 1 ? high.x : low.x,k & 2 ? high.y : low.y,k & 4 ? high.z : low.z});
        distance = std::max(distance,-p.z+view.focal*std::max(std::abs(p.x)/width,std::abs(p.y)/height));
    }
    distance = std::max(distance,1e-3f);
}

void Orbit::steer(bool over, bool held, float whole) {
    const auto& io = ImGui::GetIO();
    if (held && ImGui::IsMouseDragging(ImGuiMouseButton_Left)) {
        yaw = std::remainder(yaw-io.MouseDelta.x*.008f,6.2831853f);
        pitch = std::clamp(pitch+io.MouseDelta.y*.008f,-upright,upright);
    } else if (held && (ImGui::IsMouseDragging(ImGuiMouseButton_Middle,0) || ImGui::IsMouseDragging(ImGuiMouseButton_Right,0))) {
        const auto view = lens();
        target += (view.up*io.MouseDelta.y-view.right*io.MouseDelta.x)*(distance/view.focal);
    }
    if (over && io.MouseWheel != 0) distance = std::clamp(distance*std::pow(.88f,io.MouseWheel),whole*.05f,whole*20);
}

bool CreatureView::load(const nlohmann::json& reply, bool keep) {
    const auto& path = reply.at("arquivo").get_ref<const std::string&>();
    const auto count = reply.at("triangulos").get<std::uint32_t>(), blocks = reply.at("quadros").get<std::uint32_t>();
    const std::size_t size = std::size_t(count)*blocks*3*sizeof(Vertex);
#ifdef _WIN32
    const auto file = CreateFileW(std::filesystem::path(path).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE,
                                  nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER length{};
    const void* mapped = nullptr;
    if (size && GetFileSizeEx(file,&length) && std::size_t(length.QuadPart) == size) {
        if (const auto mapping = CreateFileMappingW(file,nullptr,PAGE_READONLY,0,0,nullptr)) {
            mapped = MapViewOfFile(mapping,FILE_MAP_READ,0,0,size);
            CloseHandle(mapping);
        }
    }
    CloseHandle(file);
    if (!mapped) return false;
#else
    void* mapped = MAP_FAILED;
    if (const int file = ::open(path.c_str(),O_RDONLY | O_CLOEXEC); file >= 0) {
        struct stat info{};
        // Tamanho diferente do anunciado: ler além do fim do arquivo derrubaria o editor.
        if (size && ::fstat(file,&info) == 0 && std::size_t(info.st_size) == size)
            mapped = ::mmap(nullptr,size,PROT_READ,MAP_PRIVATE,file,0);
        ::close(file);
    }
    if (mapped == MAP_FAILED) return false;
#endif
    clear();
    data = static_cast<const Vertex*>(mapped);
    bytes = size;
    triangles = count;
    frames = blocks;
    seconds = reply.at("segundos");
    for (const auto& row : reply.at("partes"))
        parts.push_back({row.at("malha"),row.at("osso"),row.at("acima"),row.at("primeiro"),row.at("quantos")});
    for (int axis = 0; axis < 3; ++axis) {
        low[axis] = reply.at("baixo").at(size_t(axis));
        high[axis] = reply.at("alto").at(size_t(axis));
    }
    boxes.resize(parts.size());
    if (keep) return true;
    const vec3 extent = high-low;
    camera.yaw = .5f;
    // Um corpo rente ao chão só mostra as partes visto de cima.
    camera.pitch = extent.y < .35f*std::max(extent.x,extent.z) ? 1.1f : .3f;
    framing = true;
    return true;
}

void CreatureView::clear() {
#ifdef _WIN32
    if (data) UnmapViewOfFile(data);
#else
    if (data) ::munmap(const_cast<Vertex*>(data),bytes);
#endif
    data = nullptr;
    bytes = 0;
    triangles = frames = 0;
    time = 0;
    parts.clear();
    stale = true;
}

void CreatureView::look(Side side) {
    camera.yaw = side == Side::Left ? upright : 0;
    camera.pitch = side == Side::Top ? upright : 0;
    framing = true;
}

void CreatureView::cook() {
    cooked = camera;
    stale = false;
    const auto view = camera.lens();
    const float near = view.near;
    const Vertex* source = data+std::size_t(camera.frame)*triangles*3;
    const ImVec2 white = ImGui::GetFontTexUvWhitePixel();
    constexpr float far = 1e30f;
    projected.resize(std::size_t(triangles)*3);
    order.clear();
    for (std::size_t r = 0; r < parts.size(); ++r) {
        Box box{{far,far},{-far,-far}};
        for (std::uint32_t t = parts[r].first; t < parts[r].first+parts[r].count; ++t) {
            float depth = 0;
            bool visible = true;
            for (int k = 0; k < 3; ++k) {
                vec3 p = view.local(source[t*3+k].position);
                visible = visible && p.z > near;
                if (visible) {
                    const ImVec2 at = view.screen(p);
                    p.x = at.x;
                    p.y = at.y;
                }
                projected[t*3+k] = p;
                depth += p.z;
            }
            if (!visible) continue;
            for (int k = 0; k < 3; ++k) {
                const vec3& p = projected[t*3+k];
                box.low = {std::min(box.low.x,p.x),std::min(box.low.y,p.y)};
                box.high = {std::max(box.high.x,p.x),std::max(box.high.y,p.y)};
            }
            order.push_back({depth,t});
        }
        boxes[r] = box;
    }
    std::ranges::sort(order,std::ranges::greater{},&std::pair<float,std::uint32_t>::first);
    std::size_t part = 0;
    soup.resize(order.size()*3);
    auto* out = soup.data();
    for (const auto& [depth,t] : order) {
        if (t < parts[part].first || t >= parts[part].first+parts[part].count)
            part = std::size_t(std::ranges::upper_bound(parts,t,{},&Range::first)-parts.begin())-1;
        for (int k = 0; k < 3; ++k) {
            const auto& v = source[t*3+k];
            const auto& p = projected[t*3+k];
            *out++ = {{p.x,p.y},white,shade(v.color,lighting(view,v.normal),shown[part])};
        }
    }
    strokes.clear();
    outline(Tone::Marked);
    outline(Tone::Lethal);
}

// Contorno da silhueta: pinta as partes numa máscara, amacia e segue a linha de meio tom.
void CreatureView::outline(Tone tone) {
    Box box{{camera.at.x+camera.size.x,camera.at.y+camera.size.y},camera.at};
    bool any = false;
    for (std::size_t r = 0; r < parts.size(); ++r) if (shown[r] == tone && boxes[r].low.x <= boxes[r].high.x) {
        any = true;
        box.low = {std::min(box.low.x,boxes[r].low.x),std::min(box.low.y,boxes[r].low.y)};
        box.high = {std::max(box.high.x,boxes[r].high.x),std::max(box.high.y,boxes[r].high.y)};
    }
    // Uma folga além da área: o contorno cortado pela borda não vira uma linha sobre ela.
    constexpr float margin = 4*cell;
    box.low = {std::max(box.low.x,camera.at.x-margin)-margin,std::max(box.low.y,camera.at.y-margin)-margin};
    box.high = {std::min(box.high.x,camera.at.x+camera.size.x+margin)+margin,
                std::min(box.high.y,camera.at.y+camera.size.y+margin)+margin};
    if (!any || box.high.x <= box.low.x || box.high.y <= box.low.y) return;
    const int width = int((box.high.x-box.low.x)/cell)+1, height = int((box.high.y-box.low.y)/cell)+1;
    mask.assign(std::size_t(width)*height,0);
    const auto spot = [&](const vec3& p) { return ImVec2{(p.x-box.low.x)/cell,(p.y-box.low.y)/cell}; };
    for (std::size_t r = 0; r < parts.size(); ++r) if (shown[r] == tone)
        for (std::uint32_t t = parts[r].first; t < parts[r].first+parts[r].count; ++t) {
            if (projected[t*3].z <= camera.distance*.02f || projected[t*3+1].z <= camera.distance*.02f ||
                projected[t*3+2].z <= camera.distance*.02f) continue;
            const ImVec2 a = spot(projected[t*3]), b = spot(projected[t*3+1]), c = spot(projected[t*3+2]);
            const int top = std::max(0,int(std::floor(std::min({a.y,b.y,c.y})))),
                      bottom = std::min(height-1,int(std::ceil(std::max({a.y,b.y,c.y}))));
            for (int y = top; y <= bottom; ++y) {
                // Faixa de uma linha inteira, para que o triângulo fino também marque a máscara.
                float from = 1e30f, to = -1e30f;
                for (const auto& [p,q] : {std::pair{a,b},{b,c},{c,a}}) {
                    if (std::max(p.y,q.y) < float(y)-.5f || std::min(p.y,q.y) > float(y)+.5f) continue;
                    const float slope = std::abs(q.y-p.y) > 1e-4f ? (q.x-p.x)/(q.y-p.y) : 0;
                    for (const float edge : {std::clamp(float(y)-.5f,std::min(p.y,q.y),std::max(p.y,q.y)),
                                             std::clamp(float(y)+.5f,std::min(p.y,q.y),std::max(p.y,q.y))}) {
                        const float x = slope != 0 ? p.x+slope*(edge-p.y) : p.x;
                        from = std::min(from,x);
                        to = std::max(to,x);
                    }
                    if (slope == 0) {
                        from = std::min(from,q.x);
                        to = std::max(to,q.x);
                    }
                }
                const int first = std::max(0,int(std::lround(std::max(from,-1.f)))),
                          last = std::min(width-1,int(std::lround(std::min(to,float(width)))));
                for (int x = first; x <= last; ++x) mask[std::size_t(y)*width+x] = 1;
            }
        }
    smooth.resize(mask.size());
    for (int pass = 0; pass < 2; ++pass) {
        std::ranges::fill(smooth,0.f);
        for (int y = 1; y+1 < height; ++y) for (int x = 1; x+1 < width; ++x) {
            const float* at = &mask[std::size_t(y)*width+x];
            smooth[std::size_t(y)*width+x] = (at[0]*4+(at[-1]+at[1]+at[-width]+at[width])*2+
                                             at[-width-1]+at[-width+1]+at[width-1]+at[width+1])/16;
        }
        mask.swap(smooth);
    }
    for (int y = 0; y+1 < height; ++y) for (int x = 0; x+1 < width; ++x) {
        const float* at = &mask[std::size_t(y)*width+x];
        const float corner[4] = {at[0],at[1],at[width+1],at[width]};
        const int inside = int(corner[0] > .5f)+int(corner[1] > .5f)+int(corner[2] > .5f)+int(corner[3] > .5f);
        if (!inside || inside == 4) continue;
        constexpr ImVec2 place[4] = {{0,0},{1,0},{1,1},{0,1}};
        ImVec2 cuts[4];
        int found = 0;
        for (int k = 0; k < 4; ++k) {
            const float p = corner[k], q = corner[(k+1)%4];
            if ((p > .5f) == (q > .5f)) continue;
            const float s = (.5f-p)/(q-p);
            const ImVec2 u = place[k], v = place[(k+1)%4];
            cuts[found++] = {box.low.x+(float(x)+u.x+(v.x-u.x)*s)*cell,box.low.y+(float(y)+u.y+(v.y-u.y)*s)*cell};
        }
        for (int k = 0; k+1 < found; k += 2) strokes.push_back({cuts[k],cuts[k+1],tone});
    }
}

int CreatureView::pick(ImVec2 mouse) const {
    const auto view = camera.lens();
    const vec3 ray = view.ray(mouse);
    const Vertex* source = data+std::size_t(camera.frame)*triangles*3;
    float closest = 1e30f;
    int found = -1;
    for (std::size_t r = 0; r < parts.size(); ++r) {
        if (mouse.x < boxes[r].low.x || mouse.x > boxes[r].high.x || mouse.y < boxes[r].low.y || mouse.y > boxes[r].high.y) continue;
        for (std::uint32_t t = parts[r].first; t < parts[r].first+parts[r].count; ++t) {
            const vec3 a = source[t*3].position, u = source[t*3+1].position-a, v = source[t*3+2].position-a;
            const vec3 p = glm::cross(ray,v), d = view.eye-a;
            const float det = glm::dot(u,p);
            if (det == 0) continue;
            const float s = glm::dot(d,p)/det;
            if (s < 0 || s > 1) continue;
            const vec3 q = glm::cross(d,u);
            const float w = glm::dot(ray,q)/det;
            if (w < 0 || s+w > 1) continue;
            if (const float hit = glm::dot(v,q)/det; hit > 0 && hit < closest) {
                closest = hit;
                found = int(r);
            }
        }
    }
    return found;
}

void CreatureView::floor(ImDrawList& list) const {
    const auto view = camera.lens();
    const float step = spacing(std::max({high.x-low.x,high.y-low.y,high.z-low.z,1e-3f}));
    const int count = 8;
    const vec3 middle{std::round((low.x+high.x)*.5f/step)*step,0,std::round((low.z+high.z)*.5f/step)*step};
    const float reach = step*float(count);
    for (int k = -count; k <= count; ++k) {
        const float x = middle.x+float(k)*step, z = middle.z+float(k)*step;
        view.line(list,{x,0,middle.z-reach},{x,0,middle.z+reach},std::abs(x) < step*.5f ? axisInk : gridInk,1);
        view.line(list,{middle.x-reach,0,z},{middle.x+reach,0,z},std::abs(z) < step*.5f ? axisInk : gridInk,1);
    }
    char text[48];
    if (step < 1) std::snprintf(text,sizeof(text),"Quadro: %g cm",double(std::round(step*1000)/10));
    else std::snprintf(text,sizeof(text),"Quadro: %g m",double(step));
    list.AddText({camera.at.x+px(12),camera.at.y+camera.size.y-px(10)-ImGui::GetTextLineHeight()},
                 ImGui::GetColorU32(ImGuiCol_TextDisabled),text);
}

CreatureView::Pointed CreatureView::draw(const Area& area, std::span<const Tone> tones, std::span<const Label> labels,
                                         Volume volume) {
    Pointed result;
    const auto& io = ImGui::GetIO();
    if (area.size.x < 1 || area.size.y < 1) return result;
    ImGui::SetCursorScreenPos(area.at);
    // Itens desenhados depois, como os botões sobre a vista, continuam recebendo o clique.
    ImGui::SetNextItemAllowOverlap();
    ImGui::InvisibleButton("##modelo",area.size,ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight |
                                                ImGuiButtonFlags_MouseButtonMiddle);
    const bool over = ImGui::IsItemHovered(), held = ImGui::IsItemActive();
    const bool resized = camera.size.x != area.size.x || camera.size.y != area.size.y;
    camera.at = area.at;
    camera.size = area.size;
    if (framing || (framed && resized)) {
        camera.fit(low,high,{px(56),px(48)});
        framing = false;
        framed = true;
    }
    const Shot before = camera;
    camera.steer(over,held,std::max(glm::length(high-low),1e-3f));
    if (!(camera == before)) framed = false;
    if (frames > 1) {
        time = std::fmod(time+io.DeltaTime,seconds);
        camera.frame = std::min(frames-1,std::uint32_t(std::lround(time/seconds*float(frames-1))));
    } else camera.frame = 0;
    if (!std::ranges::equal(tones,shown)) {
        shown.assign(tones.begin(),tones.end());
        stale = true;
    }
    if (stale || !(camera == cooked)) cook();

    auto& list = *ImGui::GetWindowDrawList();
    const ImVec2 end{area.at.x+area.size.x,area.at.y+area.size.y};
    list.PushClipRect(area.at,end,true);
    list.AddRectFilled(area.at,end,background);
    floor(list);
    pour(list,soup.size(),[&](std::size_t from, std::size_t count, ImDrawVert* out) {
        std::memcpy(out,soup.data()+from,count*sizeof(ImDrawVert));
    });
    for (const auto& s : strokes) list.AddLine(s.from,s.to,s.tone == Tone::Lethal ? lethalInk : accentInk,px(2));
    if (volume.height > 0 && volume.radius > 0) {
        cylinder(list,camera.lens(),{},{1,0,0,0},volume,IM_COL32(120,190,200,190),px(1.4f));
    }
    // Rótulos acima de cada parte, empurrados para baixo quando um cobriria o outro.
    std::vector<Box> used;
    const ImVec2 pad{px(8),px(4)};
    for (const auto& label : labels) {
        Box box{{1e30f,1e30f},{-1e30f,-1e30f}};
        for (const int r : label.ranges) {
            box.low = {std::min(box.low.x,boxes[r].low.x),std::min(box.low.y,boxes[r].low.y)};
            box.high = {std::max(box.high.x,boxes[r].high.x),std::max(box.high.y,boxes[r].high.y)};
        }
        if (box.low.x > box.high.x) continue;
        const ImVec2 text = ImGui::CalcTextSize(label.text.c_str()), size{text.x+2*pad.x,text.y+2*pad.y};
        const float edge = px(6);
        ImVec2 at{(box.low.x+box.high.x-size.x)*.5f,box.low.y-size.y-px(4)};
        at.x = std::clamp(at.x,area.at.x+edge,std::max(area.at.x+edge,end.x-size.x-edge));
        at.y = std::clamp(at.y,area.at.y+edge,std::max(area.at.y+edge,end.y-size.y-edge));
        for (std::size_t k = 0; k < used.size();) {
            const auto& u = used[k];
            if (at.x < u.high.x && at.x+size.x > u.low.x && at.y < u.high.y && at.y+size.y > u.low.y) {
                at.y = u.high.y+px(2);
                k = 0;
            } else ++k;
        }
        used.push_back({at,{at.x+size.x,at.y+size.y}});
        list.AddRectFilled(at,used.back().high,IM_COL32(20,26,29,225),px(3));
        list.AddText({at.x+pad.x,at.y+pad.y},label.color,label.text.c_str());
    }
    list.PopClipRect();

    if (over && !ImGui::IsMouseDragging(ImGuiMouseButton_Left)) result.hovered = pick(io.MousePos);
    // Soltar depois de girar não é um clique.
    result.clicked = over && ImGui::IsItemDeactivated() && ImGui::IsMouseReleased(ImGuiMouseButton_Left) &&
                     io.MouseDragMaxDistanceSqr[0] < io.MouseDragThreshold*io.MouseDragThreshold;
    result.twice = over && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left);
    return result;
}

// Sala de teste.
namespace {
constexpr float tile = .25f;
constexpr ImU32 visitorInk = IM_COL32(150,205,170,255), senseInk = IM_COL32(120,200,214,255), wallInk = IM_COL32(96,118,122,255);

ImU32 faded(ImU32 color, int alpha) { return (color & 0x00ffffffu) | (ImU32(alpha) << 24); }

ImU32 floorColor(float lamp, float sun) {
    const auto mix = [&](float dark, float warm, float day) {
        const float c = dark+(warm-dark)*lamp;
        return int(c+(day-c)*sun);
    };
    return IM_COL32(mix(20,106,176),mix(27,93,152),mix(31,70,100),255);
}

void ring(ImDrawList& list, const Orbit::Lens& lens, vec3 middle, float radius, ImU32 color, float width) {
    constexpr int sides = 28;
    const auto rim = [&](int k) {
        const float a = 6.2831853f*float(k)/float(sides);
        return middle+vec3(std::cos(a),0,std::sin(a))*radius;
    };
    for (int k = 0; k < sides; ++k) lens.line(list,rim(k),rim(k+1),color,width);
}

void dashes(ImDrawList& list, const Orbit::Lens& lens, vec3 from, vec3 to, ImU32 color, float width) {
    const int count = std::clamp(int(glm::distance(from,to)/.12f),1,80);
    for (int k = 0; k < count; ++k)
        lens.line(list,glm::mix(from,to,float(k)/float(count)),glm::mix(from,to,(float(k)+.55f)/float(count)),color,width);
}

// Texto com fundo, centrado acima de um ponto da sala e sempre dentro da área.
void tag(ImDrawList& list, const Orbit::Lens& lens, const Area& area, vec3 at, float lift, ImU32 color, const std::string& text) {
    const vec3 p = lens.local(at);
    if (p.z < lens.near) return;
    const ImVec2 spot = lens.screen(p), size = ImGui::CalcTextSize(text.c_str()), pad{px(6),px(2)};
    if (!area.contains(spot)) return;
    const float edge = px(4), width = size.x+2*pad.x, height = size.y+2*pad.y;
    const ImVec2 low{std::clamp(spot.x-width*.5f,area.at.x+edge,std::max(area.at.x+edge,area.at.x+area.size.x-width-edge)),
                     std::clamp(spot.y-lift-height,area.at.y+edge,std::max(area.at.y+edge,area.at.y+area.size.y-height-edge))};
    list.AddRectFilled(low,{low.x+width,low.y+height},IM_COL32(20,26,29,215),px(3));
    list.AddText({low.x+pad.x,low.y+pad.y},color,text.c_str());
}

// Faces de um sólido voltadas para a câmera, com as arestas.
void solid(ImDrawList& list, const Orbit::Lens& lens, const Body& b, ImU32 fill, ImU32 edge) {
    const glm::vec2 u = b.axis*b.half.x, v = across(b.axis)*b.half.y;
    const glm::vec2 base[] = {b.center-u-v,b.center+u-v,b.center+u+v,b.center-u+v};
    vec3 low[4], high[4];
    for (int k = 0; k < 4; ++k) low[k] = point(base[k],b.bottom), high[k] = point(base[k],b.top);
    for (int k = 0; k < 4; ++k) {
        const int n = (k+1)%4;
        const vec3 corners[] = {low[k],low[n],high[n],high[k]}, middle = (low[k]+high[n])*.5f;
        if (glm::dot(lens.eye-middle,middle-point(b.center,middle.y)) > 0) lens.face(list,corners,fill);
        lens.line(list,low[k],low[n],edge,1);
        lens.line(list,high[k],high[n],edge,px(1.3f));
        lens.line(list,low[k],high[k],edge,1);
    }
    if (lens.eye.y > b.top) lens.face(list,high,fill);
}

std::string ago(double seconds) {
    if (seconds < .1) return "agora";
    char text[32];
    std::snprintf(text,sizeof(text),"há %.1f s",seconds);
    std::ranges::replace(text,'.',',');
    return text;
}
} // namespace

void LabView::look(Look side) {
    camera.yaw = side == Look::Top ? 0 : .5f;
    camera.pitch = side == Look::Top ? upright : .95f;
    chasing = false;
    framing = true;
}

void LabView::follow(bool on) {
    chasing = on;
    if (on) {
        framed = framing = false;
        camera.distance = 0; // A distância sai do tamanho dela no próximo quadro.
    } else framing = true;
}

void LabView::floor(ImDrawList& list, const Orbit::Lens& lens, const CreatureLab& lab) {
    constexpr auto low = CreatureLab::low, high = CreatureLab::high;
    const int columns = int((high.x-low.x)/tile+.5f), rows = int((high.y-low.y)/tile+.5f);
    if (const int now = int(lab.lighting())*2+lab.doorOpen(); now != lit) {
        lit = now;
        tiles.clear();
        for (int z = 0; z < rows; ++z) for (int x = 0; x < columns; ++x) {
            const vec3 p(low.x+(float(x)+.5f)*tile,.05f,low.y+(float(z)+.5f)*tile);
            tiles.push_back(floorColor(lab.brightness(p),lab.sunlight(p)));
        }
    }
    for (int z = 0; z < rows; ++z) for (int x = 0; x < columns; ++x) {
        const float x0 = low.x+float(x)*tile, z0 = low.y+float(z)*tile;
        const vec3 corners[] = {{x0,0,z0},{x0+tile,0,z0},{x0+tile,0,z0+tile},{x0,0,z0+tile}};
        lens.face(list,corners,tiles[std::size_t(z*columns+x)]);
    }
    for (float x = low.x+1; x < high.x; ++x) lens.line(list,{x,0,low.y},{x,0,high.y},IM_COL32(0,0,0,46),1);
    for (float z = low.y+1; z < high.y; ++z) lens.line(list,{low.x,0,z},{high.x,0,z},IM_COL32(0,0,0,46),1);
    // Só a parede vista por dentro tem face: a mais próxima da câmera esconderia a sala.
    const vec3 corner[] = {point(low,0),{high.x,0,low.y},point(high,0),{low.x,0,high.y}};
    const vec3 rise(0,CreatureLab::height,0), center = point((low+high)*.5f,0);
    for (int k = 0; k < 4; ++k) {
        const vec3 a = corner[k], b = corner[(k+1)%4], middle = (a+b)*.5f;
        const bool inner = glm::dot(lens.eye-middle,center-middle) > 0;
        if (inner) {
            const vec3 face[] = {a,b,b+rise,a+rise};
            lens.face(list,face,IM_COL32(38,51,56,255));
            lens.line(list,a+rise,b+rise,wallInk,1);
            lens.line(list,a,a+rise,wallInk,1);
            lens.line(list,b,b+rise,wallInk,1);
        }
        lens.line(list,a,b,wallInk,px(inner ? 1.f : 2.f));
    }
}

void LabView::body(ImDrawList& list, const Orbit::Lens& lens, const CreatureLab& lab, const CreatureView& model,
                   std::span<const std::optional<Wear>> worn) {
    const auto& c = lab.creature();
    const auto turn = c.orientation();
    const vec3 feet = c.feet();
    const auto& ranges = model.ranges();
    if (!model.ready() || worn.size() != ranges.size()) {
        const auto& size = c.species().model;
        return cylinder(list,lens,feet,turn,{std::max(.05f,size.height),std::max(.03f,size.radius)},
                        c.alive() ? accentInk : IM_COL32(130,130,126,255),px(1.6f));
    }
    const auto source = model.vertices();
    projected.resize(source.size());
    painted.resize(source.size()/3);
    order.clear();
    for (std::size_t r = 0; r < ranges.size(); ++r) if (worn[r])
        for (std::uint32_t t = ranges[r].first; t < ranges[r].first+ranges[r].count; ++t) {
            float depth = 0;
            bool seen = true;
            for (int k = 0; k < 3; ++k) {
                const vec3 p = lens.local(feet+turn*source[t*3+k].position);
                seen = seen && p.z > lens.near;
                if (!seen) break;
                const ImVec2 at = lens.screen(p);
                projected[t*3+k] = {at.x,at.y,p.z};
                depth += p.z;
            }
            // O sorteio é do triângulo: a mancha cresce com o dano e não pisca.
            painted[t] = {worn[r]->tone,float((t*2654435761u) >> 16)/65536.f < worn[r]->wound};
            if (seen) order.push_back({depth,t});
        }
    std::ranges::sort(order,std::ranges::greater{},&std::pair<float,std::uint32_t>::first);
    const ImVec2 white = ImGui::GetFontTexUvWhitePixel();
    pour(list,order.size()*3,[&](std::size_t from, std::size_t count, ImDrawVert* out) {
        for (std::size_t i = from; i < from+count; ++i) {
            const auto t = order[i/3].second;
            const auto& v = source[t*3+i%3];
            const auto& p = projected[t*3+i%3];
            *out++ = {{p.x,p.y},white,shade(painted[t].blood ? bloodInk : v.color,lighting(lens,turn*v.normal),painted[t].tone)};
        }
    });
}

std::optional<vec3> LabView::draw(const Area& area, const CreatureLab& lab, const CreatureView& model,
                                  std::span<const std::optional<Wear>> worn) {
    std::optional<vec3> dragged;
    if (area.size.x < 1 || area.size.y < 1) return dragged;
    ImGui::SetCursorScreenPos(area.at);
    ImGui::SetNextItemAllowOverlap();
    ImGui::InvisibleButton("##sala",area.size,ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight |
                                              ImGuiButtonFlags_MouseButtonMiddle);
    const bool over = ImGui::IsItemHovered(), held = ImGui::IsItemActive(), pressed = ImGui::IsItemActivated();
    const auto& mouse = ImGui::GetIO().MousePos;
    const auto& c = lab.creature();
    const auto& form = c.species().model;
    constexpr auto low = CreatureLab::low, high = CreatureLab::high;

    const bool resized = camera.size.x != area.size.x || camera.size.y != area.size.y;
    camera.at = area.at;
    camera.size = area.size;
    if (framing || (framed && resized)) {
        camera.fit(point(low,0),point(high,CreatureLab::height),{px(18),px(26)});
        framing = false;
        framed = true;
    }
    const vec3 shape = model.ready() ? model.extent() : vec3(form.radius*2,form.height,0);
    const float size = std::max(.2f,glm::length(shape));
    if (chasing) {
        camera.target = c.center();
        if (camera.distance == 0) camera.distance = 5*size;
    }

    const vec3 visitor = lab.visitorFeet();
    if (!held) grabbed = false;
    if (over || grabbed) {
        // Distância do cursor ao eixo do corpo do visitante na tela.
        const auto lens = camera.lens();
        const vec3 a = lens.local(visitor), b = lens.local(visitor+vec3(0,CreatureLab::visitorHeight,0));
        if (a.z > lens.near && b.z > lens.near) {
            const ImVec2 from = lens.screen(a), to = lens.screen(b), way{to.x-from.x,to.y-from.y};
            const float length = way.x*way.x+way.y*way.y;
            const float t = length > 1 ? std::clamp(((mouse.x-from.x)*way.x+(mouse.y-from.y)*way.y)/length,0.f,1.f) : 0.f;
            const float away = std::hypot(from.x+way.x*t-mouse.x,from.y+way.y*t-mouse.y);
            const bool near = away < std::max(px(12),CreatureLab::visitorRadius*lens.focal/a.z);
            if (pressed && near && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
                grabbed = true;
                grip = CreatureLab::visitorHeight*t;
            }
            if (near || grabbed) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        }
        if (grabbed && ImGui::IsMouseDragging(ImGuiMouseButton_Left,2)) {
            const vec3 ray = lens.ray(mouse);
            if (const float t = (grip-lens.eye.y)/ray.y; std::isfinite(t) && t > 0) dragged = point(xz(lens.eye+ray*t),0);
        }
    }
    const Orbit before = camera;
    camera.steer(over,held && !grabbed,chasing ? 4*size : 12);
    if (!(camera == before)) framed = false;

    const auto lens = camera.lens();
    auto& list = *ImGui::GetWindowDrawList();
    const ImVec2 end{area.at.x+area.size.x,area.at.y+area.size.y};
    list.PushClipRect(area.at,end,true);
    list.AddRectFilled(area.at,end,background);
    const auto smooth = list.Flags;
    list.Flags &= ~ImDrawListFlags_AntiAliasedFill; // Sem costura entre faces vizinhas.
    floor(list,lens,lab);

    // Os sólidos entre a câmera e a criatura vêm depois dela, translúcidos.
    const vec3 center = c.center();
    const auto& room = lab.room();
    std::vector<std::pair<float,int>> solids;
    for (int i = 0; i < int(room.bodies.size()); ++i) {
        const auto b = posed(room,lab.view(),i);
        if (active(room,i) && inside(b.center,low,high)) solids.push_back({glm::distance(lens.eye,point(b.center,(b.bottom+b.top)*.5f)),i});
    }
    std::ranges::sort(solids,std::ranges::greater{});
    const auto place = [&](bool front) {
        for (const auto& [away,i] : solids) {
            const auto b = posed(room,lab.view(),i);
            const bool covers = segmentBox({local(b,lens.eye),lens.eye.y},{local(b,center),center.y},
                                           {-b.half,b.bottom},{b.half,b.top});
            if (covers != front) continue;
            const bool wood = SoundMaterialId(room.soundMaterials[std::size_t(i)]) == SoundMaterialId::Timber;
            solid(list,lens,b,wood ? IM_COL32(112,88,62,front ? 90 : 210) : IM_COL32(66,86,92,front ? 70 : 130),
                  wood ? IM_COL32(176,142,104,255) : wallInk);
        }
    };
    place(false);
    for (const auto& morsel : lab.morsels()) {
        cylinder(list,lens,morsel.point,{1,0,0,0},{.12f,.1f},IM_COL32(214,150,110,255),px(1.4f));
        tag(list,lens,area,morsel.point+vec3(0,.15f,0),px(4),IM_COL32(230,180,146,255),morsel.food);
    }

    const bool there = c.manifested();
    const vec3 feet = c.feet(), up = c.up();
    // Uma criatura pequena some na sala inteira: o anel tem um tamanho mínimo na tela.
    const float depth = std::max(lens.near,lens.local(center).z);
    if (!chasing) ring(list,lens,feet,std::max(form.radius*1.5f,px(9)*depth/lens.focal),faded(accentInk,there ? 230 : 110),px(1.5f));
    if (there) body(list,lens,lab,model,worn);
    place(true);
    list.Flags = smooth;

    if (there && c.alive()) {
        const vec3 front = c.orientation()*vec3(0,0,1), side = glm::cross(up,front);
        const float reach = std::max(px(34)*depth/lens.focal,form.radius*3), head = reach*.28f;
        const vec3 tip = center+front*reach;
        const ImU32 ink = c.speed() > .01f ? accentInk : faded(accentInk,130);
        lens.line(list,center+front*(reach*.35f),tip,ink,px(2.4f));
        lens.line(list,tip,tip-front*head+side*(head*.7f),ink,px(2.4f));
        lens.line(list,tip,tip-front*head-side*(head*.7f),ink,px(2.4f));
    }
    if (const auto& d = c.decision(); c.alive() && (d.act == Decision::Act::Conduct || d.act == Decision::Act::Attack) &&
                                      glm::distance(d.point,feet) > .15f) {
        dashes(list,lens,center,d.point,faded(accentInk,150),px(1.2f));
        if (const vec3 p = lens.local(d.point); p.z > lens.near) {
            const ImVec2 at = lens.screen(p);
            const float r = px(5);
            list.AddQuad({at.x,at.y-r},{at.x+r,at.y},{at.x,at.y+r},{at.x-r,at.y},accentInk,px(1.6f));
        }
    }

    const bool present = lab.visiting() != CreatureLab::Visit::Absent;
    const ImU32 ink = present ? visitorInk : faded(visitorInk,110);
    if (present) {
        cylinder(list,lens,visitor,{1,0,0,0},{CreatureLab::visitorHeight,CreatureLab::visitorRadius},ink,px(1.4f));
        if (const vec3 p = lens.local(visitor+vec3(0,CreatureLab::visitorHeight*.92f,0)); p.z > lens.near)
            list.AddCircleFilled(lens.screen(p),std::max(px(3),.11f*lens.focal/p.z),ink);
    } else ring(list,lens,visitor,CreatureLab::visitorRadius,ink,px(1.4f));
    tag(list,lens,area,visitor+vec3(0,present ? CreatureLab::visitorHeight : 0,0),px(8),ink,present ? "Visitante" : "Visitante fora");

    if (const auto& noticed = lab.noticed(); noticed && lab.time()-noticed->time < 12) {
        const double age = lab.time()-noticed->time;
        const ImU32 mark = faded(senseInk,int(255-std::min(150.,age*20)));
        const vec3 p = noticed->percept.point;
        for (const float r : {.12f,.22f}) ring(list,lens,p,r,mark,px(1.6f));
        lens.line(list,p,{p.x,0,p.z},mark,1);
        tag(list,lens,area,{p.x,0,p.z},-px(26),mark,std::string(venn::label(noticed->percept.sense))+", "+ago(age));
    }
    list.AddText({area.at.x+px(12),end.y-px(8)-ImGui::GetTextLineHeight()},ImGui::GetColorU32(ImGuiCol_TextDisabled),
                 chasing ? "Seguindo a criatura" : "Quadro: 1 m");
    list.PopClipRect();
    return dragged;
}
} // namespace venn
