// Copyright Seong Woo Lee. All Rights Reserved.


struct Payload
{
    float3 color;
    bool allow_reflection;
    bool missed;
};

RaytracingAccelerationStructure scene : register(t0);

RWTexture2D<float4> uav : register(u0);

static const float3 camera     = float3(0, 1.5, -7);
static const float3 light      = float3(0, 200, 0);
static const float3 sky_top    = float3(0.24, 0.44, 0.72);
static const float3 sky_bottom = float3(0.75, 0.86, 0.93);

[shader("raygeneration")]
void ray_generation()
{
    uint2 index = DispatchRaysIndex().xy;
    float2 size = DispatchRaysDimensions().xy;

    float2 uv = index / size;
    float3 target = float3((uv.x*2 - 1)*1.8*(size.x/size.y), 
                           (1 - uv.y)*4 - 2 + camera.y, 
                           0);

    RayDesc ray;
    ray.Origin = camera;
    ray.Direction = target - camera;
    ray.TMin = 0.001;
    ray.TMax = 1000;

    Payload payload;
    payload.allow_reflection = true;
    payload.missed = false;

    TraceRay(scene, RAY_FLAG_NONE, 0xff, 0, 0, 0, ray, payload);

    uav[index] = float4(payload.color, 1);
}

[shader("miss")]
void miss(inout Payload payload)
{
    float slope = normalize(WorldRayDirection()).y;
    float t = saturate(slope*5 + 0.5);
    payload.color = lerp(sky_bottom, sky_top, t);
    payload.missed = true;
}

void hit_cube(inout Payload payload, float2 uv)
{
    uint tri = PrimitiveIndex();

    // fragile normal trick for the cube.
    tri /= 2;
    float3 normal = (tri.xxx % 3 == uint3(0, 1, 2)) * (tri < 3 ? -1 : 1);
    float3 world_normal = normalize(mul(normal, (float3x3)ObjectToWorld4x3()));
    float3 color = abs(normal) / 3 + 0.5;
    if (uv.x < 0.03 || uv.y < 0.03) {
        color = 0.25.rrr;
    }
    color *= saturate(dot(world_normal, normalize(light))) + 0.33;
    payload.color = color;
}

void hit_mirror(inout Payload payload, float2 uv)
{
    if (!payload.allow_reflection) return;

    float3 position = WorldRayOrigin() + WorldRayDirection()*RayTCurrent();
    float3 normal = normalize(mul(float3(0, 1, 0), (float3x3)ObjectToWorld4x3()));
    float3 reflected = reflect(normalize(WorldRayDirection()), normal);

    RayDesc ray;
    ray.Origin    = position;
    ray.Direction = reflected;
    ray.TMin      = 0.001;
    ray.TMax      = 1000;

    payload.allow_reflection = false;
    TraceRay(scene, RAY_FLAG_NONE, 0xff, 0, 0, 0, ray, payload);
}

void hit_floor(inout Payload payload, float2 uv)
{
    float3 position = WorldRayOrigin() + WorldRayDirection()*RayTCurrent();

    bool2 pattern = frac(position.xz) > 0.5;
    payload.color = (pattern.x ^ pattern.y ? 1.0 : 0.2).rrr;

    RayDesc ray;
    ray.Origin    = position;
    ray.Direction = light - position;
    ray.TMin      = 0.001;
    ray.TMax      = 1;

    Payload shadow;
    shadow.allow_reflection = false;
    shadow.missed = false;
    TraceRay(scene, RAY_FLAG_NONE, 0xff, 0, 0, 0, ray, shadow);

    if (!shadow.missed) {
        payload.color /= 2;
    }
}


[shader("closesthit")]
void closest_hit(inout Payload payload, BuiltInTriangleIntersectionAttributes attribs)
{
    float2 uv = attribs.barycentrics;

    switch (InstanceID()) {
        case 0:
        hit_cube(payload, uv);
        break;

        case 1:
        hit_mirror(payload, uv);
        break;

        case 2:
        hit_floor(payload, uv);
        break;

        default:
        payload.color = float3(1, 0, 1);
        break;
    }
}
