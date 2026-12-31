// Live-editable stateful GPU compute pass (ping-pong buffers).
// Reads previous frame state from binding 1, writes next frame state to binding 2.
// Sliders/dials drive scene.orbit_radius, scene.orbit_speed, and scene.follow live.
// Press R in the window to reset the 64 particles back to a clean ring.
const SPREAD = 0.16;

struct Scene {
    size: vec2f,
    angle: f32,
    srgb: f32,
    time: f32,         // Seconds since startup, independent of the counter.
    delta: f32,        // Combined C++ + JS step this frame, clamped to [-64, 64].
    pointer: vec2f,    // Pointer in centered, aspect-scaled units (0, 0 when unused).
    look: f32,
    petals: f32,
    twist: f32,
    speed: f32,
    hue: f32,
    orbit_radius: f32,
    orbit_speed: f32,
    follow: f32,
}

@group(0) @binding(0) var<uniform> scene: Scene;
@group(0) @binding(1) var<storage, read> prev_particles: array<vec4f>;
@group(0) @binding(2) var<storage, read_write> particles: array<vec4f>;

@compute @workgroup_size(64)
fn compute_main(@builtin(global_invocation_id) id: vec3u) {
    let i = id.x;
    if (i >= arrayLength(&particles)) {
        return;
    }
    let count = f32(arrayLength(&particles));
    let frac = f32(i) / count;
    let energy = min(abs(scene.delta) / 12.0, 1.0);
    let spin = scene.time * scene.orbit_speed + scene.angle * 0.35;
    let theta = frac * 6.2831853 + spin;
    let wave = sin(frac * 18.849556 + scene.time * 2.1 + energy * 3.0);
    let radius = scene.orbit_radius + (SPREAD + 0.08 * energy) * wave;
    let anchor = scene.pointer * 0.35;
    let goal = anchor + vec2f(cos(theta), sin(theta)) * radius;

    let prev = prev_particles[i];
    // Guard against NaN/Inf left behind by an experimental edit.
    let valid = (prev.x == prev.x) && (prev.y == prev.y) && dot(prev.xy, prev.xy) < 16.0;
    let base = select(goal, prev.xy, valid);
    let rate = clamp(scene.follow + 0.08 * energy, 0.01, 1.0);
    let pos = mix(base, goal, rate);

    let phase = frac + scene.time * 0.12 + 0.15 * energy;
    let brightness = 0.65 + 0.35 * (0.5 + 0.5 * wave) + 0.35 * energy;
    particles[i] = vec4f(pos, phase, brightness);
}
