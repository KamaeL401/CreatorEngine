// Included inside the native material probe namespace. Times the persistent
// meshlet cull with instance admission against a baseline shader source given by
// CREATOR_INSTANCE_ADMISSION_BASELINE (a sibling .slang in the shader directory).
// Both variants share one fixture, one HZB texture and identical dispatch sizes.
void RunInstanceAdmissionBench(RecordingChangeDevice& device, ProbeRoots& roots, ProbePipelines& pipelines)
{
#ifndef LX_PROBE_VULKAN
    std::string error;
    const char* baselineName = std::getenv("CREATOR_INSTANCE_ADMISSION_BASELINE");
    Check(baselineName && *baselineName, "CREATOR_INSTANCE_ADMISSION_BASELINE names the baseline shader");
    const RHIPipelineLayoutParam params[]{RHILayout::Cbv(0), RHILayout::Srv(0), RHILayout::Srv(1),
        RHILayout::UavBufferTable(2, 0), RHILayout::SrvBufferTable(4096, 18), RHILayout::SrvBufferTable(4096, 4114),
        RHILayout::Srv(8211), RHILayout::SrvTable(16, 2)};
    const auto layout = roots.GetOrCreate({params, {}}, error);
    Check(layout.IsValid(), "Bench layout " + error);
    struct Variant
    {
        const char* name;
        std::string source;
        LX::Runtime::ComputePipeline reset, cull;
    };
    std::array<Variant, 2> variants{Variant{"baseline", RHIShaderSource::Resolve(baselineName).string(), {}, {}},
                                    Variant{"front", RHIShaderSource::Resolve("GeometryVisibility.slang").string(), {}, {}}};
    for (auto& variant : variants)
    {
        for (const bool cull : {false, true})
        {
            RHIShaderPermutation permutation;
            if (cull)
            {
                Check(permutation.Enable("GEOMETRY_VISIBILITY_OCCLUSION", error), "Bench occlusion permutation");
            }
            LX::Runtime::CompiledCompute shader;
            RHIShaderCompileOptions options;
            options.strictMath = true;
            Check(LX::Runtime::CompileCompute(variant.source, cull ? "ShadowMeshletCullCS" : "ShadowMeshletResetCS",
                                              permutation, options, shader, error),
                  std::string("Bench shader ") + variant.name + ' ' + error);
            RHIComputePipelineDesc desc;
            desc.layout = layout;
            desc.csBytecode = shader.stage.bytecode.Data();
            desc.csSize = shader.stage.bytecode.Size();
            Check((cull ? variant.cull : variant.reset).Create(pipelines, desc, std::move(shader.description), error),
                  "Bench PSO " + error);
        }
    }

    // Two 2x2 HZB values: 1.0 never occludes, 0.1 occludes every in-frustum bin.
    std::array<RHITextureHandle, 2> hzb;
    std::array<RHIBufferHandle, 2> pointBuffers;
    {
        Check(device.BeginFrame(error), "Bench HZB begin");
        auto& encoder = device.GetImmediateEncoder();
        const float values[]{1.0f, 0.1f};
        for (unsigned i = 0; i < 2; ++i)
        {
            RHITextureDesc desc;
            desc.width = desc.height = 2;
            desc.format = RHIFormat::R32Float;
            desc.allowUnorderedAccess = true;
            Check(device.CreateTexture(desc, hzb[i], error), "Bench HZB texture " + error);
            const RHITransition toUav{hzb[i], RHIResourceState::Common, RHIResourceState::UnorderedAccess};
            encoder.ResourceBarriers({{&toUav, 1}});
            const float clear[4]{values[i], values[i], values[i], values[i]};
            encoder.ClearUnorderedAccess(RHIBindingDesc::Uav2D(hzb[i], RHIFormat::R32Float), clear);
            const RHITransition toSrv{hzb[i], RHIResourceState::UnorderedAccess, RHIResourceState::ShaderResource};
            encoder.ResourceBarriers({{&toSrv, 1}});
        }
        // Structured views need stride-aligned offsets, so points live in dedicated buffers.
        for (unsigned i = 0; i < 2; ++i)
        {
            std::array<SurfacePoint, 2> points{};
            points[0].position = points[1].position = {i == 0 ? 0.f : 3.f, 0, .5f, 1};
            const auto slice = device.AllocateUpload({sizeof(points), RHIUploadUsage::Raw, 256});
            Check(slice.IsWritable(), "Bench point upload");
            std::memcpy(slice.cpuAddress, points.data(), sizeof(points));
            RHIBufferDesc desc;
            desc.bytes = sizeof(points);
            Check(device.CreateBuffer(desc, pointBuffers[i], error), "Bench point buffer");
            const RHIBufferTransition toCopy{pointBuffers[i], RHIResourceState::Common, RHIResourceState::CopyDest};
            encoder.ResourceBarriers({{}, {&toCopy, 1}});
            RHIBufferSlice destination;
            destination.buffer = pointBuffers[i];
            destination.size = desc.bytes;
            Check(encoder.CopyBuffer(destination, slice), "Bench point copy");
            const RHIBufferTransition toRead{pointBuffers[i], RHIResourceState::CopyDest,
                                             RHIResourceState::ShaderResource};
            encoder.ResourceBarriers({{}, {&toRead, 1}});
        }
        Check(device.EndFrame(error), "Bench HZB submit");
        device.WaitForGpu();
    }

    winrt::com_ptr<ID3D12QueryHeap> timer;
    std::uint64_t frequency{};
    const D3D12_QUERY_HEAP_DESC queryDesc{D3D12_QUERY_HEAP_TYPE_TIMESTAMP, 2, 0};
    Check(SUCCEEDED(device.GetDevice()->CreateQueryHeap(&queryDesc, IID_PPV_ARGS(timer.put()))) &&
              SUCCEEDED(device.GetCommandQueue()->GetTimestampFrequency(&frequency)),
          "Bench timer");

    struct Case
    {
        const char* name;
        std::uint32_t bins, meshlets, frustumRejectPercent;
        bool hzbOccludes;
    };
    constexpr std::array<Case, 8> cases{{{"visible", 4096, 64, 0, false},
                                         {"half-frustum", 4096, 64, 50, false},
                                         {"most-frustum", 4096, 64, 90, false},
                                         {"hzb-occluded", 4096, 64, 0, true},
                                         {"visible-large", 1024, 512, 0, false},
                                         {"half-frustum-large", 1024, 512, 50, false},
                                         {"most-frustum-large", 1024, 512, 90, false},
                                         {"hzb-occluded-large", 1024, 512, 0, true}}};
    constexpr unsigned kWarmup = 3, kBenchSamples = 21;
    for (const auto& benchCase : cases)
    {
        const auto rejected = [&](std::uint32_t bin) { return bin % 10 < benchCase.frustumRejectPercent / 10; };
        std::array<std::vector<double>, 2> samples;
        std::array<std::uint64_t, 2> visibleMeshlets{};
        for (unsigned iteration = 0; iteration < kWarmup + kBenchSamples; ++iteration)
        {
            for (unsigned order = 0; order < 2; ++order)
            {
                // Alternate first runner so clock ramps do not favour one variant.
                const unsigned v = (iteration + order) % 2;
                Check(device.BeginFrame(error), "Bench begin");
                const auto upload = [&](const void* data, size_t bytes) {
                    const auto slice = device.AllocateUpload({bytes, RHIUploadUsage::Raw, 256});
                    Check(slice.IsWritable(), "Bench upload");
                    std::memcpy(slice.cpuAddress, data, bytes);
                    return slice;
                };
                std::vector<uint32_t> words(20 + benchCase.meshlets * 9, 0u);
                words[3] = 80;
                words[4] = 32;
                words[5] = (20 + benchCase.meshlets * 8) * 4;
                for (uint32_t j = 0; j < benchCase.meshlets; ++j)
                {
                    words[20 + j * 8] = j;
                    words[20 + j * 8 + 3] = 1;
                    words[20 + benchCase.meshlets * 8 + j] = j % 2;
                }
                const auto topology = upload(words.data(), words.size() * 4);
                std::vector<GpuGeometryVisibility::Candidate> ranges;
                std::vector<GpuGeometryVisibility::Bin> bins;
                std::vector<RHIBindingDesc> vertices, topologies;
                std::vector<math::vector4> worlds;
                uint32_t groupCount = 0, outputCount = 0;
                for (uint32_t bin = 0; bin < benchCase.bins; ++bin)
                {
                    outputCount = (outputCount + 63) / 64 * 64;
                    ranges.push_back({{32, 32, float(bin), 1},
                                      bin,
                                      groupCount,
                                      outputCount,
                                      8u | GpuGeometryVisibility::kGroupSelection |
                                          GpuGeometryVisibility::kInstanceBounds});
                    bins.push_back({benchCase.meshlets, outputCount, 1, 0});
                    groupCount += (benchCase.meshlets + 63) / 64;
                    outputCount += benchCase.meshlets * 2 + 1 + 2u + GpuGeometryVisibility::kInstanceBoundsWords;
                    vertices.push_back(RHIBindingDesc::SrvBuffer(pointBuffers[rejected(bin) ? 1 : 0], 2,
                                                                 MeshSurfaceBatch::GeometryViewStride));
                    topologies.push_back(RHIBindingDesc::SrvBuffer(topology.buffer, static_cast<uint32_t>(topology.size / 4),
                                                                   0, static_cast<uint32_t>(topology.offset / 4)));
                    const float x = rejected(bin) ? 3.f : 0.f;
                    worlds.insert(worlds.end(), {math::vector4(1, 0, 0, 0), math::vector4(0, 1, 0, 0),
                                                 math::vector4(0, 0, 1, 0), math::vector4(x, 0, .5f, 1),
                                                 math::vector4(x, 0, .5f, 1)});
                }
                std::array<uint32_t, 48> constants{};
                constants[24] = constants[25] = benchCase.bins;
                constants[26] = GpuGeometryVisibility::kWaveWorkQueue;
                constants[27] = benchCase.bins * benchCase.meshlets;
                const float one = 1.f;
                for (unsigned c = 0; c < 4; ++c)
                {
                    std::memcpy(&constants[28 + c * 5], &one, sizeof(one));
                }
                constants[44] = constants[45] = 2;
                constants[46] = 1;
                constants[47] = 1;
                const auto uniform = device.UploadConstants(constants.data(), sizeof(constants));
                const auto rangeUpload = upload(ranges.data(), ranges.size() * sizeof(ranges[0]));
                const auto binUpload = upload(bins.data(), bins.size() * sizeof(bins[0]));
                const auto worldUpload = upload(worlds.data(), worlds.size() * sizeof(worlds[0]));
                const auto storageWords = outputCount + GpuGeometryVisibility::kWorkQueueWords;
                RHIBufferHandle ids, args;
                RHIBufferDesc desc;
                desc.allowUnorderedAccess = true;
                desc.bytes = uint64_t(storageWords) * 4;
                Check(device.CreateBuffer(desc, ids, error), "Bench ID buffer");
                desc.bytes = uint64_t(benchCase.bins) * sizeof(RHIDrawIndexedIndirectArguments);
                Check(device.CreateBuffer(desc, args, error), "Bench argument buffer");
                const RHIBindingDesc out[]{RHIBindingDesc::UavBuffer(ids, storageWords, 4),
                                           RHIBindingDesc::UavBuffer(args, benchCase.bins,
                                                                     sizeof(RHIDrawIndexedIndirectArguments))};
                const auto outputTable = device.CreateBindings(out);
                const auto vertexTable = device.CreateBindings(vertices);
                const auto topologyTable = device.CreateBindings(topologies);
                // Binding tables belong to the active recording; rebuild the HZB levels per frame.
                std::array<RHIBindingDesc, 16> levels;
                levels.fill(RHIBindingDesc::Srv2D(hzb[benchCase.hzbOccludes ? 1 : 0], RHIFormat::R32Float));
                const auto hzbTable = device.CreateBindings(levels);
                Check(uniform.IsValid() && outputTable.IsValid() && vertexTable.IsValid() && topologyTable.IsValid() &&
                          hzbTable.IsValid(),
                      "Bench tables");
                RHIReadback timerReadback, idReadback;
                Check(device.CreateBufferReadback(16, timerReadback, error), "Bench timer readback");
                const bool readIds = iteration == kWarmup;
                if (readIds)
                {
                    Check(device.CreateBufferReadback(desc.bytes = uint64_t(storageWords) * 4, idReadback, error),
                          "Bench ID readback");
                }
                auto& encoder = device.GetImmediateEncoder();
                auto* list = static_cast<DX12Encoder&>(encoder).GetCommandList();
                const RHIBufferTransition before[]{{ids, RHIResourceState::Common, RHIResourceState::UnorderedAccess},
                                                   {args, RHIResourceState::Common, RHIResourceState::UnorderedAccess}};
                encoder.ResourceBarriers({{}, before});
                for (const bool cull : {false, true})
                {
                    const auto& pipeline = cull ? variants[v].cull : variants[v].reset;
                    encoder.SetPipeline(RHIBindPoint::Compute, pipeline.GetGeneration()->GetHandle());
                    encoder.SetConstantBuffer(RHIBindPoint::Compute, 0, uniform);
                    encoder.SetRootBuffer(RHIBindPoint::Compute, 1, rangeUpload);
                    encoder.SetRootBuffer(RHIBindPoint::Compute, 2, binUpload);
                    encoder.SetBindings(RHIBindPoint::Compute, 3, outputTable);
                    encoder.SetBindings(RHIBindPoint::Compute, 4, vertexTable);
                    encoder.SetBindings(RHIBindPoint::Compute, 5, topologyTable);
                    encoder.SetRootBuffer(RHIBindPoint::Compute, 6, worldUpload);
                    encoder.SetBindings(RHIBindPoint::Compute, 7, hzbTable);
                    const auto groups =
                        cull ? (std::min)(benchCase.bins * GpuGeometryVisibility::kInitialSubdivisions,
                                          GpuGeometryVisibility::kPersistentConsumerGroups)
                             : benchCase.bins;
                    if (cull)
                    {
                        list->EndQuery(timer.get(), D3D12_QUERY_TYPE_TIMESTAMP, 0);
                    }
                    encoder.Dispatch((std::min)(groups, 65535u), (groups + 65534) / 65535, 1);
                    const RHIBufferHandle barriers[]{ids, args};
                    encoder.ResourceBarriers({{}, {}, {}, barriers});
                    if (cull)
                    {
                        list->EndQuery(timer.get(), D3D12_QUERY_TYPE_TIMESTAMP, 1);
                    }
                }
                list->ResolveQueryData(timer.get(), D3D12_QUERY_TYPE_TIMESTAMP, 0, 2,
                                       device.Resolve(timerReadback.buffer), 0);
                if (readIds)
                {
                    const RHIBufferTransition after{ids, RHIResourceState::UnorderedAccess,
                                                    RHIResourceState::CopySource};
                    encoder.ResourceBarriers({{}, {&after, 1}});
                    encoder.CopyBufferToReadback(idReadback, ids);
                }
                Check(device.EndFrame(error), "Bench submit");
                device.WaitForGpu();
                RHIReadbackImage timerImage;
                Check(device.MapReadback(timerReadback, timerImage, error), "Bench timer map");
                const auto* ticks = reinterpret_cast<const std::uint64_t*>(timerImage.data.data());
                Check(ticks[1] >= ticks[0], "Bench timestamps ordered");
                if (iteration >= kWarmup)
                {
                    samples[v].push_back(double(ticks[1] - ticks[0]) * 1000.0 / double(frequency));
                }
                device.ReleaseReadback(timerReadback);
                if (readIds)
                {
                    RHIReadbackImage idImage;
                    Check(device.MapReadback(idReadback, idImage, error), "Bench ID map");
                    const auto* words32 = reinterpret_cast<const uint32_t*>(idImage.data.data());
                    for (const auto& bin : bins)
                    {
                        visibleMeshlets[v] += words32[bin.firstIndex];
                    }
                    const auto* queue = words32 + outputCount;
                    Check(queue[2] == 0 && queue[12] == 0 && queue[13] == 0 && queue[14] == 0,
                          "Bench queue quiesced without faults");
                    device.ReleaseReadback(idReadback);
                }
                device.ReleaseBuffer(ids);
                device.ReleaseBuffer(args);
            }
        }
        Check(visibleMeshlets[0] == visibleMeshlets[1], "Bench variants produce the same visible meshlets");
        std::array<double, 2> median{}, minimum{};
        for (unsigned v = 0; v < 2; ++v)
        {
            auto sorted = samples[v];
            std::sort(sorted.begin(), sorted.end());
            median[v] = sorted[sorted.size() / 2];
            minimum[v] = sorted.front();
        }
        std::cout << "METEOR_INSTANCE_ADMISSION_BENCH case=" << benchCase.name << " bins=" << benchCase.bins
                  << " meshlets=" << benchCase.meshlets << " visibleMeshlets=" << visibleMeshlets[1]
                  << " baselineMedianMs=" << median[0] << " frontMedianMs=" << median[1]
                  << " baselineMinMs=" << minimum[0] << " frontMinMs=" << minimum[1]
                  << " ratio=" << median[1] / median[0] << " samples=" << kBenchSamples << '\n';
    }
    for (auto& texture : hzb)
    {
        device.ReleaseTexture(texture);
    }
    for (auto& buffer : pointBuffers)
    {
        device.ReleaseBuffer(buffer);
    }
#else
    (void)device;
    (void)roots;
    (void)pipelines;
#endif
}
