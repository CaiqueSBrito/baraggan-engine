// Pele, olhos e cabelo do elenco: como a superfície de um corpo responde a uma luz.
// Usa shade() de room.frag.slang. O tipo vem de LayerInfo em actors.py; a força, de Face::surface.
static const int matte = 0, skin = 1, eyeball = 2, hair = 3;
static const float gazeRange = .0075; // Repetido em deform.comp.slang.
static const float irisRadius = .22;  // Na textura do olho, centrada na íris.
static const float foldDepth = .0034; // Metros entre a altura 0 e a 1.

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

// Rugas de expressão: a altura vem no alfa da normal da pele, 128 na pele lisa. `slope` é o relevo no mundo.
void creased(float3 address, float2 dx, float2 dy, float height, float depth, SurfaceFrame basis, float3 worldDx, float3 worldDy,
             inout float4 albedo, inout float3 slope) {
    if (abs(basis.area) < 1e-12) return;
    const float2 rise = float2(castNormal.SampleGrad(address + float3(dx,0.),dx,dy).a,
                               castNormal.SampleGrad(address + float3(dy,0.),dx,dy).a) - height;
    float3 tilt = (cross(worldDy,basis.n)*rise.x + cross(basis.n,worldDx)*rise.y)*(foldDepth*depth/basis.area);
    slope -= tilt*min(1.,.9/max(length(tilt),1e-6));
    albedo.rgb *= 1. - .45*depth*saturate(1. - 2.*height); // O fundo recebe menos luz.
}

// Mechas e fios que a textura não tem, com largura fixa no mundo; somem quando não cabem num ponto da tela.
float thread(float x) { // Ruído liso de -1 a 1 ao longo de uma reta.
    const float cell = floor(x), f = x - cell, s = f*f*(3. - 2.*f);
    const float2 at = frac(sin(float2(cell,cell + 1.)*12.9898)*43758.547);
    return 2.*lerp(at.x,at.y,s) - 1.;
}
float2 strands(float u, float width, float pixel) { // `width`: metros por unidade de u; `pixel`: quanto u muda num ponto da tela.
    float2 sum = float2(0.);
    const float2 size = float2(.0032,.0009);
    for (int i = 0; i < 2; ++i) {
        const float level = log2(max(width/size[i],1.)), low = floor(level);
        const float2 count = exp2(float2(low,low + 1.));
        const float2 seen = 1. - smoothstep(float2(.30),float2(.85),pixel*count);
        sum[i] = lerp(thread(u*count.x + 7.*float(i))*seen.x,thread(u*count.y + 7.*float(i))*seen.y,level - low);
    }
    return sum;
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

// Marcas do corpo. `field` traz ferida, sangue, curativo e sujeira, na ordem de MarkKind: meio na borda, um no centro.
float speckle(float3 p) {
    const int3 cell = int3(floor(p));
    float3 f = p - float3(cell);
    f = f*f*(3. - 2.*f);
    float corner[8];
    for (int i = 0; i < 8; ++i) {
        const uint3 c = uint3(cell + int3(i & 1,(i >> 1) & 1,i >> 2));
        uint h = (c.x*0x8da6b343u) ^ (c.y*0xd8163841u) ^ (c.z*0xcb1ab31fu);
        h = (h ^ (h >> 15))*0x2c1b3c6du;
        h = (h ^ (h >> 12))*0x297a2d39u;
        corner[i] = float((h ^ (h >> 15)) & 0xffffffu)/16777215.;
    }
    const float4 x = lerp(float4(corner[0],corner[2],corner[4],corner[6]),float4(corner[1],corner[3],corner[5],corner[7]),f.x);
    const float2 y = lerp(x.xz,x.yw,f.y);
    return lerp(y.x,y.y,f.z);
}

struct Stain {
    float open, blood, depth, cloth, fold, dirt; // De 0 a 1; `depth` é a espessura do sangue.
    float lift;                                  // Relevo, na medida de `p`.
    float broad;                                 // O ruído largo, de -.5 a .5.
};
Stain stained(float4 field, float3 p, float sharp, float soft) {
    const float broad = speckle(p*36.) - .5, fine = (speckle(p*120. + 9.) - .5)*sharp;
    const float ragged = .34*broad + .18*fine;
    Stain s;
    s.broad = broad;
    const float cut = field.x + ragged - .5;
    // Em colunas, para escorrer em fios.
    const float runs = field.y > 0. ? speckle(p*float3(95.,7.,95.) + 3.) - .5 : 0.;
    const float pool = max(field.y + .7*ragged + .42*runs - .5,cut + .06);
    s.open = smoothstep(.05,.13,cut);
    s.blood = smoothstep(-.02,.05,pool);
    s.depth = smoothstep(.0,.30,pool);
    s.cloth = smoothstep(-.012 - soft,.012 + soft,field.z + .06*broad - .5);
    const float turns = 5.*field.z + .5*broad;      // As voltas da faixa seguem a borda dela.
    s.fold = smoothstep(0.,.14,abs(frac(turns) - .5));
    s.dirt = smoothstep(-.30,.34,field.w + .55*broad + .5*fine - .5)*smoothstep(0.,.3,field.w);
    s.lift = .0008*s.depth*(1. - s.open) + .0060*s.open*(1. - s.open) - (.0030 + .0030*fine)*s.open;
    s.lift = lerp(s.lift,.0020 + .0009*s.fold,s.cloth);
    return s;
}

// Põe as marcas na superfície já lida das texturas. `slope` é o relevo delas no mundo.
void marked(float4 field, float4 rest, float4 fieldDx, float4 fieldDy, float3 restDx, float3 restDy,
            SurfaceFrame basis, float3 worldDx, float3 worldDy,
            inout float4 albedo, inout float4 detail, inout Flesh f, inout float3 slope) {
    // Além da borda, o campo ainda vale, mas nem o ruído chega a mostrar a marca.
    if (field.x < .17 && field.y < .07 && field.z < .44 && field.w <= 0.) return;
    const float pixel = max(length(restDx),length(restDy));
    const float sharp = 1. - smoothstep(.0020,.0070,pixel), soft = .5*(abs(fieldDx.z) + abs(fieldDy.z));
    const Stain s = stained(field,rest.xyz,sharp,soft);
    const float over = max(max(s.blood,s.open),max(s.cloth,s.dirt));
    if (over <= 0.) return;
    const float age = rest.w, bump = speckle(rest.xyz*150. + 5.);
    float3 base = albedo.rgb;
    float rough = albedo.a;
    // Pó e barro: opacos, deixam ver o que cobrem.
    base = lerp(base,float3(.165,.135,.100)*(.7 + .6*bump),.82*s.dirt);
    rough = lerp(rough,.95,s.dirt);
    // Sangue: fino, tinge; grosso, cobre. O pano o absorve e brilha menos.
    const float3 fresh = lerp(base*float3(.46,.040,.030),float3(.060,.0021,.0017),s.depth);
    const float3 dry = lerp(base*float3(.36,.15,.10),float3(.034,.0115,.0070),s.depth);
    base = lerp(base,lerp(fresh,dry,age),s.blood);
    rough = lerp(rough,lerp(f.kind == skin ? .17 : .40,.82,age),s.blood*(.5 + .5*s.depth));
    // Carne viva.
    const float3 meat = lerp(float3(.022,.0014,.0012),float3(.105,.0075,.0060),bump*bump);
    base = lerp(base,lerp(meat,float3(.046,.0095,.0060)*(.6 + .8*bump),.85*age),s.open);
    rough = lerp(rough,lerp(.13,.70,age),s.open);
    // O curativo cobre o resto e só mancha onde há muito embaixo.
    const float soaked = smoothstep(.50,.92,max(field.x,field.y) + .30*s.broad);
    float3 gauze = float3(.60,.56,.48)*(.76 + .24*s.fold)*(.92 + .16*bump);
    gauze = lerp(gauze,lerp(float3(.120,.0055,.0045),float3(.055,.019,.011),age),.9*soaked);
    base = lerp(base,gauze,s.cloth);
    rough = lerp(rough,lerp(.92,.60,soaked*(1. - age)),s.cloth);

    const float bare = 1. - max(s.cloth,.85*s.dirt);
    albedo = float4(base,rough);
    detail.a *= 1. - over;
    detail.xy = lerp(detail.xy,float2(.5),max(.55*max(s.blood,s.open),.85*s.cloth));
    f.power *= bare;
    f.spread *= bare;
    f.thin *= bare*(1. - .7*s.blood);
    if (s.cloth > .5) f.kind = matte;
    // Relevo pela diferença até os dois pontos vizinhos.
    if (abs(basis.area) > 1e-12 && max(s.blood,s.cloth) > 0.) { // O pó não tem relevo.
        const float2 rise = float2(stained(field + fieldDx,rest.xyz + restDx,sharp,soft).lift,
                                   stained(field + fieldDy,rest.xyz + restDy,sharp,soft).lift) - s.lift;
        const float size = (length(worldDx) + length(worldDy))/max(length(restDx) + length(restDy),1e-6);
        float3 tilt = (cross(worldDy,basis.n)*rise.x + cross(basis.n,worldDx)*rise.y)*(size/basis.area);
        slope -= tilt*min(1.,.9/max(length(tilt),1e-6));
    }
}
