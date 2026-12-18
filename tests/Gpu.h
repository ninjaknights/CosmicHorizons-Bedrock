#pragma once
// A small Direct3D 12 renderer for tests and tools: runs the game's compiled shaders, and ours in
// their place, without the game.
#include "rendering/meshes/SpaceMeshes.h"
#include "rendering/shaders/ShaderPatch.h"
#include "rendering/textures/CloudTexture.h"
#include "rendering/textures/HoleTexture.h"
#include "rendering/textures/RingTexture.h"
#include "rendering/textures/SurfaceDetail.h"
#include "universe/Universe.h"

#include <algorithm>
#include <chrono>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <filesystem>
#include <fstream>
#include <glm/geometric.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <map>
#include <memory>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>
#include <wrl/client.h>

using Microsoft::WRL::ComPtr;

namespace gpu {
using namespace cosmos;
using Bytes = std::vector<std::uint8_t>;
void must(HRESULT result, char const* what) {
    if (FAILED(result)) throw std::runtime_error(std::string(what) + " failed: " + std::to_string(static_cast<unsigned long>(result)));
}
Bytes readFile(std::filesystem::path const& path) {
    std::ifstream in(path, std::ios::binary);
    return Bytes(std::istreambuf_iterator<char>(in), {});
}
template <class T>
T at(Bytes const& data, std::size_t p) {
    T value;
    std::memcpy(&value, &data.at(p + sizeof(T) - 1) - (sizeof(T) - 1), sizeof(T));
    return value;
}

struct Shader {
    bool vertex;
    std::string platform;
    std::map<std::string, int> uniforms; // Name to byte offset.
    Bytes code;
};
// Every shader of a material in file order; each variant has four platforms of both stages.
std::vector<Shader> shadersOf(Bytes const& file) {
    std::vector<Shader> out;
    std::string platform;
    for (std::size_t p = 4; p + 12 < file.size(); ++p) {
        if (std::memcmp(&file[p], "Direct3D_SM", 11) == 0) platform.assign(file.begin() + std::ptrdiff_t(p) + 9, file.begin() + std::ptrdiff_t(p) + 13);
        const bool vertex = std::memcmp(&file[p], "VSH\x05", 4) == 0;
        if (!vertex && std::memcmp(&file[p], "FSH\x05", 4) != 0) continue;
        Shader s{vertex, platform, {}, {}};
        std::size_t q = p + 10;
        for (int i = 0, n = at<std::uint16_t>(file, p + 8); i < n; ++i) {
            const std::size_t length = file[q];
            const std::string name(file.begin() + std::ptrdiff_t(q) + 1, file.begin() + std::ptrdiff_t(q + 1 + length));
            s.uniforms[name] = at<std::uint16_t>(file, q + 1 + length + 2);
            q += 1 + length + 6;
        }
        const auto size = at<std::uint32_t>(file, q);
        s.code.assign(file.begin() + std::ptrdiff_t(q) + 4, file.begin() + std::ptrdiff_t(q + 4 + size));
        out.push_back(std::move(s));
        p += at<std::uint32_t>(file, p - 4) - 1;
    }
    return out;
}

struct Vertex {
    float position[3];
    std::uint8_t color[4];
    float normal[4];
    float uv[2];
};

class Gpu {
    static constexpr UINT maxTextures = 64;
    std::vector<ComPtr<ID3D12Resource>> held; // Scene textures after the first.
    static constexpr DXGI_FORMAT format = DXGI_FORMAT_R8G8B8A8_UNORM;
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12GraphicsCommandList> list;
    ComPtr<ID3D12RootSignature> root;
    ComPtr<ID3D12DescriptorHeap> views, targets, depths;
    ComPtr<ID3D12Fence> fence;
    ComPtr<ID3D12QueryHeap> queries;
    std::uint64_t fenceValue = 0;

    ComPtr<ID3D12Resource> buffer(std::size_t size, D3D12_HEAP_TYPE heap, void const* data = nullptr) {
        D3D12_HEAP_PROPERTIES properties{heap};
        D3D12_RESOURCE_DESC desc{D3D12_RESOURCE_DIMENSION_BUFFER, 0, size, 1, 1, 1, DXGI_FORMAT_UNKNOWN, {1, 0}, D3D12_TEXTURE_LAYOUT_ROW_MAJOR, D3D12_RESOURCE_FLAG_NONE};
        ComPtr<ID3D12Resource> out;
        must(device->CreateCommittedResource(&properties, D3D12_HEAP_FLAG_NONE, &desc, heap == D3D12_HEAP_TYPE_UPLOAD ? D3D12_RESOURCE_STATE_GENERIC_READ : D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&out)), "buffer");
        if (data) {
            void* p;
            must(out->Map(0, nullptr, &p), "map");
            std::memcpy(p, data, size);
            out->Unmap(0, nullptr);
        }
        return out;
    }
    ComPtr<ID3D12Resource> image(int width, int height, D3D12_RESOURCE_FLAGS flags, D3D12_RESOURCE_STATES state) {
        D3D12_HEAP_PROPERTIES properties{D3D12_HEAP_TYPE_DEFAULT};
        D3D12_RESOURCE_DESC desc{D3D12_RESOURCE_DIMENSION_TEXTURE2D, 0, UINT64(width), UINT(height), 1, 1, format, {1, 0}, D3D12_TEXTURE_LAYOUT_UNKNOWN, flags};
        ComPtr<ID3D12Resource> out;
        must(device->CreateCommittedResource(&properties, D3D12_HEAP_FLAG_NONE, &desc, state, nullptr, IID_PPV_ARGS(&out)), "texture");
        return out;
    }
    void barrier(ID3D12Resource* resource, D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to) {
        D3D12_RESOURCE_BARRIER b{D3D12_RESOURCE_BARRIER_TYPE_TRANSITION};
        b.Transition = {resource, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, from, to};
        list->ResourceBarrier(1, &b);
    }
    void run() {
        must(list->Close(), "command list");
        ID3D12CommandList* lists[] = {list.Get()};
        queue->ExecuteCommandLists(1, lists);
        must(queue->Signal(fence.Get(), ++fenceValue), "signal");
        while (fence->GetCompletedValue() < fenceValue) {
            must(device->GetDeviceRemovedReason(), "device");
            Sleep(0);
        }
        must(allocator->Reset(), "reset");
        must(list->Reset(allocator.Get(), nullptr), "reset");
    }

public:
    ComPtr<ID3D12Device> device;
    double milliseconds = 0; // How long the last draw took on the graphics card.

    explicit Gpu(bool software) {
        ComPtr<IDXGIFactory4> factory;
        must(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory)), "factory");
        ComPtr<IDXGIAdapter> adapter;
        if (software) must(factory->EnumWarpAdapter(IID_PPV_ARGS(&adapter)), "warp");
        must(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)), "device");
        D3D12_COMMAND_QUEUE_DESC queueDesc{};
        must(device->CreateCommandQueue(&queueDesc, IID_PPV_ARGS(&queue)), "queue");
        must(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)), "allocator");
        must(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr, IID_PPV_ARGS(&list)), "list");
        must(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)), "fence");
        D3D12_DESCRIPTOR_HEAP_DESC heap{D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, maxTextures, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE};
        must(device->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&views)), "heap");
        heap = {D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 1};
        must(device->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&targets)), "heap");
        heap = {D3D12_DESCRIPTOR_HEAP_TYPE_DSV, 1};
        must(device->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&depths)), "heap");
        D3D12_QUERY_HEAP_DESC queryDesc{D3D12_QUERY_HEAP_TYPE_TIMESTAMP, 2};
        must(device->CreateQueryHeap(&queryDesc, IID_PPV_ARGS(&queries)), "queries");

        D3D12_DESCRIPTOR_RANGE range{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 0, 0, 0};
        D3D12_ROOT_PARAMETER parameters[3]{};
        parameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV, parameters[0].Descriptor = {0, 0};
        parameters[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV, parameters[1].Descriptor = {1, 0};
        parameters[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE, parameters[2].DescriptorTable = {1, &range};
        D3D12_STATIC_SAMPLER_DESC sampler{D3D12_FILTER_MIN_MAG_MIP_POINT};
        sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_WRAP, sampler.MaxLOD = 100;
        D3D12_ROOT_SIGNATURE_DESC rootDesc{3, parameters, 1, &sampler, D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT};
        ComPtr<ID3DBlob> blob, error;
        must(D3D12SerializeRootSignature(&rootDesc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &error), "root signature");
        must(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&root)), "root signature");
    }

    void setTexture(Bytes const& pixels, int width, int height, int slot = 0) {
        const auto upload = buffer(pixels.size(), D3D12_HEAP_TYPE_UPLOAD, pixels.data());
        if (held.size() <= std::size_t(slot)) held.resize(std::size_t(slot) + 1);
        auto& texture = held[std::size_t(slot)];
        texture = image(width, height, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST);
        D3D12_TEXTURE_COPY_LOCATION to{texture.Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX}, from{upload.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT};
        from.PlacedFootprint = {0, {format, UINT(width), UINT(height), 1, UINT(width * 4)}};
        list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
        barrier(texture.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        run();
        auto at = views->GetCPUDescriptorHandleForHeapStart();
        at.ptr += std::size_t(slot) * device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        device->CreateShaderResourceView(texture.Get(), nullptr, at);
    }

    enum class Blend { None, Opaque, Add, Alpha }; // None: no depth either.
    ComPtr<ID3D12PipelineState> pipeline(Bytes const& vs, Bytes const& ps, Blend blend = Blend::None) {
        const D3D12_INPUT_ELEMENT_DESC layout[] = {{"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0}, {"COLOR", 0, DXGI_FORMAT_R8G8B8A8_UNORM, 0, 12}, {"NORMAL", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 16}, {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 32}};
        D3D12_GRAPHICS_PIPELINE_STATE_DESC desc{};
        desc.pRootSignature = root.Get();
        desc.VS = {vs.data(), vs.size()}, desc.PS = {ps.data(), ps.size()};
        desc.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
        desc.SampleMask = ~0u;
        desc.RasterizerState = {D3D12_FILL_MODE_SOLID, D3D12_CULL_MODE_NONE};
        desc.RasterizerState.DepthClipEnable = TRUE;
        desc.InputLayout = {layout, 4};
        desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        desc.NumRenderTargets = 1, desc.RTVFormats[0] = format, desc.SampleDesc.Count = 1;
        if (blend != Blend::None) {
            desc.DepthStencilState = {TRUE, blend == Blend::Opaque ? D3D12_DEPTH_WRITE_MASK_ALL : D3D12_DEPTH_WRITE_MASK_ZERO, D3D12_COMPARISON_FUNC_LESS_EQUAL};
            desc.DSVFormat = DXGI_FORMAT_D32_FLOAT;
        }
        if (blend == Blend::Add || blend == Blend::Alpha) {
            auto& target = desc.BlendState.RenderTarget[0];
            target.BlendEnable = TRUE;
            target.SrcBlend = target.SrcBlendAlpha = D3D12_BLEND_SRC_ALPHA;
            target.DestBlend = target.DestBlendAlpha = blend == Blend::Add ? D3D12_BLEND_ONE : D3D12_BLEND_INV_SRC_ALPHA;
            target.BlendOp = target.BlendOpAlpha = D3D12_BLEND_OP_ADD;
        }
        ComPtr<ID3D12PipelineState> out;
        must(device->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&out)), "pipeline");
        return out;
    }

    struct Draw {
        ID3D12PipelineState* state;
        std::vector<Vertex> mesh;
        int texture = 0;
    };
    Bytes draw(ID3D12PipelineState* state, std::vector<Vertex> const& mesh, std::vector<float> vertexUniforms, std::vector<float> pixelUniforms, int width, int height) {
        return draw({{state, mesh, 0}}, std::move(vertexUniforms), std::move(pixelUniforms), width, height);
    }
    Bytes draw(std::vector<Draw> const& draws, std::vector<float> vertexUniforms, std::vector<float> pixelUniforms, int width, int height) {
        vertexUniforms.resize(256), pixelUniforms.resize(256);
        const auto vs = buffer(1024, D3D12_HEAP_TYPE_UPLOAD, vertexUniforms.data()), ps = buffer(1024, D3D12_HEAP_TYPE_UPLOAD, pixelUniforms.data());
        const auto target = image(width, height, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, D3D12_RESOURCE_STATE_RENDER_TARGET);
        const auto rtv = targets->GetCPUDescriptorHandleForHeapStart();
        device->CreateRenderTargetView(target.Get(), nullptr, rtv);
        D3D12_HEAP_PROPERTIES properties{D3D12_HEAP_TYPE_DEFAULT};
        D3D12_RESOURCE_DESC depthDesc{D3D12_RESOURCE_DIMENSION_TEXTURE2D, 0, UINT64(width), UINT(height), 1, 1, DXGI_FORMAT_D32_FLOAT, {1, 0}, D3D12_TEXTURE_LAYOUT_UNKNOWN, D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL};
        ComPtr<ID3D12Resource> depth;
        must(device->CreateCommittedResource(&properties, D3D12_HEAP_FLAG_NONE, &depthDesc, D3D12_RESOURCE_STATE_DEPTH_WRITE, nullptr, IID_PPV_ARGS(&depth)), "depth");
        const auto dsv = depths->GetCPUDescriptorHandleForHeapStart();
        device->CreateDepthStencilView(depth.Get(), nullptr, dsv);
        const UINT pitch = UINT(width * 4 + 255) / 256 * 256;
        const auto read = buffer(std::size_t(pitch) * std::size_t(height), D3D12_HEAP_TYPE_READBACK), times = buffer(16, D3D12_HEAP_TYPE_READBACK);
        const float clear[4]{};
        list->ClearRenderTargetView(rtv, clear, 0, nullptr);
        list->ClearDepthStencilView(dsv, D3D12_CLEAR_FLAG_DEPTH, 1, 0, 0, nullptr);
        list->OMSetRenderTargets(1, &rtv, FALSE, &dsv);
        const D3D12_VIEWPORT viewport{0, 0, float(width), float(height), 0, 1};
        const D3D12_RECT scissor{0, 0, width, height};
        list->RSSetViewports(1, &viewport), list->RSSetScissorRects(1, &scissor);
        list->SetGraphicsRootSignature(root.Get());
        ID3D12DescriptorHeap* heaps[] = {views.Get()};
        list->SetDescriptorHeaps(1, heaps);
        list->SetGraphicsRootConstantBufferView(0, vs->GetGPUVirtualAddress());
        list->SetGraphicsRootConstantBufferView(1, ps->GetGPUVirtualAddress());
        list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        list->EndQuery(queries.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 0);
        std::vector<ComPtr<ID3D12Resource>> meshes;
        for (const auto& one : draws) {
            if (one.mesh.empty()) continue;
            const auto& vertices = meshes.emplace_back(buffer(one.mesh.size() * sizeof(Vertex), D3D12_HEAP_TYPE_UPLOAD, one.mesh.data()));
            auto at = views->GetGPUDescriptorHandleForHeapStart();
            at.ptr += std::size_t(one.texture) * device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
            list->SetPipelineState(one.state);
            list->SetGraphicsRootDescriptorTable(2, at);
            const D3D12_VERTEX_BUFFER_VIEW view{vertices->GetGPUVirtualAddress(), UINT(one.mesh.size() * sizeof(Vertex)), sizeof(Vertex)};
            list->IASetVertexBuffers(0, 1, &view);
            list->DrawInstanced(UINT(one.mesh.size()), 1, 0, 0);
        }
        list->EndQuery(queries.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 1);
        list->ResolveQueryData(queries.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 0, 2, times.Get(), 0);
        barrier(target.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE);
        D3D12_TEXTURE_COPY_LOCATION from{target.Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX}, to{read.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT};
        to.PlacedFootprint = {0, {format, UINT(width), UINT(height), 1, pitch}};
        list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
        run();
        std::uint64_t frequency = 1, *stamps;
        queue->GetTimestampFrequency(&frequency);
        must(times->Map(0, nullptr, reinterpret_cast<void**>(&stamps)), "map");
        milliseconds = double(stamps[1] - stamps[0]) / double(frequency) * 1000;
        std::uint8_t* p;
        must(read->Map(0, nullptr, reinterpret_cast<void**>(&p)), "map");
        Bytes out(std::size_t(width) * std::size_t(height) * 4);
        for (int y = 0; y < height; ++y) std::memcpy(&out[std::size_t(y) * std::size_t(width) * 4], p + std::size_t(y) * pitch, std::size_t(width) * 4);
        return out;
    }
};

// Constant buffer for one shader, filled by uniform name as the game does.
std::vector<float> uniforms(Shader const& shader, std::map<std::string, std::vector<float>> const& values) {
    std::vector<float> out(256);
    for (const auto& [name, offset] : shader.uniforms)
        if (const auto value = values.find(name); value != values.end()) std::copy(value->second.begin(), value->second.end(), out.begin() + offset / 4);
    return out;
}
std::vector<float> floats(glm::mat4 const& m) { return std::vector<float>(&m[0][0], &m[0][0] + 16); }

void writePam(std::string const& path, Bytes const& pixels, int width, int height) {
    if (std::FILE* out = std::fopen(path.c_str(), "wb")) {
        std::fprintf(out, "P7\nWIDTH %d\nHEIGHT %d\nDEPTH 4\nMAXVAL 255\nTUPLTYPE RGB_ALPHA\nENDHDR\n", width, height);
        std::fwrite(pixels.data(), 1, pixels.size(), out);
        std::fclose(out);
    }
}

// What the game turns our vertices into.
std::vector<Vertex> meshOf(std::vector<SceneVertex> const& vertices) {
    std::vector<Vertex> out;
    out.reserve(vertices.size());
    for (const auto& v : vertices) {
        Vertex o{{v.position.x, v.position.y, v.position.z}, {}, {0, 1, 0, 0}, {v.uv.x, v.uv.y}};
        for (int c = 0; c < 4; ++c) o.color[c] = std::uint8_t(std::clamp(v.color[c], 0.0f, 1.0f) * 255);
        out.push_back(o);
    }
    return out;
}

// Draws a star system as SpaceScene.cpp does in game, with the game's own vertex shader and our
// fragment shader from its patched material.
class SceneRenderer {
    Gpu& gpu;
    Shader vs, ps;
    ComPtr<ID3D12PipelineState> opaque, add, alpha;
    StarSystem const& system;
    atlas::GeneratedAtlas const& art;
    std::map<std::size_t, int> clouds, details;
    std::vector<std::shared_ptr<const detail::Maps>> maps;
    std::filesystem::path textures;
    int slots = 1;

public:
    SceneRenderer(Gpu& gpu, Shader vertex, Shader pixel, StarSystem const& system, atlas::GeneratedAtlas const& art, std::filesystem::path textures)
    : gpu(gpu), vs(std::move(vertex)), ps(std::move(pixel)), opaque(gpu.pipeline(vs.code, ps.code, Gpu::Blend::Opaque)),
      add(gpu.pipeline(vs.code, ps.code, Gpu::Blend::Add)), alpha(gpu.pipeline(vs.code, ps.code, Gpu::Blend::Alpha)), system(system), art(art),
      maps(system.bodies.size()), textures(std::move(textures)) {
        gpu.setTexture(art.pixels, atlas::width, art.layout.height());
        for (std::size_t b = 0; b < system.bodies.size(); ++b)
            if (system.bodies[b].clouds) {
                const auto baked = clouds::bake(art.lattice, *system.bodies[b].clouds);
                gpu.setTexture(baked.pixels, baked.width, baked.height, clouds[b] = slots++);
            }
    }

    SpaceFrame frame;
    Bytes draw(glm::dvec3 camera, glm::dmat4 const& viewMatrix, glm::dmat4 const& projection, double ticks, int width, int height, bool flares = true) {
        CameraView view{viewMatrix, projection, true, true, {}, flares};
        for (const auto& [body, slot] : clouds) view.shaderClouds.push_back(body);
        buildSpaceFrame(system, art, camera, ticks, frame, &view);
        // Close planets get their full surface, at once rather than over the next few frames.
        int next = slots;
        std::vector<std::size_t> detailed;
        for (const auto& c : frame.detailCandidates) {
            auto& loaded = maps[c.body];
            if (!loaded) loaded = detail::load(system.bodies[c.body], textures);
            if (!loaded) continue;
            detail::Request request;
            request.maps = loaded, request.light = c.light, request.camera = c.camera, request.ticks = ticks;
            gpu.setTexture(*detail::shade(request), detail::width, detail::height, details[c.body] = next++);
            detailed.push_back(c.body);
        }
        buildSpaceFrame(system, art, camera, ticks, frame, &view, &detailed);
        std::vector<Gpu::Draw> draws{{opaque.Get(), meshOf(frame.opaque), 0}};
        for (const auto& mesh : frame.details) draws.push_back({opaque.Get(), meshOf(mesh.vertices), details[mesh.body]});
        draws.push_back({add.Get(), meshOf(frame.glow), 0});
        std::size_t from = 0;
        const auto haze = [&](std::size_t to) {
            draws.push_back({alpha.Get(), meshOf({frame.haze.begin() + std::ptrdiff_t(from), frame.haze.begin() + std::ptrdiff_t(to)}), 0});
            from = to;
        };
        for (const auto& layer : frame.layers) {
            haze(layer.after);
            int slot = 0;
            if (layer.kind == SpaceFrame::ShaderLayer::Clouds) slot = clouds[layer.body];
            else {
                const auto texture = rings::shaderTexture(art.rings[layer.body][layer.ring], layer.numbers);
                gpu.setTexture(texture.pixels, texture.width, texture.height, slot = next++);
            }
            draws.push_back({alpha.Get(), meshOf(layer.vertices), slot});
        }
        haze(frame.haze.size());
        if (frame.holeRequest) {
            gpu.setTexture(hole::shaderTexture(art, hole::shaderConstants(*frame.holeRequest)), hole::shaderTextureWidth, hole::shaderTextureHeight, next);
            draws.push_back({alpha.Get(), meshOf(hole::shaderCube(*frame.holeRequest, frame.holeScale)), next++});
        }
        std::map<std::string, std::vector<float>> values;
        values["u_proj"] = floats(glm::mat4(projection)), values["u_view"] = floats(glm::mat4(viewMatrix));
        values["u_viewProj"] = floats(glm::mat4(projection * viewMatrix)), values["u_model"] = floats(glm::mat4(1));
        values["FogControl"] = values["FogAndDistanceControl"] = {900, 1000, 1000, 0};
        values["UVAnimation"] = {0, 0, 1, 1}, values["HudOpacity"] = {1}, values["CurrentColor"] = {1, 1, 1, 1}, values["TileLightColor"] = {1, 1, 1, 1};
        return gpu.draw(draws, uniforms(vs, values), uniforms(ps, values), width, height);
    }
};

// Our version of a material's plain textured shader and the vertex shader it goes with.
std::pair<Shader, Shader> patchedPair(Bytes const& material, shaders::Replacements const& replacements, std::string const& platform) {
    const auto before = shadersOf(material), after = shadersOf(shaders::patchMaterial(material, replacements).material);
    for (std::size_t i = 0; i < after.size(); ++i) {
        if (after[i].vertex || after[i].platform != platform || after[i].code == before[i].code) continue;
        for (std::size_t k = i / 8 * 8; k < i / 8 * 8 + 8; ++k)
            if (after[k].vertex && after[k].platform == platform) return {after[k], after[i]};
    }
    throw std::runtime_error("no replaced shader for " + platform);
}
}
