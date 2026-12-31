// Live-editable render shader. Sliders and dials in the window drive scene.* directly.
// You can also edit formulas here and save while the host runs to hot-reload.
const SHOW_PARTICLES = true; // Draw particles written by shaders/compute.wgsl.

struct Scene {
    size: vec2f,
    angle: f32,
    srgb: f32,
    time: f32,         // Seconds since startup, independent of the counter.
    delta: f32,        // Counter step this frame (C++ + JS combined, clamped to [-64, 64]).
    pointer: vec2f,    // Pointer in centered, aspect-scaled units (0, 0 when unused).
    look: f32,         // 0 = classic, 1 = prism, 2 = tunnel
    petals: f32,       // Radial petal / ridge count
    twist: f32,        // Spiral twist (negative reverses)
    speed: f32,        // Wave animation speed
    hue: f32,          // Palette offset in turns (0..1)
    orbit_radius: f32,
    orbit_speed: f32,
    follow: f32,
}
@group(0) @binding(0) var<uniform> scene: Scene;
@group(0) @binding(1) var<storage, read> particles: array<vec4f>;

struct Vertex {
    @builtin(position) position: vec4f,
    @location(0) weights: vec3f,
}

const radius = 0.57;
const corners = array(vec2f(0, 1), vec2f(-0.8660254, -0.5), vec2f(0.8660254, -0.5));

fn rotation(a: f32) -> mat2x2f {
    return mat2x2f(vec2f(cos(a), sin(a)), vec2f(-sin(a), cos(a)));
}

fn spectrum(phase: f32) -> vec3f {
    return 0.54 + 0.46 * cos(6.2831853 * (phase + scene.hue + vec3f(0.0, 0.31, 0.61)));
}

// Fold a warped polar grid into a ring of curved, iridescent ribbons.
fn prism(uv: vec2f, t: f32, energy: f32, pointer: vec2f) -> vec3f {
    let warped = uv - pointer * 0.28;
    let r = length(warped);
    let a = atan2(warped.y, warped.x + 0.000001);
    let twist = scene.twist + energy * 1.4;
    let fold = cos(scene.petals * (a + 0.09 * t) + twist * sin(4.0 * r - t));
    let bend = sin(7.0 * r + 1.7 * fold - t);
    let field = 3.7 * r + 0.44 * fold + 0.14 * bend - 0.23 * t;
    let ink = spectrum(0.38 * field + 0.16 * fold + 0.14 * t + 0.08 * energy);
    let line = abs(fract(field) - 0.5);
    let silk = 0.5 + 0.5 * cos(6.2831853 * (field + 0.27));
    let gain = 1.0 + 0.35 * energy;
    let bands = ink * (0.085 + 0.42 * silk * silk + 0.26 * exp(-12.0 * line)) * gain;
    let glint = mix(ink, vec3f(1.0), 0.52) * (1.0 - smoothstep(0.0, 0.022, line));
    let halo = smoothstep(0.49, 0.74, r) * (1.0 - smoothstep(1.10, 1.68, r));
    return (bands + glint) * halo;
}

fn tunnel(uv: vec2f, t: f32, energy: f32, pointer: vec2f) -> vec3f {
    let centered = uv - pointer * 0.35;
    let r = length(centered);
    let depth = -log(max(0.015, r));
    let a = atan2(centered.y, centered.x + 0.000001);
    let swirl = a + (scene.twist + energy * 1.2) * 0.24 * depth + 0.17 * t;
    let wave = cos(scene.petals * swirl + 1.5 * sin(4.0 * depth + t));
    let rings = 3.0 * depth + 0.26 * wave + 0.58 * t;
    let d = abs(fract(rings) - 0.5);
    let tint = spectrum(0.23 * depth + 0.21 * wave + 0.08 * t + 0.06 * energy);
    let beam = (0.012 + 0.008 * energy) / (d + 0.016);
    let edge = pow(0.5 + 0.5 * wave, 8.0);
    return (tint * (0.13 + 0.6 * edge + beam) + 0.5 * beam * beam) * smoothstep(0.035, 0.26, r);
}

fn particle_glow(uv: vec2f) -> vec3f {
    var sum = vec3f(0.0);
    let count = arrayLength(&particles);
    for (var i = 0u; i < count; i++) {
        let pt = particles[i];
        let d = uv - pt.xy;
        sum += spectrum(pt.z) * (0.045 * pt.w) * exp(-220.0 * dot(d, d));
    }
    return sum;
}

@vertex
fn vertex_main(@builtin(vertex_index) index: u32) -> Vertex {
    // One full-screen background triangle, followed by the rotating triangle.
    if (index < 3u) {
        let screen = array(vec2f(-1, -1), vec2f(3, -1), vec2f(-1, 3));
        return Vertex(vec4f(screen[index], 0, 1), vec3f(0));
    }
    let corner = index - 3u;
    let span = min(scene.size.x, scene.size.y);
    let p = rotation(scene.angle) * corners[corner] * radius * span / scene.size;
    var weights = vec3f(0);
    weights[corner] = 1;
    return Vertex(vec4f(p, 0, 1), weights);
}

@fragment
fn fragment_main(in: Vertex) -> @location(0) vec4f {
    let span = min(scene.size.x, scene.size.y);
    let offset = in.position.xy - 0.5 * scene.size;
    let uv = offset * vec2f(2, -2) / span;
    let p = rotation(-scene.angle) * uv;
    let t = scene.time * scene.speed;
    let energy = min(abs(scene.delta) / 12.0, 1.0);
    let ice = vec3f(0.17, 0.98, 0.92);
    let iris = vec3f(0.48, 0.33, 1.0);
    let coral = vec3f(1.0, 0.38, 0.29);
    let mode = i32(round(scene.look));
    var color = vec3f(0.026, 0.040, 0.085);
    if (mode == 2) {
        color += tunnel(uv, t, energy, scene.pointer);
        if (SHOW_PARTICLES) {
            color += particle_glow(uv);
        }
    } else if (dot(in.weights, vec3f(1)) < 0.5) {
        let dotDistance = length((fract(offset / 32.0 + 0.5) - 0.5) * 32.0);
        color += 0.085 * (1.0 - smoothstep(0.3, 1.35, dotDistance));
        let glow = array(ice, iris, coral);
        for (var i = 0; i < 3; i++) {
            let v = p - corners[i] * 0.43;
            color += glow[i] * (0.17 + 0.10 * energy) * exp(-3.6 * dot(v, v));
        }
        if (dot(scene.pointer, scene.pointer) > 0.0001) {
            let cursor = uv - scene.pointer;
            color += spectrum(0.2 * t + 0.15 * energy) * 0.16 * exp(-5.0 * dot(cursor, cursor));
        }
        if (mode == 1) {
            color += prism(uv, t, energy, scene.pointer);
        }
        if (SHOW_PARTICLES) {
            color += particle_glow(uv);
        }
    } else {
        let w = in.weights;
        let edge = min(min(w.x, w.y), w.z);
        let px = edge * 0.75 * radius * span;
        color = sqrt(w.x * ice * ice + w.y * iris * iris + w.z * coral * coral);
        color *= 0.84 + 0.16 * exp(-12.0 * edge);
        if (mode == 1) {
            let ripple = sin(9.0 * p.x + 3.0 * sin(6.0 * p.y + t) - t);
            color = mix(color, spectrum(1.8 * edge + 0.12 * ripple + 0.09 * t), 0.36 + 0.18 * energy);
        }
        let contour = abs(fract(edge * 18.0 + 0.5) - 0.5);
        color += 0.12 * (1.0 - smoothstep(0.0, 0.055, contour));
        color = mix(vec3f(1), color, smoothstep(0.1, 1.7, px));
        color = mix(vec3f(0.026, 0.040, 0.085), color, smoothstep(0.0, 0.9, px));
    }
    if (scene.srgb > 0.5) {
        return vec4f(pow(color, vec3f(2.2)), 1);
    }
    return vec4f(color, 1);
}
