#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <utility>
#include <vector>

// Cadeia de mips em BC7, gerada só na preparação do pacote. Usa os modos 4 a 7,
// os únicos que guardam os quatro canais.
namespace {
using Texels = std::array<std::array<float,4>,16>;
constexpr uint16_t partitions[64] = {0xcccc,0x8888,0xeeee,0xecc8,0xc880,0xfeec,0xfec8,0xec80,0xc800,0xffec,0xfe80,0xe800,0xffe8,0xff00,0xfff0,0xf000,0xf710,0x8e,0x7100,0x8ce,0x8c,0x7310,0x3100,0x8cce,0x88c,0x3110,0x6666,0x366c,0x17e8,0xff0,0x718e,0x399c,0xaaaa,0xf0f0,0x5a5a,0x33cc,0x3c3c,0x55aa,0x9696,0xa55a,0x73ce,0x13c8,0x324c,0x3bdc,0x6996,0xc33c,0x9966,0x660,0x272,0x4e4,0x4e40,0x2720,0xc936,0x936c,0x39c6,0x639c,0x9336,0x9cc6,0x817e,0xe718,0xccf0,0xfcc,0x7744,0xee22};
constexpr uint8_t anchors[64] = {15,15,15,15,15,15,15,15,15,15,15,15,15,15,15,15,15,2,8,2,2,8,8,15,2,8,2,2,8,8,2,2,15,15,6,8,2,8,15,15,2,8,2,2,2,15,15,6,6,2,6,8,15,15,2,2,15,15,15,15,15,2,2,15};
constexpr int weights2[] = {0,21,43,64}, weights3[] = {0,9,18,27,37,46,55,64},
              weights4[] = {0,4,9,13,17,21,26,30,34,38,43,47,51,55,60,64};
constexpr const int* weightsFor(int bits) { return bits == 2 ? weights2 : bits == 3 ? weights3 : weights4; }

struct Bits {
    std::array<uint64_t,2> word{};
    int at = 0;
    void put(uint32_t value, int count) {
        for (int i = 0; i < count; ++i, ++at) word[at/64] |= uint64_t((value >> i) & 1) << (at%64);
    }
};

// Extremos e índices de um grupo de texels ao longo de um segmento.
struct Fit {
    std::array<std::array<int,4>,2> code{};
    std::array<int,2> parity{};
    std::array<uint8_t,16> index{};
    float error = std::numeric_limits<float>::max();
};

int expand(int code, int bits) { return bits >= 8 ? code : code << (8-bits) | code >> (2*bits-8); }

// paired: cada extremo tem um bit final comum aos canais.
Fit fit(const Texels& texels, uint32_t mask, int first, int channels, int bits, bool paired, int indexBits,
               int rounds) {
    const int levels = 1 << indexBits, total = bits + paired;
    const int* weights = weightsFor(indexBits);
    std::array<float,4> mean{}, low, high;
    low.fill(255); high.fill(0);
    int count = 0;
    for (int i = 0; i < 16; ++i) if (mask >> i & 1) {
        ++count;
        for (int c = 0; c < channels; ++c) {
            const float v = texels[i][first+c];
            mean[c] += v; low[c] = std::min(low[c],v); high[c] = std::max(high[c],v);
        }
    }
    for (int c = 0; c < channels; ++c) mean[c] /= float(count);
    std::array<std::array<float,4>,2> ends{};
    if (channels == 1) ends = {{{low[0]},{high[0]}}};
    else {
        float cov[4][4]{};
        for (int i = 0; i < 16; ++i) if (mask >> i & 1)
            for (int a = 0; a < channels; ++a) for (int b = a; b < channels; ++b)
                cov[a][b] += (texels[i][first+a]-mean[a])*(texels[i][first+b]-mean[b]);
        for (int a = 0; a < channels; ++a) for (int b = 0; b < a; ++b) cov[a][b] = cov[b][a];
        int widest = 0;
        for (int c = 1; c < channels; ++c) if (cov[c][c] > cov[widest][widest]) widest = c;
        std::array<float,4> axis{};
        for (int c = 0; c < channels; ++c) axis[c] = cov[widest][c];
        for (int step = 0; step < 6; ++step) {
            std::array<float,4> next{};
            float size = 0;
            for (int a = 0; a < channels; ++a) {
                for (int b = 0; b < channels; ++b) next[a] += cov[a][b]*axis[b];
                size = std::max(size,std::abs(next[a]));
            }
            if (size < 1e-9f) break;
            for (int a = 0; a < channels; ++a) axis[a] = next[a]/size;
        }
        float length = 0;
        for (int c = 0; c < channels; ++c) length += axis[c]*axis[c];
        if (length > 0) for (auto& v : axis) v /= std::sqrt(length);
        float lo = 0, hi = 0;
        for (int i = 0; i < 16; ++i) if (mask >> i & 1) {
            float t = 0;
            for (int c = 0; c < channels; ++c) t += axis[c]*(texels[i][first+c]-mean[c]);
            lo = std::min(lo,t); hi = std::max(hi,t);
        }
        for (int c = 0; c < channels; ++c) {
            ends[0][c] = std::clamp(mean[c]+lo*axis[c],0.f,255.f);
            ends[1][c] = std::clamp(mean[c]+hi*axis[c],0.f,255.f);
        }
    }
    Fit best;
    for (int round = 0; round < rounds; ++round) {
        Fit now;
        std::array<std::array<float,4>,2> actual{};
        for (int e = 0; e < 2; ++e) {
            float least = std::numeric_limits<float>::max();
            for (int p = 0; p <= int(paired); ++p) {
                std::array<int,4> code{};
                float error = 0;
                for (int c = 0; c < channels; ++c) {
                    const float scaled = ends[e][c]*float((1 << total)-1)/255.f;
                    code[c] = paired ? std::clamp(int(std::lround((scaled-float(p))*.5f)),0,(1 << bits)-1)
                                     : std::clamp(int(std::lround(scaled)),0,(1 << bits)-1);
                    const float d = float(expand(paired ? code[c]*2+p : code[c],total))-ends[e][c];
                    error += d*d;
                }
                if (error < least) { least = error; now.code[e] = code; now.parity[e] = p; }
            }
            for (int c = 0; c < channels; ++c)
                actual[e][c] = float(expand(paired ? now.code[e][c]*2+now.parity[e] : now.code[e][c],total));
        }
        float palette[4][16];
        for (int c = 0; c < channels; ++c) for (int l = 0; l < levels; ++l)
            palette[c][l] = float((int(actual[0][c])*(64-weights[l]) + int(actual[1][c])*weights[l] + 32) >> 6);
        now.error = 0;
        for (int i = 0; i < 16; ++i) if (mask >> i & 1) {
            float distance[16]{};
            for (int c = 0; c < channels; ++c) {
                const float v = texels[i][first+c];
                for (int l = 0; l < levels; ++l) distance[l] += (palette[c][l]-v)*(palette[c][l]-v);
            }
            int least = 0;
            for (int l = 1; l < levels; ++l) if (distance[l] < distance[least]) least = l;
            now.index[i] = uint8_t(least);
            now.error += distance[least];
        }
        const bool improved = now.error < best.error;
        if (improved) best = now;
        if (!improved || best.error == 0 || round+1 == rounds) break;
        // Mínimos quadrados dos extremos para os índices escolhidos.
        float aa = 0, ab = 0, bb = 0;
        std::array<float,4> av{}, bv{};
        for (int i = 0; i < 16; ++i) if (mask >> i & 1) {
            const float b = float(weights[now.index[i]])/64.f, a = 1.f-b;
            aa += a*a; ab += a*b; bb += b*b;
            for (int c = 0; c < channels; ++c) { av[c] += a*texels[i][first+c]; bv[c] += b*texels[i][first+c]; }
        }
        const float det = aa*bb-ab*ab;
        if (std::abs(det) < 1e-5f) break;
        for (int c = 0; c < channels; ++c) {
            ends[0][c] = std::clamp((av[c]*bb-bv[c]*ab)/det,0.f,255.f);
            ends[1][c] = std::clamp((bv[c]*aa-av[c]*ab)/det,0.f,255.f);
        }
    }
    return best;
}

// O índice âncora perde o bit alto: inverte o segmento quando ele está ligado.
void orient(Fit& f, uint32_t mask, int anchor, int indexBits) {
    if (!(f.index[anchor] >> (indexBits-1))) return;
    std::swap(f.code[0],f.code[1]);
    std::swap(f.parity[0],f.parity[1]);
    for (int i = 0; i < 16; ++i) if (mask >> i & 1) f.index[i] = uint8_t((1 << indexBits)-1-f.index[i]);
}
void indices(Bits& out, const std::array<uint8_t,16>& index, int bits, int second = 0) {
    for (int i = 0; i < 16; ++i) out.put(index[i], bits - (i == 0 || (second && i == second)));
}

void bc7(const Texels& texels, uint8_t* destination) {
    constexpr uint32_t all = 0xffff;
    Bits out;
    Fit whole = fit(texels,all,0,4,7,true,4,4);
    float least = whole.error;
    int mode = 6, rotation = 0, swapped = 0, partition = 0;
    Fit color, alpha;
    std::array<Fit,2> halves;
    if (least > 16) {
        for (int r = 0; r < 4 && least > 0; ++r) {
            Texels turned = texels;
            if (r) for (auto& t : turned) std::swap(t[3],t[r-1]);
            struct Option { int mode, swapped, colorBits, alphaBits, colorIndex, alphaIndex; };
            for (auto o : {Option{5,0,7,8,2,2}, Option{4,0,5,6,2,3}, Option{4,1,5,6,3,2}}) {
                const Fit a = fit(turned,all,3,1,o.alphaBits,false,o.alphaIndex,3);
                if (a.error >= least) continue;
                const Fit c = fit(turned,all,0,3,o.colorBits,false,o.colorIndex,3);
                if (a.error + c.error < least) {
                    least = a.error + c.error;
                    mode = o.mode; swapped = o.swapped; rotation = r; color = c; alpha = a;
                }
            }
        }
        if (least > 64) {
            // Estima cada partição pela dispersão fora do eixo principal e só codifica as melhores.
            std::array<std::pair<float,int>,64> order;
            for (int p = 0; p < 64; ++p) {
                float residual = 0;
                for (uint32_t mask : {uint32_t(uint16_t(~partitions[p])),uint32_t(partitions[p])}) {
                    float n = 0, m[4]{}, cov[4][4]{};
                    for (int i = 0; i < 16; ++i) if (mask >> i & 1) { ++n; for (int c = 0; c < 4; ++c) m[c] += texels[i][c]; }
                    for (auto& v : m) v /= n;
                    for (int i = 0; i < 16; ++i) if (mask >> i & 1)
                        for (int a = 0; a < 4; ++a) for (int b = a; b < 4; ++b)
                            cov[a][b] += (texels[i][a]-m[a])*(texels[i][b]-m[b]);
                    for (int a = 0; a < 4; ++a) for (int b = 0; b < a; ++b) cov[a][b] = cov[b][a];
                    int w = 0;
                    for (int c = 1; c < 4; ++c) if (cov[c][c] > cov[w][w]) w = c;
                    float axis[4]; for (int c = 0; c < 4; ++c) axis[c] = cov[w][c];
                    float value = 0;
                    for (int step = 0; step < 3; ++step) {
                        float next[4]{}, dot = 0, size = 0;
                        for (int a = 0; a < 4; ++a) { for (int b = 0; b < 4; ++b) next[a] += cov[a][b]*axis[b]; dot += next[a]*axis[a]; size += axis[a]*axis[a]; }
                        if (size < 1e-9f) break;
                        value = dot/size;
                        float big = 1e-9f; for (float v : next) big = std::max(big,std::abs(v));
                        for (int a = 0; a < 4; ++a) axis[a] = next[a]/big;
                    }
                    residual += cov[0][0]+cov[1][1]+cov[2][2]+cov[3][3]-value;
                }
                order[p] = {residual,p};
            }
            std::partial_sort(order.begin(),order.begin()+4,order.end());
            for (int k = 0; k < 4 && order[k].first < least; ++k) {
                const uint32_t second = partitions[order[k].second], first = uint16_t(~second);
                const Fit a = fit(texels,first,0,4,5,true,2,3), b = fit(texels,second,0,4,5,true,2,3);
                if (a.error + b.error < least) {
                    least = a.error + b.error;
                    mode = 7; partition = order[k].second; halves = {a,b};
                }
            }
        }
    }
    out.put(1u << mode, mode+1);
    if (mode == 6) {
        orient(whole,all,0,4);
        for (int c = 0; c < 4; ++c) for (int e = 0; e < 2; ++e) out.put(whole.code[e][c],7);
        for (int e = 0; e < 2; ++e) out.put(whole.parity[e],1);
        indices(out,whole.index,4);
    } else if (mode == 7) {
        const uint32_t second = partitions[partition];
        orient(halves[0],uint16_t(~second),0,2);
        orient(halves[1],second,anchors[partition],2);
        out.put(partition,6);
        for (int c = 0; c < 4; ++c) for (const auto& h : halves) for (int e = 0; e < 2; ++e) out.put(h.code[e][c],5);
        for (const auto& h : halves) for (int e = 0; e < 2; ++e) out.put(h.parity[e],1);
        std::array<uint8_t,16> index;
        for (int i = 0; i < 16; ++i) index[i] = halves[second >> i & 1].index[i];
        indices(out,index,2,anchors[partition]);
    } else {
        const int colorIndex = mode == 4 && swapped ? 3 : 2, alphaIndex = mode == 4 && !swapped ? 3 : 2;
        orient(color,all,0,colorIndex);
        orient(alpha,all,0,alphaIndex);
        out.put(rotation,2);
        if (mode == 4) out.put(swapped,1);
        for (int c = 0; c < 3; ++c) for (int e = 0; e < 2; ++e) out.put(color.code[e][c],mode == 4 ? 5 : 7);
        for (int e = 0; e < 2; ++e) out.put(alpha.code[e][0],mode == 4 ? 6 : 8);
        indices(out,swapped ? alpha.index : color.index,2);
        indices(out,swapped ? color.index : alpha.index,mode == 4 ? 3 : 2);
    }
    std::memcpy(destination,out.word.data(),16);
}

float linear(float v) { return v <= .04045f ? v/12.92f : std::pow((v+.055f)/1.055f,2.4f); }
float encoded(float v) { return v <= .0031308f ? v*12.92f : 1.055f*std::pow(v,1.f/2.4f)-.055f; }
}

// Grava todos os níveis, do maior ao de 1x1. A redução é por caixa e, na cor,
// em espaço linear; o alfa e os mapas de dados são médias diretas.
extern "C" void compress_texture(const uint8_t* pixels, uint32_t width, uint32_t height, uint32_t srgb,
                                 uint8_t* output) {
    std::array<float,256> decode;
    for (int i = 0; i < 256; ++i) decode[i] = srgb ? linear(float(i)/255.f) : float(i)/255.f;
    using Texel = std::array<float,4>;
    std::vector<Texel> level(size_t(width)*height), next;
    for (size_t i = 0; i < level.size(); ++i)
        for (int c = 0; c < 4; ++c) level[i][c] = c < 3 ? decode[pixels[i*4+c]] : float(pixels[i*4+c])/255.f;
    for (;;) {
        const uint32_t columns = (width+3)/4, rows = (height+3)/4;
        #pragma omp parallel for schedule(dynamic)
        for (uint32_t row = 0; row < rows; ++row)
            for (uint32_t column = 0; column < columns; ++column) {
                Texels block;
                for (uint32_t i = 0; i < 16; ++i) {
                    const auto& texel = level[size_t(std::min(row*4+i/4,height-1))*width + std::min(column*4+i%4,width-1)];
                    for (int c = 0; c < 4; ++c)
                        block[i][c] = std::round(255.f*(srgb && c < 3 ? encoded(texel[c]) : texel[c]));
                }
                bc7(block,output+(size_t(row)*columns+column)*16);
            }
        output += size_t(rows)*columns*16;
        if (width == 1 && height == 1) return;
        const uint32_t w = std::max(width/2,1u), h = std::max(height/2,1u);
        next.resize(size_t(w)*h);
        #pragma omp parallel for
        for (uint32_t y = 0; y < h; ++y)
            for (uint32_t x = 0; x < w; ++x) {
                const uint32_t x1 = std::min(x*2+1,width-1), y1 = std::min(y*2+1,height-1);
                for (int c = 0; c < 4; ++c)
                    next[size_t(y)*w+x][c] = .25f*(level[size_t(y)*2*width+x*2][c] + level[size_t(y)*2*width+x1][c] +
                                                   level[size_t(y1)*width+x*2][c] + level[size_t(y1)*width+x1][c]);
            }
        level.swap(next);
        width = w; height = h;
    }
}
