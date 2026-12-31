// Famílias procedurais gravadas no byte alto de Vertex::day.
// No atlas da cena, o alfa da normal de uma folha guarda cobertura, não metal.
static const float leafFamily = 10.;
static const float leafCutoff = .39;
// Modelos têm mips por média: sem o reforço, a copa some de longe. `side` é o lado da textura.
float leafCoverage(float alpha, float2 dx, float2 dy, float side) {
    return alpha * (1. + .25*max(0.,.5*log2(max(max(dot(dx,dx),dot(dy,dy))*side*side,1e-12))));
}
// Vista do cartão de planta em `view` oitavos de volta: x,y no atlas 4 x 2 e z, o nível. O sorteio entre vistas
// vizinhas usa só o pixel e `phase`, para a profundidade e a cor recortarem igual.
float3 cardAddress(float view, float2 uv, float2 dx, float2 dy, float2 pixel, float phase) {
    float noise = frac(52.982*frac(dot(pixel.yx,float2(.06711056,.00583715))) + phase*.414214);
    uint k = uint(floor(view) + (noise < frac(view) ? 1. : 0.)) & 7u;
    float2 at = (float2(float(k & 3u),float(k >> 2)) + (2. + uv*60.)/64.) * float2(.25,.5);
    return float3(at,clamp(log2(max(length(dx*float2(60.,120.)),length(dy*float2(60.,120.)))),0.,2.));
}
static const float cardCutoff = .4;
// Verso da folha: refletir no plano da vista é inverter quando ela está de frente e não muda nada quando está de
// perfil. Inverter sempre escurecia de uma vez a folha com normal para cima vista de baixo.
float3 leafFacing(float3 N, float3 V) { return N - 2.*min(dot(N,V),0.)*V; }
static const float exteriorGlassFamily = 11.;
// Pintura externa: reboco descascado (6) cujo desgaste vem do byte alto de Vertex::dusk e da altura.
static const float facadeFamily = 22.;
static const float concreteReliefFamily = 13.;
// Alfa do concreto é profundidade desde a superfície; zero identifica pacotes antigos.
float concreteDepth(float encoded) { return saturate((encoded - .12) / .84); }
// Aproximação de transmissão para folhas recortadas, sem espalhamento em tela.
float3 leafTransmission(float3 N, float3 V, float3 L, float3 base) {
    float back = saturate(-dot(N,L));
    float through = saturate(dot(-V,L));
    return base * float3(.68,.85,.31) * (.30 * back * lerp(.25,1.,through*through));
}
