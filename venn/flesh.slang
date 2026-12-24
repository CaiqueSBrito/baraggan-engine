// Pele, olhos e cabelo do elenco: como a superfície de um corpo responde a uma luz.
// Usa shade() de room.frag.slang. O tipo vem de LayerInfo em actors.py; a força, de Face::surface.
static const int matte = 0, skin = 1, eyeball = 2, hair = 3;
static const float gazeRange = .0075; // Repetido em deform.comp.slang.
static const float irisRadius = .22;  // Na textura do olho, centrada na íris.

struct Flesh {
    int kind;
    float power;     // 0 a 2; 1 é o natural.
    float thin;      // Quanto a luz de trás atravessa. No olho, quanto o ponto é molhado.
    float3 facing;   // Normal sem o relevo da textura.
    float3 spread;   // Pele: quanto a luz se espalha em volta do ponto, por cor, em radianos de curvatura.
    float3 axis;     // Cabelo: direção do fio. Olho: normal da córnea.
};

// Textura do olho: a íris segue o olhar e fica atrás da córnea; a borda da malha, presa às pálpebras, não se move.
// `t` e `b` são os gradientes de U e V vezes `area`.
float2 lookThrough(float2 uv, float3 gaze, float3 view, SurfaceFrame basis, out float3 cornea, out float wet) {
    cornea = basis.n;
    wet = 1. - smoothstep(.30,.42,length(uv - .5)); // Junto às pálpebras o reflexo viraria um fio aceso.
    if (abs(basis.area) < 1e-12) return uv;
    float2 aim = clamp(float2(dot(gaze,basis.t),dot(gaze,basis.b)) / basis.area,float2(-.14),float2(.14));
    float2 away = uv - .5 - aim;
    float2 moved = uv - aim * (1. - smoothstep(.24,.46,length(away)));
    float inside = 1. - smoothstep(irisRadius*.8,irisRadius*1.08,length(away));
    if (inside > 0.) {
        float2 slant = float2(dot(view,basis.t),dot(view,basis.b)) / basis.area;
        moved -= slant * (.0016 * inside / max(dot(view,basis.n),.35));
        float3 out3 = away.x * normalize(basis.t) + away.y * normalize(basis.b);
        cornea = normalize(basis.n + (.42 * inside * sign(basis.area) / irisRadius) * out3);
    }
    return moved;
}

// Rampa de luz difusa borrada por uma gaussiana: a sombra própria da pele termina avermelhada, sem corte.
float3 softened(float3 nl, float3 spread) {
    float3 x = nl / max(spread,float3(.004));
    return max(nl / (1. + exp(-1.702 * clamp(x,-24.,24.))) + spread * .39894 * exp(-.5 * x*x),0.);
}

float3 fleshed(Flesh f, float3 N, float3 V, float3 L, float3 base, float rough, float occlusion) {
    if (f.kind == eyeball) {
        // O branco do olho espalha pouco; o brilho vem da película de lágrima.
        float wrap = saturate((dot(N,L) + .15) / 1.15);
        return base * (wrap * occlusion) + f.power * f.thin * shade(f.axis,V,L,float3(0.),.17,0.,0.);
    }
    if (f.kind == skin) {
        float bump = dot(N,L), flat = dot(f.facing,L);
        float3 nl = lerp(float3(bump),float3(flat),min(f.power,1.) * float3(.72,.42,.16));
        float3 light = base * softened(nl,f.spread) * occlusion;
        light += .78 * shade(N,V,L,float3(0.),rough,0.,0.) + .18 * shade(N,V,L,float3(0.),rough*.62,0.,0.);
        // Orelha, nariz e membrana contra a luz.
        light += base * float3(.95,.27,.13) * (f.thin * f.thin * f.power * saturate(.2 - flat));
        return light;
    }
    // Fios: um brilho branco deslocado para a raiz, outro na cor do cabelo para a ponta, e a luz que atravessa.
    float3 H = normalize(V + L);
    float a = max(.12,rough * rough), sharp = 2. / (a*a);
    float2 along = float2(dot(normalize(f.axis - .07*N),H),dot(normalize(f.axis + .12*N),H));
    float2 across = sqrt(saturate(1. - along*along));
    float2 glint = pow(across,float2(sharp * 1.6,sharp * .5)) * float2(sharp * 1.6 + 2.,sharp * .5 + 2.) * .125;
    float nl = dot(N,L), wrap = saturate((nl + .4) / 1.4);
    // Fio escuro absorve quase toda a luz que entra nele.
    float3 tint = base / (max(base.r,max(base.g,base.b)) + .12);
    float3 light = base * (lerp(saturate(nl),wrap,.65) * occlusion);
    light += (f.power * wrap * occlusion) * (.022 * glint.x + tint * (.050 * glint.y));
    float through = pow(saturate(dot(-V,L)),5.);
    return light + tint * sqrt(base) * (f.power * .55 * through);
}

// Resposta a uma luz já multiplicada pelo cosseno; `lit` diz se vale consultar a sombra dela.
bool lit(Flesh f, float3 N, float3 L) {
    return dot(N,L) > (f.kind == matte ? 0. : f.kind == hair || f.thin > .02 ? -1.1 : -.3);
}
float3 respond(Flesh f, float3 N, float3 V, float3 L, float3 base, float rough, float metal, float occlusion) {
    return f.kind == matte ? shade(N,V,L,base,rough,metal,occlusion) : fleshed(f,N,V,L,base,rough,occlusion);
}

// Onde consultar a sombra: a luz que atravessa sai do outro lado da orelha ou da mecha.
float3 emerges(Flesh f, float3 L) {
    if (f.kind == hair) return L * (.022 * smoothstep(.3,-.3,dot(f.facing,L)));
    // Na pele, um passo para fora evita que o mapa de sombras manche a curva do rosto.
    if (f.kind == skin)
        return f.facing * .004 + L * (lerp(.024,.012,f.thin) * step(.02,f.thin) * smoothstep(.05,-.2,dot(f.facing,L)));
    return float3(0.);
}
// A penumbra na pele também se tinge.
float3 bled(Flesh f, float clear) {
    return f.kind != skin ? float3(clear) : lerp(float3(clear),pow(float3(clear),float3(.82,.96,1.)),min(f.power,1.));
}
