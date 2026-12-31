// SPDX-FileCopyrightText: Copyright (c) 2023-2026 Ingo Wald
// SPDX-License-Identifier: Apache-2.0

#include "viewer/render/AnariDeviceRenderer.h"
#include "viewer/render/HayMaker.h"
#include "hayStack/ColorMap.h"

namespace hm {
  using namespace hs;

  inline float average(vec3f v) { return (v.x+v.y+v.z)/3.f; }
  
  AnariDeviceRenderer::AnariDeviceRenderer(int gpuID,
                                           int tetherIndex,
                                           int tetherCount,
                                           HayMaker     *hayMaker,
                                           OnePartition *myPartition)
    : hayMaker(hayMaker),
      textureLibrary(this),
      materialLibrary(this),
      myPartition(myPartition)
  {
    std::cout << "#hanari: creating tethered device #"
              << tetherIndex << "/" << tetherCount
              << " on gpu ID #" << gpuID
              << " and w/ data rank "
              << myPartition->partitionsIndex.global.index
              << "/" << myPartition->partitionsIndex.global.count
              << std::endl;

    anari.device = 0;
    if (gpuID == -1 && tetherCount == 1 && hayMaker->world->size == 1) {
      /* gpuID -1 means 'use any/all gpus you can' -> create a
         multiGPU device; no tethering, no explicit cuda device */
      anari.device = anari::newDevice(hayMaker->library, "multiGPU");
      if (!anari.device)
        throw std::runtime_error("#hanari: could not create ANARI 'multiGPU' device");
      anari::commitParameters(anari.device, anari.device);
      return;
    }
#if HS_MPI
    if (hayMaker->world->size > 1) {
      std::cout << "#hm: compiled with MPI support and running in MPI mode: trying to load anari mpi device" << std::endl;
      anari.device = anari::newDevice(hayMaker->library, "mpi");//"default");
      if (!anari.device) {
        std::cout << "#hm: could not create ANARI 'mpi' device subtype... !?" << std::endl;
      }
    }
#endif
    if (!anari.device)
      anari.device = anari::newDevice(hayMaker->library, "default");
    anari::setParameter(anari.device, anari.device,
                        "tetherIndex", (int)tetherIndex);
    anari::setParameter(anari.device, anari.device,
                        "tetherCount", (int)tetherCount);
    anari::setParameter(anari.device, anari.device,
                        "cudaDevice", (int)gpuID);
    anari::setParameter(anari.device, anari.device,
                        "dataGroupID", (int)myPartition->partitionsIndex.global.index);
    if (tetherIndex > 0) {
      anari::setParameter(anari.device, anari.device,
                          "tetherDevice",
                          hayMaker->perDevice[0]->anari.device);
    }
    anari::commitParameters(anari.device, anari.device);
    /* iw - do NOT do anything else with this device at this point -
       if there is more than one device we first need to create all
       others and tether them befroe creating any anari objects */
  }

    /*! due to device tethering we have to split set-up into initial
        device creation and tethering (in constructor), and
        creation/initializion of all other partition-related fields
        like anari world, etc (which is only allowed to happen after
        all devices are created and thethered). Constructor does the
        former, this does the latter */
  void AnariDeviceRenderer::initAnariGlobals()
  {
    assert(myPartition);
    assert(!anari.frame);

    // ------------------------------------------------------------------
    // world
    // ------------------------------------------------------------------    
    anari.world = anari::newObject<anari::World>(anari.device);
    anari::commitParameters(anari.device, anari.world);
  
    // ------------------------------------------------------------------
    // renderer
    // ------------------------------------------------------------------
    anari.renderer = anari::newObject<anari::Renderer>(anari.device, "default");

    anari::setParameter(anari.device, anari.renderer,
                        "ambientRadiance",
                        hayMaker->localPartitions->replicated.globalRenderSettings.ambientRadiance);
    anari::setParameter(anari.device, anari.renderer,
                        "pixelSamples",
                        hayMaker->localPartitions->replicated.globalRenderSettings.samplesPerPixel);
    anari::setParameter(anari.device, anari.renderer,
                        "denoise",
                        hayMaker->localPartitions->replicated.globalRenderSettings.denoise);
    anari::setParameter(anari.device, anari.renderer,
                        "volumeMultiScatter",
                        volumeScatterSettings.enabled);
    anari::setParameter(anari.device, anari.renderer,
                        "maxVolumeBounces",
                        volumeScatterSettings.maxVolumeBounces);
    auto &bgColor = hayMaker->localPartitions->replicated.globalRenderSettings.bgColor;
    if (!hasExplicitBackground()) {
      std::vector<vec4f> bgGradient = {
        vec4f(.9f,.9f,.9f,1.f),
        vec4f(0.15f, 0.25f, .8f,1.f),
      };
      anari::setAndReleaseParameter
        (anari.device, anari.renderer,
         "background",
         anari::newArray2D(anari.device,
                           (const anari::math::float4*)bgGradient.data(),
                           1,2));
    } else {
      anari::setParameter
        (anari.device, anari.renderer,"background",
         (const anari::math::float4 &)bgColor);
    }
    anari::commitParameters(anari.device, anari.renderer);

    // ------------------------------------------------------------------
    // frame
    // ------------------------------------------------------------------
    anari.frame = anari::newObject<anari::Frame>(anari.device);

    anari::setParameter(anari.device, anari.frame, "world",    anari.world);
    // anari::setParameter(anari.device, anari.frame, "camera",   anari.camera);
    anari::setParameter(anari.device, anari.frame, "renderer", anari.renderer);
    anari::commitParameters(anari.device, anari.frame);
#if HS_EXP_ALTFRAME
    anari.alt.frame = anari::newObject<anari::Frame>(anari.device);

    anari::setParameter(anari.device, anari.alt.frame, "world",    anari.world);
    // anari::setParameter(anari.device, anari.frame, "camera",   anari.camera);
    anari::setParameter(anari.device, anari.alt.frame, "renderer", anari.renderer);
    anari::setParameter(anari.device, anari.alt.frame,
                        "isAltFrame",    int(1));
    anari::commitParameters(anari.device, anari.alt.frame);
#endif
  }
  
  void AnariDeviceRenderer::renderFrame()
  {
    anari::render(anari.device, anari.frame);
#if HS_EXP_ALTFRAME
    anari::render(anari.device, anari.alt.frame);
#endif
  }

  void AnariDeviceRenderer
  ::applyPrincipledScatterParams(anari::Volume volume,
                                 const VolumeScatterParams &scatter)
  {
    auto device = anari.device;
    anari::setParameter(device, volume, "anisotropy", scatter.anisotropy);
    anari::setParameter(device, volume, "emissionStrength", scatter.emissionStrength);
  }

  void AnariDeviceRenderer
  ::applyVolumeScatterSettings(const std::string &xfName,
                               const VolumeScatterSettings &settings)
  {
    // note: these are global to the renderer, so whichever xfName
    // sets them last wins
    if (anari.renderer) {
      anari::setParameter(anari.device, anari.renderer, "volumeMultiScatter",
                          (bool)settings.enabled);
      anari::setParameter(anari.device, anari.renderer, "maxVolumeBounces",
                          settings.maxVolumeBounces);
      anari::commitParameters(anari.device, anari.renderer);
    }

    // ... while the 'medium' ones are per volume
    for (auto vol : volumesByXFName[xfName]) {
      applyPrincipledScatterParams(vol, settings.medium);
      anari::commitParameters(anari.device, vol);
    }
  }

  void AnariDeviceRenderer
  ::setVolumeScatterSettings(const std::string &xfName,
                             const VolumeScatterSettings &settings)
  {
    volumeScatterSettings = settings;
    this->applyVolumeScatterSettings(xfName,settings);
  }

  anari::Volume AnariDeviceRenderer
  ::createVolume(anari::SpatialField field, const VolumeScatterParams &scatter)
  {
    if (!field)
      return {};
    anari::Volume volume;
    if (hayMaker->localPartitions->replicated.globalRenderSettings.enablePrincipledVolumes) {
      volume = anari::newObject<anari::Volume>(anari.device,
                                               "principledVolume");
      anari::setAndReleaseParameter(anari.device, volume, "value", field);
      // applyPrincipledScatterParams(volume, scatter);
      // principledScatterByVolume[volume] = scatter;
    } else {
      std::cout << "=======================================================" << std::endl;
      std::cout << "=======================================================" << std::endl;
      std::cout << "WARNING: transferfunction 1d, not principled!" << std::endl;
      std::cout << "=======================================================" << std::endl;
      std::cout << "=======================================================" << std::endl;
      volume = anari::newObject<anari::Volume>(anari.device,
                                               "transferFunction1D");
      anari::setAndReleaseParameter(anari.device, volume, "value", field);
    }
    anari::commitParameters(anari.device, volume);
    return volume;
  }
  
  void AnariDeviceRenderer::setTransferFunction(const std::string &xfName,
                                                const TransferFunction &xf)
  {
    applyTransferFunction(xfName,xf);
  }

  void AnariDeviceRenderer
  ::setEmissionTransferFunction(const std::string &xfName,
                                const TransferFunction &xf)
  {
    applyEmissionTransferFunction(xfName,xf);
  }

  void AnariDeviceRenderer
  ::applyEmissionTransferFunction(const std::string &xfName,
                                  const TransferFunction &xf)
  {
    auto volumes = volumesByXFName.find(xfName);
    if (volumes == volumesByXFName.end())
      return;
    const int count = int(xf.colorMap.size());
    if (count < 1)
      return;
    for (auto vol : volumes->second) {
      // if (principledScatterByVolume.find(vol) == principledScatterByVolume.end())
      //   continue;
      auto map = anari::newArray1D(anari.device, ANARI_FLOAT32_VEC4, count);
      memcpy(anariMapArray(anari.device, map), xf.colorMap.data(),
             count * sizeof(xf.colorMap[0]));
      anariUnmapArray(anari.device, map);
      anari::setAndReleaseParameter(anari.device, vol,
                                    "emissionMap", map);
      anari::commitParameters(anari.device, vol);
    }
  }
  
  anari::Group AnariDeviceRenderer
  ::createGroup(const std::vector<anari::Surface> &geoms,
                const std::vector<anari::Volume>  &volumes)
  {
    anari::Group meshGroup
      = anari::newObject<anari::Group>(anari.device);
    anari::setParameterArray1D(anari.device, meshGroup,
                               "surface", geoms.data(),geoms.size());
    anari::setParameterArray1D(anari.device, meshGroup,
                               "volume", volumes.data(),volumes.size());
    anari::commitParameters(anari.device, meshGroup);
    return meshGroup;
  }

  anari::Group AnariDeviceRenderer::render(const mini::Object::SP &object)
  {
    std::vector<anari::Surface> meshes;
    for (auto mesh : object->meshes) {
      auto handle = create(mesh);
      if (handle) meshes.push_back(handle);
    }
    return this->createGroup(meshes,{});
  }

  float radians(float deg)
  {
    return deg * M_PI / 180.f;
  }
  
  void AnariDeviceRenderer::setCamera(const hs::Camera &camera)
  {
    // ------------------------------------------------------------------
    // camera
    // ------------------------------------------------------------------
    if (!anari.camera || camera.type != anari.cameraType) {
      const char *cameraType
        = (camera.type==Camera::ORTHO)
        ?"orthographic"
        :"perspective";
      anari.camera = anari::newObject<anari::Camera>
        (anari.device, cameraType);
      anari.cameraType = camera.type;
      anari::setParameter(anari.device, anari.frame, "camera",   anari.camera);
      anari::commitParameters(anari.device, anari.frame);
      anariRelease(anari.device,anari.camera);
#if HS_EXP_ALTFRAME
      anari.alt.camera = anari::newObject<anari::Camera>
        (anari.device, cameraType);
      anari::setParameter(anari.device, anari.alt.frame, "camera",   anari.alt.camera);
      anari::commitParameters(anari.device, anari.alt.frame);
      anariRelease(anari.device,anari.alt.camera);
#endif      
    }

    float aspect = fbSize.x / (float)fbSize.y;
    vec3f camera_dir = normalize(camera.vi - camera.vp);
    anari::setParameter(anari.device, anari.camera,
                        "aspect",    aspect);
    anari::setParameter(anari.device, anari.camera,
                        "position",  (const anari::math::float3&)camera.vp);
    anari::setParameter(anari.device, anari.camera,
                        "direction", (const anari::math::float3&)camera_dir);
    anari::setParameter(anari.device, anari.camera,
                        "up",        (const anari::math::float3&)camera.vu);
    if (camera.type == Camera::ORTHO) {
      anari::setParameter(anari.device, anari.camera,
                          "height",  camera.ortho.height);
    } else {
      anari::setParameter(anari.device, anari.camera,
                          "fovy",    radians(camera.perspective.fovy));
    }
    anari::setParameter(anari.device, anari.camera,
                        "nearClip",   camera.nearClip);
    anari::commitParameters(anari.device, anari.camera);
#if HS_EXP_ALTFRAME
    float alt_aspect = hayMaker->alt_fbSize.x / (float)hayMaker->alt_fbSize.y;
    anari::setParameter(anari.device, anari.alt.camera,
                        "aspect",    alt_aspect);
    anari::setParameter(anari.device, anari.alt.camera,
                        "position",  (const anari::math::float3&)camera.vp);
    anari::setParameter(anari.device, anari.alt.camera,
                        "direction", (const anari::math::float3&)camera_dir);
    anari::setParameter(anari.device, anari.alt.camera,
                        "up",        (const anari::math::float3&)camera.vu);
    if (camera.type == Camera::ORTHO) {
      anari::setParameter(anari.device, anari.alt.camera,
                          "height",  camera.ortho.height);
    } else {
      anari::setParameter(anari.device, anari.alt.camera,
                          "fovy",    radians(camera.perspective.fovy));
    }
    anari::setParameter(anari.device, anari.alt.camera,
                        "nearClip",   camera.nearClip);
    anari::commitParameters(anari.device, anari.alt.camera);
#endif
  }

  /*! render the initial haystack scene graph into an anari
      world. note that for volume data that will _create_ the volumes
      but not yet set their transfer functions, we do this later
      through decidated settransferfunction calls */
  void AnariDeviceRenderer::renderInitialAnariWorld()
  {
    // ==================================================================
    // first, "render" all content in the sense that we create
    // geometries, lights, instances, etc, and simply 'append' them to
    // two global lists for all lights and all instances, respectively
    // ==================================================================
    
    // ------------------------------------------------------------------
    // render all mini::Scene formatted geometry - however many there
    // may be; this also includes lights because those are currently
    // stored in mini::Scene'
    // -----------------------------------------------------------------
    auto &myData = *myPartition;
    for (auto miniScene : myData.minis)
      renderMiniScene(miniScene);
    
    // ------------------------------------------------------------------
    // render all spheres
    // -----------------------------------------------------------------
    for (auto content : myData.sphereSets) {
      for (auto created : create(*content))
        rootGeoms.push_back(created);
    }
    
    for (auto content : myData.capsuleSets)
      for (auto created : create(*content))
        rootGeoms.push_back(created);
    
    // ------------------------------------------------------------------
    // render all cylinders
    // -----------------------------------------------------------------
    for (auto content : myData.cylinderSets)
      for (auto created : create(*content))
        rootGeoms.push_back(created);
    
    // ------------------------------------------------------------------
    // render all individual meshes
    // -----------------------------------------------------------------
    for (auto content : myData.triangleMeshes) {
      auto created = create(*content);
      auto meshGroup = createGroup(created,{});
      rootInstances.groups.push_back(meshGroup);
      affine3f xfm;
      rootInstances.xfms.push_back((const affine3f&)xfm);
    }
    
    // ------------------------------------------------------------------
    // render all structured volumes
    // -----------------------------------------------------------------
    for (auto vol : myData.structuredVolumes) {
      std::pair<std::string,anari::Volume> createdVolume = create(*vol);
      if (createdVolume.second) {
        rootVolumes.push_back(createdVolume.second);
        volumesByXFName[createdVolume.first].push_back(createdVolume.second);
      }
    }
    for (auto vol : myData.nanovdbVolumes) {
      std::pair<std::string,anari::Volume> createdVolume = create(*vol);
      if (createdVolume.second) {
        rootVolumes.push_back(createdVolume.second);
        volumesByXFName[createdVolume.first].push_back(createdVolume.second);
      }
    }
    // ------------------------------------------------------------------
    // render all *UN*-structured volumes
    // -----------------------------------------------------------------
    for (auto vol : myData.unsts) {
      std::pair<std::string,anari::Volume> createdVolume = create(vol);
      if (createdVolume.second) {
        rootVolumes.push_back(createdVolume.second);
        volumesByXFName[createdVolume.first].push_back(createdVolume.second);
      }
    }
    // ------------------------------------------------------------------
    // render all *AMR* volumes
    // -----------------------------------------------------------------
    for (auto vol : myData.amr) {
      std::pair<std::pair<std::string,anari::Volume>,std::vector<anari::Surface>>
        created = create(*vol);
      if (created.first.second) {
        rootVolumes.push_back(created.first.second);
        volumesByXFName[created.first.first].push_back(created.first.second);
      }
      for (auto surf : created.second)
        rootGeoms.push_back(surf);
    }
    // ==================================================================
    // now that all light and instances have been _created_ and
    // appended to the respective arrays, add these to the model
    // ==================================================================

    rootGroup = createGroup(rootGeoms,{});
    rootInstances.groups.push_back(rootGroup);
    rootInstances.xfms.push_back(affine3f{});
    
    // 'attach' the lights to the root group
    setLights(rootGroup,lights);
    
    // attach volumes to instances
    volumeGroup = createGroup({},rootVolumes);
    
    rootInstances.groups.push_back(volumeGroup);
    rootInstances.xfms.push_back(affine3f{});
      
    // ------------------------------------------------------------------
    // finally - specify top-level instances for all the stuff we
    // generated
    // -----------------------------------------------------------------

    // apply current (or, if none set yet, default) transfer
    // functions to all volumes, by xfName

    setInstances(rootInstances.groups,rootInstances.xfms);
  }

  void AnariDeviceRenderer
  ::setInstances(const std::vector<anari::Group> &groups,
                 const std::vector<affine3f> &xfms)
  {
    // auto device = device;
    // auto model  = global->model;
    std::vector<anari::Instance> instances;
    for (int i=0;i<groups.size();i++) {
      anari::Instance inst
        = anari::newObject<anari::Instance>(anari.device,"transform");
      
      anari::setParameter(anari.device, inst, "id", i);
      anari::setParameter(anari.device, inst, "group", groups[i]);

      // vec3f rc = randomColor(i);
      // anari::math::float4 instColor(rc.x,rc.y,rc.z,1.f);
      // anari::setParameter(anari.device, inst, "color", instColor);

      const affine3f xfm = xfms[i];

      anari::math::mat4 axf = anari::math::identity;
      axf[0].x = xfm.l.vx.x;
      axf[0].y = xfm.l.vx.y;
      axf[0].z = xfm.l.vx.z;
      axf[1].x = xfm.l.vy.x;
      axf[1].y = xfm.l.vy.y;
      axf[1].z = xfm.l.vy.z;
      axf[2].x = xfm.l.vz.x;
      axf[2].y = xfm.l.vz.y;
      axf[2].z = xfm.l.vz.z;
      axf[3].x = xfm.p.x;
      axf[3].y = xfm.p.y;
      axf[3].z = xfm.p.z;
      anari::setParameter(anari.device, inst, "transform", axf);
      anari::commitParameters(anari.device, inst);
      instances.push_back(inst);
    }
    anari::setAndReleaseParameter
      (anari.device,
       anari.world,
       "instance",
       anari::newArray1D(anari.device,
                         instances.data(),instances.size()));
    anari::commitParameters(anari.device, anari.world);    
  }

  void AnariDeviceRenderer
  ::setLights(anari::Group rootGroup,
              const std::vector<anari::Light> &lights)
  {
    if (!lights.empty()) {
      anari::setParameterArray1D
        (anari.device, anari.world,
         "light", lights.data(),lights.size());
    }
    anari::commitParameters(anari.device,anari.world);
  }

  std::vector<anari::Surface>
  AnariDeviceRenderer::create(const hs::Cylinders &content)
  {
    bool hasColors = content.colors.size();
      
    anari::Material material
      = materialLibrary.getOrCreate(content.material,hasColors);
    anari::Geometry geom
      = anari::newObject<anari::Geometry>(anari.device, "cylinder");
    anari::setParameterArray1D
      (anari.device, geom, "vertex.position",
       (const anari::math::float3*)content.vertices.data(),
       content.vertices.size());
    if (!content.indices.empty()) {
      anari::setParameterArray1D
        (anari.device, geom, "primitive.index",
         (const anari::math::uint2*)content.indices.data(),
         content.indices.size());
    }
    if (content.radii.empty()) {
      std::vector<float> radii;
      for (int i=0;i<content.vertices.size();i++)
        radii.push_back((float)content.radius);
      anari::setParameterArray1D
        (anari.device, geom, "primitive.radius",
         (const float*)radii.data(),
         radii.size());
    } else {
      anari::setParameterArray1D
        (anari.device, geom, "primitive.radius",
         (const float*)content.radii.data(),
         content.radii.size());
    }

    if (hasColors) {
      if (!content.colors.empty()) {
        std::vector<vec4f> color;
        for (auto col : content.colors)
          color.push_back(vec4f(col.x,col.y,col.z,1.f));
        if (color.size() == content.vertices.size()) {
          anari::setParameterArray1D
            (anari.device, geom, "vertex.color",
             (const anari::math::float4*)color.data(),
             color.size());
        } else {
          anari::setParameterArray1D
            (anari.device, geom, "primitive.color",
             (const anari::math::float4*)color.data(),
             color.size());
        }
      }
    }
    
    anari::commitParameters(anari.device, geom);

    anari::Surface  surface = anari::newObject<anari::Surface>(anari.device);
    anari::setAndReleaseParameter(anari.device, surface, "geometry", geom);
    anari::setParameter(anari.device, surface, "material", material);
    anari::commitParameters(anari.device, surface);

    return { surface };
  }
  
  
  std::vector<anari::Surface>
  AnariDeviceRenderer::create(const hs::SphereSet &content)
  {
    bool hasColor = !content.colors.empty();
    anari::Material material
      = materialLibrary.getOrCreate(content.material,hasColor);
    anari::Geometry geom
      = anari::newObject<anari::Geometry>(anari.device, "sphere");
    anari::setParameterArray1D
      (anari.device, geom, "vertex.position",
       (const anari::math::float3*)content.origins.data(),
       content.origins.size());
    if (!content.colors.empty()) {
      anari::setParameterArray1D
        (anari.device, geom, "vertex.color",
         (const anari::math::float3*)content.colors.data(),
         content.origins.size());
    }
    if (content.radii.empty()) {
      anari::setParameter(anari.device,geom,"radius",(float)content.radius);
    } else {
      anari::setParameterArray1D
        (anari.device, geom, "vertex.radius",
         (const float*)content.radii.data(),
         content.radii.size());
    }

    anari::commitParameters(anari.device, geom);

    anari::Surface  surface = anari::newObject<anari::Surface>(anari.device);
    anari::setAndReleaseParameter(anari.device, surface, "geometry", geom);
    anari::setParameter(anari.device, surface, "material", material);
    anari::commitParameters(anari.device, surface);

    return { surface };
  }

  void AnariDeviceRenderer::applyTransferFunction(const std::string &xfName,
                                                  const TransferFunction &xf)
  {
    auto volumes = volumesByXFName.find(xfName);
    if (volumes == volumesByXFName.end())
      return;

    for (auto vol : volumes->second) {
      // auto principledIt = principledScatterByVolume.find(vol);
      // const bool isPrincipled = principledIt != principledScatterByVolume.end();
      int N = xf.colorMap.size();
      auto colorArray = anari::newArray1D(anari.device,ANARI_FLOAT32_VEC3,N);
      auto alphaArray = anari::newArray1D(anari.device,ANARI_FLOAT32,N);
      vec3f *colors = (vec3f*)anariMapArray(anari.device,colorArray);
      float *alphas = (float*)anariMapArray(anari.device,alphaArray);
      for (int i=0;i<N;i++) {
        auto c = xf.colorMap[i];
        colors[i] = vec3f(c.x,c.y,c.z);
        alphas[i] = c.w;
      }
      anariUnmapArray(anari.device,colorArray);
      anariUnmapArray(anari.device,alphaArray);
      anari::setAndReleaseParameter
        (anari.device,vol,"color",colorArray);
      anari::setAndReleaseParameter
        (anari.device,vol,"opacity",alphaArray);

      float unitDist = powf(1.05f,xf.baseDensity - 100.f);
      anari::setParameter(anari.device, vol,
                          "unitDistance",
                          unitDist
                          // xf.baseDensity
                          );
      range1f valueRange = xf.getDomain();
      if (isUnsetTransferFunctionDomain(valueRange))
        valueRange = {0.f, 1.f};
      anariSetParameter(anari.device, vol, "valueRange",
                        ANARI_FLOAT32_BOX1,
                        &valueRange.lower);

      anari::commitParameters(anari.device, vol);
    }
  }
  
  void AnariDeviceRenderer::renderMiniScene(mini::Scene::SP mini)
  {
    // ------------------------------------------------------------------
    // set light(s) for given mini scene
    // ------------------------------------------------------------------
    for (auto ml : mini->quadLights)
      createAndAdd(ml);
    for (auto dl : mini->dirLights)
      createAndAdd(dl);
    if (mini->envMapLight)
      createAndAdd(*mini->envMapLight);

    // ------------------------------------------------------------------
    // render all (possibly instanced) triangle meshes from mini format
    // ------------------------------------------------------------------
    std::map<mini::Object::SP, anari::Group> miniGroups;
    for (auto inst : mini->instances) {
      if (!miniGroups[inst->object])
        miniGroups[inst->object] = render(inst->object);
      if (miniGroups[inst->object]) {
        rootInstances.groups.push_back(miniGroups[inst->object]);
        rootInstances.xfms.push_back((const affine3f&)inst->xfm);
      }
    }
  }

  
  void AnariDeviceRenderer::createAndAdd(const mini::QuadLight &ml)
  {
    anari::Light light = anari::newObject<anari::Light>
      (anari.device,"quad");
    assert(light);
    anari::setParameter(anari.device,light,"position",
                        (const anari::math::float3&)ml.corner);
    anari::setParameter(anari.device,light,"edge1",
                        (const anari::math::float3&)ml.edge0);
    anari::setParameter(anari.device,light,"edge2",
                        (const anari::math::float3&)ml.edge1);

    float intensity = reduce_max(ml.emission);
    vec3f color = ml.emission / intensity;
    anari::setParameter(anari.device,light,"color",
                        (const anari::math::float3&)color);
    anari::setParameter(anari.device,light,"intensity",
                        intensity);
    anari::commitParameters(anari.device,light);
    lights.push_back(light);
  }
  
  void AnariDeviceRenderer::createAndAdd(const mini::DirLight &ml)
  {
    anari::Light light = anari::newObject<anari::Light>
      (anari.device,"directional");
    assert(light);
    anari::setParameter(anari.device,light,"direction",(const anari::math::float3&)ml.direction);
    anari::setParameter(anari.device,light,"irradiance",2.f*average(ml.radiance));
    anari::commitParameters(anari.device,light);
    lights.push_back(light);
  }
        
  bool AnariDeviceRenderer::hasExplicitBackground() const
  {
    auto &bgColor = hayMaker->localPartitions->replicated.globalRenderSettings.bgColor;
    return !isnan(bgColor.x) && bgColor.x >= 0.f;
  }

  void AnariDeviceRenderer::createAndAdd(const mini::EnvMapLight &ml)
  {
    std::cout << MINI_TERMINAL_YELLOW
              << "#hs: creating env-map light ..."
              << MINI_TERMINAL_DEFAULT << std::endl;
    // auto device = device;
    vec2i size = ml.texture->size;
    anari::Array2D radiance
      = anariNewArray2D(anari.device, nullptr,nullptr,nullptr,
                        ANARI_FLOAT32_VEC3,
                        (size_t)size.x,(size_t)size.y);
    vec3f *as3f = (vec3f*)anariMapArray(anari.device,radiance);
    for (int i=0;i<size.x*size.y;i++) {
      as3f[i]
        = (const vec3f&)((vec4f*)ml.texture->data.data())[i];
    }
    anariUnmapArray(anari.device,radiance);
    anari::commitParameters(anari.device,radiance);
    
    anari::Light light = anari::newObject<anari::Light>(anari.device,"hdri");
    anari::setAndReleaseParameter(anari.device,light,"radiance",radiance);
    vec3f up = ml.transform.l.vz;
    vec3f dir = - ml.transform.l.vx;

    std::cout << "setting HDRI orientation dir = " << dir << ", up = " << up << std::endl;
    anari::setParameter(anari.device,light,"up",
                        (const anari::math::float3&)up);
    anari::setParameter(anari.device,light,"direction",
                        (const anari::math::float3&)dir);
    anari::setParameter(anari.device,light,"scale",1.f);
    // show the env map, unless the user asked for a specific background;
    // it still illuminates the scene, and shows up in reflections
    anari::setParameter(anari.device,light,"visible",!hasExplicitBackground());
    anari::commitParameters(anari.device,light);
    lights.push_back(light);
  }

  std::pair<std::string,anari::Volume>
  AnariDeviceRenderer::create(const StructuredVolume &vol)
  {
    anari::math::int3 volumeDims = (const anari::math::int3&)vol.dims;
      
    auto field = anari::newObject<anari::SpatialField>
      (anari.device, "structuredRegular");
    anari::setParameter(anari.device, field, "origin",
                        (const anari::math::float3&)vol.gridOrigin);
    anari::setParameter(anari.device, field, "spacing",
                        (const anari::math::float3&)vol.gridSpacing);
    if (vol.texelFormat == "float") {
      anari::setParameterArray3D
        (anari.device, field, "data", (const float *)vol.rawData.data(),
         volumeDims.x, volumeDims.y, volumeDims.z);
    } else if (vol.texelFormat == "uint8_t") {
      anari::setParameterArray3D
        (anari.device, field, "data", (const uint8_t *)vol.rawData.data(),
         volumeDims.x, volumeDims.y, volumeDims.z);
    } else if (vol.texelFormat == "uint16_t") {
      std::cout << "volume with uint16s, converting to float" << std::endl;
      static std::vector<float> volumeAsFloats(vol.rawData.size()/2);
      for (size_t i=0;i<volumeAsFloats.size();i++)
        volumeAsFloats[i] = ((uint16_t*)vol.rawData.data())[i]
          * (1.f/((1<<16)-1));
      anari::setParameterArray3D
        (anari.device, field, "data", (const float *)volumeAsFloats.data(),
         volumeDims.x, volumeDims.y, volumeDims.z);
    } else {
      throw std::runtime_error("un-supported scalar type in haymaker"
                               " structured volume");
    }
        
    anari::commitParameters(anari.device, field);

    return { vol.xfName, createVolume(field, volumeScatterSettings.medium) };
  }

  std::pair<std::string,anari::Volume>
  AnariDeviceRenderer::create(const NanoVDBVolume &vol)
  {
    auto field = anari::newObject<anari::SpatialField>(anari.device,
                                                       "nanovdb");
    anari::setParameterArray1D(anari.device, field, "data",
                               vol.data.data(), vol.data.size());
    anari::commitParameters(anari.device, field);
    return { vol.xfName, createVolume(field, volumeScatterSettings.medium) };
  }

  void AnariDeviceRenderer
  ::createDefaultColorMapper(const range1f &inputRange,
                                     const std::vector<vec4f> &colorMap)
  {
    if (inputRange.empty()) return;
    
    anari::Sampler scalarMapper
      = anari::newObject<anari::Sampler>(anari.device,"image1D");
    anari::setParameterArray1D(anari.device, scalarMapper, "image",
                               (const anari::math::float4*)colorMap.data(),
                               colorMap.size());
    // guard against constant scalar fields, which have a zero-width range
    float width = inputRange.upper-inputRange.lower;
    float scale = width > 0.f ? 1.f / width : 1.f;
    struct {
      vec4f v0,v1,v2,v3;
    } xfm;
    // matrix is column-major, so the offset goes into the last column
    xfm.v0={scale,0.f,0.f,0.f};
    xfm.v1={0.f,1.f,0.f,0.f};
    xfm.v2={0.f,0.f,1.f,0.f};
    xfm.v3={-inputRange.lower*scale,0.f,0.f,1.f};
    anariSetParameter(anari.device,scalarMapper,
                      "inTransform",
                      ANARI_FLOAT32_MAT4,
                      &xfm);
    anari::setParameter(anari.device,scalarMapper,
                        "inAttribute","attribute1");
    anari::setParameter(anari.device,scalarMapper,
                        "filter","linear");
    anari::commitParameters(anari.device,scalarMapper);
    std::cout << "color mapper created" << std::endl;
    defaultColorMapper = scalarMapper;
  }

  anari::Surface
  AnariDeviceRenderer::create(const mini::Mesh::SP &miniMesh)
  {
    anari::Material material
      = materialLibrary.getOrCreate(miniMesh->material);

#if 1
    static bool testBarneyPlugins = (std::getenv("BARNEY_PLUGINS_TEST_TRIANGLES") != nullptr);
    anari::Geometry mesh
      = anari::newObject<anari::Geometry>(anari.device,
                                          testBarneyPlugins
                                          ? "triangle@awt"
                                          : "triangle");
#else
    anari::Geometry mesh
      = anari::newObject<anari::Geometry>(anari.device, "triangle");
#endif
    anari::setParameterArray1D(anari.device, mesh, "vertex.position",
                               (const anari::math::float3*)miniMesh->vertices.data(),
                               miniMesh->vertices.size());
    anari::setParameterArray1D(anari.device, mesh, "primitive.index",
                               (const anari::math::uint3*)miniMesh->indices.data(),
                               miniMesh->indices.size());
    if (!miniMesh->texcoords.empty())
      if (miniMesh->texcoords.size() == miniMesh->vertices.size()) {
        anari::setParameterArray1D(anari.device, mesh, "vertex.attribute0",
                                   (const anari::math::float2*)miniMesh->texcoords.data(),
                                   miniMesh->texcoords.size());
      } else if (miniMesh->texcoords.size() == 3*miniMesh->indices.size()) {
        anari::setParameterArray1D(anari.device, mesh, "faceVarying.attribute0",
                                   (const anari::math::float2*)miniMesh->texcoords.data(),
                                   miniMesh->texcoords.size());
      } else  {
        PING;
        PRINT(miniMesh->texcoords.size());
        PRINT(miniMesh->vertices.size());
        PRINT(miniMesh->indices.size());
      }
#if 1
    if (!miniMesh->normals.empty()) {
      if (miniMesh->normals.size() == miniMesh->vertices.size()) {
        anari::setParameterArray1D(anari.device, mesh, "vertex.normal",
                                   (const anari::math::float3*)miniMesh->normals.data(),
                                   miniMesh->normals.size());
      } else if (miniMesh->normals.size() == 3*miniMesh->indices.size()) {
        anari::setParameterArray1D(anari.device, mesh, "faceVarying.normal",
                                   (const anari::math::float3*)miniMesh->normals.data(),
                                   miniMesh->normals.size());
      } else  {
        PING;
        PRINT(miniMesh->normals.size());
        PRINT(miniMesh->vertices.size());
        PRINT(miniMesh->indices.size());
      }
    }
#endif
    anari::commitParameters(anari.device, mesh);

    anari::Surface  surface = anari::newObject<anari::Surface>(anari.device);
    anari::setAndReleaseParameter(anari.device, surface, "geometry", mesh);
    anari::setParameter(anari.device, surface, "material", material);
    anari::commitParameters(anari.device, surface);

    return surface;
  }
  
  std::vector<anari::Surface>
  AnariDeviceRenderer::create(const hs::TriangleMesh &content)
  {
    bool colorMapped = content.colors.size();
    
    anari::Sampler scalarMapper
      = content.scalars.perVertex.empty()
      ? anari::Sampler{}
      : defaultColorMapper;
    anari::Material material
      = materialLibrary.getOrCreate(content.material,colorMapped,scalarMapper);
    anari::Geometry geom
      = anari::newObject<anari::Geometry>(anari.device, "triangle");
    anari::setParameterArray1D
      (anari.device, geom, "vertex.position",
       (const anari::math::float3*)content.vertices.data(),
       content.vertices.size());
    if (!content.normals.empty()) {
      if (content.normals.size() == content.vertices.size()) {
        anari::setParameterArray1D
          (anari.device, geom, "vertex.normal",
           (const anari::math::float3*)content.normals.data(),
           content.normals.size());
      } else  if (content.normals.size() == 3*content.indices.size()) {
        anari::setParameterArray1D
          (anari.device, geom, "faceVarying.normal",
           (const anari::math::float3*)content.normals.data(),
           content.normals.size());
      } else {
        PING;
        PRINT(content.normals.size());
        PRINT(content.vertices.size());
        PRINT(content.indices.size());
      }
    }
    anari::setParameterArray1D
      (anari.device, geom, "primitive.index",
       (const anari::math::uint3*)content.indices.data(),
       content.indices.size());
    if (!content.colors.empty()) {
      anari::setParameterArray1D
        (anari.device, geom, "vertex.color",
         (const anari::math::float3*)content.colors.data(),
         content.colors.size());
    }
    if (!content.scalars.perVertex.empty()) {
      anari::setParameterArray1D
        (anari.device, geom, "vertex.attribute1",
         (const float*)content.scalars.perVertex.data(),
         content.scalars.perVertex.size());
    }
          
    anari::commitParameters(anari.device, geom);

    anari::Surface  surface = anari::newObject<anari::Surface>(anari.device);
    anari::setAndReleaseParameter(anari.device, surface, "geometry", geom);
    anari::setParameter(anari.device, surface, "material", material);
    anari::commitParameters(anari.device, surface);

    return {surface};
  }
  
  std::vector<anari::Surface>
  AnariDeviceRenderer::create(const hs::Capsules &caps)
  {
    bool hasColorAttribute = (caps.colors.size()>0);
    anari::Material material
      = materialLibrary.getOrCreate(caps.material,hasColorAttribute);
    std::vector<vec3f> position;
    std::vector<float> radius;
    std::vector<vec4f> color;
    std::vector<uint32_t> index;
    for (auto idx : caps.indices) {
      index.push_back(position.size());
      position.push_back((const vec3f&)caps.vertices[idx.x]);
      position.push_back((const vec3f&)caps.vertices[idx.y]);
      radius.push_back(caps.vertices[idx.x].w);
      radius.push_back(caps.vertices[idx.y].w);
      if (!caps.colors.empty()) {
        color.push_back(caps.colors[idx.x]);
        color.push_back(caps.colors[idx.y]);
      }
    }
    anari::Geometry geom
      = anari::newObject<anari::Geometry>(anari.device, "curve");
    anari::setParameterArray1D
      (anari.device, geom, "vertex.position",
       (const anari::math::float3*)position.data(),
       position.size());
    anari::setParameterArray1D
      (anari.device, geom, "vertex.radius",
       (const float*)radius.data(),
       radius.size());
    anari::setParameterArray1D
      (anari.device, geom, "primitive.index",
       (const uint32_t*)index.data(),
       index.size());
    if (!caps.colors.empty()) {
      anari::setParameterArray1D
        (anari.device, geom, "vertex.color",
         (const anari::math::float4*)color.data(),
         color.size());
    }
    anari::commitParameters(anari.device, geom);

    anari::Surface  surface = anari::newObject<anari::Surface>(anari.device);
    anari::setAndReleaseParameter(anari.device, surface, "geometry", geom);
    anari::setParameter(anari.device, surface, "material", material);
    anari::commitParameters(anari.device, surface);

    return { surface };
  }
  
  std::pair<std::pair<std::string,anari::Volume>,std::vector<anari::Surface>>
  AnariDeviceRenderer::create(const TAMRVolume &input)
  {
    auto field = anari::newObject<anari::SpatialField>(anari.device, "blockStructured");
    if (!field)
      return {};

    // one per block:
    std::vector<vec3i> blockOrigins;
    std::vector<vec3i> blockDims;
    std::vector<int>   blockLevels;

    // for (int i=0;i<input.model->refinementOfLevel.size();i++)
    //   if (input.model->refinementOfLevel[i] != (1<<i))
    //     throw std::runtime_error("un-supported non-binary refinement");
    bool hasGhosts = 0;
    for (auto &grid : input.model->grids) {
      blockOrigins.push_back((const vec3i&)grid.origin);
      blockDims.push_back((const vec3i&)grid.dims);
      blockLevels.push_back(grid.level);
      if (grid.numGhostCells > 0)
        hasGhosts = true;
    }
          
    anari::setParameter(anari.device, field, "origin",
                        (const anari::math::float3&)input.gridOrigin);
    anari::setParameter(anari.device, field, "spacing",
                        (const anari::math::float3&)input.gridSpacing);
    anari::setParameterArray1D
      (anari.device, field, "block.level",
       (const int *)blockLevels.data(),
       blockLevels.size());
    anari::setParameterArray1D
      (anari.device, field, "block.origin",
       ANARI_INT32_VEC3,
       (const anari::math::int3 *)blockOrigins.data(),
       blockOrigins.size());
    anari::setParameterArray1D
      (anari.device, field, "block.dimensions",
       ANARI_INT32_VEC3,
       (const anari::math::int3 *)blockDims.data(),
       blockDims.size());
    if (hasGhosts) {
      throw std::runtime_error("model has ghost cells, anari can't do that yet; use tamrStripGhosts to remove those");
      // std::cout << "model has ghost cells, need to extract non-ghosted grids... " << std::endl;
      // size_t numCellsNoGhosts = 0;
      // for (auto grid : input.model->grids)
      //   numCellsNoGhosts += grid.numInnerCells();
      // std::vector<float> extracted(numCellsNoGhosts);
      // const float *in
      //   = input.model->scalars.data()
      //   + input.model->fieldMetas[input.fieldID].offset;
      // float *out = extracted.data();
      // for (auto grid : input.model->grids) {
      //   int Ng = grid.numGhostCells;
      //   vec3i N = (const vec3i&)grid.dims + Ng;
      //   for (int iz=0;iz<N.z;iz++)
      //     for (int iy=0;iy<N.y;iy++)
      //       for (int ix=0;ix<N.x;ix++) {
      //         float f_in = *in++;
      //         if (ix < Ng) continue;
      //         if (iy < Ng) continue;
      //         if (iz < Ng) continue;
      //         if (ix-Ng >= grid.dims.x) continue;
      //         if (iy-Ng >= grid.dims.y) continue;
      //         if (iz-Ng >= grid.dims.z) continue;
      //         *out++ = f_in;
      //       }
      // }
      // anari::setParameterArray1D
      //   (anari.device, field, "data",
      //    ANARI_FLOAT32,
      //    (const float *)extracted.data(),
      //    extracted.size());
    } else {
      range1f range;
      const float *data = (const float *)input.model->scalars.data()
        + input.model->fieldMetas[input.fieldID].offset;
      for (int i=0;i<input.model->numCellsAcrossAllGrids;i++)
        range.extend(data[i]);
      anari::setParameterArray1D
        (anari.device, field, "data",
         ANARI_FLOAT32,
         data,
         input.model->numCellsAcrossAllGrids);
    }

    anari::commitParameters(anari.device, field);

    // ------------------------------------------------------------------
    // now we have the field, create volume and iso-surface(s)
    // ------------------------------------------------------------------
    anari::Volume volume = {};
    if (input.showVolume)
      volume = createVolume(field, volumeScatterSettings.medium);
    std::vector<anari::Surface> isoSurfaces;
    auto createIso = [&](float isoValue, vec4f color) {
      if (isnan(isoValue)) return;
      anari::Geometry geom
        = anari::newObject<anari::Geometry>(anari.device,"isosurface");
      anari::setParameter(anari.device,geom,"isovalue",isoValue);
      anari::setParameter(anari.device,geom,"field",field);
      anari::commitParameters(anari.device, geom);

      anari::Material  material = anari::newObject<anari::Material>(anari.device, "matte");
      anari::setParameter(anari.device, material,
                          "color", (const anari::math::float4 &)color);
      anari::commitParameters(anari.device, material);
      
      anari::Surface  surface = anari::newObject<anari::Surface>(anari.device);
      anari::setAndReleaseParameter(anari.device, surface, "geometry", geom);
      anari::setParameter(anari.device, surface, "material", material);
      anari::commitParameters(anari.device, surface);

      isoSurfaces.push_back(surface);
    };
    createIso(input.iso0,input.color0);
    createIso(input.iso1,input.color1);
    createIso(input.iso2,input.color2);
    createIso(input.iso3,input.color3);
    
    return { { input.xfName, volume }, isoSurfaces };
  }
  
  std::pair<std::string,anari::Volume> AnariDeviceRenderer
  ::create(const UMeshVolume::SP &vol)
  {
    auto mesh = vol->mesh;
    assert(mesh);

#if 1
    static bool testBarneyPlugins = (std::getenv("BARNEY_PLUGINS_TEST_UNSTRUCTURED") != nullptr);
    auto field  
      = anari::newObject<anari::SpatialField>(anari.device,
                                          testBarneyPlugins
                                          ? "unstructured@awt"
                                          : "unstructured");
#else
    auto field = anari::newObject<anari::SpatialField>(anari.device, "unstructured");
#endif

    anari::setParameterArray1D
      (anari.device, field, "vertex.position",
       (const anari::math::float3 *)mesh->vertices.data(),
       mesh->vertices.size());
    anari::setParameterArray1D
      (anari.device, field, "vertex.data",
       (const float *)mesh->perVertex->values.data(),
       mesh->perVertex->values.size());
    std::vector<uint8_t>  cellTypeData;
    std::vector<uint32_t> cellBeginData;
    std::vector<uint32_t> indexData;

    // this isn't fully spec'ed yet
    enum { _VTK_TET = 10, _VTK_HEX=12, _VTK_WEDGE=13, _VTK_PYR=14, _VTK_POLYHEDRON=42 };
    enum { _ANARI_TET = 0, _ANARI_HEX=1, _ANARI_WEDGE=2, _ANARI_PYR=3 };
    for (auto prim : mesh->tets) {
      cellTypeData.push_back(_VTK_TET);
      cellBeginData.push_back((uint32_t)indexData.size());
      for (int i=0;i<prim.numVertices;i++)
        indexData.push_back(prim[i]);
    }
    for (auto prim : mesh->pyrs) {
      cellTypeData.push_back(_VTK_PYR);
      cellBeginData.push_back((uint32_t)indexData.size());
      for (int i=0;i<prim.numVertices;i++)
        indexData.push_back(prim[i]);
    }
    for (auto prim : mesh->wedges) {
      cellTypeData.push_back(_VTK_WEDGE);
      cellBeginData.push_back((uint32_t)indexData.size());
      for (int i=0;i<prim.numVertices;i++)
        indexData.push_back(prim[i]);
    }
    for (auto prim : mesh->hexes) {
      cellTypeData.push_back(_VTK_HEX);
      cellBeginData.push_back((uint32_t)indexData.size());
      for (int i=0;i<prim.numVertices;i++)
        indexData.push_back(prim[i]);
    }
    for (int i=0;i<(int)mesh->polyOffsets.size();i++) {
      cellTypeData.push_back(_VTK_POLYHEDRON);
      cellBeginData.push_back((uint32_t)indexData.size());
      // copy this polyhedron's face stream into the index array
      int streamOfs = mesh->polyOffsets[i];
      int numFaces = mesh->polyFaceStream[streamOfs];
      int pos = streamOfs;
      int streamEnd;
      if (i+1 < (int)mesh->polyOffsets.size())
        streamEnd = mesh->polyOffsets[i+1];
      else
        streamEnd = (int)mesh->polyFaceStream.size();
      for (int j = pos; j < streamEnd; j++)
        indexData.push_back(mesh->polyFaceStream[j]);
    }
    
    anari::setParameterArray1D
      (anari.device, field, "cell.type",
       (const uint8_t *)cellTypeData.data(),
       cellTypeData.size());
    anari::setParameterArray1D
      (anari.device, field, "cell.index",
       (const uint32_t *)cellBeginData.data(),
       cellBeginData.size());
    anari::setParameterArray1D
      (anari.device, field, "index",
       (const uint32_t *)indexData.data(),
       indexData.size());

    anari::commitParameters(anari.device, field);
    
    return { vol->xfName, createVolume(field, volumeScatterSettings.medium) };
  }


  std::pair<anari::Material,std::string>
  AnariDeviceRenderer::create(mini::Metal::SP metal)
  {
    anari::Material material
      = anari::newObject<anari::Material>(anari.device, "physicallyBased");
    anari::setParameter(anari.device,material,"alphaMode","blend");
    
    vec3f baseColor = metal->k * float (1.f/ M_PI);
    anari::setParameter(anari.device,material,"baseColor",
                        (const anari::math::float3&)baseColor);
    anari::setParameter(anari.device,material,"alphaMode","blend");
    anari::setParameter(anari.device,material,"metallic",1.f);
    anari::setParameter(anari.device,material,"opacity",1.f);
    anari::setParameter(anari.device,material,"roughness",metal->roughness);
    anari::setParameter(anari.device,material,"ior",metal->eta.x);
    anari::commitParameters(anari.device,material);
    return {material,"baseColor"};
  }
  
  std::pair<anari::Material,std::string>
  AnariDeviceRenderer::create(mini::MetallicPaint::SP metal)
  {
    anari::Material material
      = anari::newObject<anari::Material>(anari.device, "physicallyBased");
    anari::setParameter(anari.device,material,"alphaMode","blend");

    vec3f baseColor = (const vec3f&)metal->shadeColor;
    anari::setParameter(anari.device,material,"baseColor",
                        (const anari::math::float3&)baseColor);
    anari::setParameter(anari.device,material,"alphaMode","blend");
    anari::setParameter(anari.device,material,"metallic",1.f);
    anari::setParameter(anari.device,material,"opacity",1.f);
    anari::setParameter(anari.device,material,"roughness",metal->glitterSpread);
    anari::setParameter(anari.device,material,"ior",1.f/metal->eta);
    anari::setParameter(anari.device,material,"specular",.0f);
    anari::setParameter(anari.device,material,"clearcoat",.0f);
    anari::setParameter(anari.device,material,"transmission",.0f);
    anari::commitParameters(anari.device, material);
    return {material,"baseColor"};
  }

  
  std::pair<anari::Material,std::string>
  AnariDeviceRenderer::create(mini::Matte::SP matte)
  {
    anari::Material material
      = anari::newObject<anari::Material>(anari.device, "matte");
    anari::setParameter(anari.device,material,"alphaMode","blend");

    vec3f color = matte->reflectance / 3.14f;
    anari::setParameter(anari.device,material,"color",
                        (const anari::math::float3&)color);
    anari::commitParameters(anari.device, material);
    return {material,"color"};
  }
  
  std::pair<anari::Material,std::string>
  AnariDeviceRenderer::create(mini::ANARIMaterial::SP disney)
  {
    anari::Material material
      = anari::newObject<anari::Material>(anari.device, "physicallyBased");

#define STRINGIFY(x) #x
#define TOSTRING(x) STRINGIFY(x)    
#define SET_FLOAT1(name) anari::setParameter(anari.device,material,STRINGIFY(name),disney->name)
#define SET_FLOAT3(name) anari::setParameter(anari.device,material,STRINGIFY(name),(anari::math::float3&)disney->name)
#define SET_INT(name) anari::setParameter(anari.device,material,STRINGIFY(name),disney->name)
#define SET_TEXTURE(name) \
    if (disney->name##_texture) { \
      anari::Sampler tex = textureLibrary.getOrCreate(disney->name##_texture); \
      if (tex) anari::setParameter(anari.device,material,STRINGIFY(name),tex);\
    }

    SET_FLOAT3(baseColor);
    SET_TEXTURE(baseColor);
    SET_FLOAT1(opacity);
    SET_TEXTURE(opacity);
    SET_FLOAT1(metallic);
    SET_TEXTURE(metallic);
    SET_FLOAT1(roughness);
    SET_TEXTURE(roughness);
    SET_TEXTURE(normal);
    SET_FLOAT3(emissive);
    SET_TEXTURE(emissive);
    SET_TEXTURE(occlusion);
    // (anari wants this as a string)
    anari::setParameter(anari.device,material,"alphaMode",
                        disney->alphaMode == mini::ANARIMaterial::AM_OPAQUE
                        ? "opaque"
                        : (disney->alphaMode == mini::ANARIMaterial::AM_MASK
                           ? "mask" : "blend"));
    SET_FLOAT1(alphaCutoff);
    SET_FLOAT1(specular);
    SET_TEXTURE(specular);
    SET_FLOAT3(specularColor);
    SET_TEXTURE(specularColor);
    SET_FLOAT1(clearcoat);
    SET_TEXTURE(clearcoat);
    SET_FLOAT1(clearcoatRoughness);
    SET_TEXTURE(clearcoatRoughness);
    SET_TEXTURE(clearcoatNormal);
    SET_FLOAT1(transmission);
    SET_TEXTURE(transmission);
    SET_FLOAT1(ior);
    SET_TEXTURE(ior);
    SET_FLOAT1(thickness);
    SET_TEXTURE(thickness);
    SET_FLOAT1(attenuationDistance);
    SET_FLOAT3(attenuationColor);
    SET_TEXTURE(attenuationColor);
    SET_FLOAT3(sheenColor);
    SET_TEXTURE(sheenColor);
    SET_FLOAT1(sheenRoughness);
    SET_TEXTURE(sheenRoughness);
    SET_FLOAT1(iridescence);
    SET_TEXTURE(iridescence);
    SET_FLOAT1(iridescenceIor);
    SET_TEXTURE(iridescenceIor);
    SET_FLOAT1(iridescenceThickness);
    SET_TEXTURE(iridescenceThickness);

    anari::commitParameters(anari.device, material);
    return {material,"baseColor"};
  }
  
  std::pair<anari::Material,std::string>
  AnariDeviceRenderer::create(mini::DisneyMaterial::SP disney)
  {
    anari::Material material
      = anari::newObject<anari::Material>(anari.device, "physicallyBased");
    anari::setParameter(anari.device,material,"alphaMode","blend");

    anari::setParameter(anari.device,material,"baseColor",
                        (const anari::math::float3&)disney->baseColor);
    anari::setParameter(anari.device,material,"metallic",disney->metallic);
    anari::setParameter(anari.device,material,"opacity",1.f-disney->transmission);
    anari::setParameter(anari.device,material,"roughness",disney->roughness);
    // Disney implicit specular 0.5 → F0=0.04 ≡ ANARI specular=1 at ior 1.5.
    // Old Barney ignored this parameter and always used NVisii's 0.5.
    anari::setParameter(anari.device,material,"specular",1.f);
    anari::setParameter(anari.device,material,"specularColor",
                        anari::math::float3(1.f, 1.f, 1.f));
    anari::setParameter(anari.device,material,"clearcoat",.0f);
    anari::setParameter(anari.device,material,"ior",disney->ior);
    if (disney->colorTexture) {
      anari::Sampler tex = textureLibrary.getOrCreate(disney->colorTexture);
      if (tex) anari::setParameter(anari.device,material,"baseColor",tex);
    }

    anari::commitParameters(anari.device, material);
    return {material,"baseColor"};
  }

  std::pair<anari::Material,std::string> AnariDeviceRenderer::create(mini::Dielectric::SP dielectric)
  {
    // auto device = device;

    anari::Material material
      = anari::newObject<anari::Material>(anari.device, "physicallyBased");

    anari::setParameter(anari.device,material,"alphaMode","blend");
    anari::setParameter(anari.device,material,"ior",dielectric->etaInside);
    anari::setParameter(anari.device,material,"transmission",1.f);
    anari::setParameter(anari.device,material,"metallic",0.f);
    anari::setParameter(anari.device,material,"specular",1.f);
    anari::setParameter(anari.device,material,"specularColor",
                        anari::math::float3(1.f, 1.f, 1.f));
    anari::setParameter(anari.device,material,"roughness",0.f);

    anari::commitParameters(anari.device, material);
    return {material,"baseColor"};
  }

  std::pair<anari::Material,std::string> AnariDeviceRenderer::create(mini::Plastic::SP plastic)
  {
    anari::Material material
      = anari::newObject<anari::Material>(anari.device, "physicallyBased");

    anari::setParameter(anari.device,material,"alphaMode","blend");
    anari::setParameter(anari.device,material,"ior",plastic->eta);
    /* this is almost certainly wrong, but in the embree imported
       xml files all the plastic's have Ks==1.f and only non-one
       value is pigmentcolor... */
    vec3f base = min(plastic->Ks,plastic->pigmentColor);;
    anari::setParameter(anari.device,material,"baseColor",(const anari::math::float3&)base);
    anari::setParameter(anari.device,material,"transmission",0.f);
    anari::setParameter(anari.device,material,"metallic",0.f);
    anari::setParameter(anari.device,material,"specular",1.f);
    anari::setParameter(anari.device,material,"specularColor",
                        anari::math::float3(1.f, 1.f, 1.f));
    anari::setParameter(anari.device,material,"roughness",plastic->roughness);

    anari::commitParameters(anari.device, material);
    return {material,"baseColor"};
  }
  
  
  std::pair<anari::Material,std::string>
  AnariDeviceRenderer::create(mini::Material::SP miniMat)
  {
    static std::set<std::string> typesCreated;
    if (typesCreated.find(miniMat->toString()) == typesCreated.end()) {
      std::cout
        << MINI_TERMINAL_YELLOW
        << "#hs: creating at least one instance of material *** "
        << miniMat->toString() << " ***"
        << MINI_TERMINAL_DEFAULT << std::endl;
      typesCreated.insert(miniMat->toString());
    }

    if (mini::Plastic::SP plastic
        = miniMat->as<mini::Plastic>())
      return create(plastic);
    if (mini::DisneyMaterial::SP disney
        = miniMat->as<mini::DisneyMaterial>())
      return create(disney);
    if (mini::ANARIMaterial::SP anari
        = miniMat->as<mini::ANARIMaterial>())
      return create(anari);
    if (mini::Dielectric::SP dielectric
        = miniMat->as<mini::Dielectric>())
      return create(dielectric);
    if (mini::MetallicPaint::SP metallicPaint
        = miniMat->as<mini::MetallicPaint>())
      return create(metallicPaint);
    if (mini::Matte::SP matte
        = miniMat->as<mini::Matte>())
      return create(matte);
    if (mini::Metal::SP metal
        = miniMat->as<mini::Metal>())
      return create(metal);
    if (mini::Dielectric::SP dielectric
        = miniMat->as<mini::Dielectric>())
      return create(dielectric);
    // if (mini::ThinGlass::SP thinGlass = miniMat->as<mini::ThinGlass>())
    //   return create(thinGlass);
    // throw std::runtime_error("could not create barney material for mini mat "
    //                          +miniMat->toString());

    std::cout << MINI_TERMINAL_RED
              << "#warning: do not know how to realize mini material '"
              << miniMat->toString() << "'; replacing with matte gray"
              << MINI_TERMINAL_DEFAULT << std::endl;
    
    anari::Material material
      = anari::newObject<anari::Material>(anari.device, "matte");
    anari::setParameter(anari.device,material,"alphaMode","blend");
    anari::math::float3 color(.7f,.7f,.7f);
    anari::setParameter(anari.device,material,"color",color);
    anari::commitParameters(anari.device, material);
    return {material,"color"};
  }
  
    
}
