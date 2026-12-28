// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0

// The flesh of a cut, for vr_gore.frag; its shape is
// core/vr/sever_wound.h's. No texture: value noise and one cellular noise; a wound covers little
// of the view. From the bone out: bone and marrow, muscle in bundles with blood over and between
// them, fat under the skin, the skin's torn edge. Blood wets all of it, brightest when fresh.

struct Surface {
    vec3 albedo; // linear
    vec3 f0;     // specular colour, linear
    float gloss; // the lights' power is exp2(13 gloss)
    vec3 normal; // world
};

// Multiplies only (Hoskins' hash12, hash22).
float FleshHash(vec2 p) {
    vec3 q = fract(vec3(p.xyx) * 0.1031);
    q += dot(q, q.yzx + 33.33);
    return fract((q.x + q.y) * q.z);
}
vec2 FleshHash2(vec2 p) {
    vec3 q = fract(vec3(p.xyx) * vec3(0.1031, 0.1030, 0.0973));
    q += dot(q, q.yzx + 33.33);
    return fract((q.xx + q.yz) * q.zy);
}

// Smooth value noise (four hashes).
float FleshNoise(vec2 p) {
    const vec2 i = floor(p);
    const vec2 f = p - i;
    const vec2 s = f * f * (3.0 - 2.0 * f);
    return mix(mix(FleshHash(i), FleshHash(i + vec2(1.0, 0.0)), s.x),
               mix(FleshHash(i + vec2(0.0, 1.0)), FleshHash(i + vec2(1.0, 1.0)), s.x), s.y);
}

// The muscle's bundles: x how deep inside one (0 at the seam between two), y its own number.
vec2 FleshBundles(vec2 p) {
    const vec2 cell = floor(p);
    float near = 8.0, next = 8.0, id = 0.0;
    for (int y = -1; y <= 1; ++y) {
        for (int x = -1; x <= 1; ++x) {
            const vec2 c = cell + vec2(x, y);
            const vec2 d = c + FleshHash2(c) - p;
            const float r = dot(d, d);
            if (r < near) {
                next = near;
                near = r;
                id = FleshHash(c + 7.0);
            } else {
                next = min(next, r);
            }
        }
    }
    return vec2(sqrt(next) - sqrt(near), id);
}

// Fresh blood, clotted blood (it darkens over the first half minute).
vec3 BloodColour(float age) {
    return mix(vec3(0.044, 0.0019, 0.0017), vec3(0.120, 0.0046, 0.0037), exp(-max(age, 0.0) / 14.0));
}

struct Meat {
    float height; // in the uv's units
    float seam;   // 0 in the seams between the bundles, 1 on them
    float id;
    float film;   // the blood standing on it, 0 .. 1
};

Meat MeatAt(vec2 uv, float rim) {
    const vec2 bend = vec2(FleshNoise(uv * 2.7 + 3.0), FleshNoise(uv * 2.7 + 41.0)) - 0.5;
    const vec2 finer = vec2(FleshNoise(uv * 8.0 + 11.0), FleshNoise(uv * 8.0 + 67.0)) - 0.5;
    const vec2 bundle = FleshBundles(uv * vec2(3.4, 5.6) + 2.1 * bend + 0.45 * finer);
    Meat m;
    m.seam = smoothstep(0.0, 0.30, bundle.x);
    m.id = bundle.y;
    const float swell = FleshNoise(uv * 4.3 + 23.0);
    // Blood stands in the low places first.
    m.film = smoothstep(0.38, 0.72, FleshNoise(uv * 2.2 + 71.0) + 0.30 * (1.0 - m.seam) -
                                        0.35 * (swell - 0.5));
    const float grain = 0.0085 * FleshNoise(uv * vec2(17.0, 29.0) + 6.0 * finer) +
                        0.0035 * FleshNoise(uv * 61.0);
    m.height = 0.055 * swell + (0.020 * m.seam + grain) * (1.0 - 0.75 * m.film) +
               0.05 * smoothstep(0.70, 0.95, rim);
    return m;
}

// `tile`: the wound's own plane, the cut's bone at (0, 0) in units of its mean radius, as the
// tile's coordinates (core/vr/sever_flesh.h TexCoord, undone here). `rim`: 0 inside, 1 at the skin.
// `age`: seconds since the cut.
Surface WoundSurface(vec2 tile, float rim, vec3 n, vec3 u_axis, vec3 v_axis, float age) {
    const vec2 uv = (tile - 0.5) * 6.0;
    const Meat m = MeatAt(uv, rim);
    const float e = 0.010;
    const float du = MeatAt(uv + vec2(e, 0.0), rim).height - m.height;
    const float dv = MeatAt(uv + vec2(0.0, e), rim).height - m.height;
    Surface s;
    s.normal = normalize(n - (du * u_axis + dv * v_axis) * (0.75 / e));
    const float mottle = FleshNoise(uv * 6.0 + 17.0);
    // Muscle, a shade a bundle.
    vec3 albedo = mix(vec3(0.080, 0.0060, 0.0050), vec3(0.205, 0.0205, 0.0155),
                      0.45 * m.id + 0.55 * mottle);
    // Pale tissue in some of the seams.
    albedo = mix(albedo, vec3(0.330, 0.150, 0.110),
                 (1.0 - m.seam) * smoothstep(0.50, 0.75, FleshNoise(uv * 3.7 + 5.0)) * 0.55);
    // Fat under the skin, in lumps, then the skin's own edge.
    const float fat = smoothstep(0.62, 0.80, rim + 0.30 * (FleshNoise(uv * 9.0 + 2.0) - 0.5));
    albedo = mix(albedo, vec3(0.42, 0.265, 0.135) * (0.55 + 0.6 * FleshNoise(uv * 19.0)),
                 0.8 * fat);
    albedo = mix(albedo, vec3(0.130, 0.052, 0.036), smoothstep(0.93, 0.985, rim));
    // The blood over it.
    const float film = max(m.film, 0.55 * smoothstep(0.55, 0.20, length(uv)));
    albedo = mix(albedo, BloodColour(age), 0.80 * film);
    // Far from the bone (a cut strand, a finger): plain dark meat.
    albedo *= mix(1.0, 0.5, smoothstep(1.7, 3.0, length(uv)));
    s.albedo = albedo;
    s.f0 = vec3(mix(0.030, 0.042, film));
    s.gloss = mix(0.56, 0.80, film);
    return s;
}

// A bone's broken end. `marrow`: 0 its hard wall, 1 its marrow.
Surface BoneSurface(vec3 at, float marrow, vec3 n, float age) {
    const vec2 p = vec2(at.x + 0.6 * at.y, at.z - 0.7 * at.y) * 700.0;
    const float grain = FleshNoise(p), stain = FleshNoise(p * 0.21 + 3.0);
    Surface s;
    s.normal = n;
    const float soft = smoothstep(0.25, 0.7, marrow + 0.25 * (grain - 0.5));
    s.albedo = mix(vec3(0.44, 0.355, 0.245) * (0.70 + 0.35 * grain),
                   vec3(0.150, 0.0140, 0.0110) * (0.5 + 0.9 * grain), soft);
    const float blood = smoothstep(0.30, 0.68, stain);
    s.albedo = mix(s.albedo, BloodColour(age) * 1.3, 0.78 * blood);
    s.f0 = vec3(0.032);
    s.gloss = mix(0.38, 0.72, max(blood, 0.7 * soft));
    return s;
}

// The skin's torn edge (sever_wound.h's ribbon: `uv`.x along the rim, `up` 0 at it .. 1 at the
// ribbon's end): shreds of uneven length, and where there is none left.
bool FringeTorn(vec2 uv, float up) {
    const float broad = FleshNoise(vec2(uv.x * 1.1, 3.0)), fine = FleshNoise(vec2(uv.x * 4.7, 9.0));
    const float hair = FleshNoise(vec2(uv.x * 17.0 + 1.5 * up, 27.0));
    const float left = 0.10 + 1.15 * broad * (0.20 + 0.80 * fine * fine) + 0.22 * (hair - 0.5);
    return up > left || (up > 0.25 && FleshNoise(vec2(uv.x * 9.0, up * 5.0 + 40.0)) > 0.80);
}
Surface FringeSurface(vec2 uv, float up, vec3 n, float age) {
    const float blood = smoothstep(0.30, 0.62, FleshNoise(vec2(uv.x * 2.3, up * 2.0 + 60.0)));
    Surface s;
    s.normal = n;
    s.albedo = mix(vec3(0.170, 0.072, 0.050) * (0.6 + 0.5 * FleshNoise(vec2(uv.x * 11.0, up * 9.0))),
                   BloodColour(age), 0.85 * blood);
    s.f0 = vec3(0.036);
    s.gloss = mix(0.52, 0.78, blood);
    return s;
}

// The inside of a cut sleeve or trouser leg: cloth soaked dark, its weave just seen, wetter down in
// it. `rim`: 1 at its torn edge.
Surface LiningSurface(vec3 at, float rim, vec3 n, float age) {
    const vec2 p = vec2(at.x + 0.6 * at.y, at.z - 0.7 * at.y);
    const float fold = FleshNoise(p * 85.0 + 7.0), weave = FleshNoise(p * 900.0);
    const float blood = smoothstep(0.25, 0.60, FleshNoise(p * 40.0 + 19.0) + 0.35 * (1.0 - rim));
    Surface s;
    s.normal = n;
    s.albedo = mix(vec3(0.050, 0.040, 0.034), BloodColour(age) * 0.75, 0.85 * blood) *
               (0.45 + 0.45 * fold + 0.25 * weave);
    s.f0 = vec3(0.034);
    s.gloss = mix(0.40, 0.68, blood);
    return s;
}

// The skin's own edge at the wound is no straight cut: eaten away in places (the wound's inner
// ribbon shows there). `near`: 1 at the wound's rim, less by 1 every 11 cm (sever_wound.h SoakM).
bool SkinTorn(float near, vec3 at) {
    if (near < 0.90) {
        return false;
    }
    const vec2 p = vec2(at.x + 0.37 * at.y, at.z + 0.71 * at.y);
    const float bite = 0.65 * FleshNoise(p * 95.0 + 31.0) + 0.35 * FleshNoise(p * 330.0);
    return near > 1.012 - 0.105 * smoothstep(0.38, 0.80, bite);
}

// The skin or the cloth by the wound: blood soaked into it, in runs. `near`: 1 at the wound's rim.
void SoakSurface(inout Surface s, float near, vec3 at) {
    if (near <= 0.0) {
        return;
    }
    const vec2 p = vec2(at.x + 0.7 * at.y, at.z - 0.6 * at.y) * 60.0;
    const float runs = 0.6 * FleshNoise(p) + 0.4 * FleshNoise(p * 3.1 + 9.0);
    const float blood = smoothstep(0.45, 0.80, near + 0.55 * (runs - 0.5));
    s.albedo = mix(s.albedo, vec3(0.060, 0.0024, 0.0021), 0.88 * blood);
    s.f0 = mix(s.f0, vec3(0.038), blood);
    s.gloss = mix(s.gloss, max(s.gloss, 0.70), blood);
}
