// Famílias procedurais gravadas no byte alto de Vertex::day.
// No atlas da cena, o alfa da normal de uma folha guarda cobertura, não metal.
static const float leafFamily = 10.;
static const float leafCutoff = .39;
static const float exteriorGlassFamily = 11.;
static const float concreteReliefFamily = 13.;
// Alfa do concreto é profundidade desde a superfície; zero identifica pacotes antigos.
float concreteDepth(float encoded) { return saturate((encoded - .12) / .84); }
// Aproximação de transmissão para folhas recortadas, sem espalhamento em tela.
float3 leafTransmission(float3 N, float3 V, float3 L, float3 base) {
    float back = saturate(-dot(N,L));
    float through = saturate(dot(-V,L));
    return base * float3(.68,.85,.31) * (.30 * back * lerp(.25,1.,through*through));
}
