// The creature that is still being made, as light over a projector (hologram.cpp): points that find its shape, its volume, its wool, and the
// room they stand in. Colours are premultiplied: alpha is how much of the room behind is covered.
#include "bindless.hlsli"

cbuffer Holo : BLOCK(0) {
    float3 eye; float time;
    float3 right; float wide;       // tangents of half the angles
    float3 up; float tall;
    float3 forward; float mirror;   // 1, or -1 for what the disc reflects
    float2 size; float2 turn;       // pixels; cosine and sine of the turntable
    float sweep; float side; float high; float sweeping;   // the plane of light, metres; 1: only what is below it is drawn, -1: above, 0: all
    float gather; float grow; float colour; float children;
    float3 back; float count;       // of the window round the picture
    float2 texel; float first; float power;
    float4 feet[8];                 // where it touches the disc: x, z, how wide, how much light
    float2 moved; float2 spare;     // of the whole picture, in halves of the window: it stands beside the row of pictures
};

struct Vertex { float3 at; uint colour; float3 normal; float unused; };
BOUND StructuredBuffer<Vertex> vertices SLOT(0);
BOUND Texture2D<float4> picture SLOT(0);
BOUND Texture2D<float4> mirrored SLOT(1);
SamplerState smooth : register(s1);

static const float3 kAmber = float3(1, .47, .13), kIvory = float3(1, .90, .76), kRim = float3(.72, .84, 1);
static const float kDisc = 1.08, kThick = .085;
static const float kTurn = 6.2831853;

uint mixed(uint v) {
    v = v * 747796405u + 2891336453u;
    const uint w = ((v >> ((v >> 28u) + 4u)) ^ v) * 277803737u;
    return (w >> 22u) ^ w;
}
float any01(uint v) { return (mixed(v) >> 8) / 16777216.; }
float3 any3(uint v) { return float3(any01(v * 3u), any01(v * 3u + 1u), any01(v * 3u + 2u)); }
float3 unpacked(uint c) {
    const float3 v = float3(c & 255, c >> 8 & 255, c >> 16 & 255) / 255.;
    return v * (v * (v * .305306011 + .682171111) + .012522878);
}
float3 turned(float3 p) { return float3(p.x * turn.x + p.z * turn.y, p.y, p.z * turn.x - p.x * turn.y); }
float4 seen(float3 p) {
    p.y *= mirror;
    const float3 r = p - eye;
    const float away = dot(r, forward);
    return float4(dot(r, right) / wide + moved.x * away, dot(r, up) / tall + moved.y * away, 1.0033445 * (away - .1), away);   // from .1 to 30 metres
}
float bell(float v, float width) { return exp(-v * v / (width * width)); }
float grey(float3 c) { return dot(c, float3(.2126, .7152, .0722)); }

// ---- the creature

struct Lit {
    float4 at : SV_Position;
    float3 place : TEXCOORD0;
    float3 normal : TEXCOORD1;
    float3 along : TEXCOORD2;
    float3 colour : COLOR0;
    float2 way : TEXCOORD3;   // of a strand: how far from the root; how much it still grows
};

// Light of the room and of the projector on a colour, and how far it is still only light itself.
float3 shone(float3 albedo, float3 n, float3 p, float shade) {
    const float3 to_eye = normalize(eye - p), key = normalize(right * -.55 + up * .72 + forward * -.62);
    const float facing = saturate(dot(n, to_eye)), edge = pow(1 - facing, 3);
    const float day = saturate(dot(n, key) * .72 + .28);
    const float3 below = kAmber * (saturate(.55 - .55 * n.y) * exp(-max(p.y, 0) * 1.15) * 2.1);
    const float3 light = kIvory * (day * day * 1.75) + below + float3(.10, .085, .075);
    const float3 real = albedo * light * shade + kRim * (edge * .30 * saturate(n.y * .5 + .6)) * shade;
    const float much = grey(real);
    const float3 pure = lerp(kAmber, kIvory, saturate(much * 1.25)) * (much * 1.25 + .02) + kAmber * (edge * .75);
    return lerp(pure, real, colour);
}
// Lines of the beam that go up through it, and one brighter now and then.
float3 beamed(float3 c, float y) {
    const float wave = y / .0135 - time * .55, soft = saturate(1.4 - fwidth(wave) * 2.2);
    const float line_ = .5 + .5 * cos(wave * kTurn);
    c *= 1 - soft * .17 * line_;
    const float runner = frac(time * .16) * 3.2 - .3;
    return c * (1 + .45 * bell(y - runner, .035)) + kAmber * (.05 * bell(y - runner, .02));
}
float3 swept(float3 c, float y) { return c + (kAmber * 3.2 + kIvory * 1.8) * (sweeping * exp(-abs(sweep - y) / .010)) + kAmber * (sweeping * .7 * exp(-abs(sweep - y) / .07)); }

Lit VSHoloBody(uint id : SV_VertexID) {
    const Vertex v = vertices[id];
    Lit o;
    o.place = turned(v.at);
    o.normal = turned(v.normal);
    o.along = 0;
    o.colour = unpacked(v.colour);
    o.way = 0;
    o.at = seen(o.place);
    return o;
}

float4 PSHoloBody(Lit i) : SV_Target {
    if (side != 0) clip((sweep - i.place.y) * side);
    const float under = 1 - .55 * saturate(grow * 1.5) * smoothstep(.45, .6, i.place.y) * (1 - smoothstep(1.38, 1.5, i.place.y));   // the wool keeps the light from the skin
    return float4(swept(beamed(shone(i.colour, normalize(i.normal), i.place, under), i.place.y), i.place.y) * power, 1);
}

// Twelve vertices to a hair, a strip with a seam; some hairs beside each one that was sent.
Lit VSHoloStrand(uint id : SV_VertexID) {
    const uint hair = id / 12, many = (uint)children, strand = hair / many, kind = mixed(hair + 77u);
    const int step_ = clamp((int)(id % 12) - 1, 0, 9), across = (step_ & 1) * 2 - 1;
    const float grown = saturate(grow * 1.55 - .55 * any01(strand)), reach = grown * lerp(.74, 1, any01(kind));
    const float t = (step_ >> 1) * reach;
    const uint from = min((uint)t, 3u), at = strand * 5;
    const float part = t - from;
    const Vertex root = vertices[at], a = vertices[at + from], b = vertices[at + from + 1];
    const float way = t * .25;
    float3 p = lerp(a.at, b.at, part), along = normalize(b.at - a.at + 1e-6);
    const float3 off = any3(kind) - .5;
    p += off * (.022 * (1 - .45 * way)) + root.normal * (.004 * way);
    p += float3(sin(time * 1.1 + root.at.y * 5 + off.x * 3), 0, cos(time * .8 + root.at.z * 4 + off.z * 3)) * (.006 * way * way);
    p += cross(along, off) * (sin(way * 9 + off.y * 12) * .007 * way);
    Lit o;
    o.place = turned(p);
    o.normal = turned(root.normal);
    o.along = turned(along);
    o.colour = unpacked(b.colour) * (lerp(.86, 1.12, any01(kind + 5u)) * lerp(.72, 1.12, any01(strand + 9u)));
    o.way = float2(way, saturate(grow * 1.55 - .55 * any01(strand)) < 1 ? saturate(1 - (reach - way) * 5) : 0);
    const float3 to = normalize(o.place * float3(1, mirror, 1) - eye);
    const float away = dot(o.place * float3(1, mirror, 1) - eye, forward), pixel = away * tall * 2 / size.y;
    const float half_ = max(lerp(.0021, .0005, way * way) * saturate(grown * 6), pixel * .42 * saturate(grown * 40));
    float3 beside = normalize(cross(o.along * float3(1, mirror, 1), to) + 1e-6);
    beside.y *= mirror;
    o.place += beside * (half_ * across);
    o.at = seen(o.place);
    return o;
}

float4 PSHoloStrand(Lit i) : SV_Target {
    if (side != 0) clip((sweep - i.place.y) * side);
    const float3 along = normalize(i.along), key = normalize(right * -.55 + up * .72 + forward * -.62), to_eye = normalize(eye - i.place);
    const float3 n = normalize(normalize(i.normal) + key * .10 - along * (dot(i.normal, along) * .6));
    const float shade = lerp(.07, .60, pow(saturate(i.way.x * 1.1), 1.3));   // dark at the roots, so that the locks part
    float3 c = shone(i.colour, n, i.place, shade);
    const float across = dot(along, normalize(key + to_eye));
    c += kIvory * i.colour * (pow(saturate(1 - across * across), 28) * .55 * shade * saturate(dot(n, key) + .35));
    c = beamed(c, i.place.y) + (kAmber * 2.4 + kIvory * .5) * (i.way.y * i.way.y);
    return float4(c * power, 1);
}

struct Spark { float4 at : SV_Position; float2 to : TEXCOORD0; float3 colour : COLOR0; };

Spark spark(float3 p, float pixels, uint corner, float3 c) {
    const float2 to = float2(corner == 1 || corner == 2 || corner == 4 ? 1 : -1, corner == 2 || corner == 4 || corner == 5 ? 1 : -1);
    Spark o;
    o.at = seen(p);
    o.at.xy += to * (pixels / size) * o.at.w;
    o.to = to;
    o.colour = c;
    return o;
}

// The cloud: from anywhere over the disc to its place, the feet first.
Spark VSHoloPoint(uint id : SV_VertexID) {
    const uint n = id / 6;
    const Vertex v = vertices[n];
    const float3 any = any3(n);
    const float when = saturate(gather * 2.1 - v.at.y / high * .72 - any.x * .38), found = when * when * (3 - 2 * when);
    const float3 home = turned(v.at), n_ = turned(v.normal);
    const float angle = any.y * kTurn + time * (.35 + .5 * any.z) + (1 - found) * 1.4, far = .18 + .86 * sqrt(any.z);
    const float3 loose = float3(cos(angle) * far, frac(any.x * 7.31 + time * (.05 + .05 * any.y)) * 2.25, sin(angle) * far);
    const float3 p = lerp(loose, home, found);
    const float facing = dot(n_, normalize(eye - home)), here = lerp(.55, saturate(facing * 1.5 + .12), found);
    const float glitter = .75 + .5 * sin(time * (2 + 5 * any.x) + any.y * 40);
    const float3 real = unpacked(v.colour);
    float3 c = lerp(kAmber, lerp(kAmber, kIvory, .55) * (.25 + 1.3 * grey(real)), found);
    c += (kAmber + kIvory) * bell(when - .93, .07) * .8;                  // it lights up where it arrives
    c *= here * glitter * lerp(.42, .62, found) * saturate(gather * 9 - any.x * 2);
    if (sweeping > 0 || side != 0) c *= step(sweep, p.y);
    return spark(p, lerp(1.5, 1.7, found) * size.y / 900, id % 6, c * power);
}

Spark VSHoloMote(uint id : SV_VertexID) {
    const uint n = id / 6;
    const float3 any = any3(n + 90000u);
    const float life = frac(any.x + time * (.035 + .05 * any.y)), angle = any.z * kTurn + time * .12 * (any.y - .3), far = sqrt(any01(n + 7u)) * (.95 + .2 * life);
    const float3 p = float3(cos(angle) * far, life * 2.5 + .02, sin(angle) * far);
    const float near = saturate(any01(n + 31u) * 1.2 - .2);
    return spark(p, lerp(1.4, 4.2, near * near) * size.y / 900, id % 6, lerp(kAmber, kIvory, .25) * (sin(life * 3.14159) * lerp(.75, .20, near) * power));
}

float4 PSHoloPoint(Spark i) : SV_Target {
    const float d = dot(i.to, i.to);
    clip(1 - d);
    const float v = (1 - d) * (1 - d);
    return float4(i.colour * v, 0);
}

// ---- the room

float4 VSHoloScreen(uint id : SV_VertexID) : SV_Position { return float4(float2(id & 1, id >> 1) * float2(4, -4) + float2(-1, 1), 0, 1); }

float ring(float r, float at, float width, float pixel) { const float w = max(width, pixel); return bell(r - at, w) * width / w; }
float part_of(float angle, float parts, float open, float move) { const float v = abs(frac(angle / kTurn * parts + move) - .5) * 2; return smoothstep(open + .02, open - .02, v); }

float4 PSHoloScene(float4 at : SV_Position) : SV_Target {
    const float2 on = at.xy / size, p = float2(on.x * 2 - 1, 1 - on.y * 2) - moved;
    const float3 ray = normalize(forward + right * (p.x * wide) + up * (p.y * tall));
    const float4 creature = picture.SampleLevel(smooth, on, 0);

    const float2 from_middle = float2(p.x * wide / tall, p.y - .05);
    float3 c = back * lerp(1.0, .42, smoothstep(.2, 1.5, length(from_middle))) + kAmber * (.030 * exp(-dot(from_middle, from_middle) * 1.9));
    const float pulse = 1 + .05 * sin(time * 1.7) + .03 * sin(time * 4.3);

    float hit = -1;
    float3 place = 0;
    if (ray.y < -1e-4) {
        const float top = -eye.y / ray.y;
        const float3 q = eye + ray * top;
        const float r = length(q.xz), pixel = top * tall * 1.6 / size.y / max(-ray.y, .08);
        if (r < kDisc) {
            hit = top;
            place = q;
            const float angle = atan2(q.z, q.x);
            const float brushed = .5 + .5 * sin(r * 900 + sin(r * 311) * 3) * saturate(1 - pixel * 300);
            const float gleam = pow(abs(cos(angle - 1.1)), 14) + .5 * pow(abs(cos(angle + .5)), 30);
            c = float3(.0105, .0098, .0095) * (.8 + .4 * brushed) + float3(.055, .046, .038) * gleam * (.6 + .4 * brushed) * smoothstep(.25, .9, r);
            const float body = smoothstep(.80, .79, r);
            c *= lerp(1, .55, body);                                             // the lens lies a little deeper
            float light = ring(r, 1.030, .0045, pixel) * 2.4 + ring(r, .800, .0030, pixel) * 1.5;
            light += ring(r, .915, .020, pixel) * part_of(angle, 72, .32, time * .10) * .50;
            light += ring(r, .705, .008, pixel) * part_of(angle, 5, .62, -time * .045) * 1.5;
            light += ring(r, .560, .003, pixel) * .55 + ring(r, .300, .003, pixel) * .5;
            light += ring(r, .430, .012, pixel) * part_of(angle, 24, .20, time * .06) * .40;
            light += body * (.055 + .05 * saturate(1 - pixel * 55) * (.5 + .5 * cos(r * 150 - time * 1.4)));
            light += .20 * exp(-r * r * 9);
            c += lerp(kAmber, kIvory, .12) * (light * pulse * power);
            float4 image = 0;                                                     // the creature in the polished metal, softer the higher it is
            for (int k = 0; k < 8; ++k) {
                const float2 o = float2(cos(k * 2.399), sin(k * 2.399)) * sqrt((k + .5) / 8) * 7 / size.y;
                image += mirrored.SampleLevel(smooth, on + o * float2(size.y / size.x, 1), 0);
            }
            c = c * (1 - image.a / 8 * .45) + image.rgb / 8 * lerp(.30, .16, body);
            for (int f = 0; f < 8; ++f) {                                         // each foot presses on the light: dark close to it, a glow round that
                if (feet[f].w <= 0) continue;
                const float away = length(q.xz - feet[f].xy), wide = feet[f].z;
                c *= 1 - .8 * feet[f].w * bell(away, wide * 1.05);
                c += lerp(kAmber, kIvory, .25) * (feet[f].w * pulse * power * (.30 * bell(away - wide * 1.25, wide * .42) + .10 * bell(away, wide * 2.6)));
            }
        } else {
            // its edge, then the floor
            const float2 o = eye.xz, d = ray.xz;
            const float a = dot(d, d), b = dot(o, d), k = b * b - a * (dot(o, o) - kDisc * kDisc);
            const float side_at = k > 0 ? (-b - sqrt(k)) / a : -1, y = eye.y + ray.y * side_at;
            if (side_at > 0 && y <= 0 && y > -kThick) {
                const float3 n = normalize(float3(o.x + d.x * side_at, 0, o.y + d.y * side_at));
                const float shine = pow(saturate(dot(reflect(ray, n), normalize(right * -.6 + up * .4 - forward * .6))), 6);
                const float pixel_y = side_at * tall * 2 / size.y, angle = atan2(n.z, n.x);
                c = float3(.013, .012, .012) + float3(.09, .075, .06) * shine + float3(.05, .04, .03) * ring(y, -.004, .004, pixel_y);
                c += lerp(kAmber, kIvory, .2) * (ring(y, -.040, .0045, pixel_y) * part_of(angle, 36, .86, 0) * 3.0 * pulse * power);
            } else {
                const float floor_at = -(eye.y + kThick) / ray.y;
                const float3 g = eye + ray * floor_at;
                const float far = length(g.xz), pixel_g = floor_at * tall * 1.6 / size.y / max(-ray.y, .08);
                const float lost = exp(-max(far - 1, 0) * .55);
                float light = .075 * exp(-(far - kDisc) * 2.6) + .018 * exp(-(far - kDisc) * .8);
                light += (ring(far, 1.42, .003, pixel_g) * .22 + ring(far, 1.36, .018, pixel_g) * part_of(atan2(g.z, g.x), 120, .16, 0) * .12) * lost;
                c = lerp(c, back * .55, .75 * lost) + kAmber * (light * pulse * power);
                c *= 1 - .75 * exp(-max(far - kDisc, 0) * 22);                    // where the disc stands on it
            }
        }
    }

    // the plane of light that goes up through it
    float3 thrown = 0;
    float before = 1;
    if (sweeping > 0 && abs(ray.y) > 1e-4) {
        const float way = (sweep - eye.y) / ray.y;
        const float3 q = eye + ray * way;
        const float r = length(q.xz), pixel = way * tall * 1.6 / size.y / max(abs(ray.y), .05);
        if (way > 0 && r < 1.12) {
            const float net = (ring(abs(frac(q.x * 8) - .5), 0, .03, pixel * 8) + ring(abs(frac(q.z * 8) - .5), 0, .03, pixel * 8)) * .05;
            thrown += lerp(kAmber, kIvory, .3) * ((ring(r, .985, .006, pixel) * 2.2 + (.035 + net) * smoothstep(1, .97, r)) * sweeping);
        }
    }

    // the beam: brighter at its skin, in streaks that wander, gone at the top
    const float middle_at = -dot(eye.xz, ray.xz) / max(dot(ray.xz, ray.xz), 1e-4);
    const float noise = frac(52.9829189 * frac(dot(at.xy, float2(.06711056, .00583715))));
    float behind = 0, ahead = 0;
    for (int s = 0; s < 18; ++s) {
        const float way = middle_at + ((s + noise) / 18 * 2 - 1) * 1.35;
        if (way < 0 || (hit > 0 && way > hit)) continue;
        const float3 q = eye + ray * way;
        if (q.y < 0 || q.y > 2.6) continue;
        const float r = length(q.xz), edge = .99 + q.y * .055, angle = atan2(q.z, q.x);
        const float streak = .55 + .28 * sin(angle * 23 + time * .31) + .22 * sin(angle * 41 - time * .47) + .18 * sin(angle * 9 + time * .2);
        const float thick = bell(r - edge, .075) * .85 * max(streak, 0) + (r < edge ? .10 + .22 * exp(-r * r * 3.5) : 0);
        const float v = thick * exp(-q.y * 1.25) * smoothstep(2.6, 1.2, q.y);
        if (way > middle_at) behind += v; else ahead += v;
    }
    const float3 beam = lerp(kAmber, kIvory, .10) * (.026 * pulse * power);
    c += beam * behind;
    c = c * (1 - creature.a * .955) + creature.rgb + beam * ahead * lerp(1, .55, creature.a) + thrown * lerp(1, .30, creature.a);
    return float4(c, 1);
}

// ---- the glow round what is bright

float3 fetched(float2 at) { return picture.SampleLevel(smooth, at, 0).rgb; }

float4 PSHoloDown(float4 at : SV_Position) : SV_Target {
    const float2 on = at.xy * texel * 2;   // texel: of what is read
    float3 sum = 0;
    float weight = 0;
    for (int y = -1; y <= 1; y += 2) for (int x = -1; x <= 1; x += 2) {
        float3 c = min(fetched(on + float2(x, y) * texel), 24);
        float w = 1;
        if (first > 0) {
            const float v = max(c.r, max(c.g, c.b));
            c *= smoothstep(.35, 1.5, v);
            w = 1 / (1 + v);
        }
        sum += c * w;
        weight += w;
    }
    return float4(sum / weight, 1);
}

float4 PSHoloUp(float4 at : SV_Position) : SV_Target {
    const float2 on = at.xy / size;
    float3 sum = 0;
    for (int y = -1; y <= 1; ++y) for (int x = -1; x <= 1; ++x) sum += fetched(on + float2(x, y) * texel) * ((2 - abs(x)) * (2 - abs(y)));
    return float4(sum / 16 * .85, 1);
}

float4 PSHoloFinal(float4 at : SV_Position) : SV_Target {
    const float2 on = at.xy / size;
    float3 c = fetched(on) + mirrored.SampleLevel(smooth, on, 0).rgb * .16;
    c = saturate(c * (2.51 * c + .03) / (c * (2.43 * c + .59) + .14));
    c = c <= .0031308 ? c * 12.92 : 1.055 * pow(max(c, 1e-6), 1 / 2.4) - .055;
    const float2 rim = min(at.xy, size - at.xy) / (size.y * .16);
    const float noise = frac(52.9829189 * frac(dot(at.xy, float2(.06711056, .00583715))));
    c = lerp(count > 0 ? back : c, c, smoothstep(0, 1, saturate(min(rim.x, rim.y))));
    return float4(c + (noise - .5) / 255, 1);
}
