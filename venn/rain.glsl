// Aleatório por célula, sem textura nem funções trigonométricas.
vec3 rainCellNoise(vec2 cell) {
    vec3 p = fract(cell.xyx * vec3(.1031, .1030, .0973));
    p += dot(p, p.yxz + 33.33);
    return fract((p.xxy + p.yzz) * p.zyx);
}

// Atenua o sinal, sem alargar o suporte nem clarear o detalhe distante.
float rainDetailWeight(float radius, float pixelWidth) {
    return smoothstep(.40, 1.30, radius / max(pixelWidth, 1e-5));
}

// Desfasar a queda por coluna, sem mover a grade lateralmente. Nas bordas
// entre colunas o sinal já é nulo, mesmo na ponta de um rastro inclinado.
vec2 fallingCell(vec2 uv, vec2 grid, float time, float speed) {
    vec2 cell = uv * grid;
    vec2 lane = rainCellNoise(vec2(floor(cell.x),grid.x)).xy;
    cell.y += lane.x - time * (speed * grid.y * mix(.68,1.32,lane.y));
    return cell;
}

vec4 rainDropLayer(vec2 uv, vec2 pixel, float time, float wind, vec2 grid, float speed) {
    // Inclinação local: mudar o vento não desloca a gota pelo tempo acumulado.
    uv.x -= .022 * wind * (uv.y - .5);
    vec2 domain = fallingCell(uv,grid,time,speed);
    vec3 seed = rainCellNoise(floor(domain));
    if (seed.z <= .23)
        return vec4(0.);

    // Ritmo local: a onda tem tangente zero na virada e no reinício. A
    // modulação é pequena o bastante para não inverter a descida da gota.
    float phase = fract(time * mix(.28, .62, seed.y) + seed.z);
    float pulse = smoothstep(0., 1., 1. - abs(2. * phase - 1.));
    float life = smoothstep(0., .22, phase) * (1. - smoothstep(.63, 1., phase));
    float strength = life * smoothstep(.23, .54, seed.z);

    // Mesmo com a modulação e a curva da cauda, o suporte fica no interior
    // da célula móvel. A troca de semente só acontece onde o sinal é zero.
    vec2 center = mix(vec2(.16, .45), vec2(.84, .84), seed.xy);
    center.y += .07 * (pulse - .5);
    vec2 d = fract(domain) - center;
    float size = mix(.043, .115, seed.z * seed.z);
    vec2 headRadius = size * vec2(1., mix(.58,.96,seed.x));
    vec2 head = d / headRadius;
    vec2 footprint = pixel * grid;
    vec2 headPixels = footprint / headRadius;
    float headAA = rainDetailWeight(1., max(headPixels.x, headPixels.y));
    float dome = max(1. - dot(head, head), 0.);
    vec2 slope = 1.40 * head * (dome * headAA);
    float glint = 1.15 * dome * headAA * smoothstep(.02, .64, dot(head, vec2(-.6, -.8)));

    // V cresce para baixo: o rastro fica acima da cabeça e se afina até sumir.
    float tailLength = mix(.19, .39, seed.z);
    float tailY = -d.y / tailLength;
    float age = clamp(tailY, 0., 1.);
    float bend = mix(-.055, .055, seed.y) - .01 * wind;
    float tailX = d.x - bend * age * age;
    float tailRadius = size * mix(.64, .20, age);
    float line = tailX / tailRadius;
    float tailPixel = footprint.x + (2. * abs(bend) / tailLength) * footprint.y;
    float tail = max(1. - line * line, 0.) * smoothstep(-.10, .03, tailY)
               * (1. - smoothstep(.22, 1., age)) * rainDetailWeight(tailRadius, tailPixel);
    slope.x += .31 * line * tail;
    float clear = max(dome * headAA, .78 * tail);
    return strength * vec4(slope, clear, glint);
}

float rainOuterStreaks(vec2 uv, vec2 pixel, float time, float wind) {
    const vec2 grid = vec2(21., 6.);
    float shear = .16 * wind;
    // O cisalhamento inclina as trajetórias; a velocidade horizontal tem o sinal do vento.
    vec2 domain = fallingCell(vec2(uv.x - shear * uv.y,uv.y),grid,time,.92);
    vec3 seed = rainCellNoise(floor(domain) + vec2(19., 37.));
    if (seed.z <= .55)
        return 0.;

    vec2 d = fract(domain) - mix(vec2(.18, .29), vec2(.82, .71), seed.xy);
    float halfLength = mix(.085, .22, seed.y);
    float width = mix(.044, .084, seed.x);
    float y = d.y / halfLength;
    float tilt = mix(-.060, .060, seed.z * (1. / .45) - (.55 / .45));
    float x = (d.x - tilt * y) / width;
    // As duas pontas desaparecem antes das bordas; a faixa exterior não grava rastro.
    float along = max(1. - y * y, 0.);
    float across = max(1. - x * x, 0.);
    float acrossPixel = grid.x * (pixel.x + abs(shear) * pixel.y)
                      + abs(tilt) / halfLength * grid.y * pixel.y;
    return smoothstep(.55, .91, seed.z) * along * along * across * across
         * rainDetailWeight(width, acrossPixel);
}

vec4 rainOnPane(vec2 uv, vec2 pixel, float time, float wind, float rain) {
    vec4 water = .84 * rainDropLayer(uv, pixel, time, wind, vec2(12., 5.), .105);
    water += .52 * rainDropLayer(uv + vec2(.43, .71), pixel, time, wind, vec2(19., 8.), .22);
    water.w += .46 * rainOuterStreaks(uv, pixel, time, wind);
    return rain * clamp(water, vec4(-.6, -.6, 0., 0.), vec4(.6, .6, 1., 1.));
}
