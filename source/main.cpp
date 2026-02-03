#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include <DirectXMath.h>
#include <d3d12.h>
#include <dxgi1_4.h>

#include "third_party/DirectX/d3dx12.h"

#include "shader.fxh"
#include "core.h"


#pragma comment(lib, "user32")
#pragma comment(lib, "gdi32")
#pragma comment(lib, "d3d12")
#pragma comment(lib, "dxgi")

#define assert_succeeded(exp) assert( SUCCEEDED(exp) )


struct D3D12_State {
    IDXGIFactory4*              dxgi_factory;
    ID3D12Device5*              device;
    DXGI_ADAPTER_DESC1          adapter_desc;

    ID3D12DescriptorHeap*       uav_heap;

    ID3D12CommandQueue*         cmd_queue;

    ID3D12Fence*                fence;
    UINT64                      fence_value;


    // Those are strongly coupled. Maybe I want multiple windows in near future.
    //
    HWND                        hwnd;
    IDXGISwapChain3*            swapchain;
    ID3D12Resource*             render_target;


    ID3D12CommandAllocator*     cmd_allocator;
    ID3D12GraphicsCommandList4* cmd_list;


    ID3D12Resource*             blas;
};

struct D3D12_Mesh {
    ID3D12Resource* vbo;
    ID3D12Resource* ibo;
};

struct Vec3 {
    f32 f[3];
};

const Vec3 quad_vertices[] = {
    {-1, 0, -1}, {-1, 0,  1}, {1, 0, 1},
    {-1, 0, -1}, { 1, 0, -1}, {1, 0, 1}
};
const Vec3 cube_vertices[] = {
    {-1, -1, -1}, {1, -1, -1}, {-1, 1, -1}, {1, 1, -1},
    {-1, -1,  1}, {1, -1,  1}, {-1, 1,  1}, {1, 1,  1}
};
const u16 cube_indices[] = {
    4, 6, 0, 2, 0, 6, 0, 1, 4, 5, 4, 1,
    0, 2, 1, 3, 1, 2, 1, 3, 5, 7, 5, 3,
    2, 6, 3, 7, 3, 6, 4, 5, 6, 7, 6, 5
};

ID3D12Resource* g_quad_vbo;
ID3D12Resource* g_cube_vbo;
ID3D12Resource* g_cube_ibo;
ID3D12Resource* g_quad_blas;
ID3D12Resource* g_cube_blas;
const UINT g_num_instances = 3;
ID3D12Resource* g_instances;
ID3D12Resource* g_tlas;
ID3D12Resource* g_tlas_update_scratch;
D3D12_RAYTRACING_INSTANCE_DESC* g_instance_data;
ID3D12RootSignature* g_root_signature;
ID3D12StateObject* g_pso;
ID3D12Resource* g_shader_ids;
f32 g_time = 0.f;
bool g_should_resize = false;



LRESULT WINAPI window_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam)
{
    LRESULT result = {};

    switch (msg) {
        case WM_CLOSE:
        case WM_DESTROY: {
            PostQuitMessage(0);
        } break;

        case WM_SIZE: {
            g_should_resize = true;
        } break;

        default: {
            result = DefWindowProcW(hwnd, msg, wparam, lparam);
        } break;
    }

    return result;
}

void d3d12_init(D3D12_State* d3d12, bool use_debug_layer) 
{
    IDXGIAdapter1* adapter = nullptr;
    DXGI_ADAPTER_DESC1 adapter_desc = {};

    ID3D12Debug* debug_controller = nullptr;
    DWORD create_factory_flags = 0;

    if (use_debug_layer) {
        if (SUCCEEDED( D3D12GetDebugInterface(IID_PPV_ARGS(&debug_controller)))) {
            debug_controller->EnableDebugLayer();
            create_factory_flags |= DXGI_CREATE_FACTORY_DEBUG;
        } else {
            assert( !"Failed to enable debug layer." );
        }

        ID3D12Debug5* debug_controller5 = nullptr;
        if (SUCCEEDED( debug_controller->QueryInterface(IID_PPV_ARGS(&debug_controller5)) )) {
            debug_controller5->SetEnableGPUBasedValidation(TRUE);
            debug_controller5->SetEnableAutoName(TRUE);
            debug_controller5->Release();
        }
    }


    CreateDXGIFactory2(create_factory_flags, IID_PPV_ARGS(&d3d12->dxgi_factory));
    D3D_FEATURE_LEVEL feature_levels[] = {
        D3D_FEATURE_LEVEL_12_2,
        D3D_FEATURE_LEVEL_12_1,
        D3D_FEATURE_LEVEL_12_0,
        D3D_FEATURE_LEVEL_11_1,
        D3D_FEATURE_LEVEL_11_0
    };
    UINT num_feature_levels = count_of(feature_levels);

    for (UINT i = 0; i < num_feature_levels; ++i) {
        int adapter_index = 0;
        while (d3d12->dxgi_factory->EnumAdapters1(adapter_index, &adapter) != DXGI_ERROR_NOT_FOUND) {
            adapter->GetDesc1(&adapter_desc);

            if (SUCCEEDED(D3D12CreateDevice(adapter, feature_levels[i], IID_PPV_ARGS(&d3d12->device)))) {
                goto lb_found_device;
            }

            adapter->Release();
            ++adapter_index;
        }
    }

lb_found_device:
    assert( d3d12->device );
    d3d12->adapter_desc = adapter_desc;


    if (debug_controller) {
        ID3D12InfoQueue* info_queue = nullptr;
        d3d12->device->QueryInterface(IID_PPV_ARGS(&info_queue));
        assert(info_queue);
        
        info_queue->SetBreakOnSeverity(D3D12_MESSAGE_SEVERITY_CORRUPTION, TRUE);
        info_queue->SetBreakOnSeverity(D3D12_MESSAGE_SEVERITY_ERROR, TRUE);

        D3D12_MESSAGE_ID hide[] = {
            D3D12_MESSAGE_ID_MAP_INVALID_NULLRANGE,
            D3D12_MESSAGE_ID_UNMAP_INVALID_NULLRANGE,
            D3D12_MESSAGE_ID_EXECUTECOMMANDLISTS_WRONGSWAPCHAINBUFFERREFERENCE,
            D3D12_MESSAGE_ID_RESOURCE_BARRIER_MISMATCHING_COMMAND_LIST_TYPE
        };

        D3D12_INFO_QUEUE_FILTER filter = {};
        filter.DenyList.NumIDs  = (UINT)count_of(hide);
        filter.DenyList.pIDList = hide;

        info_queue->AddStorageFilterEntries(&filter);
        info_queue->Release();
    }

    {
        D3D12_COMMAND_QUEUE_DESC desc = {};
        desc.Type  = D3D12_COMMAND_LIST_TYPE_DIRECT;
        desc.Flags = D3D12_COMMAND_QUEUE_FLAG_NONE;
        d3d12->device->CreateCommandQueue(&desc, IID_PPV_ARGS(&d3d12->cmd_queue));
    }


    d3d12->fence_value = 1;
    d3d12->device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&d3d12->fence));


    // @Temporary: You want to make a pool.
    d3d12->device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&d3d12->cmd_allocator));
    d3d12->device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, d3d12->cmd_allocator, nullptr, IID_PPV_ARGS(&d3d12->cmd_list));
    d3d12->cmd_list->Close();

    D3D12_COMMAND_QUEUE_DESC cmd_queue_desc = {};
    d3d12->device->CreateCommandQueue(&cmd_queue_desc, IID_PPV_ARGS(&d3d12->cmd_queue));
}

void d3d12_flush(D3D12_State* d3d12)
{
    d3d12->cmd_queue->Signal(d3d12->fence, d3d12->fence_value);
    d3d12->fence->SetEventOnCompletion(d3d12->fence_value, nullptr);
    d3d12->fence_value++;
}

void d3d12_resize_surface(D3D12_State* d3d12, IDXGISwapChain3* swapchain, HWND hwnd)
{
    if (!swapchain) {
        return;
    }

    RECT r;
    GetClientRect(hwnd, &r);
    UINT width  = r.right  - r.left;
    UINT height = r.bottom - r.top;

    d3d12_flush(d3d12);

    // @Robustness
    swapchain->ResizeBuffers(0, width, height, DXGI_FORMAT_UNKNOWN, DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING);

    if (d3d12->render_target) {
        d3d12->render_target->Release();
    }

    D3D12_RESOURCE_DESC rt_desc = {};
    {
        rt_desc.Dimension          = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        rt_desc.Width              = width;
        rt_desc.Height             = height;
        rt_desc.DepthOrArraySize   = 1;
        rt_desc.MipLevels          = 1;
        rt_desc.Format             = DXGI_FORMAT_R8G8B8A8_UNORM; // @Robustness
        rt_desc.SampleDesc.Quality = 0;
        rt_desc.SampleDesc.Count   = 1;
        rt_desc.Flags              = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    }

    auto default_heap_prop = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_DEFAULT);
    assert_succeeded( d3d12->device->CreateCommittedResource(&default_heap_prop, D3D12_HEAP_FLAG_NONE, &rt_desc, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr, IID_PPV_ARGS(&d3d12->render_target)) );


    D3D12_UNORDERED_ACCESS_VIEW_DESC uav_desc = {};
    {
        uav_desc.Format        = DXGI_FORMAT_R8G8B8A8_UNORM; // @Robustness
        uav_desc.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
    }
    d3d12->device->CreateUnorderedAccessView(d3d12->render_target, nullptr, &uav_desc, d3d12->uav_heap->GetCPUDescriptorHandleForHeapStart());
}

void d3d12_create_surface_for_hwnd(D3D12_State* d3d12, HWND hwnd, UINT buffer_count)
{
    DXGI_SWAP_CHAIN_DESC1 desc = {};
    {
        desc.Format             = DXGI_FORMAT_R8G8B8A8_UNORM;
        desc.Stereo             = 0;
        desc.SampleDesc.Count   = 1;
        desc.SampleDesc.Quality = 0;
        desc.BufferUsage        = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        desc.BufferCount        = buffer_count;
        desc.Scaling            = DXGI_SCALING_NONE;
        desc.SwapEffect         = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        desc.AlphaMode          = DXGI_ALPHA_MODE_IGNORE;
        desc.Flags              = DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING;
    }
    
    DXGI_SWAP_CHAIN_FULLSCREEN_DESC fullscreen_desc = {};
    fullscreen_desc.Windowed = TRUE;

    IDXGISwapChain1* swapchain1 = nullptr;
    assert_succeeded(d3d12->dxgi_factory->CreateSwapChainForHwnd(d3d12->cmd_queue, hwnd, &desc, &fullscreen_desc, nullptr, &swapchain1));

    swapchain1->QueryInterface(IID_PPV_ARGS(&d3d12->swapchain));
    swapchain1->Release();

    D3D12_DESCRIPTOR_HEAP_DESC uav_heap_desc = {};
    {
        uav_heap_desc.Type           = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
        uav_heap_desc.NumDescriptors = 1;
        uav_heap_desc.Flags          = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    }
    d3d12->device->CreateDescriptorHeap(&uav_heap_desc, IID_PPV_ARGS(&d3d12->uav_heap));

    d3d12_resize_surface(d3d12, d3d12->swapchain, hwnd);
}

ID3D12Resource* d3d12_create_upload_heap(ID3D12Device5* device, void* data, u32 size)
{
    ID3D12Resource* buffer;
    auto upload_heap_prop = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_UPLOAD);
    auto buffer_desc = CD3DX12_RESOURCE_DESC::Buffer(size);
    device->CreateCommittedResource(&upload_heap_prop, D3D12_HEAP_FLAG_NONE, &buffer_desc, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&buffer));

    void* ptr;
    buffer->Map(0, nullptr, &ptr);
    memcpy(ptr, data, size);
    buffer->Unmap(0, nullptr);

    return buffer;
}

void d3d12_debug_init_mesh(D3D12_State *d3d12)
{
    // @Temporary: Alloc on the GPU-side please.
    g_quad_vbo = d3d12_create_upload_heap(d3d12->device, (void*)quad_vertices, count_of(quad_vertices)*sizeof(quad_vertices[0]));
    g_cube_vbo = d3d12_create_upload_heap(d3d12->device, (void*)cube_vertices, count_of(cube_vertices)*sizeof(cube_vertices[0]));
    g_cube_ibo = d3d12_create_upload_heap(d3d12->device, (void*)cube_indices, count_of(cube_indices)*sizeof(cube_indices[0]));
}

D3D12_Mesh d3d12_create_mesh(D3D12_State* d3d12,
                             void* vertices, UINT vertex_size, UINT num_vertices,
                             void* indices, UINT index_size, UINT num_indices)
{
    // @Temporary: Alloc on the GPU-side please.
    auto create_buffer = [](ID3D12Device5* device, void* data, u32 size) {
        ID3D12Resource* buffer;
        auto upload_heap_prop = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_UPLOAD);
        auto buffer_desc = CD3DX12_RESOURCE_DESC::Buffer(size);
        device->CreateCommittedResource(&upload_heap_prop, D3D12_HEAP_FLAG_NONE, &buffer_desc, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&buffer));

        void* ptr;
        buffer->Map(0, nullptr, &ptr);
        memcpy(data, ptr, size);
        buffer->Unmap(0, nullptr);

        return buffer;
    };

    D3D12_Mesh result = {};
    result.vbo = create_buffer(d3d12->device, vertices, vertex_size*num_vertices);
    result.ibo = create_buffer(d3d12->device, indices, index_size*num_indices);

    return result;
}

ID3D12Resource* d3d12_create_acceleration_structure(D3D12_State* d3d12,
                                                    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS* inputs,
                                                    UINT64* out_update_scratch_size = nullptr)
{
    D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO prebuild_info;
    d3d12->device->GetRaytracingAccelerationStructurePrebuildInfo(inputs, &prebuild_info);

    if (out_update_scratch_size) {
        *out_update_scratch_size = prebuild_info.UpdateScratchDataSizeInBytes;
    }

    auto create_buffer = [](ID3D12Device5* device, UINT size, auto initial_state) {
        ID3D12Resource* buffer;
        auto desc = CD3DX12_RESOURCE_DESC::Buffer(size, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
        D3D12_HEAP_PROPERTIES default_heap_prop = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_DEFAULT);
        device->CreateCommittedResource(&default_heap_prop, D3D12_HEAP_FLAG_NONE, &desc, initial_state, nullptr, IID_PPV_ARGS(&buffer));
        return buffer;
    };

    ID3D12Resource* scratch = create_buffer(d3d12->device, prebuild_info.ScratchDataSizeInBytes,   D3D12_RESOURCE_STATE_COMMON);
    ID3D12Resource* as      = create_buffer(d3d12->device, prebuild_info.ResultDataMaxSizeInBytes, D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE);

    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC build_desc = {};
    {
        build_desc.DestAccelerationStructureData    = as->GetGPUVirtualAddress();
        build_desc.Inputs                           = *inputs;
        build_desc.ScratchAccelerationStructureData = scratch->GetGPUVirtualAddress();
    }

    d3d12->cmd_allocator->Reset();
    d3d12->cmd_list->Reset(d3d12->cmd_allocator, nullptr);
    d3d12->cmd_list->BuildRaytracingAccelerationStructure(&build_desc, 0, nullptr);
    d3d12->cmd_list->Close();
    d3d12->cmd_queue->ExecuteCommandLists(1, reinterpret_cast<ID3D12CommandList**>(&d3d12->cmd_list));

    // Sync
    d3d12_flush(d3d12);

    scratch->Release();
    return as;
}

ID3D12Resource* d3d12_create_blas(D3D12_State* d3d12,
                                  ID3D12Resource* vbo, u32 num_vertices,
                                  ID3D12Resource* ibo = nullptr, u32 num_indices = 0)
{
    D3D12_RAYTRACING_GEOMETRY_DESC geo_desc = {};
    {
        geo_desc.Type  = D3D12_RAYTRACING_GEOMETRY_TYPE_TRIANGLES;
        geo_desc.Flags = D3D12_RAYTRACING_GEOMETRY_FLAG_OPAQUE;
        geo_desc.Triangles.Transform3x4 = 0;
        geo_desc.Triangles.IndexFormat  = ibo ? DXGI_FORMAT_R16_UINT : DXGI_FORMAT_UNKNOWN;
        geo_desc.Triangles.VertexFormat = DXGI_FORMAT_R32G32B32_FLOAT;
        geo_desc.Triangles.IndexCount   = ibo ? num_indices : 0;
        geo_desc.Triangles.VertexCount  = num_vertices;
        geo_desc.Triangles.IndexBuffer  = ibo ? ibo->GetGPUVirtualAddress() : 0;
        geo_desc.Triangles.VertexBuffer.StartAddress  = vbo->GetGPUVirtualAddress();
        geo_desc.Triangles.VertexBuffer.StrideInBytes = sizeof(f32)*3;
    }

    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS inputs = {};
    {
        inputs.Type           = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL;
        inputs.Flags          = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE;
        inputs.NumDescs       = 1;
        inputs.DescsLayout    = D3D12_ELEMENTS_LAYOUT_ARRAY;
        inputs.pGeometryDescs = &geo_desc;
    }

    ID3D12Resource* result = d3d12_create_acceleration_structure(d3d12, &inputs);
    return result;
}

ID3D12Resource* create_tlas(D3D12_State* d3d12,
                            ID3D12Resource* instances, UINT num_instances,
                            UINT64* out_update_scratch_size)
{
    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS inputs = {};
    {
        inputs.Type          = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL;
        inputs.Flags         = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_ALLOW_UPDATE; D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAGS Flags;
        inputs.NumDescs      = num_instances;
        inputs.DescsLayout   = D3D12_ELEMENTS_LAYOUT_ARRAY;
        inputs.InstanceDescs = instances->GetGPUVirtualAddress();
    }

    auto result = d3d12_create_acceleration_structure(d3d12, &inputs, out_update_scratch_size);
    return result;
}

void d3d12_init_top_level(D3D12_State* d3d12)
{
    UINT64 update_scratch_size;
    g_tlas = create_tlas(d3d12, g_instances, g_num_instances, &update_scratch_size);

    UINT64 size = max(update_scratch_size, 8ULL);
    auto desc = CD3DX12_RESOURCE_DESC::Buffer(size, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    auto default_heap_prop = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_DEFAULT);
    d3d12->device->CreateCommittedResource(&default_heap_prop, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&g_tlas_update_scratch));
}

void d3d12_init_root_signature(D3D12_State* d3d12)
{
    // @Robustness
    D3D12_DESCRIPTOR_RANGE uav_range = {};
    {
        uav_range.RangeType                         = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
        uav_range.NumDescriptors                    = 1;
        uav_range.BaseShaderRegister                = 0;
        uav_range.RegisterSpace                     = 0;
        uav_range.OffsetInDescriptorsFromTableStart = 0;
    }

    constexpr UINT num_params = 2;
    D3D12_ROOT_PARAMETER params[num_params] = {};
    params[0].ParameterType                       = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[0].DescriptorTable.NumDescriptorRanges = 1;
    params[0].DescriptorTable.pDescriptorRanges   = &uav_range;
    params[1].ParameterType                       = D3D12_ROOT_PARAMETER_TYPE_SRV;
    params[1].Descriptor.ShaderRegister           = 0;
    params[1].Descriptor.RegisterSpace            = 0;

    D3D12_ROOT_SIGNATURE_DESC desc = {};
    desc.NumParameters = num_params;
    desc.pParameters   = params;

    ID3DBlob* blob;
    assert_succeeded( D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1_0, &blob, nullptr) );
    assert_succeeded( d3d12->device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&g_root_signature)) );
    blob->Release();
}

void d3d12_init_pipeline(D3D12_State* d3d12)
{
    D3D12_DXIL_LIBRARY_DESC lib = {};
    lib.DXILLibrary.pShaderBytecode = g_compiled_shader;
    lib.DXILLibrary.BytecodeLength  = sizeof(g_compiled_shader);

    D3D12_HIT_GROUP_DESC hit_group = {};
    hit_group.HitGroupExport         = L"hit_group";
    hit_group.Type                   = D3D12_HIT_GROUP_TYPE_TRIANGLES;
    hit_group.ClosestHitShaderImport = L"closest_hit";

    // @Temporary
    D3D12_RAYTRACING_SHADER_CONFIG shader_config = {};
    shader_config.MaxPayloadSizeInBytes  = 20;
    shader_config.MaxAttributeSizeInBytes = 8;

    D3D12_GLOBAL_ROOT_SIGNATURE global_root_signature[] = {g_root_signature};

    D3D12_RAYTRACING_PIPELINE_CONFIG pipeline_config = {};
    pipeline_config.MaxTraceRecursionDepth = 3;

    constexpr UINT num_subobjects = 5;
    D3D12_STATE_SUBOBJECT subobjects[num_subobjects] = {};
    subobjects[0].Type  = D3D12_STATE_SUBOBJECT_TYPE_DXIL_LIBRARY; 
    subobjects[0].pDesc = &lib;
    subobjects[1].Type  = D3D12_STATE_SUBOBJECT_TYPE_HIT_GROUP; 
    subobjects[1].pDesc = &hit_group;
    subobjects[2].Type  = D3D12_STATE_SUBOBJECT_TYPE_RAYTRACING_SHADER_CONFIG; 
    subobjects[2].pDesc = &shader_config;
    subobjects[3].Type  = D3D12_STATE_SUBOBJECT_TYPE_GLOBAL_ROOT_SIGNATURE; 
    subobjects[3].pDesc = global_root_signature;
    subobjects[4].Type  = D3D12_STATE_SUBOBJECT_TYPE_RAYTRACING_PIPELINE_CONFIG; 
    subobjects[4].pDesc = &pipeline_config;

    D3D12_STATE_OBJECT_DESC desc = {};
    desc.Type = D3D12_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE;
    desc.NumSubobjects = num_subobjects;
    desc.pSubobjects   = subobjects;

    d3d12->device->CreateStateObject(&desc, IID_PPV_ARGS(&g_pso));
}

void d3d12_init_shader_tables(D3D12_State* d3d12)
{
    // @Temporary
    const int num_shader_ids = 3;

    auto id_desc = CD3DX12_RESOURCE_DESC::Buffer(num_shader_ids*D3D12_RAYTRACING_SHADER_TABLE_BYTE_ALIGNMENT);
    auto upload_heap_prop = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_UPLOAD);
    d3d12->device->CreateCommittedResource(&upload_heap_prop, D3D12_HEAP_FLAG_NONE, &id_desc, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&g_shader_ids));

    ID3D12StateObjectProperties* props;
    g_pso->QueryInterface(&props);

    void* ptr;

    auto write_id = [&](LPCWSTR name) {
        void* id = props->GetShaderIdentifier(name);
        memcpy(ptr, id, D3D12_SHADER_IDENTIFIER_SIZE_IN_BYTES);
        ptr = (u8*)ptr + D3D12_RAYTRACING_SHADER_TABLE_BYTE_ALIGNMENT;
    };

    g_shader_ids->Map(0, nullptr, &ptr);
    write_id(L"ray_generation");
    write_id(L"miss");
    write_id(L"hit_group");
    g_shader_ids->Unmap(0, nullptr);

    props->Release();
}

void update_transforms()
{
    // @Temporary: Init transform.
    using namespace DirectX;

    XMMATRIX cube_transform = XMMatrixRotationRollPitchYaw(g_time/2.f, g_time/3.f, g_time/5.f);
    cube_transform *= XMMatrixTranslation(-1.5f, 2.f, 2.f);
    XMStoreFloat3x4((XMFLOAT3X4*)&g_instance_data[0].Transform, cube_transform);

    XMMATRIX mirror_transform = XMMatrixRotationX(-1.8f);
    mirror_transform *= XMMatrixRotationY(XMScalarSinEst(g_time) / 8.f + 1.f);
    mirror_transform *= XMMatrixTranslation(2.f, 2.f, 2.f);
    XMStoreFloat3x4((XMFLOAT3X4*)&g_instance_data[1].Transform, mirror_transform);

    XMMATRIX floor_transform = XMMatrixScaling(5.f, 5.f, 5.f);
    floor_transform *= XMMatrixTranslation(0.f, 0.f, 2.f);
    XMStoreFloat3x4((XMFLOAT3X4*)&g_instance_data[2].Transform, floor_transform);
}

ID3D12Resource* init_scene(D3D12_State* d3d12, u32 num_instances)
{
    ID3D12Resource* instances = nullptr;

    auto size = sizeof(D3D12_RAYTRACING_INSTANCE_DESC)*num_instances;
    auto buffer_desc = CD3DX12_RESOURCE_DESC::Buffer(size);
    auto upload_heap_prop = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_UPLOAD);
    d3d12->device->CreateCommittedResource(&upload_heap_prop, D3D12_HEAP_FLAG_NONE, &buffer_desc, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&instances));

    D3D12_RANGE read_range = {0,0};
    instances->Map(0, &read_range, (void**)&g_instance_data);

    for (u32 i = 0; i < num_instances; ++i) {
        g_instance_data[i].InstanceID   = i;
        g_instance_data[i].InstanceMask = 1;
        g_instance_data[i].AccelerationStructure = (i ? g_quad_blas : g_cube_blas)->GetGPUVirtualAddress(); // @Temporary
    }

    update_transforms();

    return instances;
}

void d3d12_update_tlas(D3D12_State* d3d12, ID3D12Resource* tlas)
{
    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC desc = {};
    {
        desc.DestAccelerationStructureData    = tlas->GetGPUVirtualAddress();
        desc.Inputs.Type                      = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL;
        desc.Inputs.Flags                     = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PERFORM_UPDATE;
        desc.Inputs.NumDescs                  = g_num_instances;
        desc.Inputs.DescsLayout               = D3D12_ELEMENTS_LAYOUT_ARRAY;
        desc.Inputs.InstanceDescs             = g_instances->GetGPUVirtualAddress();
        desc.SourceAccelerationStructureData  = tlas->GetGPUVirtualAddress();
        desc.ScratchAccelerationStructureData = g_tlas_update_scratch->GetGPUVirtualAddress();
    }

    D3D12_RESOURCE_BARRIER barrier = {};
    {
        barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
        barrier.UAV.pResource = tlas;
    }

    d3d12->cmd_list->BuildRaytracingAccelerationStructure(&desc, 0, nullptr);
    d3d12->cmd_list->ResourceBarrier(1, &barrier);
}

void d3d12_render(D3D12_State* d)
{
    d->cmd_allocator->Reset();
    d->cmd_list->Reset(d->cmd_allocator, nullptr);

    update_transforms();
    d3d12_update_tlas(d, g_tlas);

    d->cmd_list->SetPipelineState1(g_pso);
    d->cmd_list->SetComputeRootSignature(g_root_signature);
    d->cmd_list->SetDescriptorHeaps(1, &d->uav_heap);
    d->cmd_list->SetComputeRootDescriptorTable(0, d->uav_heap->GetGPUDescriptorHandleForHeapStart());
    d->cmd_list->SetComputeRootShaderResourceView(1, g_tlas->GetGPUVirtualAddress());

    auto rt_desc = d->render_target->GetDesc();

    D3D12_DISPATCH_RAYS_DESC dispatch_desc = {};
    {
        auto base = g_shader_ids->GetGPUVirtualAddress();
        dispatch_desc.RayGenerationShaderRecord.StartAddress = base + D3D12_RAYTRACING_SHADER_TABLE_BYTE_ALIGNMENT*0;
        dispatch_desc.RayGenerationShaderRecord.SizeInBytes  = D3D12_SHADER_IDENTIFIER_SIZE_IN_BYTES;
        dispatch_desc.MissShaderTable.StartAddress           = base + D3D12_RAYTRACING_SHADER_TABLE_BYTE_ALIGNMENT*1;
        dispatch_desc.MissShaderTable.SizeInBytes            = D3D12_SHADER_IDENTIFIER_SIZE_IN_BYTES;
        dispatch_desc.HitGroupTable.StartAddress             = base + D3D12_RAYTRACING_SHADER_TABLE_BYTE_ALIGNMENT*2;
        dispatch_desc.HitGroupTable.SizeInBytes              = D3D12_SHADER_IDENTIFIER_SIZE_IN_BYTES;
        dispatch_desc.Width  = rt_desc.Width;
        dispatch_desc.Height = rt_desc.Height;
        dispatch_desc.Depth  = 1;
    }

    d->cmd_list->DispatchRays(&dispatch_desc);


    ID3D12Resource* backbuffer = nullptr;
    d->swapchain->GetBuffer(d->swapchain->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&backbuffer));

    auto transition_barrier = [&](ID3D12Resource* res, auto before, auto after) {
        D3D12_RESOURCE_BARRIER barrier = {};
        {
            barrier.Type  = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            barrier.Flags = D3D12_RESOURCE_BARRIER_FLAG_NONE;
            barrier.Transition.pResource   = res;
            barrier.Transition.StateBefore = before;
            barrier.Transition.StateAfter  = after;
        }
        d->cmd_list->ResourceBarrier(1, &barrier);
    };

    transition_barrier(d->render_target, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
    transition_barrier(backbuffer, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_DEST);

    d->cmd_list->CopyResource(backbuffer, d->render_target);

    transition_barrier(backbuffer, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PRESENT);
    transition_barrier(d->render_target, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

    backbuffer->Release();


    d->cmd_list->Close();
    d->cmd_queue->ExecuteCommandLists(1, (ID3D12CommandList**)&d->cmd_list);


    d3d12_flush(d);
    d->swapchain->Present(1, 0);
}

u64 read_os_timer()
{
    LARGE_INTEGER li;
    QueryPerformanceCounter(&li);
    u64 result = li.QuadPart;
    return result;
}

u64 get_os_timer_frequency()
{
    LARGE_INTEGER li;
    QueryPerformanceFrequency(&li);
    u64 result = li.QuadPart;
    return result;
}

int main(void)
{
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    HINSTANCE hinstance = GetModuleHandle(0);
    WNDCLASSEXW wcex = {};
    {
        wcex.cbSize        = sizeof(wcex);
        wcex.style         = CS_HREDRAW | CS_VREDRAW | CS_OWNDC;
        wcex.lpfnWndProc   = window_proc;
        wcex.cbClsExtra    = 0;
        wcex.cbWndExtra    = 0;
        wcex.hInstance     = hinstance;
        wcex.hIcon         = LoadIcon(NULL, IDI_APPLICATION);
        wcex.hCursor       = LoadCursor(NULL, IDC_ARROW);
        wcex.hbrBackground = (HBRUSH)GetStockObject(BLACK_BRUSH);
        wcex.lpszMenuName  = NULL;
        wcex.lpszClassName = L"Win32_Window_Class";
    }

    if (!RegisterClassExW(&wcex)) {
        assert( !"Couldn't register window class." );
    }

    HWND hwnd = CreateWindowExW(WS_EX_APPWINDOW, wcex.lpszClassName, L"DXR",
                                WS_THICKFRAME | WS_SYSMENU | WS_MAXIMIZEBOX | WS_MINIMIZEBOX | WS_VISIBLE,
                                CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT,
                                0, 0, hinstance, 0);
    if (!hwnd) {
        assert( !"Couldn't create window." );
    }

    bool should_app_close = false;

    D3D12_State* d3d12_state = new D3D12_State;
    memset(d3d12_state, 0, sizeof(D3D12_State));
#if _BUILD_DEBUG
    bool use_debug_layer = true;
#else
    bool use_debug_layer = false;
#endif



    d3d12_init(d3d12_state, use_debug_layer);
    d3d12_create_surface_for_hwnd(d3d12_state, hwnd, 2);

    d3d12_debug_init_mesh(d3d12_state);

    g_quad_blas = d3d12_create_blas(d3d12_state, g_quad_vbo, count_of(quad_vertices));
    g_cube_blas = d3d12_create_blas(d3d12_state, g_cube_vbo, count_of(cube_vertices), g_cube_ibo, count_of(cube_indices));

    // @Temporary
    g_instances = init_scene(d3d12_state, g_num_instances);

    d3d12_init_top_level(d3d12_state);

    d3d12_init_root_signature(d3d12_state);
    d3d12_init_pipeline(d3d12_state);
    d3d12_init_shader_tables(d3d12_state);





    u64 last_os_timer = read_os_timer();
    f32 inverse_os_timer_frequency = 1.f / (f32)get_os_timer_frequency();

    while (!should_app_close) {
        for (MSG msg; PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE); ) {
            if (msg.message == WM_QUIT) {
                should_app_close = true;
            }
            TranslateMessage(&msg);
            DispatchMessage(&msg);
        }

        u64 new_os_timer = read_os_timer();
        f32 elapsed = static_cast<f32>(new_os_timer - last_os_timer)*inverse_os_timer_frequency;
        last_os_timer = new_os_timer;
        g_time += elapsed;

        if (g_should_resize) {
            d3d12_resize_surface(d3d12_state, d3d12_state->swapchain, hwnd);
            g_should_resize = false;
        }
        d3d12_render(d3d12_state);
    }

    return 0;
}
