// Aleatório por célula, sem textura nem funções trigonométricas.
float3 rainCellNoise(float2 cell) {
    float3 p = frac(cell.xyx * float3(.1031, .1030, .0973));
    p += dot(p, p.yxz + 33.33);
    return frac((p.xxy + p.yzz) * p.zyx);
}

// Ruído contínuo em [0,1] compartilhado pelo escoamento e pela ondulação.
// Interpolação cúbica de cantos independentes, sem alterar as gotas dos vidros.
float rainSmoothNoise(float2 p) {
    float2 cell = floor(p);
    float2 f = p - cell;
    float2 w = f * f * (3. - 2. * f);
    float a = rainCellNoise(cell).x;
    float b = rainCellNoise(cell + float2(1.,0.)).x;
    float c = rainCellNoise(cell + float2(0.,1.)).x;
    float d = rainCellNoise(cell + float2(1.,1.)).x;
    return lerp(lerp(a,b,w.x), lerp(c,d,w.x), w.y);
}

// Atenua o sinal, sem alargar o suporte nem clarear o detalhe distante.
float rainDetailWeight(float radius, float pixelWidth) {
    return smoothstep(.40, 1.30, radius / max(pixelWidth, 1e-5));
}

// Desfasar a queda por coluna, sem mover a grade lateralmente. Nas bordas
// entre colunas o sinal já é nulo, mesmo na ponta de um rastro inclinado.
float2 fallingCell(float2 uv, float2 grid, float time, float speed) {
    float2 cell = uv * grid;
    float2 lane = rainCellNoise(float2(floor(cell.x),grid.x)).xy;
    cell.y += lane.x - time * (speed * grid.y * lerp(.68,1.32,lane.y));
    return cell;
}

float4 rainDropLayer(float2 uv, float2 pixel, float time, float wind, float2 grid, float speed) {
    // Inclinação local: mudar o vento não desloca a gota pelo tempo acumulado.
    uv.x -= .022 * wind * (uv.y - .5);
    float2 domain = fallingCell(uv,grid,time,speed);
    float3 seed = rainCellNoise(floor(domain));
    if (seed.z <= .23)
        return float4(0.);

    // Ritmo local: a onda tem tangente zero na virada e no reinício. A
    // modulação é pequena o bastante para não inverter a descida da gota.
    float phase = frac(time * lerp(.28, .62, seed.y) + seed.z);
    float pulse = smoothstep(0., 1., 1. - abs(2. * phase - 1.));
    float life = smoothstep(0., .22, phase) * (1. - smoothstep(.63, 1., phase));
    float strength = life * smoothstep(.23, .54, seed.z);

    // Mesmo com a modulação e a curva da cauda, o suporte fica no interior
    // da célula móvel. A troca de semente só acontece onde o sinal é zero.
    float2 center = lerp(float2(.16, .45), float2(.84, .84), seed.xy);
    center.y += .07 * (pulse - .5);
    float2 d = frac(domain) - center;
    float size = lerp(.043, .115, seed.z * seed.z);
    float2 headRadius = size * float2(1., lerp(.58,.96,seed.x));
    float2 head = d / headRadius;
    float2 footprint = pixel * grid;
    float2 headPixels = footprint / headRadius;
    float headAA = rainDetailWeight(1., max(headPixels.x, headPixels.y));
    float dome = max(1. - dot(head, head), 0.);
    float2 slope = 1.40 * head * (dome * headAA);
    float glint = 1.15 * dome * headAA * smoothstep(.02, .64, dot(head, float2(-.6, -.8)));

    // V cresce para baixo: o rastro fica acima da cabeça e se afina até sumir.
    float tailLength = lerp(.19, .39, seed.z);
    float tailY = -d.y / tailLength;
    float age = clamp(tailY, 0., 1.);
    float bend = lerp(-.055, .055, seed.y) - .01 * wind;
    float tailX = d.x - bend * age * age;
    float tailRadius = size * lerp(.64, .20, age);
    float line = tailX / tailRadius;
    float tailPixel = footprint.x + (2. * abs(bend) / tailLength) * footprint.y;
    float tail = max(1. - line * line, 0.) * smoothstep(-.10, .03, tailY)
               * (1. - smoothstep(.22, 1., age)) * rainDetailWeight(tailRadius, tailPixel);
    slope.x += .31 * line * tail;
    float clear = max(dome * headAA, .78 * tail);
    return strength * float4(slope, clear, glint);
}

float rainOuterStreaks(float2 uv, float2 pixel, float time, float wind) {
    const float2 grid = float2(21., 6.);
    float shear = .16 * wind;
    // O cisalhamento inclina as trajetórias; a velocidade horizontal tem o sinal do vento.
    float2 domain = fallingCell(float2(uv.x - shear * uv.y,uv.y),grid,time,.92);
    float3 seed = rainCellNoise(floor(domain) + float2(19., 37.));
    if (seed.z <= .55)
        return 0.;

    float2 d = frac(domain) - lerp(float2(.18, .29), float2(.82, .71), seed.xy);
    float halfLength = lerp(.085, .22, seed.y);
    float width = lerp(.044, .084, seed.x);
    float y = d.y / halfLength;
    float tilt = lerp(-.060, .060, seed.z * (1. / .45) - (.55 / .45));
    float x = (d.x - tilt * y) / width;
    // As duas pontas desaparecem antes das bordas; a faixa exterior não grava rastro.
    float along = max(1. - y * y, 0.);
    float across = max(1. - x * x, 0.);
    float acrossPixel = grid.x * (pixel.x + abs(shear) * pixel.y)
                      + abs(tilt) / halfLength * grid.y * pixel.y;
    return smoothstep(.55, .91, seed.z) * along * along * across * across
         * rainDetailWeight(width, acrossPixel);
}

float4 rainOnPane(float2 uv, float2 pixel, float time, float wind, float rain) {
    float4 water = .84 * rainDropLayer(uv, pixel, time, wind, float2(12., 5.), .105);
    water += .52 * rainDropLayer(uv + float2(.43, .71), pixel, time, wind, float2(19., 8.), .22);
    water.w += .46 * rainOuterStreaks(uv, pixel, time, wind);
    return rain * clamp(water, float4(-.6, -.6, 0., 0.), float4(.6, .6, 1., 1.));
}
