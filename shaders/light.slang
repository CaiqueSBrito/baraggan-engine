// Lâmpada incandescente da lanterna, com luminância próxima de 0,9.
static const float3 torch = float3(1.,.86,.66);

// Casa e setores, seguidos pelos modelos do Studio e pelo elenco.
// Repetido em atlas.hpp (atlasLayerLimit) e studio.hpp (materialLimit); room.vert e room.frag usam estas constantes.
static const int atlasLayers = 2048, studioLayers = 192;
static const int modelBase = atlasLayers, castBase = modelBase + studioLayers;

struct FinishMaterial {
    float4 tint;    // RGB linear; W é a camada substituta + 1 (positivo nativo, negativo Unity), ou zero.
    float4 params;  // Relevo, rugosidade, metalicidade e escala de UV.
};

struct FinishDecal {
    float4 position; // XYZ em metros, W é o raio.
    float4 normal;
    float4 color;    // RGB linear, W é a opacidade.
};

struct FinishData {
    int4 flags; // Materiais ativos, decalques, bits do abajur, exterior ativo.
    FinishMaterial materials[80];
    FinishDecal decals[16];
    float4 exterior; // Céu, sol e umidade (aplicada a weather.y na CPU).
    float4 lamp;     // Posição efetiva e ganho relativo à potência original.
    float4 haze;     // Tom da neblina; W multiplica o véu de distância (1: sem neblina).
    float4 dusk;     // Tom do céu visível ao entardecer.
    float4 air;      // Início da neblina (m), contraste exterior, umidade mínima, halo das altas luzes.
};

struct Frame {
    float4x4 viewProjection;
    float4x4 inverseVP;
    float4x4 previousVP;
    float4x4 sunVP;
    float4x4 sunFarVP[2];
    float4x4 flashVP;
    float4 eyeExposure;
    float4 lamp;
    float4 sun;
    float4 beam;
    float4 effects;     // Indireta, oclusão, reflexos, atmosfera.
    float4 screen;      // Largura, altura, fase, histórico (0: inválido, 1: móvel, 2: imóvel).
    float4 projection;  // Coeficientes A, B de z = A + B/distância (câmera e cubo).
    float4 air;         // Tempo em segundos, escala da projeção em X e Y, rajada.
    float4 meter;       // Δt, exposição automática, reinício, fase temporal ativa.
    float4 probeCenter;
    float4 daylight;    // Pesos de dia, entardecer, noite; pulso do relâmpago.
    float4 weather;     // Chuva, umidade acumulada, tempo em movimento, variação do pulso.
    float4 motion[128]; // Rotação e deslocamento XZ de portas, mesa e poltrona.
    float4 sunScale;    // XY: UV por metro; Z: profundidade ortográfica em metros.
    float4 probeExtent;
    float4 exterior;    // Alcance da vista em metros (zero: sem exterior), véu por metro, luz da rua, câmera ao ar livre.
    float4 lightGrid;   // Canto da grade de luzes, células por metro, células por lado.
    int4 debug;      // X: modo diagnóstico; Y: casas no atlas de luz; Z: circuito das luzes pré-calculadas.
    FinishData finish;
    float4 dustFeet;   // XYZ dos pés, W intensidade 0..1.
    float4 dustMotion; // XYZ direção da deriva, W ação (velocidade*0.06).
    float4 dustBreach[16]; // 8 eventos × (centro+início, eixo+semente/flags).
    float4 bloom; // Intensidade, bit ligado, limiar, espalhamento.
    float4 lampColor;       // RGB linear do abajur.
    float4 bounce;          // X: a vista é a dos olhos de um corpo à mostra; Z: peso do segundo campo.
    float4 previousMotion[128];
    float4 previousAir;     // Tempo, rajada e chuva do quadro anterior; W: reinício.
    float4 output;          // Largura e altura da saída, deslocamento subpixel.
    int4 volumes[64];       // Por casa: deslocamento X no atlas e células em X, Y e Z.
    float4 volumeLight[64]; // Origem X e Z; luz mínima do dia e das lâmpadas.
    float4x4 localVP;   // Projeção perto da câmera, com a base do pacote já subtraída.
    float4 renderBase;  // Base do pacote em XYZ; W não usado.
    float4 rigTurn[25]; // Peças articuladas do veículo e o chassi: quaternion xyzw e deslocamento.
    float4 rigAt[25];
    float4 previousRigTurn[25];
    float4 previousRigAt[25];
    float4 cabin;           // Palhetas: posição de 0 a 1, sentido (±1) e efeito; W: luz do painel do veículo.
    float4 wiperPivot[2];   // Pivô em repouso no pacote e comprimento da palheta (zero: sem ela).
    float4 wiperAxis[2];    // Eixo em repouso e curso em radianos.
    float4 climateState;
    float4 climateSlots[2];
    float4 climateLight;
    float4 localClimate; // Água superficial, visibilidade, índice disponível, clima simulado.
    float4 localWind; // Vento XZ, rajada, clima simulado.
    float4 previousLocalWind;
    float4 clearing; // XYZ: corpo que a câmera acompanha; W: quanto a folhagem até ele se dissolve.
};
[[vk::binding(15)]] ConstantBuffer<Frame> frame;
// Residência por ID lógico. X: >= 0, camada residente; < 0, -(miniatura + 1). Y: alta resolução (0: nenhuma;
// 1..4: 2K; 5: 4K). Z: camada auxiliar + 1 que vale no lugar da do vértice. Depois de atlasLayers, o solo por região.
[[vk::binding(40)]] StructuredBuffer<int4> atlasTable;
[[vk::binding(43)]] StructuredBuffer<uint> weatherCover;

#define WEATHER_COVER_INLINE
#include "../src/world/weather_cover.inc"
#undef WEATHER_COVER_INLINE

bool weatherCovered(float3 p) {
    if (frame.localClimate.z <= 0.) return false;
    uint width = weatherCover[0], height = weatherCover[1];
    float2 origin = float2(asfloat(weatherCover[2]),asfloat(weatherCover[3]));
    float side = asfloat(weatherCover[4]);
    int2 cell = int2(floor((p.xz - origin) / side));
    if (cell.x < 0 || cell.y < 0 || cell.x >= int(width) || cell.y >= int(height)) return false;
    uint at = 7 + uint(cell.x) + uint(cell.y) * width;
    uint end = weatherCover[at + 1];
    for (uint i = weatherCover[at]; i < end; ++i) {
        uint id = weatherCover[weatherCover[5] + i];
        uint rectAt = weatherCover[6] + id * 6;
        float4 rect = float4(asfloat(weatherCover[rectAt]),asfloat(weatherCover[rectAt + 1]),
                             asfloat(weatherCover[rectAt + 2]),asfloat(weatherCover[rectAt + 3]));
        float level = asfloat(weatherCover[rectAt + 4]);
        if (weatherCoverContains(p,rect,level,weatherCover[rectAt + 5] != 0)) return true;
    }
    return false;
}

// Vértices do pacote chegam deslocados pela base; a projeção local evita perder precisão longe da origem.
float4 projectWorld(float3 p) {
    return mul(frame.localVP, float4(p - frame.renderBase.xyz, 1.));
}
float4 projectBefore(float3 p) {
    return mul(frame.previousVP, float4(p - frame.renderBase.xyz, 1.));
}

#include "../scene/daylight.slang"

float4 effectiveLamp() {
    float4 lamp = frame.lamp;
    if ((frame.finish.flags.z & 1) != 0)
        lamp = float4(frame.finish.lamp.xyz, lamp.w * frame.finish.lamp.w);
    return lamp;
}

float solarGain() {
    return frame.finish.flags.w != 0 ? frame.finish.exterior.y : 1.;
}

// O céu não depende do sol: tirar o sol não o apaga.
float skyGain() {
    return frame.finish.flags.w != 0 ? frame.finish.exterior.x : 1.;
}

float3 scaleSky(float3 sky) {
    return sky * skyGain();
}

// A luz indireta pré-calculada soma a do céu e o rebote do sol sem separá-los; o céu responde pela maior parte.
float indirectGain() {
    return lerp(solarGain(), skyGain(), .65);
}

// O clarão é uma fonte exterior: entra pelas mesmas aberturas que o céu
// e a luz direcional. O abajur e a lanterna não mudam com o clima.
float3 skyLight() {
    if (frame.climateState.w > 0.)
        return scaleSky(frame.climateLight.rgb + frame.daylight.w * float3(2.15,3.25,5.1));
    float3 sky = frame.daylight.x * skyColor(0) + frame.daylight.y * skyColor(1) + frame.daylight.z * skyColor(2);
    return scaleSky(sky * lerp(float3(1.),float3(.46,.56,.68),frame.weather.x)
                  + frame.daylight.w * float3(2.15,3.25,5.1));
}
float3 directLight() {
    float3 sun = frame.daylight.x * sunColor(0) + frame.daylight.y * sunColor(1) + frame.daylight.z * sunColor(2);
    sun = sun * (1. - .91 * frame.weather.x) + frame.daylight.w * float3(6.8,9.4,13.);
    return sun * solarGain();
}

float weatherFogRate() {
    if (frame.localClimate.w <= 0. || frame.effects.w <= 0.) return 0.;
    return max(0.,3.912 / max(frame.localClimate.y,35.) - 3.912 / 1500.);
}

float weatherFogExposure(float3 p) {
    return weatherCovered(p) ? .22 : 1.;
}

float3 weatherFogColor() {
    return skyLight() * float3(.31,.37,.43);
}

float3 weatherFogAlong(float3 light, float3 from, float3 to) {
    float rate = weatherFogRate();
    float3 segment = to - from;
    float distance = length(segment);
    if (rate <= 0. || distance <= .001) return light;
    float exposureSum = 0.;
    for (int i = 0; i < 4; ++i)
        exposureSum += weatherFogExposure(from + segment * ((float(i) + .5) * .25));
    return lerp(light,weatherFogColor(),1. - exp(-rate * distance * exposureSum * .25));
}

// De 0, num lugar fechado, a 1, onde o céu visível já ilumina.
float openness(float visibleSky) {
    return smoothstep(0.,.02,visibleSky);
}

float luminance(float3 c) {
    return dot(c,float3(.2126,.7152,.0722));
}

// Consulta do próprio sampler; laranja distingue a miniatura em streaming.
float3 mipColor(float lod, bool thumbnail) {
    float3 tint = thumbnail ? float3(1.,.46,.13) : float3(.20,.72,1.);
    return tint * (.25 + .75 * clamp(lod / (thumbnail ? 8. : 10.),0.,1.));
}

// Normal octaédrica em RG; B fica disponível para a contribuição da lanterna.
float2 signs(float2 v) {
    return select(v >= 0., float2(1.), float2(-1.));
}
float2 encodeNormal(float3 n) {
    n /= dot(abs(n),float3(1.));
    return .5 + .5 * (n.z < 0. ? (1. - abs(n.yx))*signs(n.xy) : n.xy);
}
float3 decodeNormal(float2 rg) {
    float2 f = rg * 2. - 1.;
    float3 n = float3(f,1. - abs(f.x) - abs(f.y));
    n.xy -= signs(f) * max(-n.z,0.);
    return normalize(n);
}

float3 sunCoord(float3 p) {
    return (mul(frame.sunVP, float4(p,1.))).xyz * float3(.5,.5,1.) + float3(.5,.5,0);
}

float linearDepth(float z) {
    return frame.projection.y / (z - frame.projection.x);
}

float3 positionAt(float2 uv, float z) {
    float4 p = mul(frame.inverseVP, float4(uv * 2. - 1., z, 1.));
    return p.xyz / p.w + frame.renderBase.xyz;
}

// Mesmo passo angular para sombras e iluminação em espaço de tela.
float2 rotateDisk(float2 axis) {
    return mul(float2x2(-.737369, -.67549, .67549, -.737369), axis);
}

float3 toSrgb(float3 linear) {
    return select(linear > .0031308, 1.055 * pow(linear, 1./2.4) - .055, 12.92 * linear);
}
