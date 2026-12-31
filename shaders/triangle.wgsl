struct Scene {
    size: vec2f,
    angle: f32,
    srgb: f32,
}
@group(0) @binding(0) var<uniform> scene: Scene;

struct Vertex {
    @builtin(position) position: vec4f,
    @location(0) weights: vec3f,
}

const corners = array(vec2f(0, 1), vec2f(-0.8660254, -0.5), vec2f(0.8660254, -0.5));
const basis = array(vec3f(1, 0, 0), vec3f(0, 1, 0), vec3f(0, 0, 1));
const radius = 0.74;

fn rotation(a: f32) -> mat2x2f {
    return mat2x2f(vec2f(cos(a), sin(a)), vec2f(-sin(a), cos(a)));
}

@vertex
fn vertex_main(@builtin(vertex_index) index: u32) -> Vertex {
    // One full-screen background triangle, followed by the rotating triangle.
    if (index < 3u) {
        let screen = array(vec2f(-1, -1), vec2f(3, -1), vec2f(-1, 3));
        return Vertex(vec4f(screen[index], 0, 1), vec3f(0));
    }
    let i = index - 3u;
    let scale = min(scene.size.x, scene.size.y) / scene.size;
    let point = rotation(scene.angle) * corners[i] * radius * scale;
    return Vertex(vec4f(point, 0, 1), basis[i]);
}

@fragment
fn fragment_main(in: Vertex) -> @location(0) vec4f {
    let span = min(scene.size.x, scene.size.y);
    let offset = in.position.xy - 0.5 * scene.size;
    let p = rotation(-scene.angle) * (offset * vec2f(2, -2) / span);
    let ice = vec3f(0.17, 0.98, 0.92);
    let iris = vec3f(0.48, 0.33, 1.0);
    let coral = vec3f(1.0, 0.38, 0.29);
    var color = vec3f(0.026, 0.040, 0.085);
    if (dot(in.weights, vec3f(1)) < 0.5) {
        let dotDistance = length((fract(offset / 32.0 + 0.5) - 0.5) * 32.0);
        color += 0.085 * (1.0 - smoothstep(0.3, 1.35, dotDistance));
        let glow = array(ice, iris, coral);
        for (var i = 0; i < 3; i++) {
            let v = p - corners[i] * 0.43;
            color += glow[i] * 0.17 * exp(-3.6 * dot(v, v));
        }
    } else {
        let w = in.weights;
        let edge = min(min(w.x, w.y), w.z);
        let px = edge * 0.75 * radius * span;
        color = sqrt(w.x * ice * ice + w.y * iris * iris + w.z * coral * coral);
        color *= 0.84 + 0.16 * exp(-12.0 * edge);
        let contour = abs(fract(edge * 18.0 + 0.5) - 0.5);
        color += 0.12 * (1.0 - smoothstep(0.0, 0.055, contour));
        color = mix(vec3f(1), color, smoothstep(0.1, 1.7, px));
    }
    color = clamp(color, vec3f(0), vec3f(1));
    if (scene.srgb > 0.5) {
        color = select(color / 12.92, pow((color + 0.055) / 1.055, vec3f(2.4)), color > vec3f(0.04045));
    }
    return vec4f(color, 1);
}
